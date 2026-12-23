// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/*
 * RF GEIGER - a Geiger counter for Wi-Fi.
 *
 * Port of the M5StickC Plus2 "rf-geiger" sketch. Every frame the radio hears
 * in promiscuous mode (management, data and control: ACK / Block-ACK frames
 * of Wi-Fi 6 traffic count too) rolls a die weighted by its RSSI. A hit
 * gives a short click on the buzzer and a red flash of one LED, with a
 * Geiger-tube style dead time. The radio hops channels, but stays on the
 * busiest one most of the time, so a nearby burst is followed.
 *
 *   UP / DOWN    : range  NEAR / MID / FAR (RSSI floor that still clicks)
 *   LEFT / RIGHT : sensitivity 1..4 (click chance per strong frame)
 *   A            : output SND+LED / SND / LED / MUTE (saved in NVS)
 *   B            : band 2.4+5 / 2.4 / 5 GHz
 *   hold B       : quit
 *
 * The screen only uses white on black, outlines and fill patterns, so it
 * reads the same on any 1bpp panel.
 */
#include "menu_rf_geiger.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Arduboy2.h"
#include "bsp_pong.h"
#include "button_driver.h"
#include "buzzer.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "input_events.h"
#include "nvs.h"
#include "poom_led_rainbow.h"
#include "poom_sbus.h"
#include "poom_scanner_core.h"
#include "poom_wifi_ctrl.h"
#include "ws2812.h"

#define POOM_MENU_RESUME_TOPIC "poom/menu/resume"
#define GEIGER_TAG             "rf_geiger"
#define GEIGER_NVS_NS          "rf_geiger"
#define GEIGER_NVS_KEY_OUT     "out"

/* Button events come from iot_button.h (via button_driver.h). Don't define
 * them as macros: #ifndef can't see an enum, and a wrong value shadows it. */

/* ---- How it sounds (values from the M5 original) ---------------------- */
#define GEIGER_CLICK_US     (600U)    /* ~2 periods of the tone: a sharp tick */
#define GEIGER_CLICK_HZ     (3600U)
#define GEIGER_LED_MS       (25U)     /* long enough to see the flash */
#define GEIGER_LED_BRIGHT   (38U)     /* 15% of 255 */
#define GEIGER_DEAD_US      (900LL)   /* dead time, as in a real tube */
#define GEIGER_HOP_MS       (110U)
#define GEIGER_TOP_DBM      (-35)

/* ---- UI timing / geometry --------------------------------------------- */
#define GEIGER_TICK_MS      (100U)
#define GEIGER_CPM_BUCKETS  (50U)     /* 50 x 100 ms = 5 s window for CPM */
#define GEIGER_HIST_PITCH   (3)
#define GEIGER_HIST_LEN     (128 / GEIGER_HIST_PITCH)
#define GEIGER_HIST_EVERY   (5U)      /* one history bar per 500 ms */
#define GEIGER_TOAST_MS     (1200)
#define GEIGER_HINT_MS      (2500)
#define GEIGER_UI_STACK     (4096U)
#define GEIGER_CLICK_STACK  (3072U)

/* ---- Channel model ----------------------------------------------------- */
#if defined(CONFIG_IDF_TARGET_ESP32C5)
#define GEIGER_HAS_5G (1)
static const uint8_t s_channels[] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
    36, 40, 44, 48, 52, 56, 60, 64,
    100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144,
    149, 153, 157, 161, 165,
};
#define GEIGER_2G_COUNT (13U)
#else
#define GEIGER_HAS_5G (0)
static const uint8_t s_channels[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
#define GEIGER_2G_COUNT (13U)
#endif
#define GEIGER_CH_COUNT (sizeof(s_channels) / sizeof(s_channels[0]))

typedef enum { BAND_BOTH = 0, BAND_2G, BAND_5G, BAND_COUNT } geiger_band_t;
typedef enum { OUT_SND_LED = 0, OUT_SND, OUT_LED, OUT_MUTE, OUT_COUNT } geiger_out_t;
typedef enum { RANGE_NEAR = 0, RANGE_MID, RANGE_FAR, RANGE_COUNT } geiger_range_t;
#define SENS_COUNT (4U)

static const char *const s_band_name[BAND_COUNT] = {"2.4+5G", "2.4G", "5G"};
static const char *const s_out_name[OUT_COUNT] = {"SND+LED", "SND", "LED", "MUTE"};
static const char *const s_range_name[RANGE_COUNT] = {"NEAR", "MID", "FAR"};
/* Weakest RSSI that can still click, per range. */
static const int8_t s_range_floor[RANGE_COUNT] = {-70, -82, -95};
/* Click chance per frame at full strength; index 0 = least sensitive. */
static const float s_sens_p[SENS_COUNT] = {0.03f, 0.10f, 0.30f, 1.0f};

typedef struct {
    uint8_t button;
    uint8_t event;
} geiger_btn_t;

/* ---- State shared with the Wi-Fi / timer callbacks (static: never freed
 * while a late callback could still run). ------------------------------ */
static volatile bool s_running;
static volatile bool s_ui_busy;
static volatile uint8_t s_band = BAND_BOTH;
static volatile uint8_t s_out = OUT_SND_LED;
static volatile uint8_t s_range = RANGE_FAR;
static volatile uint8_t s_sens = 2U;
static volatile uint8_t s_cur_ch = 1U;
static volatile uint32_t s_n_frames;
static volatile uint32_t s_n_clicks;
static volatile int8_t s_peak_rssi = -127;
static float s_ch_score[GEIGER_CH_COUNT];
static int8_t s_ch_lut[166];
static uint8_t s_explore_idx;
static int64_t s_last_click_us;
static portMUX_TYPE s_click_mux = portMUX_INITIALIZER_UNLOCKED;

static TaskHandle_t s_ui_task;
static TaskHandle_t s_click_task;
static QueueHandle_t s_buttons;
static esp_timer_handle_t s_hop_timer;
static bool s_subscribed;
static bool s_wifi_on;
static const char s_sbus_user[] = "menu_rf_geiger";

/* LED strip */
static ws2812_strip_t s_strip;
static bool s_strip_ok;
static bool s_rainbow_was_running;

/* UI-only state */
static uint16_t s_cpm_bucket[GEIGER_CPM_BUCKETS];
static uint8_t s_cpm_head;
static uint8_t s_hist[GEIGER_HIST_LEN];
static uint8_t s_hist_head;
static uint32_t s_hist_acc;
static uint8_t s_hist_tick;
static uint32_t s_cpm;
static uint32_t s_fps;
static float s_cps;
static int8_t s_shown_rssi = -127;
static char s_toast[24];
static int64_t s_toast_until_us;

/* ======================================================================= */
/* Settings                                                                */
/* ======================================================================= */

static void geiger_load_prefs_(void)
{
    nvs_handle_t h;
    uint8_t v;
    if(nvs_open(GEIGER_NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    if(nvs_get_u8(h, GEIGER_NVS_KEY_OUT, &v) == ESP_OK && v < OUT_COUNT) s_out = v;
    nvs_close(h);
}

static void geiger_save_prefs_(void)
{
    nvs_handle_t h;
    if(nvs_open(GEIGER_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if(nvs_set_u8(h, GEIGER_NVS_KEY_OUT, s_out) == ESP_OK) (void)nvs_commit(h);
    nvs_close(h);
}

static inline bool geiger_snd_(void) { return s_out == OUT_SND_LED || s_out == OUT_SND; }
static inline bool geiger_led_(void) { return s_out == OUT_SND_LED || s_out == OUT_LED; }

static bool geiger_band_has_(uint8_t idx)
{
    if(s_band == BAND_2G) return idx < GEIGER_2G_COUNT;
    if(s_band == BAND_5G) return idx >= GEIGER_2G_COUNT;
    return true;
}

/* ======================================================================= */
/* Radio                                                                   */
/* ======================================================================= */

/* 0 at the floor, 1 at -35 dBm; squared so near and far differ more. */
static inline float geiger_weight_(int rssi, int floor_dbm)
{
    float w = (float)(rssi - floor_dbm) / (float)(GEIGER_TOP_DBM - floor_dbm);
    if(w < 0.0f) w = 0.0f;
    if(w > 1.0f) w = 1.0f;
    return w * w;
}

static void geiger_trigger_(int rssi)
{
    if(s_out == OUT_MUTE || s_ui_busy || s_click_task == NULL) return;
    const float p = s_sens_p[s_sens] * geiger_weight_(rssi, s_range_floor[s_range]);
    if((float)(esp_random() >> 8) * (1.0f / 16777216.0f) >= p) return;

    const int64_t now = esp_timer_get_time();
    bool fire = false;
    portENTER_CRITICAL(&s_click_mux);
    if(now - s_last_click_us >= GEIGER_DEAD_US)
    {
        s_last_click_us = now;
        fire = true;
    }
    portEXIT_CRITICAL(&s_click_mux);
    if(!fire) return;
    s_n_clicks++;
    xTaskNotifyGive(s_click_task);
}

static void geiger_rx_cb_(void *buf, wifi_promiscuous_pkt_type_t type)
{
    (void)type;
    if(!s_running || buf == NULL) return;
    const wifi_pkt_rx_ctrl_t *rx = &((const wifi_promiscuous_pkt_t *)buf)->rx_ctrl;
    const int rssi = rx->rssi;
    s_n_frames++;
    if(rssi > s_peak_rssi) s_peak_rssi = (int8_t)rssi;
    const uint8_t ch = (uint8_t)rx->channel;
    if(ch < sizeof(s_ch_lut) && s_ch_lut[ch] >= 0)
    {
        s_ch_score[s_ch_lut[ch]] += 0.05f + geiger_weight_(rssi, -95);
    }
    geiger_trigger_(rssi);
}

/* Stay on the busiest channel of the band most of the time; one hop in
 * four (or when it is quiet) visit the next channel so new bursts are found. */
static void geiger_hop_cb_(void *arg)
{
    (void)arg;
    if(!s_running) return;
    int best = -1;
    for(uint8_t i = 0U; i < GEIGER_CH_COUNT; ++i)
    {
        s_ch_score[i] *= 0.93f;
        if(!geiger_band_has_(i)) continue;
        if(best < 0 || s_ch_score[i] > s_ch_score[best]) best = i;
    }
    if(best < 0) return;

    uint8_t idx;
    if(s_ch_score[best] < 1.0f || (esp_random() & 3U) == 0U)
    {
        for(uint8_t n = 0U; n < 2U * GEIGER_CH_COUNT; ++n)
        {
            s_explore_idx = (uint8_t)((s_explore_idx + 1U) % GEIGER_CH_COUNT);
            if(geiger_band_has_(s_explore_idx) && (s_explore_idx != best || n > GEIGER_CH_COUNT)) break;
        }
        idx = s_explore_idx;
    }
    else
    {
        idx = (uint8_t)best;
    }
    if(!geiger_band_has_(idx)) idx = (uint8_t)best;
    if(s_channels[idx] != s_cur_ch)
    {
        s_cur_ch = s_channels[idx];
        (void)esp_wifi_set_channel(s_cur_ch, WIFI_SECOND_CHAN_NONE);
    }
}

static esp_err_t geiger_wifi_start_(void)
{
    esp_err_t err;
    memset(s_ch_lut, -1, sizeof(s_ch_lut));
    for(uint8_t i = 0U; i < GEIGER_CH_COUNT; ++i) s_ch_lut[s_channels[i]] = (int8_t)i;

    (void)poom_scanner_core_stop(); /* release a former promiscuous owner */
    err = poom_wifi_ctrl_init_null();
    if(err != ESP_OK) return err;
    s_wifi_on = true;
#if GEIGER_HAS_5G
    (void)esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO);
#endif
    s_cur_ch = 1U;
    (void)esp_wifi_set_channel(s_cur_ch, WIFI_SECOND_CHAN_NONE);

    /* Control frames matter: Wi-Fi 6 / 11ac data the chip can't decode is
     * still answered by ACK / Block-ACK at legacy rates, which it hears. */
    const wifi_promiscuous_filter_t filter = {
        .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA |
                       WIFI_PROMIS_FILTER_MASK_CTRL,
    };
    const wifi_promiscuous_filter_t ctrl = {.filter_mask = WIFI_PROMIS_CTRL_FILTER_MASK_ALL};
    if((err = esp_wifi_set_promiscuous_filter(&filter)) != ESP_OK) return err;
    if((err = esp_wifi_set_promiscuous_ctrl_filter(&ctrl)) != ESP_OK) return err;
    if((err = esp_wifi_set_promiscuous_rx_cb(geiger_rx_cb_)) != ESP_OK) return err;
    if((err = esp_wifi_set_promiscuous(true)) != ESP_OK) return err;

    const esp_timer_create_args_t args = {.callback = geiger_hop_cb_, .name = "geiger_hop"};
    if((err = esp_timer_create(&args, &s_hop_timer)) != ESP_OK) return err;
    return esp_timer_start_periodic(s_hop_timer, GEIGER_HOP_MS * 1000ULL);
}

static void geiger_wifi_stop_(void)
{
    if(s_hop_timer != NULL)
    {
        (void)esp_timer_stop(s_hop_timer);
        (void)esp_timer_delete(s_hop_timer);
        s_hop_timer = NULL;
    }
    if(s_wifi_on)
    {
        (void)esp_wifi_set_promiscuous(false);
        (void)esp_wifi_set_promiscuous_rx_cb(NULL);
        (void)poom_wifi_ctrl_deinit();
        s_wifi_on = false;
    }
}

/* ======================================================================= */
/* Click output (own task: Wi-Fi callback only notifies)                   */
/* ======================================================================= */

static void geiger_led_set_(bool on)
{
    if(!s_strip_ok) return;
    ws2812_clear(&s_strip);
    if(on) ws2812_set_pixel(&s_strip, 0, 255, 0, 0, 0); /* first LED, red */
    (void)ws2812_show(&s_strip);
}

static void geiger_click_task_(void *arg)
{
    (void)arg;
    bool led_lit = false;
    int64_t led_off_us = 0;
    while(s_running)
    {
        TickType_t wait = portMAX_DELAY;
        if(led_lit)
        {
            const int64_t left = led_off_us - esp_timer_get_time();
            wait = (left <= 0) ? 0 : pdMS_TO_TICKS((uint32_t)(left / 1000) + 1U);
        }
        const uint32_t hits = ulTaskNotifyTake(pdTRUE, wait);
        if(!s_running) break;
        if(hits > 0U && !s_ui_busy)
        {
            if(geiger_led_())
            {
                if(!led_lit) geiger_led_set_(true);
                led_lit = true;
                led_off_us = esp_timer_get_time() + GEIGER_LED_MS * 1000LL;
            }
            if(geiger_snd_())
            {
                (void)ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 4096U);
                (void)ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
                esp_rom_delay_us(GEIGER_CLICK_US);
                (void)ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0U);
                (void)ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
            }
        }
        if(led_lit && (esp_timer_get_time() >= led_off_us || !geiger_led_()))
        {
            geiger_led_set_(false);
            led_lit = false;
        }
    }
    if(led_lit) geiger_led_set_(false);
    TaskHandle_t ui = s_ui_task;
    s_click_task = NULL;
    if(ui != NULL) xTaskNotifyGive(ui);
    vTaskDelete(NULL);
}

static void geiger_output_init_(void)
{
    buzzer_init(PIN_NUM_BUZZER);
    (void)ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, GEIGER_CLICK_HZ);
    s_rainbow_was_running = poom_led_rainbow_deinit();
    s_strip_ok = (ws2812_init(&s_strip, PIN_NUM_WS2812, PIN_NUM_LEDS, false, 10000000) == ESP_OK);
    if(s_strip_ok)
    {
        ws2812_set_brightness(&s_strip, GEIGER_LED_BRIGHT);
        geiger_led_set_(false);
    }
}

static void geiger_output_release_(void)
{
    buzzer_tone(0U, 0U);
    if(s_strip_ok)
    {
        geiger_led_set_(false);
        ws2812_deinit(&s_strip);
        s_strip_ok = false;
    }
    poom_led_rainbow_init();
    if(s_rainbow_was_running) (void)poom_led_rainbow_start();
    s_rainbow_was_running = false;
}

/* Short confirmation chirp, only when sound is on. */
static void geiger_chirp_(uint32_t hz)
{
    if(!geiger_snd_()) return;
    s_ui_busy = true;
    buzzer_tone(hz, 35U);
    (void)ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, GEIGER_CLICK_HZ);
    s_ui_busy = false;
}

/* ======================================================================= */
/* Screen (1bpp: white on black, outlines and patterns only)               */
/* ======================================================================= */

static uint8_t geiger_log_level_(float cps, uint8_t steps)
{
    /* 0..1000 clicks/s on a log scale. */
    if(cps <= 0.0f) return 0U;
    float v = log10f(1.0f + cps) / 3.0f;
    if(v > 1.0f) v = 1.0f;
    uint8_t n = (uint8_t)(v * (float)steps + 0.5f);
    if(n == 0U) n = 1U;
    return n;
}

static void geiger_draw_text_right_(int16_t right_x, int16_t y, const char *s)
{
    poom_arduboy_draw_tiny_text((int16_t)(right_x - poom_arduboy_tiny_text_width(s)), y, s, WHITE);
}

static void geiger_render_(void)
{
    char buf[24];
    poom_arduboy_clear();

    /* Header: inverted bar. */
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, 9, WHITE);
    poom_arduboy_draw_tiny_text(2, 2, "RF GEIGER", BLACK);
    const char *band = s_band_name[s_band];
    poom_arduboy_draw_tiny_text((int16_t)(126 - poom_arduboy_tiny_text_width(band)), 2, band, BLACK);

    /* Big CPM number. */
    (void)snprintf(buf, sizeof(buf), "%lu", (unsigned long)s_cpm);
    poom_arduboy_set_text_size(2);
    poom_arduboy_set_cursor(2, 12);
    (void)poom_arduboy_print(buf);
    poom_arduboy_set_text_size(1);
    const int16_t num_w = (int16_t)(12 * (int16_t)strlen(buf));
    poom_arduboy_draw_tiny_text((int16_t)(4 + num_w), 22, "CPM", WHITE);

    /* Right column: channel, peak RSSI, frames/s. */
    (void)snprintf(buf, sizeof(buf), "CH %u", (unsigned)s_cur_ch);
    geiger_draw_text_right_(126, 12, buf);
    if(s_shown_rssi > -127) (void)snprintf(buf, sizeof(buf), "%dDBM", (int)s_shown_rssi);
    else (void)snprintf(buf, sizeof(buf), "--DBM");
    geiger_draw_text_right_(126, 19, buf);
    (void)snprintf(buf, sizeof(buf), "%luF/S", (unsigned long)s_fps);
    geiger_draw_text_right_(126, 26, buf);

    /* Meter: 25 segments, outlined when off, solid when on. */
    const uint8_t segs = 25U;
    const uint8_t lit = geiger_log_level_(s_cps, segs);
    for(uint8_t i = 0U; i < segs; ++i)
    {
        const int16_t x = (int16_t)(1 + i * 5);
        if(i < lit) poom_arduboy_fill_rect(x, 33, 4, 6, WHITE);
        else poom_arduboy_draw_pixel((int16_t)(x + 1), 38, WHITE);
    }

    /* History: newest bar on the right, log height, 11 px tall. */
    for(uint8_t i = 0U; i < GEIGER_HIST_LEN; ++i)
    {
        const uint8_t h = s_hist[(uint8_t)((s_hist_head + i) % GEIGER_HIST_LEN)];
        if(h == 0U) continue;
        const int16_t x = (int16_t)(1 + i * GEIGER_HIST_PITCH);
        poom_arduboy_fill_rect(x, (int16_t)(52 - h), 2, h, WHITE);
    }
    for(int16_t x = 0; x < ARDUBOY_WIDTH; x += 2) poom_arduboy_draw_pixel(x, 53, WHITE);

    /* Toast (setting change / hint) over the history, inverted box. */
    if(esp_timer_get_time() < s_toast_until_us && s_toast[0] != '\0')
    {
        const int16_t w = (int16_t)(poom_arduboy_tiny_text_width(s_toast) + 8);
        const int16_t x = (int16_t)((ARDUBOY_WIDTH - w) / 2);
        poom_arduboy_fill_rect((int16_t)(x - 1), 40, (int16_t)(w + 2), 11, BLACK);
        poom_arduboy_fill_rect(x, 41, w, 9, WHITE);
        poom_arduboy_draw_tiny_text((int16_t)(x + 4), 43, s_toast, BLACK);
    }

    /* Footer: range, sensitivity boxes, output mode. */
    (void)snprintf(buf, sizeof(buf), "R:%s", s_range_name[s_range]);
    poom_arduboy_draw_tiny_text(1, 57, buf, WHITE);
    poom_arduboy_draw_tiny_text(38, 57, "S:", WHITE);
    for(uint8_t i = 0U; i < SENS_COUNT; ++i)
    {
        const int16_t x = (int16_t)(47 + i * 6);
        if(i <= s_sens) poom_arduboy_fill_rect(x, 57, 4, 5, WHITE);
        else poom_arduboy_draw_rect(x, 57, 4, 5, WHITE);
    }
    geiger_draw_text_right_(127, 57, s_out_name[s_out]);

    poom_arduboy_display();
}

static void geiger_toast_(const char *text, int ms)
{
    (void)snprintf(s_toast, sizeof(s_toast), "%s", text);
    s_toast_until_us = esp_timer_get_time() + (int64_t)ms * 1000LL;
}

static void geiger_update_stats_(void)
{
    static uint32_t prev_clicks;
    static uint32_t prev_frames;
    static uint8_t sec_tick;
    static uint32_t sec_frames;

    const uint32_t clicks = s_n_clicks;
    const uint32_t frames = s_n_frames;
    const uint16_t dc = (uint16_t)(clicks - prev_clicks);
    sec_frames += frames - prev_frames;
    prev_clicks = clicks;
    prev_frames = frames;

    s_cpm_bucket[s_cpm_head] = dc;
    s_cpm_head = (uint8_t)((s_cpm_head + 1U) % GEIGER_CPM_BUCKETS);
    uint32_t sum = 0U;
    uint32_t last_sec = 0U;
    for(uint8_t i = 0U; i < GEIGER_CPM_BUCKETS; ++i) sum += s_cpm_bucket[i];
    for(uint8_t k = 1U; k <= 10U; ++k)
    {
        last_sec += s_cpm_bucket[(uint8_t)((s_cpm_head + GEIGER_CPM_BUCKETS - k) % GEIGER_CPM_BUCKETS)];
    }
    s_cpm = sum * (60U / 5U);
    s_cps += 0.35f * ((float)last_sec - s_cps);

    s_hist_acc += dc;
    if(++s_hist_tick >= GEIGER_HIST_EVERY)
    {
        /* clicks per 500 ms -> per s, log height 0..11 px */
        s_hist[s_hist_head] = geiger_log_level_((float)s_hist_acc * 2.0f, 11U);
        s_hist_head = (uint8_t)((s_hist_head + 1U) % GEIGER_HIST_LEN);
        s_hist_acc = 0U;
        s_hist_tick = 0U;
    }

    if(++sec_tick >= 10U)
    {
        s_fps = sec_frames;
        sec_frames = 0U;
        sec_tick = 0U;
        s_shown_rssi = s_peak_rssi;
        s_peak_rssi = -127;
    }
}

static void geiger_reset_ui_(void)
{
    memset(s_cpm_bucket, 0, sizeof(s_cpm_bucket));
    memset(s_hist, 0, sizeof(s_hist));
    memset(s_ch_score, 0, sizeof(s_ch_score));
    s_cpm_head = s_hist_head = s_hist_tick = 0U;
    s_hist_acc = s_cpm = s_fps = 0U;
    s_cps = 0.0f;
    s_shown_rssi = s_peak_rssi = -127;
    s_n_clicks = s_n_frames = 0U;
    s_last_click_us = 0;
    s_explore_idx = 0U;
}

/* ======================================================================= */
/* Input + lifecycle                                                       */
/* ======================================================================= */

static void geiger_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx)
{
    (void)user_ctx;
    if(!s_running || s_buttons == NULL || msg == NULL || msg->len < sizeof(button_event_msg_t)) return;
    button_event_msg_t ev;
    memcpy(&ev, msg->data, sizeof(ev));
    if(ev.event != BUTTON_SINGLE_CLICK && ev.event != BUTTON_LONG_PRESS_START) return;
    const geiger_btn_t b = {.button = ev.button, .event = ev.event};
    (void)xQueueSend(s_buttons, &b, 0);
}

/* Returns false when the app should quit. */
static bool geiger_handle_button_(const geiger_btn_t *b)
{
    char t[24];
    if(b->event == BUTTON_LONG_PRESS_START)
    {
        return b->button != BUTTON_B;
    }
    switch(b->button)
    {
        case BUTTON_UP:
            if(s_range + 1U < RANGE_COUNT) s_range++;
            (void)snprintf(t, sizeof(t), "RANGE %s", s_range_name[s_range]);
            geiger_toast_(t, GEIGER_TOAST_MS);
            geiger_chirp_(1200U + 400U * s_range);
            break;
        case BUTTON_DOWN:
            if(s_range > 0U) s_range--;
            (void)snprintf(t, sizeof(t), "RANGE %s", s_range_name[s_range]);
            geiger_toast_(t, GEIGER_TOAST_MS);
            geiger_chirp_(1200U + 400U * s_range);
            break;
        case BUTTON_RIGHT:
            if(s_sens + 1U < SENS_COUNT) s_sens++;
            (void)snprintf(t, sizeof(t), "SENSITIVITY %u/4", (unsigned)(s_sens + 1U));
            geiger_toast_(t, GEIGER_TOAST_MS);
            geiger_chirp_(2400U + 400U * s_sens);
            break;
        case BUTTON_LEFT:
            if(s_sens > 0U) s_sens--;
            (void)snprintf(t, sizeof(t), "SENSITIVITY %u/4", (unsigned)(s_sens + 1U));
            geiger_toast_(t, GEIGER_TOAST_MS);
            geiger_chirp_(2400U + 400U * s_sens);
            break;
        case BUTTON_A:
            s_out = (uint8_t)((s_out + 1U) % OUT_COUNT);
            geiger_save_prefs_();
            (void)snprintf(t, sizeof(t), "OUTPUT %s", s_out_name[s_out]);
            geiger_toast_(t, GEIGER_TOAST_MS);
            geiger_chirp_(2000U);
            break;
        case BUTTON_B:
#if GEIGER_HAS_5G
            s_band = (uint8_t)((s_band + 1U) % BAND_COUNT);
#else
            s_band = BAND_2G;
#endif
            for(uint8_t i = 0U; i < GEIGER_CH_COUNT; ++i) s_ch_score[i] = 0.0f;
            (void)snprintf(t, sizeof(t), "BAND %s", s_band_name[s_band]);
            geiger_toast_(t, GEIGER_TOAST_MS);
            geiger_chirp_(1000U);
            break;
        default:
            break;
    }
    return true;
}

static void geiger_ui_task_(void *arg)
{
    (void)arg;
    TickType_t last = xTaskGetTickCount();
    while(s_running)
    {
        geiger_btn_t b;
        const TickType_t now = xTaskGetTickCount();
        const TickType_t elapsed = now - last;
        const TickType_t wait = elapsed >= pdMS_TO_TICKS(GEIGER_TICK_MS) ? 0 :
                                pdMS_TO_TICKS(GEIGER_TICK_MS) - elapsed;
        if(xQueueReceive(s_buttons, &b, wait) == pdTRUE)
        {
            if(!geiger_handle_button_(&b)) break;
            geiger_render_();
            continue;
        }
        last = xTaskGetTickCount();
        geiger_update_stats_();
        geiger_render_();
    }

    /* ---- teardown ---- */
    ESP_LOGI(GEIGER_TAG, "exit");
    s_running = false;
    geiger_wifi_stop_();
    if(s_click_task != NULL)
    {
        xTaskNotifyGive(s_click_task);
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
    }
    geiger_output_release_();
    if(s_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", geiger_button_cb_, (void *)s_sbus_user);
        s_subscribed = false;
    }
    if(s_buttons != NULL)
    {
        vQueueDelete(s_buttons);
        s_buttons = NULL;
    }
    s_ui_task = NULL;
    const uint8_t token = 1U;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
    vTaskDelete(NULL);
}

static void geiger_fail_(const char *what, esp_err_t err)
{
    char line[24];
    ESP_LOGE(GEIGER_TAG, "%s failed: %s", what, esp_err_to_name(err));
    s_running = false;
    geiger_wifi_stop_();
    geiger_output_release_();
    if(s_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", geiger_button_cb_, (void *)s_sbus_user);
        s_subscribed = false;
    }
    if(s_buttons != NULL)
    {
        vQueueDelete(s_buttons);
        s_buttons = NULL;
    }
    poom_arduboy_clear();
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, 9, WHITE);
    poom_arduboy_draw_tiny_text(2, 2, "RF GEIGER", BLACK);
    (void)snprintf(line, sizeof(line), "%s ERR %d", what, (int)err);
    poom_arduboy_draw_tiny_text(4, 28, line, WHITE);
    poom_arduboy_display();
    vTaskDelay(pdMS_TO_TICKS(1500));
    const uint8_t token = 1U;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
}

void menu_rf_geiger_show(void)
{
    if(s_running) return;
    ESP_LOGI(GEIGER_TAG, "open");
    geiger_load_prefs_();
    geiger_reset_ui_();
#if !GEIGER_HAS_5G
    s_band = BAND_2G;
#endif
    s_running = true;

    s_buttons = xQueueCreate(8U, sizeof(geiger_btn_t));
    if(s_buttons == NULL)
    {
        geiger_fail_("QUEUE", ESP_ERR_NO_MEM);
        return;
    }
    s_subscribed = poom_sbus_subscribe_cb("input/button", geiger_button_cb_, (void *)s_sbus_user);
    if(!s_subscribed)
    {
        geiger_fail_("BUTTONS", ESP_FAIL);
        return;
    }

    geiger_toast_("HOLD B TO QUIT", GEIGER_HINT_MS);
    geiger_render_();
    geiger_output_init_();

    if(xTaskCreate(geiger_click_task_, "rf_geiger_clk", GEIGER_CLICK_STACK, NULL, 6, &s_click_task) != pdPASS)
    {
        s_click_task = NULL;
        geiger_fail_("TASK", ESP_ERR_NO_MEM);
        return;
    }
    const esp_err_t err = geiger_wifi_start_();
    if(err != ESP_OK)
    {
        s_running = false;
        xTaskNotifyGive(s_click_task);
        vTaskDelay(pdMS_TO_TICKS(50));
        geiger_fail_("WIFI", err);
        return;
    }
    if(xTaskCreate(geiger_ui_task_, "rf_geiger_ui", GEIGER_UI_STACK, NULL, 4, &s_ui_task) != pdPASS)
    {
        s_running = false;
        xTaskNotifyGive(s_click_task);
        vTaskDelay(pdMS_TO_TICKS(50));
        geiger_fail_("TASK", ESP_ERR_NO_MEM);
    }
}
