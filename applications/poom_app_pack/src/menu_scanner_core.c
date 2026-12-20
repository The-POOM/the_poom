// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "menu_scanner_core.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Arduboy2.h"
#include "button_driver.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "input_events.h"
#include "poom_sbus.h"
#include "poom_scanner_core.h"
#include "poom_ui_menu.h"

#define POOM_MENU_RESUME_TOPIC "poom/menu/resume"

#define MENU_SCANNER_REFRESH_MS (120U)
#define MENU_SCANNER_STACK (3328U)
#define MENU_SCANNER_PRIO (4U)

#define LIST_Y0 (14)
#define ROW_STEP (8)
#define ROW_HILITE_H (8)
#define VISIBLE_ROWS (5)

#define BAR_X (70)
#define BAR_W (28)
#define BAR_H (6)
#define CHANNEL_RSSI_RIGHT (119)

#ifndef BTN_A
#define BTN_A (0U)
#endif
#ifndef BTN_B
#define BTN_B (1U)
#endif
#ifndef BTN_UP
#define BTN_UP (4U)
#endif
#ifndef BTN_DOWN
#define BTN_DOWN (5U)
#endif
#ifndef BTN_LEFT
#define BTN_LEFT (2U)
#endif
#ifndef BTN_RIGHT
#define BTN_RIGHT (3U)
#endif

#ifndef BUTTON_SINGLE_CLICK
#define BUTTON_SINGLE_CLICK (4U)
#endif

typedef enum
{
    MENU_SCANNER_STATE_SELECT = 0,
    MENU_SCANNER_STATE_CHANNELS,
    MENU_SCANNER_STATE_WIFI_AIR,
} menu_scanner_state_t;

typedef struct
{
    uint8_t button;
    uint8_t event;
} menu_scanner_button_msg_t;

static bool s_scanner_active = false;
static bool s_scanner_buttons_subscribed = false;
static TaskHandle_t s_scanner_ui_task = NULL;
static QueueHandle_t s_scanner_btn_q = NULL;
static char s_scanner_sbus_user[] = "menu_scanner_core";

static menu_scanner_state_t s_state = MENU_SCANNER_STATE_SELECT;
static uint8_t s_selected = 0U;
static char s_status[18] = "READY";
static int s_chan_selected = 0;
static int s_chan_scroll = 0;
static uint8_t s_wifi_selected_channel = 1U;
static uint8_t s_ieee_selected_channel = POOM_SCANNER_CORE_IEEE802154_CH_MIN;
static uint8_t* s_channel_order = NULL;
static int s_channel_order_count = 0;
static TickType_t s_wifi_air_window_tick = 0U;
static bool s_wifi_air_has_sample = false;
static poom_scanner_core_wifi_air_stats_t* s_wifi_air_stats = NULL;
static portMUX_TYPE s_scanner_input_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_wifi_air_page = 0U;

static const char* const s_wifi_air_tabs[] = {"SUMMARY", "FRAMES"};

static void menu_scanner_button_cb_(const poom_sbus_msg_t* msg, void* user_ctx);
static void menu_scanner_ui_task_(void* arg);

static bool menu_scanner_wifi_air_alloc_(void)
{
    if(s_wifi_air_stats != NULL)
    {
        return true;
    }
    s_wifi_air_stats = malloc(sizeof(*s_wifi_air_stats));
    if((s_wifi_air_stats == NULL) || !esp_ptr_internal(s_wifi_air_stats))
    {
        free(s_wifi_air_stats);
        s_wifi_air_stats = NULL;
        return false;
    }
    (void)memset(s_wifi_air_stats, 0, sizeof(*s_wifi_air_stats));
    return true;
}

static void menu_scanner_wifi_air_free_(void)
{
    free(s_wifi_air_stats);
    s_wifi_air_stats = NULL;
}

static bool menu_scanner_channel_order_alloc_(void)
{
    if(s_channel_order != NULL)
    {
        return true;
    }

    s_channel_order = malloc(POOM_SCANNER_CORE_WIFI_CH_COUNT * sizeof(*s_channel_order));
    if((s_channel_order == NULL) || !esp_ptr_internal(s_channel_order))
    {
        free(s_channel_order);
        s_channel_order = NULL;
        return false;
    }
    return true;
}

static void menu_scanner_channel_order_free_(void)
{
    free(s_channel_order);
    s_channel_order = NULL;
    s_channel_order_count = 0;
}

/**
 * @brief Returns the display label for the current state.
 *
 * @param[in] selected Parameter passed to the helper.
 * @return const char*
 */
static const char* menu_scanner_mode_label_(uint8_t selected)
{
    return (selected == 0U) ? "WIFI" : "15.4";
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] title Parameter passed to the helper.
 * @return void
 */
static void menu_scanner_draw_frame_(const char* title)
{
    (void)title;
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
}

static void menu_scanner_finish_(const char* title,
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
}

/**
 * @brief Renders the current menu state.
 *
 * @return void
 */
static void menu_scanner_render_select_(void)
{
    menu_scanner_draw_frame_("SCAN CHANNELS");

    const int16_t list_y0 = 16;
    const int16_t row_step = 10;
    const int16_t row_h = 9;

    for(int i = 0; i < 2; i++)
    {
        const int16_t y = (int16_t)(list_y0 + i * row_step);

        poom_arduboy_set_cursor(2, y);
        if(i == 0)
        {
            (void)poom_arduboy_print(F("WIFI"));
        }
        else
        {
            (void)poom_arduboy_print(F("IEEE 802.15.4"));
        }

        if((uint8_t)i == s_selected)
        {
            poom_arduboy_fill_rect(0, (int16_t)(y - 1), ARDUBOY_WIDTH, row_h, INVERT);
        }
    }

    menu_scanner_finish_("SCAN CHANNELS", NULL, NULL, "SELECT", NULL, "BACK");
    poom_arduboy_display();
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] x Parameter passed to the helper.
 * @param[in] y Parameter passed to the helper.
 * @param[in] w Parameter passed to the helper.
 * @param[in] h Parameter passed to the helper.
 * @param[in] pct Parameter passed to the helper.
 * @return void
 */
static void menu_scanner_draw_pct_bar_(int16_t x, int16_t y, uint8_t w, uint8_t h, uint8_t pct)
{
    if((w < 4U) || (h < 3U))
    {
        return;
    }

    if(pct > 100U)
    {
        pct = 100U;
    }

    poom_arduboy_draw_rect(x, y, w, h, WHITE);

    const uint8_t inner_w = (uint8_t)(w - 2U);
    const uint8_t inner_h = (uint8_t)(h - 2U);
    const uint8_t fill = (uint8_t)(((uint16_t)inner_w * (uint16_t)pct) / 100U);
    if(fill > 0U)
    {
        poom_arduboy_fill_rect((int16_t)(x + 1), (int16_t)(y + 1), fill, inner_h, WHITE);
    }
}

/**
 * @brief Adjusts the internal selection or scroll state.
 *
 * @param[in] count Parameter passed to the helper.
 * @return void
 */
static void menu_scanner_channels_adjust_scroll_(int count)
{
    if(count <= 0)
    {
        s_chan_selected = 0;
        s_chan_scroll = 0;
        return;
    }

    if(s_chan_selected < 0)
    {
        s_chan_selected = 0;
    }
    if(s_chan_selected > (count - 1))
    {
        s_chan_selected = count - 1;
    }

    if(s_chan_selected < s_chan_scroll)
    {
        s_chan_scroll = s_chan_selected;
    }
    if(s_chan_selected >= (s_chan_scroll + VISIBLE_ROWS))
    {
        s_chan_scroll = s_chan_selected - VISIBLE_ROWS + 1;
    }

    int max_scroll = count - VISIBLE_ROWS;
    if(max_scroll < 0)
    {
        max_scroll = 0;
    }
    if(s_chan_scroll < 0)
    {
        s_chan_scroll = 0;
    }
    if(s_chan_scroll > max_scroll)
    {
        s_chan_scroll = max_scroll;
    }
}

static uint32_t menu_scanner_rate_(uint32_t count, uint32_t window_ms)
{
    if(window_ms == 0U)
    {
        return 0U;
    }
    return (uint32_t)(((uint64_t)count * 1000ULL) / (uint64_t)window_ms);
}

static uint8_t menu_scanner_percent_(uint32_t part, uint32_t total)
{
    uint32_t percent;

    if(total == 0U)
    {
        return 0U;
    }
    percent = (uint32_t)(((uint64_t)part * 100ULL) / (uint64_t)total);
    return (uint8_t)((percent > 100U) ? 100U : percent);
}

static void menu_scanner_update_wifi_air_(void)
{
    TickType_t now = xTaskGetTickCount();

    if(s_wifi_air_stats == NULL)
    {
        return;
    }

    if((s_wifi_air_window_tick == 0U) ||
       ((now - s_wifi_air_window_tick) >= pdMS_TO_TICKS(1000U)))
    {
        poom_scanner_core_wifi_air_stats_t snapshot;
        if(poom_scanner_core_get_wifi_air_stats(&snapshot, true))
        {
            *s_wifi_air_stats = snapshot;
            s_wifi_air_has_sample = snapshot.window_ms > 0U;
        }
        s_wifi_air_window_tick = now;
    }
}

/**
 * @brief Internal helper for `menu_scanner_range_count`.
 *
 * @param[in] ch_min Parameter passed to the helper.
 * @param[in] ch_max Parameter passed to the helper.
 * @param[in] cap Parameter passed to the helper.
 * @return int
 */
static int menu_scanner_range_count_(uint8_t ch_min, uint8_t ch_max, int cap)
{
    if(ch_max < ch_min)
    {
        return 0;
    }

    int count = (int)(ch_max - ch_min + 1U);
    if(count > cap)
    {
        count = cap;
    }
    if(count < 0)
    {
        count = 0;
    }

    return count;
}

typedef struct
{
    uint8_t channel;
    uint32_t count;
    uint8_t pct;
    int16_t rssi_avg_dbm;
    int8_t rssi_max_dbm;
} menu_scanner_chan_entry_t;

static void menu_scanner_format_count_(char* out, size_t out_len, uint32_t count)
{
    if((out == NULL) || (out_len == 0U))
    {
        return;
    }

    if(count >= 1000000U)
    {
        (void)snprintf(out, out_len, "%luM", (unsigned long)(count / 1000000U));
    }
    else if(count >= 1000U)
    {
        (void)snprintf(out, out_len, "%luK", (unsigned long)(count / 1000U));
    }
    else
    {
        (void)snprintf(out, out_len, "%lu", (unsigned long)count);
    }
}

static void menu_scanner_draw_channel_row_(const menu_scanner_chan_entry_t* entry,
                                           int16_t y,
                                           bool selected)
{
    if(entry == NULL)
    {
        return;
    }

    char channel[8];
    char count[8];
    char percent[8];
    char rssi[8];
    (void)snprintf(channel, sizeof(channel), "C%u", (unsigned)entry->channel);
    menu_scanner_format_count_(count, sizeof(count), entry->count);
    (void)snprintf(percent, sizeof(percent), "%u%%", (unsigned)entry->pct);
    if(entry->count == 0U)
    {
        (void)snprintf(rssi, sizeof(rssi), "--");
    }
    else
    {
        (void)snprintf(rssi, sizeof(rssi), "%d", (int)entry->rssi_avg_dbm);
    }

    poom_arduboy_draw_tiny_text(2, (int16_t)(y + 1), channel, WHITE);
    poom_arduboy_draw_tiny_text(20, (int16_t)(y + 1), count, WHITE);
    poom_arduboy_draw_tiny_text(46, (int16_t)(y + 1), percent, WHITE);
    menu_scanner_draw_pct_bar_(BAR_X, y, BAR_W, BAR_H, entry->pct);
    poom_arduboy_draw_tiny_text(
        (int16_t)(CHANNEL_RSSI_RIGHT - poom_arduboy_tiny_text_width(rssi)),
        (int16_t)(y + 1),
        rssi,
        WHITE);

    if(selected)
    {
        poom_arduboy_fill_rect(0, (int16_t)(y - 1), ARDUBOY_WIDTH, ROW_HILITE_H, INVERT);
    }
}

/**
 * @brief Sorts internal items for this menu module.
 *
 * @param[in] entries Parameter passed to the helper.
 * @param[in] count Parameter passed to the helper.
 * @return void
 */
static void menu_scanner_sort_entries_desc_(menu_scanner_chan_entry_t *entries, int count)
{
    if((entries == NULL) || (count <= 1))
    {
        return;
    }

    for(int i = 0; i < (count - 1); i++)
    {
        int best = i;
        for(int j = i + 1; j < count; j++)
        {
            const bool better = (entries[j].count > entries[best].count) ||
                                ((entries[j].count == entries[best].count) && (entries[j].channel < entries[best].channel));
            if(better)
            {
                best = j;
            }
        }

        if(best != i)
        {
            const menu_scanner_chan_entry_t tmp = entries[i];
            entries[i] = entries[best];
            entries[best] = tmp;
        }
    }
}

static int menu_scanner_find_channel_(const menu_scanner_chan_entry_t* entries,
                                      int count,
                                      uint8_t channel)
{
    if(entries == NULL)
    {
        return -1;
    }

    for(int i = 0; i < count; i++)
    {
        if(entries[i].channel == channel)
        {
            return i;
        }
    }
    return -1;
}

static void menu_scanner_commit_selected_channel_(void)
{
    if((s_channel_order == NULL) ||
       (s_chan_selected < 0) ||
       (s_chan_selected >= s_channel_order_count))
    {
        return;
    }

    if(s_selected == 0U)
    {
        s_wifi_selected_channel = s_channel_order[s_chan_selected];
    }
    else
    {
        s_ieee_selected_channel = s_channel_order[s_chan_selected];
    }
}

/**
 * @brief Renders the current menu state.
 *
 * @return void
 */
static void menu_scanner_render_channels_wifi_(void)
{
    poom_scanner_core_wifi_stats_t st;
    (void)memset(&st, 0, sizeof(st));
    (void)poom_scanner_core_get_wifi_stats(&st);

    uint32_t total = 0U;
    int count = (int)st.channel_count;
    if(count < 0)
    {
        count = 0;
    }
    if(count > (int)POOM_SCANNER_CORE_WIFI_CH_COUNT)
    {
        count = (int)POOM_SCANNER_CORE_WIFI_CH_COUNT;
    }

    menu_scanner_chan_entry_t entries[POOM_SCANNER_CORE_WIFI_CH_COUNT];
    for(int i = 0; i < count; i++)
    {
        entries[i].channel = st.channels[i];
        entries[i].count = st.packet_count[i];
        entries[i].pct = 0U;
        entries[i].rssi_avg_dbm = st.rssi_avg_dbm[i];
        entries[i].rssi_max_dbm = st.rssi_max_dbm[i];
        total += entries[i].count;
    }
    for(int i = 0; i < count; i++)
    {
        entries[i].pct = (total > 0U) ? (uint8_t)(((uint64_t)entries[i].count * 100ULL) / (uint64_t)total) : 0U;
    }
    menu_scanner_sort_entries_desc_(entries, count);
    s_channel_order_count = count;
    if(s_channel_order != NULL)
    {
        for(int i = 0; i < count; i++)
        {
            s_channel_order[i] = entries[i].channel;
        }
    }

    const int selected_index = menu_scanner_find_channel_(entries, count, s_wifi_selected_channel);
    s_chan_selected = (selected_index >= 0) ? selected_index : 0;
    menu_scanner_draw_frame_("SCAN WIFI");

    const int pages = (count > 0) ? ((count + VISIBLE_ROWS - 1) / VISIBLE_ROWS) : 1;
    menu_scanner_channels_adjust_scroll_(count);
    char total_text[8];
    char header[18];
    const uint8_t page = (uint8_t)((s_chan_selected / VISIBLE_ROWS) + 1);
    const uint8_t page_count = (uint8_t)pages;
    menu_scanner_format_count_(total_text, sizeof(total_text), total);
    (void)snprintf(header,
                   sizeof(header),
                   "T%s P%u/%u",
                   total_text,
                   (unsigned)page,
                   (unsigned)page_count);
    if((count > 0) && (s_chan_selected >= 0) && (s_chan_selected < count))
    {
        s_wifi_selected_channel = entries[s_chan_selected].channel;
    }

    for(int row = 0; row < VISIBLE_ROWS; row++)
    {
        const int idx = s_chan_scroll + row;
        if(idx >= count)
        {
            break;
        }

        const int16_t y = (int16_t)(LIST_Y0 + row * ROW_STEP);
        menu_scanner_draw_channel_row_(&entries[idx], y, idx == s_chan_selected);
    }

    poom_ui_scrollbar_draw((size_t)s_chan_scroll, VISIBLE_ROWS, (size_t)count);
    menu_scanner_finish_("SCAN WIFI", header, "MOVE", "DETAIL", "PG", "BACK");
    poom_arduboy_display();
}

/**
 * @brief Renders the current menu state.
 *
 * @return void
 */
static void menu_scanner_render_channels_ieee_(void)
{
    poom_scanner_core_ieee802154_stats_t st;
    (void)memset(&st, 0, sizeof(st));
    (void)poom_scanner_core_get_ieee802154_stats(&st);

    uint32_t total = 0U;
    const int count = menu_scanner_range_count_(st.channel_min, st.channel_max, POOM_SCANNER_CORE_IEEE802154_CH_COUNT);

    menu_scanner_chan_entry_t entries[POOM_SCANNER_CORE_IEEE802154_CH_COUNT];
    for(int i = 0; i < count; i++)
    {
        entries[i].channel = (uint8_t)(st.channel_min + (uint8_t)i);
        entries[i].count = st.packet_count[i];
        entries[i].pct = 0U;
        entries[i].rssi_avg_dbm = st.rssi_avg_dbm[i];
        entries[i].rssi_max_dbm = st.rssi_max_dbm[i];
        total += entries[i].count;
    }
    for(int i = 0; i < count; i++)
    {
        entries[i].pct = (total > 0U) ? (uint8_t)(((uint64_t)entries[i].count * 100ULL) / (uint64_t)total) : 0U;
    }
    menu_scanner_sort_entries_desc_(entries, count);
    s_channel_order_count = count;
    if(s_channel_order != NULL)
    {
        for(int i = 0; i < count; i++)
        {
            s_channel_order[i] = entries[i].channel;
        }
    }

    const int selected_index = menu_scanner_find_channel_(entries, count, s_ieee_selected_channel);
    s_chan_selected = (selected_index >= 0) ? selected_index : 0;
    menu_scanner_draw_frame_("SCAN 15.4");

    const int pages = (count > 0) ? ((count + VISIBLE_ROWS - 1) / VISIBLE_ROWS) : 1;
    menu_scanner_channels_adjust_scroll_(count);
    char total_text[8];
    char header[18];
    const uint8_t page = (uint8_t)((s_chan_selected / VISIBLE_ROWS) + 1);
    const uint8_t page_count = (uint8_t)pages;
    menu_scanner_format_count_(total_text, sizeof(total_text), total);
    (void)snprintf(header,
                   sizeof(header),
                   "T%s P%u/%u",
                   total_text,
                   (unsigned)page,
                   (unsigned)page_count);
    for(int row = 0; row < VISIBLE_ROWS; row++)
    {
        const int idx = s_chan_scroll + row;
        if(idx >= count)
        {
            break;
        }

        const int16_t y = (int16_t)(LIST_Y0 + row * ROW_STEP);
        menu_scanner_draw_channel_row_(&entries[idx], y, idx == s_chan_selected);
    }

    poom_ui_scrollbar_draw((size_t)s_chan_scroll, VISIBLE_ROWS, (size_t)count);
    menu_scanner_finish_("SCAN 15.4", header, "MOVE", "RESET", "PG", "BACK");
    poom_arduboy_display();
}

static void menu_scanner_render_wifi_air_(void)
{
    char left[20];
    char right[20];
    uint32_t frames_per_second = 0U;
    uint32_t deauth_per_second = 0U;
    uint8_t retry_percent = 0U;
    uint8_t data_percent = 0U;
    uint8_t management_percent = 0U;
    uint8_t control_percent = 0U;
    uint32_t rts_per_second = 0U;
    uint32_t cts_per_second = 0U;

    menu_scanner_update_wifi_air_();
    if(s_wifi_air_has_sample)
    {
        frames_per_second = menu_scanner_rate_(s_wifi_air_stats->total_frames,
                                               s_wifi_air_stats->window_ms);
        deauth_per_second = menu_scanner_rate_(s_wifi_air_stats->deauth_frames,
                                               s_wifi_air_stats->window_ms);
        retry_percent = menu_scanner_percent_(s_wifi_air_stats->retry_frames,
                                              s_wifi_air_stats->retry_eligible_frames);
        data_percent = menu_scanner_percent_(s_wifi_air_stats->data_frames,
                                             s_wifi_air_stats->total_frames);
        management_percent = menu_scanner_percent_(s_wifi_air_stats->management_frames,
                                                   s_wifi_air_stats->total_frames);
        control_percent = menu_scanner_percent_(s_wifi_air_stats->control_frames,
                                                s_wifi_air_stats->total_frames);
        rts_per_second = menu_scanner_rate_(s_wifi_air_stats->rts_frames,
                                            s_wifi_air_stats->window_ms);
        cts_per_second = menu_scanner_rate_(s_wifi_air_stats->cts_frames,
                                            s_wifi_air_stats->window_ms);
    }

    menu_scanner_draw_frame_("CHANNEL DETAIL");
    poom_ui_tabs_draw(s_wifi_air_tabs, 2U, s_wifi_air_page, 12);

    if(s_wifi_air_page == 0U)
    {
        (void)snprintf(left, sizeof(left), "CH %u",
                       (unsigned)s_wifi_selected_channel);
        (void)snprintf(right, sizeof(right), "%s",
                       (s_wifi_selected_channel <= 14U) ? "2.4 GHz" : "5 GHz");
        poom_arduboy_draw_tiny_text(4, 20, left, WHITE);
        poom_arduboy_draw_tiny_text(70, 20, right, WHITE);

        (void)snprintf(left, sizeof(left), "RX %lu/s",
                       (unsigned long)frames_per_second);
        (void)snprintf(right, sizeof(right), "RETRY %u%%",
                       (unsigned)retry_percent);
        poom_arduboy_draw_tiny_text(4, 29, left, WHITE);
        poom_arduboy_draw_tiny_text(70, 29, right, WHITE);

        (void)snprintf(left, sizeof(left), "DEAUTH %lu/s",
                       (unsigned long)deauth_per_second);
        (void)snprintf(right, sizeof(right), "TOTAL %lu",
                       (unsigned long)(s_wifi_air_has_sample
                                           ? s_wifi_air_stats->total_frames
                                           : 0U));
        poom_arduboy_draw_tiny_text(4, 38, left, WHITE);
        poom_arduboy_draw_tiny_text(70, 38, right, WHITE);

        (void)snprintf(left, sizeof(left), "RETRY FR %lu",
                       (unsigned long)(s_wifi_air_has_sample
                                           ? s_wifi_air_stats->retry_frames
                                           : 0U));
        (void)snprintf(right, sizeof(right), "WINDOW %lums",
                       (unsigned long)(s_wifi_air_has_sample
                                           ? s_wifi_air_stats->window_ms
                                           : 0U));
        poom_arduboy_draw_tiny_text(4, 47, left, WHITE);
        poom_arduboy_draw_tiny_text(70, 47, right, WHITE);
    }
    else
    {
        (void)snprintf(left, sizeof(left), "DATA %u%%",
                       (unsigned)data_percent);
        (void)snprintf(right, sizeof(right), "MGMT %u%%",
                       (unsigned)management_percent);
        poom_arduboy_draw_tiny_text(4, 20, left, WHITE);
        poom_arduboy_draw_tiny_text(70, 20, right, WHITE);

        (void)snprintf(left, sizeof(left), "CTRL %u%%",
                       (unsigned)control_percent);
        (void)snprintf(right, sizeof(right), "RTS %lu/s",
                       (unsigned long)rts_per_second);
        poom_arduboy_draw_tiny_text(4, 29, left, WHITE);
        poom_arduboy_draw_tiny_text(70, 29, right, WHITE);

        (void)snprintf(left, sizeof(left), "CTS %lu/s",
                       (unsigned long)cts_per_second);
        (void)snprintf(right, sizeof(right), "CH %u",
                       (unsigned)s_wifi_selected_channel);
        poom_arduboy_draw_tiny_text(4, 38, left, WHITE);
        poom_arduboy_draw_tiny_text(70, 38, right, WHITE);
    }

    menu_scanner_finish_("CHANNEL DETAIL", NULL, "<TAB", NULL, NULL, "BACK");
    poom_arduboy_display();
}

/**
 * @brief Renders the current menu state.
 *
 * @return void
 */
static void menu_scanner_render_(void)
{
    if(s_state == MENU_SCANNER_STATE_SELECT)
    {
        menu_scanner_render_select_();
    }
    else if(s_state == MENU_SCANNER_STATE_CHANNELS)
    {
        if(s_selected == 0U)
        {
            menu_scanner_render_channels_wifi_();
        }
        else
        {
            menu_scanner_render_channels_ieee_();
        }
    }
    else if(s_state == MENU_SCANNER_STATE_WIFI_AIR)
    {
        menu_scanner_render_wifi_air_();
    }
}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @return void
 */
static void menu_scanner_exit_(void)
{
    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();
    QueueHandle_t button_queue = NULL;

    portENTER_CRITICAL(&s_scanner_input_lock);
    s_scanner_active = false;
    button_queue = s_scanner_btn_q;
    s_scanner_btn_q = NULL;
    portEXIT_CRITICAL(&s_scanner_input_lock);

    (void)poom_scanner_core_stop();
    menu_scanner_wifi_air_free_();
    menu_scanner_channel_order_free_();

    if(s_scanner_ui_task != NULL)
    {
        if(s_scanner_ui_task != current_task)
        {
            TaskHandle_t t = s_scanner_ui_task;
            s_scanner_ui_task = NULL;
            vTaskDelete(t);
        }
        else
        {
            s_scanner_ui_task = NULL;
        }
    }

    if(button_queue != NULL)
    {
        vQueueDelete(button_queue);
    }

    if(s_scanner_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", menu_scanner_button_cb_, s_scanner_sbus_user);
        s_scanner_buttons_subscribed = false;
    }

    const uint8_t token = 1;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
}

/**
 * @brief Handles the current menu action.
 *
 * @param[in] button Parameter passed to the helper.
 * @return void
 */
static void menu_scanner_handle_select_button_(uint8_t button)
{
    if(button == BTN_UP || button == BTN_DOWN)
    {
        s_selected = (s_selected == 0U) ? 1U : 0U;
    }
    else if(button == BTN_A)
    {
        esp_err_t st;
        (void)snprintf(s_status, sizeof(s_status), "%s...", menu_scanner_mode_label_(s_selected));
        menu_scanner_render_();

        s_chan_selected = 0;
        s_chan_scroll = 0;

        if(s_selected == 0U)
        {
            if(menu_scanner_wifi_air_alloc_())
            {
                st = poom_scanner_core_start_wifi(200U);
            }
            else
            {
                st = ESP_ERR_NO_MEM;
            }
        }
        else
        {
            st = poom_scanner_core_start_ieee802154(200U);
        }

        if(st == ESP_OK)
        {
            (void)snprintf(s_status, sizeof(s_status), "%s OK", menu_scanner_mode_label_(s_selected));
            s_state = MENU_SCANNER_STATE_CHANNELS;
        }
        else
        {
            if(s_selected == 0U)
            {
                menu_scanner_wifi_air_free_();
            }
            if(st == ESP_ERR_NO_MEM)
            {
                (void)snprintf(s_status, sizeof(s_status), "NO MEMORY");
            }
            else if(st == ESP_ERR_NOT_SUPPORTED)
            {
                (void)snprintf(s_status, sizeof(s_status), "NO %s", menu_scanner_mode_label_(s_selected));
            }
            else
            {
                (void)snprintf(s_status, sizeof(s_status), "ERR %d", (int)st);
            }
        }
    }
    else if(button == BTN_B)
    {
        menu_scanner_exit_();
    }
}

/**
 * @brief Handles the current menu action.
 *
 * @param[in] button Parameter passed to the helper.
 * @return void
 */
static void menu_scanner_handle_channels_button_(uint8_t button)
{
    if(button == BTN_A)
    {
        if(s_selected == 0U)
        {
            esp_err_t status = poom_scanner_core_wifi_focus_channel(
                s_wifi_selected_channel);
            if(status == ESP_OK)
            {
                (void)memset(s_wifi_air_stats, 0, sizeof(*s_wifi_air_stats));
                s_wifi_air_has_sample = false;
                s_wifi_air_window_tick = xTaskGetTickCount();
                s_wifi_air_page = 0U;
                s_state = MENU_SCANNER_STATE_WIFI_AIR;
            }
            else
            {
                (void)snprintf(s_status, sizeof(s_status), "AIR ERR %d", (int)status);
            }
        }
        else
        {
            poom_scanner_core_reset_stats();
        }
    }
    else if(button == BTN_UP)
    {
        s_chan_selected--;
    }
    else if(button == BTN_DOWN)
    {
        s_chan_selected++;
    }
    else if(button == BTN_LEFT)
    {
        s_chan_selected -= VISIBLE_ROWS;
    }
    else if(button == BTN_RIGHT)
    {
        s_chan_selected += VISIBLE_ROWS;
    }
    else if(button == BTN_B)
    {
        (void)poom_scanner_core_stop();
        menu_scanner_wifi_air_free_();
        (void)snprintf(s_status, sizeof(s_status), "READY");
        s_state = MENU_SCANNER_STATE_SELECT;
    }

    if((button == BTN_UP) || (button == BTN_DOWN) ||
       (button == BTN_LEFT) || (button == BTN_RIGHT))
    {
        menu_scanner_commit_selected_channel_();
    }
}

static void menu_scanner_handle_wifi_air_button_(uint8_t button)
{
    if(button == BTN_LEFT || button == BTN_RIGHT)
    {
        s_wifi_air_page = (s_wifi_air_page == 0U) ? 1U : 0U;
    }
    else if(button == BTN_B)
    {
        if(poom_scanner_core_wifi_resume_hopping() == ESP_OK)
        {
            s_wifi_air_has_sample = false;
            s_wifi_air_window_tick = 0U;
            s_wifi_air_page = 0U;
            s_state = MENU_SCANNER_STATE_CHANNELS;
        }
    }
}

/**
 * @brief Handles button events for this menu module.
 *
 * @param[in] msg Parameter passed to the helper.
 * @param[in] user_ctx Parameter passed to the helper.
 * @return void
 */
static void menu_scanner_button_cb_(const poom_sbus_msg_t* msg, void* user_ctx)
{
    QueueHandle_t button_queue = NULL;
    (void)user_ctx;

    if(msg == NULL || msg->len < sizeof(button_event_msg_t))
    {
        return;
    }

    button_event_msg_t ev;
    memcpy(&ev, msg->data, sizeof(ev));
    if(ev.event != BUTTON_SINGLE_CLICK)
    {
        return;
    }

    menu_scanner_button_msg_t qmsg = {
        .button = ev.button,
        .event = ev.event,
    };

    /* Keep the queue alive while sending. The exit path clears this handle
     * under the same lock before deleting the queue. */
    portENTER_CRITICAL(&s_scanner_input_lock);
    if(s_scanner_active)
    {
        button_queue = s_scanner_btn_q;
        if(button_queue != NULL)
        {
            (void)xQueueSend(button_queue, &qmsg, 0);
        }
    }
    portEXIT_CRITICAL(&s_scanner_input_lock);
}

/**
 * @brief Runs the internal task for this menu module.
 *
 * @param[in] arg Parameter passed to the helper.
 * @return void
 */
static void menu_scanner_ui_task_(void* arg)
{
    (void)arg;

    while(s_scanner_active)
    {
        menu_scanner_button_msg_t msg;
        if(s_scanner_btn_q != NULL && xQueueReceive(s_scanner_btn_q, &msg, pdMS_TO_TICKS(MENU_SCANNER_REFRESH_MS)) == pdTRUE)
        {
            if(s_state == MENU_SCANNER_STATE_SELECT)
            {
                menu_scanner_handle_select_button_(msg.button);
            }
            else if(s_state == MENU_SCANNER_STATE_CHANNELS)
            {
                menu_scanner_handle_channels_button_(msg.button);
            }
            else if(s_state == MENU_SCANNER_STATE_WIFI_AIR)
            {
                menu_scanner_handle_wifi_air_button_(msg.button);
            }
        }

        if(s_scanner_active)
        {
            menu_scanner_render_();
        }
    }

    s_scanner_ui_task = NULL;
    vTaskDelete(NULL);
}

void menu_scanner_core_show(void)
{
    portENTER_CRITICAL(&s_scanner_input_lock);
    s_scanner_active = true;
    portEXIT_CRITICAL(&s_scanner_input_lock);
    s_state = MENU_SCANNER_STATE_SELECT;
    s_selected = 0U;
    s_wifi_selected_channel = 1U;
    s_ieee_selected_channel = POOM_SCANNER_CORE_IEEE802154_CH_MIN;
    s_channel_order_count = 0;
    s_wifi_air_window_tick = 0U;
    s_wifi_air_has_sample = false;
    (void)snprintf(s_status, sizeof(s_status), "READY");

    (void)poom_scanner_core_stop();
    menu_scanner_wifi_air_free_();
    if(!menu_scanner_channel_order_alloc_())
    {
        (void)snprintf(s_status, sizeof(s_status), "NO MEMORY");
        menu_scanner_exit_();
        return;
    }

    if(s_scanner_btn_q == NULL)
    {
        s_scanner_btn_q = xQueueCreate(8, sizeof(menu_scanner_button_msg_t));
        if(s_scanner_btn_q == NULL)
        {
            (void)snprintf(s_status, sizeof(s_status), "NO QUEUE");
            menu_scanner_exit_();
            return;
        }
    }

    if(!s_scanner_buttons_subscribed)
    {
        if(poom_sbus_subscribe_cb("input/button", menu_scanner_button_cb_, s_scanner_sbus_user))
        {
            s_scanner_buttons_subscribed = true;
        }
        else
        {
            (void)snprintf(s_status, sizeof(s_status), "BTN SUB ERR");
            menu_scanner_exit_();
            return;
        }
    }

    menu_scanner_render_select_();

    if(s_scanner_ui_task == NULL)
    {
        if(xTaskCreate(menu_scanner_ui_task_,
                       "menu_scan_core",
                       MENU_SCANNER_STACK,
                       NULL,
                       MENU_SCANNER_PRIO,
                       &s_scanner_ui_task) != pdPASS)
        {
            s_scanner_ui_task = NULL;
            (void)snprintf(s_status, sizeof(s_status), "NO TASK");
            menu_scanner_exit_();
        }
    }
}
