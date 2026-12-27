// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "poom_sd_browser.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Arduboy2.h"
#include "esp_timer.h"
#include "poom_sd_browser_storage.h"
#include "poom_sbus.h"
#include "poom_ui_menu.h"
#include "sd_card.h"

#if POOM_SD_BROWSER_ENABLE_LOG
    static const char* POOM_SD_BROWSER_TAG = "poom_sd_browser";

    #define POOM_SD_BROWSER_PRINTF_E(fmt, ...) \
        printf("[E] [%s] %s:%d: " fmt "\n", POOM_SD_BROWSER_TAG, __func__, __LINE__, ##__VA_ARGS__)

    #define POOM_SD_BROWSER_PRINTF_W(fmt, ...) \
        printf("[W] [%s] %s:%d: " fmt "\n", POOM_SD_BROWSER_TAG, __func__, __LINE__, ##__VA_ARGS__)

    #define POOM_SD_BROWSER_PRINTF_I(fmt, ...) \
        printf("[I] [%s] %s:%d: " fmt "\n", POOM_SD_BROWSER_TAG, __func__, __LINE__, ##__VA_ARGS__)

    #if POOM_SD_BROWSER_DEBUG_LOG_ENABLED
        #define POOM_SD_BROWSER_PRINTF_D(fmt, ...) \
            printf("[D] [%s] %s:%d: " fmt "\n", POOM_SD_BROWSER_TAG, __func__, __LINE__, ##__VA_ARGS__)
    #else
        #define POOM_SD_BROWSER_PRINTF_D(...) do { } while (0)
    #endif
#else
    #define POOM_SD_BROWSER_PRINTF_E(...) do { } while (0)
    #define POOM_SD_BROWSER_PRINTF_W(...) do { } while (0)
    #define POOM_SD_BROWSER_PRINTF_I(...) do { } while (0)
    #define POOM_SD_BROWSER_PRINTF_D(...) do { } while (0)
#endif

#ifndef BTN_A
#define BTN_A (0U)
#endif

#ifndef BTN_B
#define BTN_B (1U)
#endif

#ifndef BTN_LEFT
#define BTN_LEFT (2U)
#endif

#ifndef BTN_RIGHT
#define BTN_RIGHT (3U)
#endif

#ifndef BTN_UP
#define BTN_UP (4U)
#endif

#ifndef BTN_DOWN
#define BTN_DOWN (5U)
#endif

#ifndef BUTTON_SINGLE_CLICK
#define BUTTON_SINGLE_CLICK (4U)
#endif

#define POOM_SD_BROWSER_HEADER_H (11)
#define POOM_SD_BROWSER_COMPACT_ROWS (5U)
#define POOM_SD_BROWSER_COMPACT_ROW_Y (12)
#define POOM_SD_BROWSER_COMPACT_ROW_STEP (9)
#define POOM_SD_BROWSER_COMPACT_TEXT_X (18)
#define POOM_SD_BROWSER_COMPACT_TEXT_WIDTH (101)
#define POOM_SD_BROWSER_DETAIL_TEXT_WIDTH (118)
#define POOM_SD_BROWSER_SCROLL_TOPIC "poom/sd_browser/scroll"
#define POOM_SD_BROWSER_SCROLL_STEP_US (350000ULL)
#define POOM_SD_BROWSER_SCROLL_PAUSE_STEPS (3U)

typedef struct
{
    uint8_t button;
    uint8_t event;
    uint32_t ts_ms;
} poom_sd_browser_button_event_t;

static poom_sd_browser_storage_t s_storage;
static bool s_running = false;
static bool s_buttons_subscribed = false;
static bool s_file_details_mode = false;
static bool s_error_mode = false;
static size_t s_list_offset = 0U;
static poom_sd_browser_exit_cb_t s_exit_callback = NULL;
static void* s_exit_callback_ctx = NULL;

static char s_start_dir[POOM_SD_BROWSER_STORAGE_MAX_PATH_LEN] = POOM_SD_BROWSER_STORAGE_ROOT;
static poom_sd_browser_filter_cb_t s_filter_cb = NULL;
static void* s_filter_ctx = NULL;
static poom_sd_browser_file_selected_cb_t s_file_selected_cb = NULL;
static void* s_file_selected_ctx = NULL;
static esp_timer_handle_t s_scroll_timer = NULL;
static bool s_scroll_subscribed = false;
static uint32_t s_scroll_generation = 0U;
static size_t s_scroll_phase = 0U;

static esp_err_t poom_sd_browser_draw_list_(const poom_sd_browser_storage_t* storage);
static esp_err_t poom_sd_browser_draw_file_details_(void);
static void poom_sd_browser_update_scroll_timer_(void);
static void poom_sd_browser_stop_scroll_(void);

/**
 * @brief Internal helper for `poom_sd_browser_filter_bridge`.
 *
 * @param[in] name Parameter passed to the function.
 * @param[in] is_directory Parameter passed to the function.
 * @param[in] user_ctx Parameter passed to the function.
 * @return bool
 */
static bool poom_sd_browser_filter_bridge_(const char* name, bool is_directory, void* user_ctx)
{
    (void)user_ctx;

    if(s_filter_cb == NULL)
    {
        return true;
    }

    return s_filter_cb(name, is_directory, s_filter_ctx);
}


/**
 * @brief Internal helper for `poom_sd_browser_row_y`.
 *
 * @param[in] row Parameter passed to the function.
 * @return inline int16_t
 */
static inline int16_t poom_sd_browser_row_y_(uint8_t row)
{
    return (int16_t)((int16_t)row * 8);
}

/**
 * @brief Internal helper for `poom_sd_browser_text_width_px`.
 *
 * @param[in] s Parameter passed to the function.
 * @return inline size_t
 */
static inline size_t poom_sd_browser_text_width_px_(const char* s)
{
    if(s == NULL)
    {
        return 0U;
    }

    return strlen(s) * 6U;
}

/**
 * @brief Draws the current module state.
 *
 * @param[in] text Parameter passed to the function.
 * @param[in] x Parameter passed to the function.
 * @param[in] row Parameter passed to the function.
 * @return void
 */
static void poom_sd_browser_draw_text_row_(const char* text, int16_t x, uint8_t row)
{
    poom_arduboy_set_cursor(x, poom_sd_browser_row_y_(row));
    (void)poom_arduboy_print((text != NULL) ? text : "");
}

/**
 * @brief Draws the current module state.
 *
 * @param[in] text Parameter passed to the function.
 * @param[in] row Parameter passed to the function.
 * @return void
 */
static void poom_sd_browser_draw_text_center_row_(const char* text, uint8_t row)
{
    const size_t w = poom_sd_browser_text_width_px_(text);
    int16_t x = 0;

    if(w < (size_t)ARDUBOY_WIDTH)
    {
        x = (int16_t)((ARDUBOY_WIDTH - (int16_t)w) / 2);
    }

    poom_sd_browser_draw_text_row_(text, x, row);
}

/**
 * @brief Draws the module header.
 *
 * @param[in] title Parameter passed to the function.
 * @return void
 */
static void poom_sd_browser_draw_header_(const char* title)
{
    const size_t w = poom_sd_browser_text_width_px_(title);
    int16_t x = 0;

    if(w < (size_t)ARDUBOY_WIDTH)
    {
        x = (int16_t)((ARDUBOY_WIDTH - (int16_t)w) / 2);
    }

    poom_arduboy_set_cursor(x, 2);
    (void)poom_arduboy_print((title != NULL) ? title : "");
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, POOM_SD_BROWSER_HEADER_H, INVERT);
}

/**
 * @brief Formats internal text for display.
 *
 * @param[in] storage Parameter passed to the function.
 * @param[in] out_title Parameter passed to the function.
 * @param[in] out_title_len Parameter passed to the function.
 * @return void
 */
static void poom_sd_browser_format_header_title_(const poom_sd_browser_storage_t* storage,
                                                 char* out_title,
                                                 size_t out_title_len)
{
    const char* base_name;

    if((out_title == NULL) || (out_title_len == 0U))
    {
        return;
    }

    if((storage == NULL) ||
       (storage->current_path[0] == '\0') ||
       (strcmp(storage->current_path, POOM_SD_BROWSER_STORAGE_ROOT) == 0))
    {
        (void)snprintf(out_title, out_title_len, "SD");
        return;
    }

    base_name = strrchr(storage->current_path, '/');
    base_name = (base_name != NULL) ? (base_name + 1) : storage->current_path;
    if(base_name[0] == '\0')
    {
        (void)snprintf(out_title, out_title_len, "SD");
        return;
    }

    (void)snprintf(out_title, out_title_len, "%.21s", base_name);
}

/**
 * @brief Draws a centered status message screen.
 *
 * @param[in] line0 Top line text.
 * @param[in] line1 Bottom line text.
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_draw_status_(const char* line0, const char* line1, bool show_nav)
{
    char text0[22];
    char text1[22];

    snprintf(text0, sizeof(text0), "%s", (line0 != NULL) ? line0 : "");
    snprintf(text1, sizeof(text1), "%s", (line1 != NULL) ? line1 : "");

    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);

    poom_sd_browser_draw_header_("SD");
    poom_arduboy_draw_rect(0, 12, ARDUBOY_WIDTH, (int16_t)(ARDUBOY_HEIGHT - 12), WHITE);

    poom_sd_browser_draw_text_center_row_(text0, 3);
    poom_sd_browser_draw_text_center_row_(text1, 5);

    if(show_nav)
    {
        poom_sd_browser_draw_text_row_("A:Retry", 0, 7);
        poom_sd_browser_draw_text_row_("B:Back", 76, 7);
    }

    poom_arduboy_display();

    return ESP_OK;
}

/**
 * @brief Draws a mount-failure screen with a more specific message.
 *
 * @param[in] err Error returned by `sd_card_mount()`.
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_draw_mount_error_(esp_err_t err)
{
    if(err == ESP_ERR_NOT_SUPPORTED)
    {
        return poom_sd_browser_draw_status_("Bad filesystem", "Use SD menu", true);
    }

    if(err == ESP_ERR_NOT_FOUND)
    {
        return poom_sd_browser_draw_status_("Cannot access SD", "Check card", true);
    }

    return poom_sd_browser_draw_status_("SD mount error", "Check card", true);
}

/**
 * @brief Keeps selected item visible by adjusting list offset.
 *
 * @param[in] storage Storage context.
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_sync_offset_(const poom_sd_browser_storage_t* storage)
{
    const size_t visible_rows = POOM_SD_BROWSER_COMPACT_ROWS;
    if(storage == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if(storage->items_count <= visible_rows)
    {
        s_list_offset = 0U;
        return ESP_OK;
    }

    if(storage->selected_index < s_list_offset)
    {
        s_list_offset = storage->selected_index;
    }
    else if(storage->selected_index >= (s_list_offset + visible_rows))
    {
        s_list_offset = storage->selected_index - (visible_rows - 1U);
    }

    return ESP_OK;
}

/**
 * @brief Copy a file name using only supported menu glyphs and a pixel limit.
 * @param[out] out Destination buffer.
 * @param[in] out_size Destination capacity, including the terminator.
 * @param[in] text Source file name or directory name.
 * @param[in] max_width Maximum text width in pixels.
 */
static void poom_sd_browser_compact_text_(char* out, size_t out_size, const char* text, int16_t max_width)
{
    size_t length = 0U;
    bool truncated = false;
    if(out_size == 0U)
    {
        return;
    }
    out[0] = '\0';
    while((text != NULL) && (*text != '\0') && (length + 1U < out_size))
    {
        const char c = *text++;
        out[length] = (c == ' ') ? c : ((poom_ui_glyph_get(c) != NULL) ? c : '?');
        out[length + 1U] = '\0';
        if(poom_ui_text_width(out) > max_width)
        {
            out[length] = '\0';
            truncated = true;
            break;
        }
        length++;
    }
    if((text != NULL) && (*text != '\0'))
    {
        truncated = true;
    }
    if(truncated && (out_size >= 4U))
    {
        while((length + 4U > out_size) || (poom_ui_text_width(out) + 6 > max_width))
        {
            if(length == 0U)
            {
                return;
            }
            out[--length] = '\0';
        }
        (void)memcpy(&out[length], "...", 4U);
    }
}

/**
 * @brief Measure a name after applying the compact font's character fallback.
 * @param[in] text File or directory name.
 * @return Width in pixels.
 */
static int16_t poom_sd_browser_name_width_(const char* text)
{
    int16_t width = 0;
    if(text == NULL)
    {
        return 0;
    }
    for(; *text != '\0'; text++)
    {
        const poom_ui_glyph_t* glyph = poom_ui_glyph_get(*text);
        if((*text != ' ') && (glyph == NULL))
        {
            glyph = poom_ui_glyph_get('?');
        }
        width = (int16_t)(width + ((glyph != NULL) ? glyph->width : 2) + 1);
    }
    return (width > 0) ? (int16_t)(width - 1) : 0;
}

/**
 * @brief Find the visible start of the selected name for the current animation.
 * @param[in] name Original, unchanged file or directory name.
 * @param[in] max_width Available width in pixels.
 * @return Pointer into name at the first visible character.
 */
static const char* poom_sd_browser_scrolled_name_(const char* name, int16_t max_width)
{
    size_t last_offset = 0U;
    while((name[last_offset] != '\0') &&
          (poom_sd_browser_name_width_(name + last_offset) > max_width))
    {
        last_offset++;
    }
    if(last_offset == 0U)
    {
        return name;
    }
    const size_t cycle = last_offset + 2U * POOM_SD_BROWSER_SCROLL_PAUSE_STEPS;
    const size_t phase = s_scroll_phase % cycle;
    if(phase < POOM_SD_BROWSER_SCROLL_PAUSE_STEPS)
    {
        return name;
    }
    const size_t offset = phase - POOM_SD_BROWSER_SCROLL_PAUSE_STEPS;
    return name + ((offset < last_offset) ? offset : last_offset);
}

/**
 * @brief Queue a scroll tick for the browser's existing SBUS dispatcher.
 * @param[in] arg Browser session generation captured when creating the timer.
 */
static void poom_sd_browser_scroll_timer_cb_(void* arg)
{
    const uint32_t generation = (uint32_t)(uintptr_t)arg;
    (void)poom_sbus_publish(POOM_SD_BROWSER_SCROLL_TOPIC, &generation, sizeof(generation), 0);
}

/**
 * @brief Redraw a long selected name in the same context as button events.
 * @param[in] msg Scroll tick and originating session.
 * @param[in] user Unused callback context.
 */
static void poom_sd_browser_scroll_event_cb_(const poom_sbus_msg_t* msg, void* user)
{
    uint32_t generation;
    (void)user;
    if((msg == NULL) || (msg->len != sizeof(generation)))
    {
        return;
    }
    (void)memcpy(&generation, msg->data, sizeof(generation));
    if(!s_running || s_error_mode || (generation != s_scroll_generation))
    {
        return;
    }
    s_scroll_phase++;
    if(s_file_details_mode)
    {
        (void)poom_sd_browser_draw_file_details_();
    }
    else
    {
        (void)poom_sd_browser_draw_list_(&s_storage);
    }
}

/**
 * @brief Start scrolling only when the selected name exceeds its available width.
 */
static void poom_sd_browser_update_scroll_timer_(void)
{
    const poom_sd_browser_storage_item_t* item = poom_sd_browser_storage_get_selected(&s_storage);
    const int16_t width = s_file_details_mode ? POOM_SD_BROWSER_DETAIL_TEXT_WIDTH :
                                               POOM_SD_BROWSER_COMPACT_TEXT_WIDTH;
    const bool needs_scroll = s_running && !s_error_mode && (item != NULL) &&
                              (poom_sd_browser_name_width_(item->name) > width);
    if(!needs_scroll)
    {
        poom_sd_browser_stop_scroll_();
        return;
    }
    if(s_scroll_timer == NULL)
    {
        if(!poom_sbus_subscribe_cb(POOM_SD_BROWSER_SCROLL_TOPIC, poom_sd_browser_scroll_event_cb_, NULL))
        {
            POOM_SD_BROWSER_PRINTF_W("could not subscribe to scroll updates");
            return;
        }
        s_scroll_subscribed = true;
        /* Reject queued ticks from any timer belonging to an earlier selection. */
        s_scroll_generation++;
        const esp_timer_create_args_t args = {
            .callback = poom_sd_browser_scroll_timer_cb_,
            .arg = (void*)(uintptr_t)s_scroll_generation,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "sd_scroll",
            .skip_unhandled_events = true,
        };
        if(esp_timer_create(&args, &s_scroll_timer) != ESP_OK)
        {
            (void)poom_sbus_unsubscribe_cb(POOM_SD_BROWSER_SCROLL_TOPIC, poom_sd_browser_scroll_event_cb_, NULL);
            s_scroll_subscribed = false;
            POOM_SD_BROWSER_PRINTF_W("could not create scroll timer");
            return;
        }
    }
    if(!esp_timer_is_active(s_scroll_timer) &&
       (esp_timer_start_periodic(s_scroll_timer, POOM_SD_BROWSER_SCROLL_STEP_US) != ESP_OK))
    {
        POOM_SD_BROWSER_PRINTF_W("could not start scroll timer");
    }
}

/**
 * @brief Release the scroll timer and unsubscribe from its updates.
 */
static void poom_sd_browser_stop_scroll_(void)
{
    if(s_scroll_timer != NULL)
    {
        if(esp_timer_is_active(s_scroll_timer))
        {
            (void)esp_timer_stop(s_scroll_timer);
        }
        (void)esp_timer_delete(s_scroll_timer);
        s_scroll_timer = NULL;
    }
    if(s_scroll_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb(POOM_SD_BROWSER_SCROLL_TOPIC, poom_sd_browser_scroll_event_cb_, NULL);
        s_scroll_subscribed = false;
    }
    s_scroll_phase = 0U;
}

/**
 * @brief Draw a small folder or document icon for a directory entry.
 * @param[in] y Top of the list row.
 * @param[in] directory True for a folder, false for a file.
 */
static void poom_sd_browser_draw_compact_icon_(int16_t y, bool directory)
{
    if(directory)
    {
        poom_arduboy_fill_rect(6, (int16_t)(y + 1), 4, 2, WHITE);
        poom_arduboy_fill_rect(6, (int16_t)(y + 2), 8, 5, WHITE);
    }
    else
    {
        poom_arduboy_fill_rect(7, (int16_t)(y + 1), 6, 6, WHITE);
        poom_arduboy_draw_pixel(12, (int16_t)(y + 1), BLACK);
    }
}

/**
 * @brief Draw the compact directory list inside the shared POOM frame.
 * @param[in] storage Current directory and selection.
 */
static void poom_sd_browser_draw_compact_list_(const poom_sd_browser_storage_t* storage)
{
    poom_ui_frame_t frame;
    char title[22];
    char text[POOM_SD_BROWSER_STORAGE_MAX_NAME_LEN + 1U];

    poom_sd_browser_format_header_title_(storage, text, sizeof(text));
    poom_sd_browser_compact_text_(title, sizeof(title), text, 120);
    poom_arduboy_clear();
    poom_ui_frame_init(&frame);
    poom_ui_frame_header(&frame, title);

    for(size_t row = 0U; row < POOM_SD_BROWSER_COMPACT_ROWS; row++)
    {
        const size_t index = s_list_offset + row;
        if(index >= storage->items_count)
        {
            break;
        }
        const poom_sd_browser_storage_item_t* item = &storage->items[index];
        const int16_t y = (int16_t)(POOM_SD_BROWSER_COMPACT_ROW_Y + row * POOM_SD_BROWSER_COMPACT_ROW_STEP);
        poom_sd_browser_draw_compact_icon_(y, item->is_directory);
        const char* name = (index == storage->selected_index) ?
            poom_sd_browser_scrolled_name_(item->name, POOM_SD_BROWSER_COMPACT_TEXT_WIDTH) : item->name;
        poom_sd_browser_compact_text_(text, sizeof(text), name, POOM_SD_BROWSER_COMPACT_TEXT_WIDTH);
        poom_ui_text_draw(POOM_SD_BROWSER_COMPACT_TEXT_X, (int16_t)(y + 2), text, WHITE);
        if(index == storage->selected_index)
        {
            poom_arduboy_fill_rect(3, y, 117, 8, INVERT);
        }
    }
    if(storage->items_count == 0U)
    {
        poom_ui_text_draw(4, POOM_SD_BROWSER_COMPACT_ROW_Y, "EMPTY", WHITE);
    }
    poom_ui_scrollbar_draw(s_list_offset, POOM_SD_BROWSER_COMPACT_ROWS, storage->items_count);
    poom_ui_frame_controls(&frame, "CHOOSE", "OPEN", "BACK");
    poom_ui_frame_finish(&frame);
    poom_arduboy_display();
}

/**
 * @brief Draws current directory listing on display.
 *
 * @param[in] storage Storage context.
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_draw_list_(const poom_sd_browser_storage_t* storage)
{
    if(storage == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    (void)poom_sd_browser_sync_offset_(storage);
    poom_sd_browser_draw_compact_list_(storage);
    poom_sd_browser_update_scroll_timer_();
    return ESP_OK;
}

/**
 * @brief Draws selected file details screen.
 *
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_draw_file_details_(void)
{
    poom_ui_frame_t frame;
    char compact_name[POOM_SD_BROWSER_STORAGE_MAX_NAME_LEN + 1U];
    char line_size[22];
    const poom_sd_browser_storage_item_t* item = poom_sd_browser_storage_get_selected(&s_storage);
    if((item == NULL) || item->is_directory)
    {
        return ESP_ERR_NOT_FOUND;
    }
    const char* name = poom_sd_browser_scrolled_name_(item->name, POOM_SD_BROWSER_DETAIL_TEXT_WIDTH);
    poom_sd_browser_compact_text_(compact_name, sizeof(compact_name), name, POOM_SD_BROWSER_DETAIL_TEXT_WIDTH);
    (void)snprintf(line_size, sizeof(line_size), "SIZE: %u B", (unsigned int)item->file_size_bytes);
    poom_arduboy_clear();
    poom_ui_frame_init(&frame);
    poom_ui_frame_header(&frame, "FILE");
    poom_ui_text_draw(4, 15, compact_name, WHITE);
    poom_ui_text_draw(4, 26, line_size, WHITE);
    poom_ui_frame_controls(&frame, NULL, (s_file_selected_cb != NULL) ? "SELECT" : NULL, "BACK");
    poom_ui_frame_finish(&frame);
    poom_arduboy_display();
    poom_sd_browser_update_scroll_timer_();
    return ESP_OK;
}

/**
 * @brief Invokes configured exit callback.
 *
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_emit_exit_callback_(void)
{
    if(s_exit_callback != NULL)
    {
        s_exit_callback(s_exit_callback_ctx);
    }

    return ESP_OK;
}

/**
 * @brief Opens selected item as directory or file details.
 *
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_open_selected_(void)
{
    bool is_file = false;
    esp_err_t err;

    err = poom_sd_browser_storage_enter_selected(&s_storage, &is_file);
    if(err != ESP_OK)
    {
        return err;
    }

    if(is_file)
    {
        const poom_sd_browser_storage_item_t* item = poom_sd_browser_storage_get_selected(&s_storage);

        if(item == NULL)
        {
            return ESP_ERR_NOT_FOUND;
        }

        s_file_details_mode = true;
        return poom_sd_browser_draw_file_details_();
    }

    s_file_details_mode = false;
    return poom_sd_browser_draw_list_(&s_storage);
}

/**
 * @brief Internal helper for `poom_sd_browser_emit_file_selected`.
 *
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_emit_file_selected_(void)
{
    char abs_path[POOM_SD_BROWSER_STORAGE_MAX_PATH_LEN];
    const poom_sd_browser_storage_item_t* item = poom_sd_browser_storage_get_selected(&s_storage);

    if(s_file_selected_cb == NULL)
    {
        return ESP_ERR_INVALID_STATE;
    }

    abs_path[0] = '\0';
    if((s_storage.current_path[0] == '\0') || (item == NULL) || item->is_directory || (item->name[0] == '\0'))
    {
        return ESP_ERR_INVALID_STATE;
    }

    int written = snprintf(abs_path, sizeof(abs_path), "%s/%s", s_storage.current_path, item->name);
    if((written < 0) || ((size_t)written >= sizeof(abs_path)))
    {
        return ESP_ERR_INVALID_SIZE;
    }

    (void)poom_sd_browser_stop();
    s_file_selected_cb(abs_path, s_file_selected_ctx);
    return ESP_OK;
}

/**
 * @brief Processes back action depending on current browser mode.
 *
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_go_back_(void)
{
    esp_err_t err;

    if(s_file_details_mode)
    {
        s_file_details_mode = false;
        return poom_sd_browser_draw_list_(&s_storage);
    }

    if(s_storage.is_root)
    {
        err = poom_sd_browser_stop();
        if(err != ESP_OK)
        {
            return err;
        }

        return poom_sd_browser_emit_exit_callback_();
    }

    err = poom_sd_browser_storage_go_parent(&s_storage);
    if(err != ESP_OK)
    {
        return err;
    }

    return poom_sd_browser_draw_list_(&s_storage);
}

/**
 * @brief Handles button event message for SD browser controls.
 *
 * @param[in] event Button event payload.
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_handle_button_event_(const poom_sd_browser_button_event_t* event)
{
    esp_err_t err = ESP_OK;

    if(event == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if(event->event != BUTTON_SINGLE_CLICK)
    {
        return ESP_OK;
    }

    s_scroll_phase = 0U;

    if(s_error_mode)
    {
        if((event->button == BTN_B) || (event->button == BTN_LEFT))
        {
            (void)poom_sd_browser_stop();
            return poom_sd_browser_emit_exit_callback_();
        }
        if((event->button == BTN_A) || (event->button == BTN_RIGHT))
        {
            (void)poom_sd_browser_stop();
            return poom_sd_browser_start();
        }
        return ESP_OK;
    }

    if(event->button == BTN_UP)
    {
        if(!s_file_details_mode)
        {
            (void)poom_sd_browser_storage_select_prev(&s_storage);
            err = poom_sd_browser_draw_list_(&s_storage);
        }
    }
    else if(event->button == BTN_DOWN)
    {
        if(!s_file_details_mode)
        {
            (void)poom_sd_browser_storage_select_next(&s_storage);
            err = poom_sd_browser_draw_list_(&s_storage);
        }
    }
    else if((event->button == BTN_A) || (event->button == BTN_RIGHT))
    {
        if(!s_file_details_mode)
        {
            err = poom_sd_browser_open_selected_();
        }
        else if(s_file_selected_cb != NULL)
        {
            err = poom_sd_browser_emit_file_selected_();
        }
    }
    else if((event->button == BTN_B) || (event->button == BTN_LEFT))
    {
        err = poom_sd_browser_go_back_();
    }

    return err;
}

/**
 * @brief SBUS callback for button topic.
 *
 * @param[in] msg Input SBUS message.
 * @param[in] user User context pointer.
 * @return void
 */
static void poom_sd_browser_button_topic_handler_(const poom_sbus_msg_t* msg, void* user)
{
    poom_sd_browser_button_event_t event;

    (void)user;

    if((msg == NULL) || (msg->len < sizeof(event)))
    {
        return;
    }

    (void)memcpy(&event, msg->data, sizeof(event));
    if(poom_sd_browser_handle_button_event_(&event) != ESP_OK)
    {
        POOM_SD_BROWSER_PRINTF_D("button handling returned error");
    }
}

/**
 * @brief Internal helper for `poom_sd_browser_ensure_buttons_subscribed`.
 *
 * @return esp_err_t
 */
static esp_err_t poom_sd_browser_ensure_buttons_subscribed_(void)
{
    if(s_buttons_subscribed)
    {
        return ESP_OK;
    }

    if(!poom_sbus_subscribe_cb("input/button", poom_sd_browser_button_topic_handler_, "poom_sd_browser"))
    {
        POOM_SD_BROWSER_PRINTF_E("poom_sbus_subscribe_cb failed");
        return ESP_FAIL;
    }

    s_buttons_subscribed = true;
    return ESP_OK;
}

/**
 * @brief Starts SD browser and subscribes button handling.
 *
 * @return esp_err_t
 */
esp_err_t poom_sd_browser_start(void)
{
    return poom_sd_browser_start_ex(NULL);
}

esp_err_t poom_sd_browser_start_ex(const poom_sd_browser_config_t* config)
{
    esp_err_t err;

    if(s_running)
    {
        return ESP_OK;
    }

    s_scroll_generation++;
    s_scroll_phase = 0U;
    s_error_mode = false;

    (void)poom_sd_browser_draw_status_("Mounting SD...", "Please wait", false);

    sd_card_begin();
    if(sd_card_is_not_mounted())
    {
        err = sd_card_mount();
        if(err != ESP_OK)
        {
            POOM_SD_BROWSER_PRINTF_E("sd_card_mount failed: %s", esp_err_to_name(err));
            (void)poom_sd_browser_draw_mount_error_(err);
            (void)poom_sd_browser_ensure_buttons_subscribed_();
            memset(&s_storage, 0, sizeof(s_storage));
            s_error_mode = true;
            s_running = true;
            return err;
        }
    }

    if(config != NULL)
    {
        (void)snprintf(s_start_dir, sizeof(s_start_dir), "%s", (config->start_dir != NULL) ? config->start_dir : POOM_SD_BROWSER_STORAGE_ROOT);
        s_filter_cb = config->filter;
        s_filter_ctx = config->filter_ctx;
        s_file_selected_cb = config->on_file_selected;
        s_file_selected_ctx = config->on_file_selected_ctx;
    }
    else
    {
        (void)snprintf(s_start_dir, sizeof(s_start_dir), "%s", POOM_SD_BROWSER_STORAGE_ROOT);
        s_filter_cb = NULL;
        s_filter_ctx = NULL;
        s_file_selected_cb = NULL;
        s_file_selected_ctx = NULL;
    }

    err = poom_sd_browser_storage_init_at(&s_storage, s_start_dir);
    if(err != ESP_OK)
    {
        POOM_SD_BROWSER_PRINTF_E("storage init failed: %s", esp_err_to_name(err));
        (void)poom_sd_browser_draw_status_("Storage error", "Init failed", true);
        (void)poom_sd_browser_ensure_buttons_subscribed_();
        memset(&s_storage, 0, sizeof(s_storage));
        s_error_mode = true;
        s_running = true;
        return err;
    }

    err = poom_sd_browser_storage_reload(&s_storage, poom_sd_browser_filter_bridge_, NULL);
    if(err != ESP_OK)
    {
        POOM_SD_BROWSER_PRINTF_W("storage reload failed: %s", esp_err_to_name(err));
        (void)poom_sd_browser_storage_deinit(&s_storage);
        (void)poom_sd_browser_draw_status_("Read error", "Cannot list SD", true);
        (void)poom_sd_browser_ensure_buttons_subscribed_();
        memset(&s_storage, 0, sizeof(s_storage));
        s_error_mode = true;
        s_running = true;
        return err;
    }

    err = poom_sd_browser_ensure_buttons_subscribed_();
    if(err != ESP_OK)
    {
        (void)poom_sd_browser_storage_deinit(&s_storage);
        memset(&s_storage, 0, sizeof(s_storage));
        (void)poom_sd_browser_draw_status_("Input error", "No buttons", true);
        s_error_mode = true;
        s_running = true;
        return err;
    }

    s_running = true;
    s_file_details_mode = false;
    s_list_offset = 0U;

    POOM_SD_BROWSER_PRINTF_I("started");
    return poom_sd_browser_draw_list_(&s_storage);
}

/**
 * @brief Stops SD browser and unsubscribes button handling.
 *
 * @return esp_err_t
 */
esp_err_t poom_sd_browser_stop(void)
{
    if(!s_running)
    {
        return ESP_OK;
    }

    s_running = false;
    poom_sd_browser_stop_scroll_();

    if(s_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", poom_sd_browser_button_topic_handler_, "poom_sd_browser");
        s_buttons_subscribed = false;
    }

    (void)poom_sd_browser_storage_deinit(&s_storage);
    memset(&s_storage, 0, sizeof(s_storage));

    s_file_details_mode = false;
    s_error_mode = false;
    s_list_offset = 0U;
    POOM_SD_BROWSER_PRINTF_I("stopped");
    return ESP_OK;
}

/**
 * @brief Checks whether SD browser is running.
 *
 * @return bool
 */
bool poom_sd_browser_is_running(void)
{
    return s_running;
}

/**
 * @brief Registers exit callback executed when user exits at SD root.
 *
 * @param[in] callback Exit callback. NULL disables callback.
 * @param[in] user_ctx User context pointer passed to callback.
 * @return esp_err_t
 */
esp_err_t poom_sd_browser_set_exit_callback(poom_sd_browser_exit_cb_t callback, void* user_ctx)
{
    s_exit_callback = callback;
    s_exit_callback_ctx = user_ctx;
    return ESP_OK;
}
