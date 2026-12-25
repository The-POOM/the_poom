// SPDX-License-Identifier: GPL-3.0-or-later
/** @file menu_wifi_observer.c
 * @brief Passive Wi-Fi Guard and Recon screens and session lifecycle.
 *
 * The UI owns one bounded observer session and button queue. Reports contain
 * observed network data and are saved only on request. The worker releases
 * its resources before returning to the launcher or opening Fox Hunt.
 */
#include "menu_wifi_guard.h"

#include "Arduboy2.h"
#include "button_driver.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "input_events.h"
#include "menu_fox_hunt.h"
#include "poom_sbus.h"
#include "poom_ui_menu.h"
#include "poom_wifi_observer.h"
#include "sd_card.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WIFI_OBSERVER_STOP_ATTEMPTS     500U
#define WIFI_OBSERVER_STOP_POLL_MS      10U
#define WIFI_OBSERVER_NOTICE_MS         2000U
#define WIFI_OBSERVER_EVENT_WAIT_MS     30U
#define WIFI_OBSERVER_TEARDOWN_RETRY_MS 250U
#define WIFI_OBSERVER_QUEUE_LENGTH      12U
#define WIFI_OBSERVER_TASK_STACK        6144U
#define WIFI_OBSERVER_TASK_PRIORITY     4U
#define WIFI_OBSERVER_LIST_ROWS         4U
#define WIFI_OBSERVER_LIST_FIRST_Y      14U
#define WIFI_OBSERVER_LIST_ROW_HEIGHT   9U
#define WIFI_OBSERVER_TEXT_X            2U
#define WIFI_OBSERVER_TEXT_CHARS        20U
#define WIFI_OBSERVER_FONT_WIDTH        6U
#define WIFI_OBSERVER_DETAIL_TINY_CHARS 29U
#define WIFI_OBSERVER_AP_NAME_CHARS     13U
#define WIFI_OBSERVER_SCROLL_STEP_MS    350U
#define WIFI_OBSERVER_SCROLL_GAP_CHARS  3U
#define WIFI_OBSERVER_RECON_META_X      76U
#define WIFI_OBSERVER_RECON_RIGHT_X     119U
#define WIFI_OBSERVER_RECON_RATE_MS     1000U
#define WIFI_OBSERVER_RECON_MAX_RATE    999U
#define WIFI_OBSERVER_RECON_MAX_CHANNEL 177U

typedef enum
{
    RECON_PROBES,
    RECON_APS,
    RECON_STATIONS,
    RECON_CHANNELS,
    RECON_INFO,
    RECON_PAGE_COUNT
} recon_page_t;

typedef enum
{
    RECON_INFO_APS,
    RECON_INFO_STATIONS,
    RECON_INFO_PROBES,
    RECON_INFO_PACKETS,
    RECON_INFO_DROPPED,
    RECON_INFO_NOT_STORED,
    RECON_INFO_TUNE_ERRORS,
    RECON_INFO_COUNT
} recon_info_t;

typedef enum
{
    GUARD_OVERVIEW,
    GUARD_PWN,
    GUARD_PINE,
    GUARD_MULTI_SSID,
    GUARD_FLOCK,
    GUARD_INDICATORS,
    GUARD_ACTIVITY,
    GUARD_DIAGNOSTICS,
    GUARD_SAVE,
    GUARD_PAGE_COUNT
} guard_page_t;

typedef enum
{
    ROW_AP,
    ROW_STATION,
    ROW_PROBE,
    ROW_ACTIVITY,
    ROW_CHANNEL,
    ROW_INFO
} row_kind_t;
typedef struct
{
    row_kind_t kind;
    uint8_t index;
} row_t;
typedef struct
{
    poom_wifi_observer_t* observer;
    QueueHandle_t buttons;
    uint8_t page;
    uint8_t selected;
    uint8_t menu_selected;
    uint8_t row_count;
    row_t rows[POOM_OBSERVER_APS + POOM_OBSERVER_PROBES +
               POOM_OBSERVER_ACTIVITY_COUNT];
    row_t detail;
    bool recon;
    bool in_menu;
    bool details;
    bool names;
    bool focused;
    bool subscribed;
    esp_err_t error;
    uint32_t notice_until;
    uint32_t selection_ms;
    uint32_t rate_ms;
    uint32_t rate_frames;
    uint16_t packet_rate;
    char notice[22];
} observer_ui_t;
static observer_ui_t* s_ui;
static portMUX_TYPE s_input_lock = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t s_input_queue;
static bool s_stop_requested;
_Static_assert(POOM_OBSERVER_APS + POOM_OBSERVER_PROBES +
                       POOM_OBSERVER_ACTIVITY_COUNT >=
                   POOM_OBSERVER_STATIONS,
               "Rows must also fit every station");
static const char s_user[]               = "wifi_observer";
static const char* const s_guard_pages[] = {
    "OVERVIEW",   "PWNAGOTCHI", "PINE-LIKE",   "MULTI SSID", "FLOCK CANDIDATES",
    "INDICATORS", "ACTIVITY",   "DIAGNOSTICS", "SAVE REPORT"};
static const char* const s_recon_tabs[] = {"PRB", "AP", "STA", "CH", "SYS"};

/** @brief Return monotonic milliseconds modulo 2^32.
 * @return Milliseconds since boot, truncated to 32 bits.
 */
static uint32_t wifi_observer_now_ms_(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/** @brief Log internal/PSRAM headroom and the current UI task stack margin. */
static void wifi_observer_memory_log_(const char* stage)
{
    printf("[wifi_observer] mem %s hp_free=%u hp_largest=%u psram_free=%u "
           "stack_free_words=%u\n",
           stage,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
           (unsigned)uxTaskGetStackHighWaterMark(NULL));
}
/** @brief Check whether a session currently owns the UI state.
 * @return True while a session is active or completing teardown.
 */
bool menu_wifi_observer_is_active(void)
{
    portENTER_CRITICAL(&s_input_lock);
    const bool active = s_ui != NULL;
    portEXIT_CRITICAL(&s_input_lock);
    return active;
}
/** @brief Request shutdown and wait up to approximately five seconds.
 * @return True if ownership was released; false if shutdown is still pending.
 */
bool menu_wifi_observer_stop(void)
{
    portENTER_CRITICAL(&s_input_lock);
    s_stop_requested = true;
    portEXIT_CRITICAL(&s_input_lock);
    for(unsigned i = 0;
        i < WIFI_OBSERVER_STOP_ATTEMPTS && menu_wifi_observer_is_active(); ++i)
    {
        vTaskDelay(pdMS_TO_TICKS(WIFI_OBSERVER_STOP_POLL_MS));
    }
    return !menu_wifi_observer_is_active();
}
/** @brief Notify the launcher that this application has released control. */
static void wifi_observer_resume_menu_(void)
{
    const uint8_t token = 1U;
    (void)poom_sbus_publish("poom/menu/resume", &token, sizeof(token), 0U);
}
/** @brief Draw one clipped display line at the supplied vertical position.
 * @param y Vertical position in display pixels.
 * @param text Non-null NUL-terminated text to draw.
 */
static void wifi_observer_draw_line_(unsigned y, const char* text)
{
    char clipped[WIFI_OBSERVER_TEXT_CHARS + 1U];
    snprintf(clipped, sizeof(clipped), "%.*s", (int)WIFI_OBSERVER_TEXT_CHARS,
             text);
    const size_t width = strlen(clipped) * WIFI_OBSERVER_FONT_WIDTH;
    const unsigned x =
        y == 0U ? (ARDUBOY_WIDTH - width) / 2U : WIFI_OBSERVER_TEXT_X;
    poom_arduboy_set_cursor(x, y == 0U ? 2U : y);
    (void)poom_arduboy_print(clipped);
}
/** @brief Draw a detail line using the compact font for Recon.
 * @param s Active UI session, which selects the font family.
 * @param y Vertical position in display pixels.
 * @param text Non-null NUL-terminated text to draw.
 */
static void wifi_observer_draw_detail_line_(const observer_ui_t* s,
                                            unsigned y,
                                            const char* text)
{
    if(!s->recon)
    {
        wifi_observer_draw_line_(y, text);
        return;
    }
    char clipped[WIFI_OBSERVER_DETAIL_TINY_CHARS + 1U];
    snprintf(clipped, sizeof(clipped), "%.*s",
             (int)WIFI_OBSERVER_DETAIL_TINY_CHARS, text);
    const int16_t width = poom_arduboy_tiny_text_width(clipped);
    const int16_t x = y == 0U ? (int16_t)((ARDUBOY_WIDTH - width) / 2) : 2;
    poom_arduboy_draw_tiny_text(x, (int16_t)(y + 1U), clipped, WHITE);
}
/** @brief Format six MAC address bytes into caller-owned storage.
 * @param out Destination string buffer.
 * @param capacity Destination capacity in bytes.
 * @param mac Address containing six readable bytes.
 */
static void wifi_observer_format_mac_(char* out,
                                      size_t capacity,
                                      const uint8_t* mac)
{
    snprintf(out, capacity, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1],
             mac[2], mac[3], mac[4], mac[5]);
}
/** @brief Queue a button click while the session accepts input.
 * @param msg Bus message containing a button event.
 * @param user Unused subscriber context.
 */
static void wifi_observer_button_cb_(const poom_sbus_msg_t* msg, void* user)
{
    (void)user;
    if(!msg || msg->len < sizeof(button_event_msg_t))
    {
        return;
    }
    button_event_msg_t event;
    memcpy(&event, msg->data, sizeof(event));
    if(event.event != BUTTON_SINGLE_CLICK)
    {
        return;
    }
    portENTER_CRITICAL(&s_input_lock);
    if(s_input_queue)
    {
        (void)xQueueSend(s_input_queue, &event.button, 0U);
    }
    portEXIT_CRITICAL(&s_input_lock);
}
/** @brief Set a temporary message on the active session.
 * @param s Active UI session.
 * @param message Non-null NUL-terminated notice text.
 */
static void wifi_observer_set_notice_(observer_ui_t* s, const char* message)
{
    snprintf(s->notice, sizeof(s->notice), "%.21s", message);
    s->notice_until = wifi_observer_now_ms_() + WIFI_OBSERVER_NOTICE_MS;
}
/** @brief Write a uniquely named JSONL report to the SD card.
 * @param s Active UI session and report source.
 * @return True when report writing and file closing both succeed.
 */
static bool wifi_observer_save_report_(observer_ui_t* s)
{
    if(sd_card_is_not_mounted())
    {
        sd_card_begin();
        if(sd_card_mount() != ESP_OK)
        {
            return false;
        }
    }
    const char* dir = s->recon ? "/wifi_recon" : "/wifi_guard";
    if(sd_card_create_dir(dir) != ESP_OK)
    {
        return false;
    }
    char path[96];
    int descriptor       = -1;
    const uint32_t stamp = wifi_observer_now_ms_();
    for(unsigned sequence = 0; sequence < 256U; ++sequence)
    {
        snprintf(path, sizeof(path),
                 SD_CARD_PATH "%s/session_%010lu_%03u.jsonl", dir,
                 (unsigned long)stamp, sequence);
        descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if(descriptor >= 0)
        {
            break;
        }
        if(errno != EEXIST)
        {
            return false;
        }
    }
    if(descriptor < 0)
    {
        return false;
    }
    FILE* file = fdopen(descriptor, "w");
    if(!file)
    {
        close(descriptor);
        return false;
    }
    const bool ok = poom_observer_model_write_report(
        poom_wifi_observer_model(s->observer), file, wifi_observer_now_ms_(),
        poom_wifi_observer_dropped(s->observer),
        poom_wifi_observer_tune_errors(s->observer));
    return fclose(file) == 0 && ok;
}
/** @brief Return the first applicable observation label for an access point.
 * @param a Observed access point whose flags select the label.
 * @return Pointer to static, NUL-terminated text.
 */
static const char* wifi_observer_ap_marker_(const poom_observer_ap_t* a)
{
    if(a->flags & POOM_OBSERVER_PWNAGOTCHI)
    {
        return "PWN JSON";
    }
    if(a->flags & POOM_OBSERVER_MULTI_SSID)
    {
        return "MULTI SSID";
    }
    if(a->flags & POOM_OBSERVER_SECURITY_CONFLICT)
    {
        return "SEC CONFLICT";
    }
    if(a->flags & POOM_OBSERVER_PINE_CONFIRMED)
    {
        return "PINE HEURISTIC";
    }
    if(a->flags & POOM_OBSERVER_FLOCK_NAME)
    {
        return "FLOCK NAME CANDIDATE";
    }
    if(a->flags & POOM_OBSERVER_FLOCK_OUI)
    {
        return "SHARED OUI CANDIDATE";
    }
    return "PINE CANDIDATE";
}
/** @brief Rebuild the rows of the currently selected Recon tab. */
static void wifi_recon_collect_rows_(observer_ui_t* s,
                                     const poom_observer_model_t* m,
                                     row_t previous)
{
    if(s->page == RECON_APS)
    {
        for(uint8_t i = 0; i < POOM_OBSERVER_APS; ++i)
        {
            if(m->aps[i].used)
            {
                s->rows[s->row_count++] = (row_t) {ROW_AP, i};
            }
        }
    }
    else if(s->page == RECON_STATIONS)
    {
        for(uint8_t i = 0; i < POOM_OBSERVER_STATIONS; ++i)
        {
            if(m->stations[i].used)
            {
                s->rows[s->row_count++] = (row_t) {ROW_STATION, i};
            }
        }
    }
    else if(s->page == RECON_PROBES)
    {
        for(uint8_t i = 0; i < POOM_OBSERVER_PROBES; ++i)
        {
            if(m->probes[i].used)
            {
                s->rows[s->row_count++] = (row_t) {ROW_PROBE, i};
            }
        }
    }
    else if(s->page == RECON_CHANNELS)
    {
        bool present[WIFI_OBSERVER_RECON_MAX_CHANNEL + 1U] = {false};
        for(uint8_t i = 0; i < POOM_OBSERVER_APS; ++i)
        {
            if(m->aps[i].used && m->aps[i].channel <= WIFI_OBSERVER_RECON_MAX_CHANNEL)
            {
                present[m->aps[i].channel] = true;
            }
        }
        for(uint8_t channel = 1U;
            channel <= WIFI_OBSERVER_RECON_MAX_CHANNEL;
            ++channel)
        {
            if(present[channel])
            {
                if(previous.kind == ROW_CHANNEL && previous.index == channel)
                {
                    s->selected = s->row_count;
                }
                s->rows[s->row_count++] = (row_t) {ROW_CHANNEL, channel};
            }
        }
    }
    else
    {
        for(uint8_t i = 0; i < RECON_INFO_COUNT; ++i)
        {
            s->rows[s->row_count++] = (row_t) {ROW_INFO, i};
        }
    }
}

/** @brief Update the Recon packet rate once per second. */
static void wifi_recon_update_rate_(observer_ui_t* s)
{
    const uint32_t now = wifi_observer_now_ms_();
    const uint32_t elapsed = now - s->rate_ms;
    if(elapsed < WIFI_OBSERVER_RECON_RATE_MS)
    {
        return;
    }
    const uint32_t frames = poom_wifi_observer_model(s->observer)->frames;
    const uint32_t received = frames >= s->rate_frames
                                  ? frames - s->rate_frames
                                  : frames;
    const uint32_t rate = (uint32_t)((uint64_t)received * 1000U / elapsed);
    s->packet_rate = (uint16_t)(rate > WIFI_OBSERVER_RECON_MAX_RATE
                                    ? WIFI_OBSERVER_RECON_MAX_RATE
                                    : rate);
    s->rate_frames = frames;
    s->rate_ms = now;
}

/** @brief Rebuild the bounded row list for the currently selected page. */
static void wifi_observer_collect_rows_(observer_ui_t* s)
{
    const poom_observer_model_t* m = poom_wifi_observer_model(s->observer);
    const uint8_t previous_count = s->row_count;
    const row_t previous = s->rows[s->selected];
    s->row_count = 0;
    if(!m || (!s->recon && !s->page))
    {
        return;
    }
    if(s->recon)
    {
        wifi_recon_collect_rows_(s, m, previous);
    }
    else if(s->page <= GUARD_INDICATORS)
    {
        for(uint8_t i = 0; i < POOM_OBSERVER_APS; ++i)
        {
            const poom_observer_ap_t* a = &m->aps[i];
            bool include = false;
            if(s->page == GUARD_PWN)
            {
                include = (a->flags & POOM_OBSERVER_PWNAGOTCHI) != 0;
            }
            else if(s->page == GUARD_PINE)
            {
                include = (a->flags & (POOM_OBSERVER_PINE_OUI |
                                       POOM_OBSERVER_PINE_PATTERN)) != 0;
            }
            else if(s->page == GUARD_MULTI_SSID)
            {
                include = (a->flags & POOM_OBSERVER_MULTI_SSID) != 0;
            }
            else if(s->page == GUARD_FLOCK)
            {
                include = (a->flags & (POOM_OBSERVER_FLOCK_NAME |
                                       POOM_OBSERVER_FLOCK_OUI)) != 0;
            }
            else if(s->page == GUARD_INDICATORS)
            {
                include = a->flags != 0;
            }
            if(a->used && include)
            {
                s->rows[s->row_count++] = (row_t) {ROW_AP, i};
            }
        }
        if(s->page == GUARD_FLOCK || s->page == GUARD_INDICATORS)
        {
            for(uint8_t i = 0; i < POOM_OBSERVER_PROBES; ++i)
            {
                if(m->probes[i].used && m->probes[i].flags)
                {
                    s->rows[s->row_count++] = (row_t) {ROW_PROBE, i};
                }
            }
        }
    }
    else if(s->page == GUARD_ACTIVITY)
    {
        for(uint8_t i = 0; i < POOM_OBSERVER_ACTIVITY_COUNT; ++i)
        {
            if(poom_observer_activity_alert(&m->activity[i],
                                            (poom_observer_activity_kind_t)i,
                                            wifi_observer_now_ms_()))
            {
                s->rows[s->row_count++] = (row_t) {ROW_ACTIVITY, i};
            }
        }
    }
    if(s->selected >= s->row_count)
    {
        if(s->selected != 0U)
        {
            s->selection_ms = wifi_observer_now_ms_();
        }
        s->selected = 0;
    }
    if(previous_count == 0U && s->row_count != 0U)
    {
        s->selection_ms = wifi_observer_now_ms_();
    }
}
/** @brief Return the selected observation's channel.
 * @param s Active UI session with a valid selected observation.
 * @return Observed channel, or zero for an unrecognized row type.
 */
static uint8_t wifi_observer_detail_channel_(const observer_ui_t* s)
{
    const poom_observer_model_t* m = poom_wifi_observer_model(s->observer);
    switch(s->detail.kind)
    {
        case ROW_AP:
            return m->aps[s->detail.index].channel;
        case ROW_STATION:
            return m->stations[s->detail.index].channel;
        case ROW_PROBE:
            return m->probes[s->detail.index].channel;
        case ROW_ACTIVITY:
            return m->activity[s->detail.index].channel;
        case ROW_CHANNEL:
            return s->detail.index;
        case ROW_INFO:
            break;
    }
    return 0;
}
/** @brief Draw the selected observation using the current model.
 * @param s Active UI session with a valid detail selection.
 * @param m Observer-owned model, valid for the duration of this call.
 */
static void wifi_observer_draw_detail_(const observer_ui_t* s,
                                       const poom_observer_model_t* m)
{
    char text[64];
    char mac[18];
    if(s->detail.kind == ROW_AP)
    {
        const poom_observer_ap_t* a = &m->aps[s->detail.index];
        wifi_observer_draw_detail_line_(s, 0, a->ssid[0] ? a->ssid : "HIDDEN AP");
        wifi_observer_format_mac_(mac, sizeof(mac), a->bssid);
        wifi_observer_draw_detail_line_(s, 14, mac);
        if(s->recon)
        {
            snprintf(text, sizeof(text), "CH:%u  RSSI:%ddBm", a->channel,
                     a->rssi);
            wifi_observer_draw_detail_line_(s, 22, text);
            snprintf(text, sizeof(text), "SECURITY:%s",
                     poom_observer_security_name(a->security));
            wifi_observer_draw_detail_line_(s, 30, text);
            snprintf(text, sizeof(text), "FRAMES:%lu",
                     (unsigned long)a->observations);
            wifi_observer_draw_detail_line_(s, 38, text);
            snprintf(text, sizeof(text), "LAST:%lus AGO",
                     (unsigned long)((wifi_observer_now_ms_() - a->last_ms) /
                                     1000U));
            wifi_observer_draw_detail_line_(s, 46, text);
        }
        else if(s->names && a->name_count)
        {
            for(uint8_t i = 0; i < a->name_count; ++i)
            {
                wifi_observer_draw_detail_line_(s, 22U + 8U * i, a->names[i]);
            }
            wifi_observer_draw_detail_line_(s, 46, "U/D:INFO L:FOX HUNT");
        }
        else
        {
            snprintf(text, sizeof(text), "CH%u %ddBm %s", a->channel, a->rssi,
                     poom_observer_security_name(a->security));
            wifi_observer_draw_detail_line_(s, 22, text);
            if(a->flags & POOM_OBSERVER_PWNAGOTCHI)
            {
                snprintf(text, sizeof(text), "PWN %.16s", a->pwn_name);
                wifi_observer_draw_detail_line_(s, 30, text);
                snprintf(text, sizeof(text), "PWND:%lu V:%.8s",
                         (unsigned long)a->pwn_total, a->pwn_version);
                wifi_observer_draw_detail_line_(s, 38, text);
            }
            else
            {
                wifi_observer_draw_detail_line_(
                    s,
                    30, a->flags ? wifi_observer_ap_marker_(a) : "OBSERVED AP");
                snprintf(text, sizeof(text), "NAMES:%u SEEN:%lu", a->name_count,
                         (unsigned long)a->observations);
                wifi_observer_draw_detail_line_(s, 38, text);
            }
            wifi_observer_draw_detail_line_(s, 46, "U/D:NAMES L:FOX HUNT");
        }
    }
    else if(s->detail.kind == ROW_STATION)
    {
        const poom_observer_station_t* a = &m->stations[s->detail.index];
        wifi_observer_draw_detail_line_(s, 0, "STATION RELATION");
        wifi_observer_format_mac_(mac, sizeof(mac), a->mac);
        wifi_observer_draw_detail_line_(s, 14, mac);
        if(a->has_ap)
        {
            wifi_observer_format_mac_(mac, sizeof(mac), a->bssid);
            wifi_observer_draw_detail_line_(s, 22, mac);
        }
        else
        {
            wifi_observer_draw_detail_line_(s, 22, "AP NOT OBSERVED");
        }
        snprintf(text, sizeof(text), "CH%u %ddBm %s", a->channel, a->rssi,
                 a->active ? "SEEN" : "STALE");
        wifi_observer_draw_detail_line_(s, 30, text);
        snprintf(text, sizeof(text), "AP CHANGES:%lu",
                 (unsigned long)a->relationship_changes);
        wifi_observer_draw_detail_line_(s, 38, text);
        snprintf(text, sizeof(text), "FRAMES:%lu",
                 (unsigned long)a->observations);
        wifi_observer_draw_detail_line_(s, 46, text);
    }
    else if(s->detail.kind == ROW_PROBE)
    {
        const poom_observer_probe_t* a = &m->probes[s->detail.index];
        wifi_observer_draw_detail_line_(s, 0,
                                        a->ssid[0] ? a->ssid : "WILDCARD PROBE");
        wifi_observer_format_mac_(mac, sizeof(mac), a->mac);
        wifi_observer_draw_detail_line_(s, 14, mac);
        snprintf(text, sizeof(text), "CH%u %ddBm", a->channel, a->rssi);
        wifi_observer_draw_detail_line_(s, 22, text);
        snprintf(text, sizeof(text), "REPEATS:%lu",
                 (unsigned long)(a->count - 1U));
        wifi_observer_draw_detail_line_(s, 30, text);
        snprintf(
            text, sizeof(text), "LAST:%lus AGO",
            (unsigned long)((wifi_observer_now_ms_() - a->last_ms) / 1000U));
        wifi_observer_draw_detail_line_(s, 38, text);
        wifi_observer_draw_detail_line_(s,
            46, a->flags & POOM_OBSERVER_FLOCK_NAME  ? "FLOCK NAME CANDIDATE"
                : a->flags & POOM_OBSERVER_FLOCK_OUI ? "SHARED OUI CANDIDATE"
                                                     : "PASSIVE OBSERVATION");
    }
    else
    {
        const poom_observer_activity_t* a = &m->activity[s->detail.index];
        wifi_observer_draw_detail_line_(s,
            0, poom_observer_activity_name(
                   (poom_observer_activity_kind_t)s->detail.index));
        wifi_observer_format_mac_(mac, sizeof(mac), a->bssid);
        wifi_observer_draw_detail_line_(s, 14, mac);
        snprintf(text, sizeof(text), "WINDOW:%lu / 5s",
                 (unsigned long)a->window_count);
        wifi_observer_draw_detail_line_(s, 22, text);
        snprintf(text, sizeof(text), "SESSION:%lu CH%u",
                 (unsigned long)a->count, a->channel);
        wifi_observer_draw_detail_line_(s, 30, text);
        wifi_observer_draw_detail_line_(s, 38, "PATTERN, NOT PROOF");
        wifi_observer_draw_detail_line_(s, 46, "COUNTS ACROSS APS");
    }
}
/** @brief Draw the mode-specific summary using the current observation model.
 * @param s Active UI session.
 * @param m Current observation model.
 */
static void wifi_observer_draw_overview_(const observer_ui_t* s,
                                         const poom_observer_model_t* m)
{
    char text[64];
    if(s->recon)
    {
        snprintf(text, sizeof(text), "APS REC/ALL %u/%u", m->active_aps,
                 m->ap_count);
        wifi_observer_draw_line_(14, text);
        snprintf(text, sizeof(text), "STA REC/ALL %u/%u", m->active_stations,
                 m->station_count);
        wifi_observer_draw_line_(24, text);
        snprintf(text, sizeof(text), "PROBES %lu",
                 (unsigned long)m->probe_count);
        wifi_observer_draw_line_(34, text);
        snprintf(text, sizeof(text), "SCAN CH%u %s",
                 poom_wifi_observer_channel(s->observer),
                 s->focused ? "LOCK" : "HOP");
        wifi_observer_draw_line_(44, text);
    }
    else
    {
        unsigned indicators = 0U;
        unsigned patterns   = 0U;
        for(size_t i = 0; i < POOM_OBSERVER_APS; ++i)
        {
            if(m->aps[i].used && m->aps[i].flags)
            {
                ++indicators;
            }
        }
        for(size_t i = 0; i < POOM_OBSERVER_PROBES; ++i)
        {
            if(m->probes[i].used && m->probes[i].flags)
            {
                ++indicators;
            }
        }
        const uint32_t now = wifi_observer_now_ms_();
        for(size_t i = 0; i < POOM_OBSERVER_ACTIVITY_COUNT; ++i)
        {
            if(poom_observer_activity_alert(
                   &m->activity[i], (poom_observer_activity_kind_t)i, now))
            {
                ++patterns;
            }
        }
        snprintf(text, sizeof(text), "APS OBSERVED %u", m->ap_count);
        wifi_observer_draw_line_(14, text);
        snprintf(text, sizeof(text), "FLAGGED ITEMS %u", indicators);
        wifi_observer_draw_line_(24, text);
        snprintf(text, sizeof(text), "ACTIVE PATTERNS %u", patterns);
        wifi_observer_draw_line_(34, text);
        wifi_observer_draw_line_(44, "PASSIVE MONITOR");
    }
}
/** @brief Format an AP name, scrolling only the selected long name.
 * @param out Output buffer with room for the visible name and terminator.
 * @param name NUL-terminated display name.
 * @param selected Whether this row is selected.
 * @param selection_ms Time at which the selection became active.
 */
static void wifi_observer_format_ap_name_(
    char out[WIFI_OBSERVER_AP_NAME_CHARS + 1U],
    const char* name,
    bool selected,
    uint32_t selection_ms)
{
    const size_t length = strlen(name);
    if(!selected || length <= WIFI_OBSERVER_AP_NAME_CHARS)
    {
        snprintf(out, WIFI_OBSERVER_AP_NAME_CHARS + 1U, "%.*s",
                 (int)WIFI_OBSERVER_AP_NAME_CHARS, name);
        return;
    }
    const size_t cycle = length + WIFI_OBSERVER_SCROLL_GAP_CHARS;
    const size_t phase = ((wifi_observer_now_ms_() - selection_ms) /
                          WIFI_OBSERVER_SCROLL_STEP_MS) %
                         cycle;
    for(size_t i = 0; i < WIFI_OBSERVER_AP_NAME_CHARS; ++i)
    {
        const size_t position = (phase + i) % cycle;
        out[i]                = position < length ? name[position] : ' ';
    }
    out[WIFI_OBSERVER_AP_NAME_CHARS] = '\0';
}
/** @brief Draw one page of observations with the current selection highlighted.
 * @param s Active UI session.
 * @param m Current observation model.
 */
static void wifi_observer_draw_list_(const observer_ui_t* s,
                                     const poom_observer_model_t* m)
{
    const unsigned first_y = s->recon ? 21U : WIFI_OBSERVER_LIST_FIRST_Y;
    const uint8_t first =
        (s->selected / WIFI_OBSERVER_LIST_ROWS) * WIFI_OBSERVER_LIST_ROWS;
    for(uint8_t i = first;
        i < s->row_count && i < first + WIFI_OBSERVER_LIST_ROWS; ++i)
    {
        const row_t row = s->rows[i];
        char label[48];
        if(row.kind == ROW_AP)
        {
            const poom_observer_ap_t* a = &m->aps[row.index];
            wifi_observer_format_ap_name_(label,
                                          a->ssid[0] ? a->ssid : "HIDDEN",
                                          i == s->selected, s->selection_ms);
        }
        else if(row.kind == ROW_STATION)
        {
            wifi_observer_format_mac_(label, sizeof(label),
                                      m->stations[row.index].mac);
        }
        else if(row.kind == ROW_PROBE)
        {
            snprintf(label, sizeof(label), "%s x%lu",
                     m->probes[row.index].ssid[0] ? m->probes[row.index].ssid
                                                  : "WILDCARD",
                     (unsigned long)m->probes[row.index].count);
        }
        else if(row.kind == ROW_CHANNEL)
        {
            unsigned count = 0U;
            int8_t best = INT8_MIN;
            for(uint8_t j = 0; j < POOM_OBSERVER_APS; ++j)
            {
                if(m->aps[j].used && m->aps[j].channel == row.index)
                {
                    ++count;
                    if(m->aps[j].rssi > best)
                    {
                        best = m->aps[j].rssi;
                    }
                }
            }
            snprintf(label, sizeof(label), "CH%u %uAP %ddBm", row.index, count,
                     best);
        }
        else if(row.kind == ROW_INFO)
        {
            static const char* const labels[RECON_INFO_COUNT] = {
                "APS LIVE/ALL", "STA LIVE/ALL", "PROBES", "PACKETS",
                "DROPPED", "NOT STORED", "TUNE ERRORS"};
            snprintf(label, sizeof(label), "%s", labels[row.index]);
        }
        else
        {
            snprintf(label, sizeof(label), "%s",
                     poom_observer_activity_name(
                         (poom_observer_activity_kind_t)row.index));
        }
        const unsigned y = first_y +
                           (i - first) * WIFI_OBSERVER_LIST_ROW_HEIGHT;
        if(row.kind == ROW_STATION)
        {
            char mac[18];
            char channel[8];
            char rssi[8];
            wifi_observer_format_mac_(mac, sizeof(mac),
                                      m->stations[row.index].mac);
            snprintf(channel, sizeof(channel), "C%u",
                     m->stations[row.index].channel);
            snprintf(rssi, sizeof(rssi), "%d", m->stations[row.index].rssi);
            poom_arduboy_draw_tiny_text(2, (int16_t)(y + 1), mac, WHITE);
            poom_arduboy_draw_tiny_text(WIFI_OBSERVER_RECON_META_X,
                                        (int16_t)(y + 1), channel, WHITE);
            poom_arduboy_draw_tiny_text(
                (int16_t)(WIFI_OBSERVER_RECON_RIGHT_X -
                          poom_arduboy_tiny_text_width(rssi)),
                (int16_t)(y + 1), rssi, WHITE);
        }
        else if(s->recon)
        {
            poom_arduboy_draw_tiny_text(2, (int16_t)(y + 1), label, WHITE);
        }
        else
        {
            wifi_observer_draw_line_(y, label);
        }
        if(row.kind == ROW_AP)
        {
            char channel[8];
            char rssi[10];
            snprintf(channel, sizeof(channel), "C%u",
                     m->aps[row.index].channel);
            snprintf(rssi, sizeof(rssi), "%ddBm", m->aps[row.index].rssi);
            if(s->recon)
            {
                poom_arduboy_draw_tiny_text(WIFI_OBSERVER_RECON_META_X,
                                            (int16_t)(y + 1), channel, WHITE);
                poom_arduboy_draw_tiny_text(
                    (int16_t)(WIFI_OBSERVER_RECON_RIGHT_X -
                              poom_arduboy_tiny_text_width(rssi)),
                    (int16_t)(y + 1), rssi, WHITE);
            }
            else
            {
                poom_arduboy_set_cursor(84, y);
                (void)poom_arduboy_print(rssi);
            }
        }
        else if(row.kind == ROW_INFO)
        {
            char value[16];
            const uint8_t index = row.index;
            if(index == RECON_INFO_APS)
            {
                snprintf(value, sizeof(value), "%u/%u", m->active_aps,
                         m->ap_count);
            }
            else if(index == RECON_INFO_STATIONS)
            {
                snprintf(value, sizeof(value), "%u/%u", m->active_stations,
                         m->station_count);
            }
            else if(index == RECON_INFO_PROBES)
            {
                snprintf(value, sizeof(value), "%lu", (unsigned long)m->probe_count);
            }
            else if(index == RECON_INFO_PACKETS)
            {
                snprintf(value, sizeof(value), "%lu", (unsigned long)m->frames);
            }
            else if(index == RECON_INFO_DROPPED)
            {
                snprintf(value, sizeof(value), "%lu",
                         (unsigned long)poom_wifi_observer_dropped(s->observer));
            }
            else if(index == RECON_INFO_NOT_STORED)
            {
                snprintf(value, sizeof(value), "%lu",
                         (unsigned long)m->ap_overflow + m->station_overflow +
                             m->probe_overflow);
            }
            else
            {
                snprintf(value, sizeof(value), "%lu",
                         (unsigned long)poom_wifi_observer_tune_errors(s->observer));
            }
            if(s->recon)
            {
                poom_arduboy_draw_tiny_text(
                    (int16_t)(WIFI_OBSERVER_RECON_RIGHT_X -
                              poom_arduboy_tiny_text_width(value)),
                    (int16_t)(y + 1), value, WHITE);
            }
            else
            {
                poom_arduboy_set_cursor(84, y);
                (void)poom_arduboy_print(value);
            }
        }
        if(i == s->selected)
        {
            poom_arduboy_fill_rect(0, (int16_t)(y - 1U), ARDUBOY_WIDTH, 9,
                                   INVERT);
        }
    }
    poom_ui_scrollbar_draw(first, WIFI_OBSERVER_LIST_ROWS, s->row_count);
}
/** @brief Draw the application's page selector using the standard list layout.
 * @param s Active UI session with the selected page.
 */
static void wifi_observer_draw_menu_(const observer_ui_t* s)
{
    const poom_ui_list_t list = {
        .items = s_guard_pages,
        .count = GUARD_PAGE_COUNT,
        .selected = s->menu_selected,
        .visible_rows = 5U,
    };
    poom_ui_list_draw(&list);
}

static void wifi_observer_finish_(const observer_ui_t* s,
                                  const char* title,
                                  const char* right,
                                  const char* control_ud,
                                  const char* control_a,
                                  const char* control_r,
                                  const char* control_b)
{
    poom_ui_frame_t frame;
    poom_ui_frame_init(&frame);
    poom_ui_frame_header(&frame, title);
    frame.right = right;
    poom_ui_frame_controls_ex(&frame, control_ud, control_a, control_r,
                              control_b);
    poom_ui_frame_finish(&frame);
    (void)s;
    poom_arduboy_display();
}

static void wifi_observer_draw_recon_tabs_(const observer_ui_t* s)
{
    char status[16];
    poom_ui_tabs_draw(s_recon_tabs, RECON_PAGE_COUNT, s->page, 12);
    snprintf(status, sizeof(status), "P:%03u C%u", (unsigned)s->packet_rate,
             (unsigned)poom_wifi_observer_channel(s->observer));
    poom_ui_text_draw((int16_t)(125 - poom_ui_text_width(status)), 1, status,
                      BLACK);
}

/** @brief Render the active page, error, detail, and optional notice.
 * @param s Active UI session owned by the worker task.
 */
static void wifi_observer_draw_(observer_ui_t* s)
{
    char text[64];
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    if(s->error != ESP_OK)
    {
        wifi_observer_draw_line_(16, "RADIO NOT READY");
        wifi_observer_draw_line_(26, esp_err_to_name(s->error));
        wifi_observer_finish_(s, s->recon ? "WIFI RECON" : "WIFI GUARD", NULL,
                              NULL, "RETRY", NULL, "EXIT");
        return;
    }

    const poom_observer_model_t* m = poom_wifi_observer_model(s->observer);
    if(s->in_menu)
    {
        wifi_observer_draw_menu_(s);
        wifi_observer_finish_(s, s->recon ? "WIFI RECON" : "WIFI GUARD",
                              NULL, "MOVE", "SELECT", NULL, "BACK");
        return;
    }
    if(s->details)
    {
        wifi_observer_draw_detail_(s, m);
        const char* ud = (s->recon && s->detail.kind == ROW_AP)
                             ? "<FOX"
                             : (!s->recon ? "NAMES" : NULL);
        wifi_observer_finish_(s, s->recon ? "WIFI RECON" : s_guard_pages[s->page],
                              NULL, ud, s->focused ? "HOP" : "LOCK", "SAVE",
                              "BACK");
        return;
    }

    if(s->recon)
    {
        wifi_observer_draw_recon_tabs_(s);
        if(s->row_count)
        {
            wifi_observer_draw_list_(s, m);
        }
        else
        {
            wifi_observer_draw_line_(25, s->page == RECON_PROBES
                                            ? "NO PROBES"
                                            : s->page == RECON_STATIONS
                                                  ? "NO STATIONS"
                                                  : "WAITING FOR FRAMES");
        }
        const char* action = s->page == RECON_INFO ? "SAVE"
                             : s->page == RECON_CHANNELS ? "LOCK"
                             : s->row_count ? "DETAIL" : NULL;
        wifi_observer_finish_(s, "WIFI RECON", NULL, "<TAB", action, NULL,
                              "BACK");
        return;
    }

    wifi_observer_draw_line_(0, s_guard_pages[s->page]);
    if(!s->page)
    {
        wifi_observer_draw_overview_(s, m);
    }
    else if(s->page == GUARD_DIAGNOSTICS)
    {
        snprintf(text, sizeof(text), "FRAMES %lu", (unsigned long)m->frames);
        wifi_observer_draw_line_(14, text);
        snprintf(text, sizeof(text), "RX DROPPED %lu",
                 (unsigned long)poom_wifi_observer_dropped(s->observer));
        wifi_observer_draw_line_(24, text);
        snprintf(text, sizeof(text), "FULL %lu/%lu/%lu",
                 (unsigned long)m->ap_overflow,
                 (unsigned long)m->station_overflow,
                 (unsigned long)m->probe_overflow);
        wifi_observer_draw_line_(34, text);
        snprintf(text, sizeof(text), "TUNE ERRORS %lu",
                 (unsigned long)poom_wifi_observer_tune_errors(s->observer));
        wifi_observer_draw_line_(44, text);
    }
    else if(s->page == GUARD_SAVE)
    {
        wifi_observer_draw_line_(19, "SAVE SESSION TO SD");
        wifi_observer_draw_line_(34, "/wifi_guard/*.jsonl");
    }
    else if(!s->row_count)
    {
        wifi_observer_draw_line_(24, m->frames ? "NO MATCHES"
                                               : "WAITING FOR FRAMES");
    }
    else
    {
        wifi_observer_draw_list_(s, m);
    }
    if((int32_t)(s->notice_until - wifi_observer_now_ms_()) > 0)
    {
        wifi_observer_draw_line_(47, s->notice);
    }
    wifi_observer_finish_(s, s_guard_pages[s->page], NULL,
                          s->page == GUARD_SAVE ? NULL : "MOVE",
                          s->page == GUARD_SAVE ? "SAVE"
                          : s->row_count ? "DETAIL" : NULL,
                          NULL, "BACK");
}
/** @brief Run observation, input handling, rendering, and orderly session
 * teardown.
 * @param arg Session owned by this task until teardown completes.
 * @note Teardown retries until the radio owner reports a successful stop.
 */
static void wifi_observer_task_(void* arg)
{
    observer_ui_t* s      = arg;
    bool running          = true;
    bool hunt             = false;
    uint8_t hunt_bssid[6] = {0};
    uint8_t hunt_channel  = 0;
    char hunt_name[33]    = {0};
    wifi_observer_memory_log_("task-start");
    s->error              = poom_wifi_observer_start(&s->observer);
    wifi_observer_memory_log_(s->error == ESP_OK ? "radio-started"
                                                 : "radio-start-failed");
    while(running)
    {
        portENTER_CRITICAL(&s_input_lock);
        const bool stop = s_stop_requested;
        portEXIT_CRITICAL(&s_input_lock);
        if(stop)
        {
            hunt = false;
            break;
        }
        if(s->observer)
        {
            poom_wifi_observer_poll(s->observer);
            wifi_observer_collect_rows_(s);
            if(s->recon)
            {
                wifi_recon_update_rate_(s);
            }
        }
        uint8_t button;
        if(xQueueReceive(s->buttons, &button,
                         pdMS_TO_TICKS(WIFI_OBSERVER_EVENT_WAIT_MS)) == pdTRUE)
        {
            if(button == BUTTON_B)
            {
                if(s->details)
                {
                    s->details      = false;
                    s->names        = false;
                    s->selection_ms = wifi_observer_now_ms_();
                }
                else if(!s->in_menu && s->error == ESP_OK)
                {
                    if(s->recon)
                    {
                        running = false;
                    }
                    else
                    {
                        s->in_menu       = true;
                        s->menu_selected = s->page;
                        s->selected      = 0U;
                    }
                }
                else
                {
                    running = false;
                }
            }
            else if(s->error != ESP_OK)
            {
                if(button == BUTTON_A)
                {
                    s->error = poom_wifi_observer_stop(&s->observer);
                    if(s->error == ESP_OK)
                    {
                        s->error = poom_wifi_observer_start(&s->observer);
                    }
                }
            }
            else if(s->in_menu)
            {
                const uint8_t pages =
                    s->recon ? RECON_PAGE_COUNT : GUARD_PAGE_COUNT;
                if(button == BUTTON_UP || button == BUTTON_DOWN)
                {
                    s->menu_selected =
                        (s->menu_selected +
                         (button == BUTTON_UP ? pages - 1U : 1U)) %
                        pages;
                }
                else if(button == BUTTON_A)
                {
                    s->page         = s->menu_selected;
                    s->selected     = 0U;
                    s->in_menu      = false;
                    s->selection_ms = wifi_observer_now_ms_();
                }
            }
            else if(s->details)
            {
                if(button == BUTTON_A)
                {
                    const esp_err_t error = poom_wifi_observer_focus(
                        s->observer,
                        s->focused ? 0U : wifi_observer_detail_channel_(s));
                    if(error == ESP_OK)
                    {
                        s->focused = !s->focused;
                    }
                    else
                    {
                        wifi_observer_set_notice_(s, "CHANNEL REJECTED");
                    }
                }
                else if(button == BUTTON_RIGHT)
                {
                    wifi_observer_set_notice_(s, wifi_observer_save_report_(s)
                                                     ? "REPORT SAVED"
                                                     : "SD WRITE FAILED");
                }
                else if(button == BUTTON_LEFT && s->detail.kind == ROW_AP)
                {
                    const poom_observer_ap_t* a =
                        &poom_wifi_observer_model(s->observer)
                             ->aps[s->detail.index];
                    if(poom_wifi_observer_focus(s->observer, a->channel) !=
                       ESP_OK)
                    {
                        wifi_observer_set_notice_(s, "CHANNEL REJECTED");
                    }
                    else
                    {
                        memcpy(hunt_bssid, a->bssid, 6U);
                        memcpy(hunt_name, a->ssid, sizeof(hunt_name));
                        hunt_channel = a->channel;
                        hunt         = true;
                        running      = false;
                    }
                }
                else if(!s->recon &&
                        (button == BUTTON_UP || button == BUTTON_DOWN))
                {
                    s->names = !s->names;
                }
            }
            else if(button == BUTTON_UP || button == BUTTON_DOWN)
            {
                if(s->row_count)
                {
                    s->selected =
                        (s->selected +
                         (button == BUTTON_UP ? s->row_count - 1U : 1U)) %
                        s->row_count;
                    s->selection_ms = wifi_observer_now_ms_();
                }
            }
            else if(s->recon && (button == BUTTON_LEFT || button == BUTTON_RIGHT))
            {
                s->page = (uint8_t)((s->page +
                                     (button == BUTTON_LEFT ? RECON_PAGE_COUNT - 1U
                                                             : 1U)) %
                                    RECON_PAGE_COUNT);
                s->selected = 0U;
                s->selection_ms = wifi_observer_now_ms_();
            }
            else if(button == BUTTON_A)
            {
                if(s->recon && s->page == RECON_CHANNELS)
                {
                    if(s->row_count)
                    {
                        const bool locked = s->focused &&
                                            s->rows[s->selected].index ==
                                                poom_wifi_observer_channel(s->observer);
                        const uint8_t channel = locked ? 0U
                                                       : s->rows[s->selected].index;
                        const esp_err_t error =
                            poom_wifi_observer_focus(s->observer, channel);
                        if(error == ESP_OK)
                        {
                            s->focused = channel != 0U;
                        }
                        else
                        {
                            wifi_observer_set_notice_(s, "CHANNEL REJECTED");
                        }
                    }
                }
                else if(s->page == (s->recon ? RECON_INFO : GUARD_SAVE))
                {
                    wifi_observer_set_notice_(s, wifi_observer_save_report_(s)
                                                     ? "REPORT SAVED"
                                                     : "SD WRITE FAILED");
                }
                else if(s->row_count)
                {
                    s->detail  = s->rows[s->selected];
                    s->details = true;
                }
            }
        }
        if(running)
        {
            wifi_observer_collect_rows_(s);
            wifi_observer_draw_(s);
        }
    }
    esp_err_t stop_error;
    while((stop_error = poom_wifi_observer_stop(&s->observer)) != ESP_OK)
    {
        poom_arduboy_clear();
        wifi_observer_draw_line_(0, "RADIO STOP FAILED");
        wifi_observer_draw_line_(19, esp_err_to_name(stop_error));
        wifi_observer_draw_line_(37, "RETRYING TEARDOWN");
        poom_arduboy_display();
        vTaskDelay(pdMS_TO_TICKS(WIFI_OBSERVER_TEARDOWN_RETRY_MS));
    }
    portENTER_CRITICAL(&s_input_lock);
    s_input_queue = NULL;
    portEXIT_CRITICAL(&s_input_lock);
    if(s->subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", wifi_observer_button_cb_,
                                       (void*)s_user);
    }
    vQueueDelete(s->buttons);
    portENTER_CRITICAL(&s_input_lock);
    s_ui = NULL;
    if(s_stop_requested)
    {
        hunt = false;
    }
    portEXIT_CRITICAL(&s_input_lock);
    free(s);
    wifi_observer_memory_log_("session-freed");
    if(hunt)
    {
        app_fox_hunt_wifi_ap(hunt_bssid, hunt_channel, hunt_name);
    }
    else
    {
        wifi_observer_resume_menu_();
    }
    vTaskDelete(NULL);
}
/** @brief Allocate and start a Guard or Recon UI session.
 * @param recon True selects Recon; false selects Guard.
 */
static void wifi_observer_show_(bool recon)
{
    if(menu_wifi_observer_is_active())
    {
        return;
    }
    observer_ui_t* s = calloc(1, sizeof(*s));
    if(!s)
    {
        wifi_observer_resume_menu_();
        return;
    }
    portENTER_CRITICAL(&s_input_lock);
    s_ui             = s;
    s_stop_requested = false;
    portEXIT_CRITICAL(&s_input_lock);
    s->recon   = recon;
    s->in_menu = !recon;
    s->page    = recon ? (uint8_t)RECON_APS : (uint8_t)GUARD_OVERVIEW;
    s->rate_ms = wifi_observer_now_ms_();
    s->buttons = xQueueCreate(WIFI_OBSERVER_QUEUE_LENGTH, sizeof(uint8_t));
    if(s->buttons)
    {
        portENTER_CRITICAL(&s_input_lock);
        s_input_queue = s->buttons;
        portEXIT_CRITICAL(&s_input_lock);
        s->subscribed = poom_sbus_subscribe_cb(
            "input/button", wifi_observer_button_cb_, (void*)s_user);
        if(s->subscribed &&
           xTaskCreate(wifi_observer_task_, "wifi_observer_ui",
                       WIFI_OBSERVER_TASK_STACK, s, WIFI_OBSERVER_TASK_PRIORITY,
                       NULL) == pdPASS)
        {
            return;
        }
    }
    portENTER_CRITICAL(&s_input_lock);
    s_input_queue = NULL;
    portEXIT_CRITICAL(&s_input_lock);
    if(s->subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", wifi_observer_button_cb_,
                                       (void*)s_user);
    }
    if(s->buttons)
    {
        vQueueDelete(s->buttons);
    }
    free(s);
    portENTER_CRITICAL(&s_input_lock);
    s_ui = NULL;
    portEXIT_CRITICAL(&s_input_lock);
    wifi_observer_resume_menu_();
}
/** @brief Open the passive Wi-Fi Guard session. */
void menu_wifi_guard_show(void)
{
    wifi_observer_show_(false);
}
/** @brief Open the passive Wi-Fi Recon session. */
void menu_wifi_recon_show(void)
{
    wifi_observer_show_(true);
}
