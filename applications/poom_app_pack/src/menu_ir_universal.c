// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "menu_ir_universal.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "Arduboy2.h"
#include "bsp_pong.h"
#include "button_driver.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "input_events.h"
#include "ir_dec.h"
#include "ir_rcv.h"
#include "ir_tx.h"
#include "ir_file.h"
#include "nvs.h"
#include "poom_led_rainbow.h"
#include "poom_sd_browser.h"
#include "poom_secrets_store.h"
#include "poom_sbus.h"
#include "poom_ui_keyboard.h"
#include "poom_ui_menu.h"
#include "sd_card.h"

#define POOM_MENU_RESUME_TOPIC "poom/menu/resume"

#define MENU_IR_UNIV_TAG "menu_ir_univ"

#ifndef MENU_IR_UNIV_ENABLE_LOG
#define MENU_IR_UNIV_ENABLE_LOG (1)
#endif

#if MENU_IR_UNIV_ENABLE_LOG
#define MENU_IR_UNIV_PRINTF_E(fmt, ...) \
    printf("[E] [%s] %s:%d: " fmt "\n", MENU_IR_UNIV_TAG, __func__, __LINE__, ##__VA_ARGS__)
#define MENU_IR_UNIV_PRINTF_W(fmt, ...) \
    printf("[W] [%s] %s:%d: " fmt "\n", MENU_IR_UNIV_TAG, __func__, __LINE__, ##__VA_ARGS__)
#define MENU_IR_UNIV_PRINTF_I(fmt, ...) \
    printf("[I] [%s] %s:%d: " fmt "\n", MENU_IR_UNIV_TAG, __func__, __LINE__, ##__VA_ARGS__)
#define MENU_IR_UNIV_PRINTF_D(fmt, ...) \
    printf("[D] [%s] %s:%d: " fmt "\n", MENU_IR_UNIV_TAG, __func__, __LINE__, ##__VA_ARGS__)
#else
#define MENU_IR_UNIV_PRINTF_E(...)
#define MENU_IR_UNIV_PRINTF_W(...)
#define MENU_IR_UNIV_PRINTF_I(...)
#define MENU_IR_UNIV_PRINTF_D(...)
#endif

#define MENU_IR_UNIV_TASK_STACK_WORDS (4096U)
#define MENU_IR_UNIV_TASK_PRIORITY (4U)
#define MENU_IR_UNIV_BUTTON_QUEUE_DEPTH (8U)
#define MENU_IR_UNIV_STATUS_HOLD_MS (900U)
#define MENU_IR_UNIV_ERROR_HOLD_MS (1300U)
#define MENU_IR_UNIV_RCV_TIMEOUT_MS (200U)
#define MENU_IR_UNIV_RX_BUFFER_SYMBOLS (IR_RAW_MAX_TIMINGS / 2U + 1U)
/* 2 us ticks allow a 60 ms idle delimiter within the 15-bit RMT limit.
 * Internal gaps shorter than this remain part of a single RAW capture. */
#define MENU_IR_UNIV_RX_CLK_HZ (500000U)
#define MENU_IR_UNIV_RX_IDLE_NS (60000000U)
#define MENU_IR_UNIV_PROTO_RAW (0xFFU)
#define MENU_IR_UNIV_RX_DUMP_SYMBOLS_MAX (80U)

#ifndef MENU_IR_UNIV_RX_DUMP
#define MENU_IR_UNIV_RX_DUMP (0)
#endif

#define MENU_IR_UNIV_HEADER_H (11)
#define MENU_IR_UNIV_BOX_Y (12)
#define MENU_IR_UNIV_BOX_H (41)
#define MENU_IR_UNIV_TEXT_X (6)
#define MENU_IR_UNIV_ROW0_Y (16)
#define MENU_IR_UNIV_ROW_STEP (10)

/* Grid coordinates are drawn before poom_ui_frame_finish() lifts the content. */
#define MENU_IR_UNIV_GRID_COLUMNS (3U)
#define MENU_IR_UNIV_GRID_ROWS (2U)
#define MENU_IR_UNIV_GRID_X (3)
#define MENU_IR_UNIV_GRID_Y (15)
#define MENU_IR_UNIV_GRID_CELL_WIDTH (38)
#define MENU_IR_UNIV_GRID_CELL_HEIGHT (14)
#define MENU_IR_UNIV_GRID_COLUMN_STEP (40)
#define MENU_IR_UNIV_GRID_ROW_STEP (18)
#define MENU_IR_UNIV_GRID_DETAIL_Y (50)
#define MENU_IR_UNIV_GRID_TEXT_INSET (2)
#define MENU_IR_UNIV_GRID_REFRESH_MS (250U)
#define MENU_IR_UNIV_GRID_SCROLL_MS (400U)

#define MENU_IR_UNIV_NEC_CLK_HZ (1000000U)
#define MENU_IR_UNIV_NEC_CARRIER_HZ (38000U)
#define MENU_IR_UNIV_NEC_DUTY_CYCLE (0.33f)

#ifndef BUTTON_SINGLE_CLICK
#define BUTTON_SINGLE_CLICK (4U)
#endif

#ifndef BUTTON_PRESS_DOWN
#define BUTTON_PRESS_DOWN (0U)
#endif

#ifndef BUTTON_PRESS_UP
#define BUTTON_PRESS_UP (1U)
#endif

#ifndef BUTTON_LONG_PRESS_START
#define BUTTON_LONG_PRESS_START (6U)
#endif

#ifndef BUTTON_LONG_PRESS_HOLD
#define BUTTON_LONG_PRESS_HOLD (7U)
#endif

#ifndef BUTTON_LONG_PRESS_UP
#define BUTTON_LONG_PRESS_UP (8U)
#endif

typedef enum
{
    MENU_IR_UNIV_SCREEN_MAIN = 0,
    MENU_IR_UNIV_SCREEN_LEARN_TARGET,
    MENU_IR_UNIV_SCREEN_LEARN_WAIT_IR,
    MENU_IR_UNIV_SCREEN_LEARN_SELECT_BUTTON,
    MENU_IR_UNIV_SCREEN_LEARN_NAME,
    MENU_IR_UNIV_SCREEN_NEW_REMOTE_NAME,
    MENU_IR_UNIV_SCREEN_EMULATOR,
    MENU_IR_UNIV_SCREEN_SD_COMMANDS,
} menu_ir_univ_screen_t;

typedef enum
{
    MENU_IR_UNIV_LEARN_TARGET_EMBEDDED = 0,
    MENU_IR_UNIV_LEARN_TARGET_SD,
} menu_ir_univ_learn_target_t;

typedef enum
{
    MENU_IR_UNIV_PROTO_NONE = IR_PROTOCOL_NONE,
    MENU_IR_UNIV_PROTO_NEC = IR_PROTOCOL_NEC,
    MENU_IR_UNIV_PROTO_NEC_EXT = IR_PROTOCOL_NEC_EXT,
    MENU_IR_UNIV_PROTO_SAMSUNG32 = IR_PROTOCOL_SAMSUNG32,
    MENU_IR_UNIV_PROTO_SIRC = IR_PROTOCOL_SIRC,
    MENU_IR_UNIV_PROTO_SIRC15 = IR_PROTOCOL_SIRC15,
    MENU_IR_UNIV_PROTO_SIRC20 = IR_PROTOCOL_SIRC20,
    MENU_IR_UNIV_PROTO_RC5 = IR_PROTOCOL_RC5,
    MENU_IR_UNIV_PROTO_RC5X = IR_PROTOCOL_RC5X,
    MENU_IR_UNIV_PROTO_RC6 = IR_PROTOCOL_RC6,
    MENU_IR_UNIV_PROTO_RCA = IR_PROTOCOL_RCA,
    MENU_IR_UNIV_PROTO_PIONEER = IR_PROTOCOL_PIONEER,
    MENU_IR_UNIV_PROTO_KASEIKYO = IR_PROTOCOL_KASEIKYO,
    MENU_IR_UNIV_PROTO_NEC42 = IR_PROTOCOL_NEC42,
    MENU_IR_UNIV_PROTO_NEC42_EXT = IR_PROTOCOL_NEC42_EXT,
} menu_ir_univ_proto_t;

typedef struct
{
    uint8_t protocol;
    uint8_t flags;
    uint16_t reserved;
    uint32_t address;
    uint32_t command;
} menu_ir_univ_code_t;

typedef struct
{
    uint8_t protocol;
    uint16_t address;
    uint8_t command;
    uint8_t reserved;
} menu_ir_univ_code_legacy_t;

typedef struct
{
    uint8_t button;
    uint8_t event;
    uint32_t ts_ms;
} menu_ir_univ_button_msg_t;

typedef struct
{
    menu_ir_univ_screen_t screen;
    uint8_t main_selected;
    uint8_t assign_selected;
    uint8_t learn_target_selected;
    uint8_t emulator_mapped_count;
    uint8_t sd_selected;
    uint8_t sd_first_row;
    TickType_t sd_text_started;
    TickType_t sd_status_started;
    const char* sd_status;

    bool left_down;
    bool right_down;

    menu_ir_univ_learn_target_t learn_target;

    menu_ir_univ_code_t pending_code;
    ir_raw_signal_t* pending_raw;
    char pending_name[21];
    char remote_name[21];
    poom_ui_keyboard_t keyboard;
} menu_ir_univ_state_t;

static TaskHandle_t s_menu_ir_univ_task = NULL;
static QueueHandle_t s_menu_ir_univ_button_queue = NULL;
static bool s_menu_ir_univ_buttons_subscribed = false;
static char s_menu_ir_univ_sbus_user[] = "menu_ir_univ";
static bool s_menu_ir_univ_restore_rainbow = false;
static bool s_menu_ir_univ_led_owned = false;

#define MENU_IR_UNIV_SD_PATH_MAX (256U)
#define MENU_IR_UNIV_REMOTES_DIR "/ir/remotes"
#define MENU_IR_UNIV_SD_MAX_COMMANDS (255U)
#define MENU_IR_UNIV_SD_NAME_MAX (20U)
#define MENU_IR_UNIV_SD_TITLE_MAX (21U)

static char s_menu_ir_univ_sd_selected_path[MENU_IR_UNIV_SD_PATH_MAX] = {0};
static bool s_menu_ir_univ_sd_path_pending = false;
static bool s_menu_ir_univ_sd_learn_path_pending = false;
static bool s_menu_ir_univ_sd_select_for_learn = false;
static bool s_menu_ir_univ_sd_bad_ext_pending = false;
static char s_menu_ir_univ_sd_start_dir[MENU_IR_UNIV_SD_PATH_MAX] = "/sdcard/ir/remotes";
static char s_menu_ir_univ_sd_title[MENU_IR_UNIV_SD_TITLE_MAX + 1U] = {0};
static ir_file_command_t* s_menu_ir_univ_sd_cmds = NULL;
static uint8_t s_menu_ir_univ_sd_cmd_count = 0U;
static bool s_menu_ir_univ_sd_full_nec_ext;

static void menu_ir_univ_draw_sd_commands_(const menu_ir_univ_state_t* s);
static bool menu_ir_univ_sd_load_file_(const char* abs_path);
static void menu_ir_univ_sd_exit_cb_(void* user_ctx);
static void menu_ir_univ_sd_file_selected_cb_(const char* abs_path, void* user_ctx);
static void menu_ir_univ_launch_sd_browser_and_handover_(void);
static void menu_ir_univ_sd_set_title_from_text_(const char* text);
static void menu_ir_univ_sd_set_title_from_comment_(const char* line);
static void menu_ir_univ_sd_set_title_from_path_(const char* abs_path);

static void menu_ir_univ_draw_main_(uint8_t selected);
static void menu_ir_univ_draw_learn_target_(uint8_t selected);
static void menu_ir_univ_draw_status_(const char* line1, const char* line2, const char* footer);
static void menu_ir_univ_draw_assign_list_(uint8_t selected, bool raw);
static void menu_ir_univ_draw_emulator_(const char* remote_name, const char* button_name,
                                        const char* signal_name, uint8_t mapped_count);
static bool menu_ir_univ_export_active_profile_(const char* remote_name);
static bool menu_ir_univ_sd_append_learned_code_(const char* abs_path, const menu_ir_univ_code_t* code,
                                                 const ir_raw_signal_t* raw, const char* signal_name);
static void menu_ir_univ_exit_(void);
static void menu_ir_univ_button_cb_(const poom_sbus_msg_t* msg, void* user_ctx);
static void menu_ir_univ_task_(void* arg);
static bool menu_ir_univ_pop_button_msg_(menu_ir_univ_button_msg_t* out_msg, uint32_t timeout_ms);
static bool menu_ir_univ_is_exit_chord_active_(const menu_ir_univ_state_t* s);

static bool menu_ir_univ_is_long_press_event_(uint8_t event)
{
    return (event == BUTTON_LONG_PRESS_START) ||
           (event == BUTTON_LONG_PRESS_HOLD) ||
           (event == BUTTON_LONG_PRESS_UP);
}

static void menu_ir_univ_handover_exit_to_sd_browser_(void);

static const uint8_t s_menu_ir_univ_assign_buttons[] = {
    BUTTON_UP,
    BUTTON_DOWN,
    BUTTON_LEFT,
    BUTTON_RIGHT,
    BUTTON_A,
    BUTTON_B,
};

/**
 * @brief Returns the display label for the current state.
 *
 * @param[in] idx Parameter passed to the helper.
 * @return const char*
 */
static const char* menu_ir_univ_assign_label_(uint8_t idx)
{
    switch(idx)
    {
        case 0U: return "UP";
        case 1U: return "DOWN";
        case 2U: return "LEFT";
        case 3U: return "RIGHT";
        case 4U: return "A";
        case 5U: return "B";
        default: return "?";
    }
}

static const char* menu_ir_univ_button_label_(uint8_t button)
{
    switch(button)
    {
        case BUTTON_UP: return "UP";
        case BUTTON_DOWN: return "DOWN";
        case BUTTON_LEFT: return "LEFT";
        case BUTTON_RIGHT: return "RIGHT";
        case BUTTON_A: return "A";
        case BUTTON_B: return "B";
        default: return "?";
    }
}

/**
 * @brief Internal helper for `menu_ir_univ_button_key`.
 *
 * @param[in] button Parameter passed to the helper.
 * @return const char*
 */
static const char* menu_ir_univ_button_key_(uint8_t button)
{
    switch(button)
    {
        case BUTTON_A: return "ir_a";
        case BUTTON_B: return "ir_b";
        case BUTTON_LEFT: return "ir_l";
        case BUTTON_RIGHT: return "ir_r";
        case BUTTON_UP: return "ir_u";
        case BUTTON_DOWN: return "ir_d";
        default: return NULL;
    }
}

static const char* menu_ir_univ_button_name_key_(uint8_t button)
{
    switch(button)
    {
        case BUTTON_A: return "irn_a";
        case BUTTON_B: return "irn_b";
        case BUTTON_LEFT: return "irn_l";
        case BUTTON_RIGHT: return "irn_r";
        case BUTTON_UP: return "irn_u";
        case BUTTON_DOWN: return "irn_d";
        default: return NULL;
    }
}

static void menu_ir_univ_load_remote_name_(char* out_name, size_t out_name_len)
{
    size_t name_len;

    if((out_name == NULL) || (out_name_len == 0U)) return;

    (void)snprintf(out_name, out_name_len, "%s", "REMOTE");
    name_len = out_name_len;
    if((poom_secrets_init() == ESP_OK) &&
       (poom_secrets_get_str("irp_name", out_name, &name_len) == ESP_OK) &&
       (out_name[0] != '\0'))
    {
        return;
    }
    (void)snprintf(out_name, out_name_len, "%s", "REMOTE");
}

static void menu_ir_univ_load_button_name_(uint8_t button, char* out_name, size_t out_name_len)
{
    const char* key = menu_ir_univ_button_name_key_(button);
    size_t name_len;

    if((out_name == NULL) || (out_name_len == 0U)) return;

    (void)snprintf(out_name, out_name_len, "%s", menu_ir_univ_button_label_(button));
    if(key == NULL) return;

    name_len = out_name_len;
    if((poom_secrets_init() != ESP_OK) ||
       (poom_secrets_get_str(key, out_name, &name_len) != ESP_OK) ||
       (out_name[0] == '\0'))
    {
        (void)snprintf(out_name, out_name_len, "%s", menu_ir_univ_button_label_(button));
    }
}

static void menu_ir_univ_clear_embedded_remote_(void)
{
    (void)poom_secrets_init();
    for(uint8_t i = 0U; i < (uint8_t)(sizeof(s_menu_ir_univ_assign_buttons) /
                                       sizeof(s_menu_ir_univ_assign_buttons[0])); i++)
    {
        const uint8_t button = s_menu_ir_univ_assign_buttons[i];
        const char* code_key = menu_ir_univ_button_key_(button);
        const char* name_key = menu_ir_univ_button_name_key_(button);
        if(code_key != NULL) (void)poom_secrets_erase_key(code_key);
        if(name_key != NULL) (void)poom_secrets_erase_key(name_key);
    }
}

/**
 * @brief Draws the menu header.
 *
 * @param[in] title Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_draw_header_(const char* title)
{
    poom_arduboy_set_cursor(22, 2);
    (void)poom_arduboy_print(title);
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, MENU_IR_UNIV_HEADER_H, INVERT);
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] line1 Parameter passed to the helper.
 * @param[in] line2 Parameter passed to the helper.
 * @param[in] footer Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_draw_status_(const char* line1, const char* line2, const char* footer)
{
    char line1_buf[22];
    char line2_buf[22];

    (void)snprintf(line1_buf, sizeof(line1_buf), "%.*s", 21, (line1 != NULL) ? line1 : "");
    (void)snprintf(line2_buf, sizeof(line2_buf), "%.*s", 21, (line2 != NULL) ? line2 : "");

    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);

    menu_ir_univ_draw_header_(F("IR UNIVERSAL"));

    poom_arduboy_draw_rect(0, MENU_IR_UNIV_BOX_Y, ARDUBOY_WIDTH, MENU_IR_UNIV_BOX_H, WHITE);

    poom_arduboy_set_cursor(MENU_IR_UNIV_TEXT_X, MENU_IR_UNIV_ROW0_Y);
    (void)poom_arduboy_print(line1_buf);

    poom_arduboy_set_cursor(MENU_IR_UNIV_TEXT_X, (int16_t)(MENU_IR_UNIV_ROW0_Y + MENU_IR_UNIV_ROW_STEP));
    (void)poom_arduboy_print(line2_buf);

    poom_arduboy_set_cursor(0, 56);
    (void)poom_arduboy_print((footer != NULL) ? footer : "");

    poom_arduboy_display();
}

/**
 * @brief Draw an IR selection menu with the same frame and controls as NFC.
 * @param[in] title Menu header.
 * @param[in] labels Menu entries, owned by the caller.
 * @param[in] count Number of entries.
 * @param[in] selected Selected entry.
 * @param[in] action Label for the A button.
 * @param[in] back Label for the B button.
 */
static void menu_ir_univ_draw_list_(const char* title, const char* const* labels,
                                    size_t count, uint8_t selected,
                                    const char* action, const char* back)
{
    poom_ui_frame_t frame;
    const poom_ui_list_t list = {
        .items = labels,
        .count = count,
        .selected = selected,
        .visible_rows = 5U,
    };

    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    poom_ui_frame_init(&frame);
    poom_ui_frame_header(&frame, title);
    poom_ui_list_draw(&list);
    poom_ui_frame_controls(&frame, "CHOOSE", action, back);
    poom_ui_frame_finish(&frame);
    poom_arduboy_display();
}

/**
 * @brief Draw the IR Universal main menu.
 * @param[in] selected Selected main-menu entry.
 */
static void menu_ir_univ_draw_main_(uint8_t selected)
{
    const char* const labels[] = {"LEARN SIGNAL", "NEW REMOTE", "REMOTE MODE", "FLIPPER FILE"};
    menu_ir_univ_draw_list_("IR UNIVERSAL", labels, sizeof(labels) / sizeof(labels[0]),
                            selected, "SELECT", "EXIT");
}

/**
 * @brief Draw the destination selector for a learned signal.
 * @param[in] selected Selected destination.
 */
static void menu_ir_univ_draw_learn_target_(uint8_t selected)
{
    const char* const labels[] = {"EMBEDDED REMOTE", "SD IR FILE"};
    menu_ir_univ_draw_list_("LEARN TO", labels, sizeof(labels) / sizeof(labels[0]),
                            selected, "SELECT", "BACK");
}

/**
 * @brief Copy displayable text without exceeding a pixel width.
 *
 * Unsupported characters, including the menu's inline control markers, are
 * replaced with a question mark so file names cannot draw control icons.
 * @param[out] out Destination buffer.
 * @param[in] out_size Destination capacity, including the terminator.
 * @param[in] text Source text.
 * @param[in] max_width Maximum width in pixels.
 */
static void menu_ir_univ_sd_fit_text_(char* out, size_t out_size, const char* text, int16_t max_width)
{
    size_t length = 0U;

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
            break;
        }
        length++;
    }
}

/**
 * @brief Draw the SD remote grid using the shared POOM frame.
 * @param[in] s Current selection, viewport and transmission status.
 */
static void menu_ir_univ_draw_sd_commands_(const menu_ir_univ_state_t* s)
{
    poom_ui_frame_t frame;
    char title[MENU_IR_UNIV_SD_TITLE_MAX + 1U];
    char counter[12];
    char label[MENU_IR_UNIV_SD_NAME_MAX + 1U];
    const size_t total_rows = (s_menu_ir_univ_sd_cmd_count + MENU_IR_UNIV_GRID_COLUMNS - 1U) /
                              MENU_IR_UNIV_GRID_COLUMNS;

    poom_arduboy_clear();
    poom_ui_frame_init(&frame);
    (void)snprintf(counter, sizeof(counter), "%u/%u",
                   (unsigned)((s_menu_ir_univ_sd_cmd_count > 0U) ? s->sd_selected + 1U : 0U),
                   (unsigned)s_menu_ir_univ_sd_cmd_count);
    menu_ir_univ_sd_fit_text_(title, sizeof(title),
                              (s_menu_ir_univ_sd_title[0] != '\0') ? s_menu_ir_univ_sd_title : "IR SD",
                              (int16_t)(116 - poom_ui_text_width(counter)));
    poom_ui_frame_header(&frame, title);
    frame.right = counter;
    poom_ui_frame_controls(&frame, "<|NAV", "SEND", "BACK");

    for(size_t row = 0U; row < MENU_IR_UNIV_GRID_ROWS; row++)
    {
        for(size_t col = 0U; col < MENU_IR_UNIV_GRID_COLUMNS; col++)
        {
            const size_t idx = (s->sd_first_row + row) * MENU_IR_UNIV_GRID_COLUMNS + col;
            if(idx >= s_menu_ir_univ_sd_cmd_count)
            {
                break;
            }
            const int16_t x = (int16_t)(MENU_IR_UNIV_GRID_X + col * MENU_IR_UNIV_GRID_COLUMN_STEP);
            const int16_t y = (int16_t)(MENU_IR_UNIV_GRID_Y + row * MENU_IR_UNIV_GRID_ROW_STEP);
            const bool selected = idx == s->sd_selected;
            if(selected)
            {
                poom_arduboy_fill_rect(x, y, MENU_IR_UNIV_GRID_CELL_WIDTH, MENU_IR_UNIV_GRID_CELL_HEIGHT, WHITE);
            }
            else
            {
                poom_arduboy_draw_rect(x, y, MENU_IR_UNIV_GRID_CELL_WIDTH, MENU_IR_UNIV_GRID_CELL_HEIGHT, WHITE);
            }
            menu_ir_univ_sd_fit_text_(label, sizeof(label), s_menu_ir_univ_sd_cmds[idx].name,
                                      MENU_IR_UNIV_GRID_CELL_WIDTH - 2 * MENU_IR_UNIV_GRID_TEXT_INSET);
            poom_ui_text_draw((int16_t)(x + (MENU_IR_UNIV_GRID_CELL_WIDTH - poom_ui_text_width(label)) / 2),
                              (int16_t)(y + 4), label, selected ? BLACK : WHITE);
        }
    }

    if(s_menu_ir_univ_sd_cmd_count > 0U)
    {
        const char* detail = s_menu_ir_univ_sd_cmds[s->sd_selected].name;
        if(s->sd_status != NULL)
        {
            detail = s->sd_status;
        }
        else
        {
            /* Scroll only if the complete, sanitized name does not fit. */
            menu_ir_univ_sd_fit_text_(label, sizeof(label), detail, 116);
            const size_t len = strlen(detail);
            if((strlen(label) < len) && (len > 0U))
            {
                const TickType_t elapsed = xTaskGetTickCount() - s->sd_text_started;
                const size_t offset = (size_t)(elapsed / pdMS_TO_TICKS(MENU_IR_UNIV_GRID_SCROLL_MS)) % (len + 1U);
                detail += (offset < len) ? offset : 0U;
            }
        }
        menu_ir_univ_sd_fit_text_(label, sizeof(label), detail, 116);
        poom_ui_text_draw(4, MENU_IR_UNIV_GRID_DETAIL_Y, label, WHITE);
    }
    else
    {
        poom_ui_text_draw(4, MENU_IR_UNIV_GRID_Y, "NO COMMANDS", WHITE);
    }
    poom_ui_scrollbar_draw(s->sd_first_row, MENU_IR_UNIV_GRID_ROWS, total_rows);
    poom_ui_frame_finish(&frame);
    poom_arduboy_display();
}

/**
 * @brief Move through the remote grid and keep the selected row visible.
 * @param[in,out] s Remote view state.
 * @param[in] button Directional button that was pressed.
 * @return True if the selection changed.
 */
static bool menu_ir_univ_sd_move_(menu_ir_univ_state_t* s, uint8_t button)
{
    const unsigned count = s_menu_ir_univ_sd_cmd_count;
    const unsigned selected = s->sd_selected;
    unsigned next = selected;

    if(count == 0U)
    {
        return false;
    }
    if((button == BUTTON_LEFT) && (selected % MENU_IR_UNIV_GRID_COLUMNS > 0U))
    {
        next--;
    }
    else if((button == BUTTON_RIGHT) && (selected % MENU_IR_UNIV_GRID_COLUMNS < MENU_IR_UNIV_GRID_COLUMNS - 1U) &&
            (selected + 1U < count))
    {
        next++;
    }
    else if((button == BUTTON_UP) && (selected >= MENU_IR_UNIV_GRID_COLUMNS))
    {
        next -= MENU_IR_UNIV_GRID_COLUMNS;
    }
    else if((button == BUTTON_DOWN) && (selected + MENU_IR_UNIV_GRID_COLUMNS < count))
    {
        next += MENU_IR_UNIV_GRID_COLUMNS;
    }
    else if((button == BUTTON_DOWN) && ((selected / MENU_IR_UNIV_GRID_COLUMNS) < ((count - 1U) / MENU_IR_UNIV_GRID_COLUMNS)))
    {
        next = count - 1U;
    }
    if(next == selected)
    {
        return false;
    }
    s->sd_selected = (uint8_t)next;
    const unsigned row = next / MENU_IR_UNIV_GRID_COLUMNS;
    if(row < s->sd_first_row)
    {
        s->sd_first_row = (uint8_t)row;
    }
    else if(row >= s->sd_first_row + MENU_IR_UNIV_GRID_ROWS)
    {
        s->sd_first_row = (uint8_t)(row - MENU_IR_UNIV_GRID_ROWS + 1U);
    }
    s->sd_text_started = xTaskGetTickCount();
    s->sd_status = NULL;
    return true;
}

/**
 * @brief Draw the physical-button selector for a learned signal.
 * @param[in] selected Selected button.
 * @param[in] raw True when the learned signal is raw.
 */
static void menu_ir_univ_draw_assign_list_(uint8_t selected, bool raw)
{
    const char* labels[sizeof(s_menu_ir_univ_assign_buttons) / sizeof(s_menu_ir_univ_assign_buttons[0])];
    const size_t count = sizeof(labels) / sizeof(labels[0]);
    for(size_t i = 0U; i < count; i++)
    {
        labels[i] = menu_ir_univ_assign_label_((uint8_t)i);
    }
    menu_ir_univ_draw_list_(raw ? "BIND RAW" : "BIND", labels, count, selected, "SAVE", "BACK");
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] mapped_count Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_draw_emulator_(const char* remote_name, const char* button_name,
                                        const char* signal_name, uint8_t mapped_count)
{
    char title[22];
    char line1[22];
    char line2[22];
    size_t title_len;
    int16_t title_x = 2;

    (void)snprintf(title, sizeof(title), "%.*s", 21,
                   (remote_name != NULL) ? remote_name : "REMOTE");
    title_len = strlen(title);
    if(title_len * 6U < (size_t)(ARDUBOY_WIDTH - 4))
    {
        title_x = (int16_t)((ARDUBOY_WIDTH - (int16_t)(title_len * 6U)) / 2);
    }

    if((button_name != NULL) && (signal_name != NULL))
    {
        (void)snprintf(line1, sizeof(line1), "%s", button_name);
        (void)snprintf(line2, sizeof(line2), "%s", signal_name);
    }
    else
    {
        (void)snprintf(line1, sizeof(line1), "DIRECT BUTTONS");
        (void)snprintf(line2, sizeof(line2), "Mapped: %u/6", (unsigned)mapped_count);
    }

    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    poom_arduboy_set_cursor(title_x, 2);
    (void)poom_arduboy_print(title);
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, MENU_IR_UNIV_HEADER_H, INVERT);
    poom_arduboy_draw_rect(0, MENU_IR_UNIV_BOX_Y, ARDUBOY_WIDTH, MENU_IR_UNIV_BOX_H, WHITE);
    poom_arduboy_set_cursor(MENU_IR_UNIV_TEXT_X, MENU_IR_UNIV_ROW0_Y);
    (void)poom_arduboy_print(line1);
    poom_arduboy_set_cursor(MENU_IR_UNIV_TEXT_X,
                            (int16_t)(MENU_IR_UNIV_ROW0_Y + MENU_IR_UNIV_ROW_STEP));
    (void)poom_arduboy_print(line2);
    poom_arduboy_set_cursor(0, 56);
    (void)poom_arduboy_print(F("B HOLD:BACK"));
    poom_arduboy_display();
}

/**
 * @brief Internal helper for `menu_ir_univ_pop_button_msg`.
 *
 * @param[in] out_msg Parameter passed to the helper.
 * @param[in] timeout_ms Parameter passed to the helper.
 * @return bool
 */
static bool menu_ir_univ_pop_button_msg_(menu_ir_univ_button_msg_t* out_msg, uint32_t timeout_ms)
{
    if((s_menu_ir_univ_button_queue == NULL) || (out_msg == NULL))
    {
        return false;
    }

    return xQueueReceive(s_menu_ir_univ_button_queue, out_msg, pdMS_TO_TICKS(timeout_ms)) == pdPASS;
}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @param[in] s Parameter passed to the helper.
 * @return bool
 */
static bool menu_ir_univ_is_exit_chord_active_(const menu_ir_univ_state_t* s)
{
    if(s == NULL)
    {
        return false;
    }

    return s->left_down && s->right_down;
}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @return void
 */
static void menu_ir_univ_exit_(void)
{
    if(s_menu_ir_univ_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", menu_ir_univ_button_cb_, s_menu_ir_univ_sbus_user);
        s_menu_ir_univ_buttons_subscribed = false;
    }

    if(s_menu_ir_univ_button_queue != NULL)
    {
        vQueueDelete(s_menu_ir_univ_button_queue);
        s_menu_ir_univ_button_queue = NULL;
    }

    if(s_menu_ir_univ_led_owned)
    {
        poom_led_rainbow_init();
        if(s_menu_ir_univ_restore_rainbow)
        {
            (void)poom_led_rainbow_start();
        }
        s_menu_ir_univ_restore_rainbow = false;
        s_menu_ir_univ_led_owned = false;
    }

    const uint8_t token = 1U;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0U);
}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @return void
 */
static void menu_ir_univ_handover_exit_to_sd_browser_(void)
{
    if(s_menu_ir_univ_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", menu_ir_univ_button_cb_, s_menu_ir_univ_sbus_user);
        s_menu_ir_univ_buttons_subscribed = false;
    }

    if(s_menu_ir_univ_button_queue != NULL)
    {
        vQueueDelete(s_menu_ir_univ_button_queue);
        s_menu_ir_univ_button_queue = NULL;
    }
}

/**
 * @brief Handles button events for this menu module.
 *
 * @param[in] msg Parameter passed to the helper.
 * @param[in] user_ctx Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_button_cb_(const poom_sbus_msg_t* msg, void* user_ctx)
{
    menu_ir_univ_button_msg_t button_msg;

    (void)user_ctx;

    if((msg == NULL) || (msg->len < sizeof(button_event_msg_t)) || (s_menu_ir_univ_button_queue == NULL))
    {
        return;
    }

    (void)memcpy(&button_msg, msg->data, sizeof(button_msg));
    (void)xQueueSend(s_menu_ir_univ_button_queue, &button_msg, 0);
}

#if !defined(PIN_NUM_IR_TX) || !defined(PIN_NUM_IR_RX)

void menu_ir_universal_show(void)
{
    menu_ir_univ_draw_status_("IR not available", "Board has no IR", "B:BACK");
    vTaskDelay(pdMS_TO_TICKS(MENU_IR_UNIV_ERROR_HOLD_MS));
    const uint8_t token = 1U;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0U);
}

#else

/**
 * @brief Internal helper for `menu_ir_univ_sd_has_ir_ext`.
 *
 * @param[in] abs_path Parameter passed to the helper.
 * @return bool
 */
static bool menu_ir_univ_sd_has_ir_ext_(const char* abs_path)
{
    if((abs_path == NULL) || (abs_path[0] == '\0'))
    {
        return false;
    }

    const char* dot = strrchr(abs_path, '.');
    if(dot == NULL)
    {
        return false;
    }

    return strcasecmp(dot, ".ir") == 0;
}

/**
 * @brief Internal helper for `menu_ir_univ_sd_filter_ir`.
 *
 * @param[in] name Parameter passed to the helper.
 * @param[in] is_directory Parameter passed to the helper.
 * @param[in] user_ctx Parameter passed to the helper.
 * @return bool
 */
static bool menu_ir_univ_sd_filter_ir_(const char* name, bool is_directory, void* user_ctx)
{
    (void)user_ctx;

    if(is_directory)
    {
        return true;
    }

    return menu_ir_univ_sd_has_ir_ext_(name);
}

/**
 * @brief Starts the internal runtime for this menu module.
 *
 * @param[in] abs_path Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_sd_set_start_dir_from_abs_path_(const char* abs_path)
{
    if((abs_path == NULL) || (abs_path[0] == '\0'))
    {
        return;
    }

    const char* slash = strrchr(abs_path, '/');
    if((slash == NULL) || (slash == abs_path))
    {
        return;
    }

    const size_t dir_len = (size_t)(slash - abs_path);
    if(dir_len >= sizeof(s_menu_ir_univ_sd_start_dir))
    {
        return;
    }

    (void)snprintf(s_menu_ir_univ_sd_start_dir, sizeof(s_menu_ir_univ_sd_start_dir), "%.*s", (int)dir_len, abs_path);
}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @param[in] user_ctx Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_sd_exit_cb_(void* user_ctx)
{
    (void)user_ctx;
    s_menu_ir_univ_sd_select_for_learn = false;
    (void)poom_sd_browser_set_exit_callback(NULL, NULL);
    menu_ir_universal_show();
}

/**
 * @brief Handles an internal callback for this menu module.
 *
 * @param[in] abs_path Parameter passed to the helper.
 * @param[in] user_ctx Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_sd_file_selected_cb_(const char* abs_path, void* user_ctx)
{
    const bool select_for_learn = s_menu_ir_univ_sd_select_for_learn;

    (void)user_ctx;
    (void)poom_sd_browser_set_exit_callback(NULL, NULL);
    s_menu_ir_univ_sd_select_for_learn = false;

    s_menu_ir_univ_sd_selected_path[0] = '\0';
    s_menu_ir_univ_sd_path_pending = false;
    s_menu_ir_univ_sd_bad_ext_pending = false;
    s_menu_ir_univ_sd_learn_path_pending = false;
    if((abs_path != NULL) && (abs_path[0] != '\0'))
    {
        menu_ir_univ_sd_set_start_dir_from_abs_path_(abs_path);

        if(menu_ir_univ_sd_has_ir_ext_(abs_path))
        {
            (void)snprintf(s_menu_ir_univ_sd_selected_path, sizeof(s_menu_ir_univ_sd_selected_path), "%s", abs_path);
            if(select_for_learn) s_menu_ir_univ_sd_learn_path_pending = true;
            else s_menu_ir_univ_sd_path_pending = true;
        }
        else
        {
            s_menu_ir_univ_sd_bad_ext_pending = true;
        }
    }

    menu_ir_universal_show();
}

/**
 * @brief Internal helper for `menu_ir_univ_launch_sd_browser_and_handover`.
 *
 * @return void
 */
static void menu_ir_univ_launch_sd_browser_and_handover_(void)
{
    sd_card_begin();
    if(sd_card_is_not_mounted())
    {
        (void)sd_card_mount();
    }
    if(!sd_card_is_not_mounted())
    {
        (void)sd_card_create_dir("/ir");
        (void)sd_card_create_dir(MENU_IR_UNIV_REMOTES_DIR);
    }

    poom_sd_browser_config_t cfg = {
        .start_dir = s_menu_ir_univ_sd_start_dir,
        .header = "IR",
        .filter = menu_ir_univ_sd_filter_ir_,
        .filter_ctx = NULL,
        .on_file_selected = menu_ir_univ_sd_file_selected_cb_,
        .on_file_selected_ctx = NULL,
    };

    (void)poom_sd_browser_set_exit_callback(menu_ir_univ_sd_exit_cb_, NULL);
    (void)poom_sd_browser_start_ex(&cfg);
}

/**
 * @brief Internal helper for `menu_ir_univ_sd_set_title_from_text`.
 *
 * @param[in] text Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_sd_set_title_from_text_(const char* text)
{
    const char* start = text;
    size_t len;

    if(text == NULL)
    {
        return;
    }

    while((*start == ' ') || (*start == '\t'))
    {
        start++;
    }

    len = strlen(start);
    while((len > 0U) && ((start[len - 1U] == ' ') || (start[len - 1U] == '\t')))
    {
        len--;
    }

    if(len == 0U)
    {
        return;
    }

    (void)snprintf(s_menu_ir_univ_sd_title, sizeof(s_menu_ir_univ_sd_title), "%.*s", (int)len, start);

    for(size_t i = 0U; s_menu_ir_univ_sd_title[i] != '\0'; i++)
    {
        if(s_menu_ir_univ_sd_title[i] == '_')
        {
            s_menu_ir_univ_sd_title[i] = ' ';
        }
    }
}

/**
 * @brief Internal helper for `menu_ir_univ_sd_set_title_from_comment`.
 *
 * @param[in] line Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_sd_set_title_from_comment_(const char* line)
{
    const char* text;

    if((line == NULL) || (line[0] != '#') || (s_menu_ir_univ_sd_title[0] != '\0'))
    {
        return;
    }

    text = line + 1;
    while((*text == ' ') || (*text == '\t'))
    {
        text++;
    }

    menu_ir_univ_sd_set_title_from_text_(text);
}

/**
 * @brief Internal helper for `menu_ir_univ_sd_set_title_from_path`.
 *
 * @param[in] abs_path Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_sd_set_title_from_path_(const char* abs_path)
{
    const char* base;
    const char* dot;
    char title[MENU_IR_UNIV_SD_TITLE_MAX + 1U];
    size_t len;

    if((abs_path == NULL) || (abs_path[0] == '\0'))
    {
        return;
    }

    base = strrchr(abs_path, '/');
    base = (base != NULL) ? (base + 1) : abs_path;
    if(base[0] == '\0')
    {
        return;
    }

    dot = strrchr(base, '.');
    len = (dot != NULL) ? (size_t)(dot - base) : strlen(base);
    if(len == 0U)
    {
        return;
    }

    (void)snprintf(title, sizeof(title), "%.*s", (int)len, base);
    menu_ir_univ_sd_set_title_from_text_(title);
}

/**
 * @brief Loads internal data used by this menu module.
 *
 * @param[in] abs_path Parameter passed to the helper.
 * @return bool
 */
/* Read title metadata before the first command. Old POOM exports store an
 * 8-bit NECext command and rely on the transmitter to add the complement. */
static bool menu_ir_univ_sd_read_header_(FILE* file, bool set_title)
{
    char line[96];
    bool full_nec_ext = false;
    long offset;
    while((offset = ftell(file)) >= 0 && fgets(line, sizeof(line), file))
    {
        if(strncmp(line, "name:", 5) == 0)
        {
            (void)fseek(file, offset, SEEK_SET);
            break;
        }
        line[strcspn(line, "\r\n")] = '\0';
        if(strcmp(line, "# POOM IR IDENTIFY") == 0) full_nec_ext = true;
        else if(set_title) menu_ir_univ_sd_set_title_from_comment_(line);
    }
    return full_nec_ext;
}

static bool menu_ir_univ_sd_load_file_(const char* abs_path)
{
    free(s_menu_ir_univ_sd_cmds);
    s_menu_ir_univ_sd_cmds = NULL;
    s_menu_ir_univ_sd_cmd_count = 0U;
    s_menu_ir_univ_sd_title[0] = '\0';
    if(!abs_path || !*abs_path) return false;

    FILE* file = fopen(abs_path, "r");
    if(!file) return false;
    s_menu_ir_univ_sd_full_nec_ext = menu_ir_univ_sd_read_header_(file, true);
    char* line = malloc(IR_FILE_LINE_SIZE);
    ir_raw_signal_t* raw = malloc(IR_FILE_RAW_SIZE);
    ir_file_command_t cmd;
    unsigned capacity = 0;
    while(line && raw && s_menu_ir_univ_sd_cmd_count < MENU_IR_UNIV_SD_MAX_COMMANDS &&
          ir_file_read(file, line, raw, &cmd))
    {
        if(s_menu_ir_univ_sd_full_nec_ext && !ir_file_command_valid(&cmd)) continue;
        if(s_menu_ir_univ_sd_cmd_count == capacity)
        {
            capacity += 16;
            ir_file_command_t* grown = realloc(s_menu_ir_univ_sd_cmds, capacity * sizeof(cmd));
            if(!grown) break;
            s_menu_ir_univ_sd_cmds = grown;
        }
        s_menu_ir_univ_sd_cmds[s_menu_ir_univ_sd_cmd_count++] = cmd;
    }
    free(raw);
    free(line);
    fclose(file);

    if(!s_menu_ir_univ_sd_title[0]) menu_ir_univ_sd_set_title_from_path_(abs_path);
    return s_menu_ir_univ_sd_cmd_count > 0U;
}

static esp_err_t menu_ir_univ_sd_send_(ir_tx_handle_t* tx, const ir_file_command_t* cmd)
{
    if(!cmd->raw)
    {
        return s_menu_ir_univ_sd_full_nec_ext
            ? ir_file_send(tx, cmd, NULL, true)
            : ir_tx_send(tx, cmd->protocol, cmd->address, cmd->command);
    }
    FILE* file = fopen(s_menu_ir_univ_sd_selected_path, "r");
    if(!file) return ESP_ERR_NOT_FOUND;
    char* line = malloc(IR_FILE_LINE_SIZE);
    ir_raw_signal_t* raw = malloc(IR_FILE_RAW_SIZE);
    ir_file_command_t loaded;
    esp_err_t result = ESP_ERR_NO_MEM;
    if(line && raw)
    {
        result = ir_file_read_at(file, line, raw, &loaded, cmd->offset) && loaded.raw &&
                 strcmp(loaded.name, cmd->name) == 0
            ? ir_file_send(tx, &loaded, raw, false)
            : ESP_ERR_INVALID_RESPONSE;
    }
    free(raw);
    free(line);
    fclose(file);
    return result;
}

typedef enum
{
    MENU_IR_UNIV_LOAD_OK = 0,
    MENU_IR_UNIV_LOAD_NO_CODE,
    MENU_IR_UNIV_LOAD_STORE_ERR,
    MENU_IR_UNIV_LOAD_BAD_DATA,
} menu_ir_univ_load_result_t;

/**
 * @brief Loads internal data used by this menu module.
 *
 * @param[in] button Parameter passed to the helper.
 * @param[in] out_code Parameter passed to the helper.
 * @return menu_ir_univ_load_result_t
 */
static menu_ir_univ_load_result_t menu_ir_univ_load_code_for_button_(uint8_t button, menu_ir_univ_code_t* out_code,
                                                                   ir_raw_signal_t** out_raw)
{
    esp_err_t err;
    const char* key;
    size_t blob_len = 0U;
    uint8_t raw[8] = {0};
    menu_ir_univ_code_t code = {0};
    menu_ir_univ_code_legacy_t legacy = {0};

    if(out_raw != NULL) *out_raw = NULL;

    if(out_code == NULL)
    {
        return MENU_IR_UNIV_LOAD_STORE_ERR;
    }

    key = menu_ir_univ_button_key_(button);
    if(key == NULL)
    {
        return MENU_IR_UNIV_LOAD_NO_CODE;
    }

    err = poom_secrets_init();
    if(err != ESP_OK)
    {
        MENU_IR_UNIV_PRINTF_E("poom_secrets_init failed: %s", esp_err_to_name(err));
        return MENU_IR_UNIV_LOAD_STORE_ERR;
    }

    err = poom_secrets_get_blob(key, NULL, &blob_len);
    if(err == ESP_ERR_NVS_NOT_FOUND)
    {
        return MENU_IR_UNIV_LOAD_NO_CODE;
    }
    if(err != ESP_OK)
    {
        MENU_IR_UNIV_PRINTF_E("poom_secrets_get_blob len failed (%s): %s", key, esp_err_to_name(err));
        return MENU_IR_UNIV_LOAD_STORE_ERR;
    }

    if(blob_len >= sizeof(ir_raw_signal_t) &&
       blob_len <= sizeof(ir_raw_signal_t) + IR_RAW_MAX_TIMINGS * sizeof(uint32_t))
    {
        ir_raw_signal_t* signal = malloc(blob_len);
        if(signal == NULL) return MENU_IR_UNIV_LOAD_STORE_ERR;
        size_t len = blob_len;
        err = poom_secrets_get_blob(key, signal, &len);
        if(err != ESP_OK || len != blob_len || !ir_raw_signal_valid(signal, len))
        {
            free(signal);
            return MENU_IR_UNIV_LOAD_BAD_DATA;
        }
        code.protocol = MENU_IR_UNIV_PROTO_RAW;
        *out_code = code;
        if(out_raw != NULL) *out_raw = signal;
        else free(signal);
        return MENU_IR_UNIV_LOAD_OK;
    }
    else if(blob_len == 4U)
    {
        size_t tmp_len = sizeof(raw);
        err = poom_secrets_get_blob(key, raw, &tmp_len);
        if((err != ESP_OK) || (tmp_len != 4U))
        {
            MENU_IR_UNIV_PRINTF_E("poom_secrets_get_blob raw failed (%s): %s", key, esp_err_to_name(err));
            return MENU_IR_UNIV_LOAD_BAD_DATA;
        }

        code.protocol = raw[0];
        code.address = (uint32_t)raw[1];
        code.command = raw[2];
        code.flags = 0U;
        code.reserved = raw[3];
    }
    else if(blob_len == sizeof(legacy))
    {
        size_t tmp_len = sizeof(legacy);
        err = poom_secrets_get_blob(key, &legacy, &tmp_len);
        if((err != ESP_OK) || (tmp_len != sizeof(legacy)))
        {
            MENU_IR_UNIV_PRINTF_E("poom_secrets_get_blob legacy failed (%s): %s", key, esp_err_to_name(err));
            return MENU_IR_UNIV_LOAD_BAD_DATA;
        }

        code.protocol = legacy.protocol;
        code.flags = 0U;
        code.reserved = legacy.reserved;
        code.address = legacy.address;
        code.command = legacy.command;
    }
    else if(blob_len == sizeof(menu_ir_univ_code_t))
    {
        size_t tmp_len = sizeof(code);
        err = poom_secrets_get_blob(key, &code, &tmp_len);
        if((err != ESP_OK) || (tmp_len != sizeof(code)))
        {
            MENU_IR_UNIV_PRINTF_E("poom_secrets_get_blob struct failed (%s): %s", key, esp_err_to_name(err));
            return MENU_IR_UNIV_LOAD_BAD_DATA;
        }
    }
    else
    {
        MENU_IR_UNIV_PRINTF_W("Invalid blob len (%s): %u", key, (unsigned)blob_len);
        return MENU_IR_UNIV_LOAD_BAD_DATA;
    }

    if(!ir_protocol_is_supported((ir_protocol_t)code.protocol))
    {
        MENU_IR_UNIV_PRINTF_W("Invalid protocol (%s): %u", key, (unsigned)code.protocol);
        return MENU_IR_UNIV_LOAD_BAD_DATA;
    }

    *out_code = code;
    return MENU_IR_UNIV_LOAD_OK;
}

/**
 * @brief Saves internal data used by this menu module.
 *
 * @param[in] button Parameter passed to the helper.
 * @param[in] code Parameter passed to the helper.
 * @return bool
 */
static bool menu_ir_univ_save_code_for_button_(uint8_t button, const menu_ir_univ_code_t* code,
                                               const ir_raw_signal_t* raw)
{
    esp_err_t err;
    const char* key;

    if(code == NULL)
    {
        return false;
    }

    key = menu_ir_univ_button_key_(button);
    if(key == NULL)
    {
        return false;
    }

    err = poom_secrets_init();
    if(err != ESP_OK)
    {
        return false;
    }

    if(code->protocol == MENU_IR_UNIV_PROTO_RAW)
    {
        if(raw == NULL || !ir_raw_signal_valid(raw, ir_raw_signal_size(raw))) return false;
        /* One blob at the existing button key: replacement is atomic in NVS. */
        err = poom_secrets_set_blob(key, raw, ir_raw_signal_size(raw));
    }
    else
    {
        err = poom_secrets_set_blob(key, code, sizeof(*code));
    }
    return err == ESP_OK;
}

/* Export only decoded entries.  RAW captures remain complete in the embedded
 * NVS profile, where their exact timing blob is preserved by the established
 * learn/send path.  The parsed part uses Flipper's .ir text format. */
static bool menu_ir_univ_export_active_profile_(const char* remote_name)
{
    char file_name[24];
    char abs_path[MENU_IR_UNIV_SD_PATH_MAX];
    FILE* f;
    uint8_t exported = 0U;

    if((remote_name == NULL) || (remote_name[0] == '\0')) return false;

    sd_card_begin();
    if(sd_card_is_not_mounted() && (sd_card_mount() != ESP_OK)) return false;
    if(sd_card_is_not_mounted()) return false;
    if((sd_card_create_dir("/ir") != ESP_OK) ||
       (sd_card_create_dir(MENU_IR_UNIV_REMOTES_DIR) != ESP_OK)) return false;

    for(size_t i = 0U; i < sizeof(file_name) - 4U; i++)
    {
        const unsigned char c = (unsigned char)remote_name[i];
        if(c == '\0')
        {
            file_name[i] = '\0';
            break;
        }
        file_name[i] = (char)(((c >= 'a') && (c <= 'z')) ||
                              ((c >= 'A') && (c <= 'Z')) ||
                              ((c >= '0') && (c <= '9')) || (c == '-') || (c == '_')
                              ? c : '_');
        file_name[i + 1U] = '\0';
    }
    if(file_name[0] == '\0') (void)snprintf(file_name, sizeof(file_name), "%s", "REMOTE");
    (void)strncat(file_name, ".ir", sizeof(file_name) - strlen(file_name) - 1U);
    if(snprintf(abs_path, sizeof(abs_path), "%s%s/%s", SD_CARD_PATH,
                MENU_IR_UNIV_REMOTES_DIR, file_name) >= (int)sizeof(abs_path)) return false;

    f = fopen(abs_path, "w");
    if(f == NULL) return false;

    (void)fprintf(f, "Filetype: IR signals file\nVersion: 1\n# %s\n", remote_name);
    for(uint8_t i = 0U; i < (uint8_t)(sizeof(s_menu_ir_univ_assign_buttons) /
                                       sizeof(s_menu_ir_univ_assign_buttons[0])); i++)
    {
        const uint8_t button = s_menu_ir_univ_assign_buttons[i];
        menu_ir_univ_code_t code = {0};
        ir_raw_signal_t* raw = NULL;
        char signal_name[MENU_IR_UNIV_SD_NAME_MAX + 1U];

        if(menu_ir_univ_load_code_for_button_(button, &code, &raw) != MENU_IR_UNIV_LOAD_OK)
        {
            free(raw);
            continue;
        }
        menu_ir_univ_load_button_name_(button, signal_name, sizeof(signal_name));
        if(raw == NULL)
        {
            const uint8_t* address = (const uint8_t*)&code.address;
            const uint8_t* command = (const uint8_t*)&code.command;
            (void)fprintf(f,
                          "name: %s\ntype: parsed\nprotocol: %s\n"
                          "address: %02X %02X %02X %02X\n"
                          "command: %02X %02X %02X %02X\n#\n",
                          signal_name, ir_protocol_name((ir_protocol_t)code.protocol),
                          address[0], address[1], address[2], address[3],
                          command[0], command[1], command[2], command[3]);
            exported++;
        }
        free(raw);
    }

    return (fclose(f) == 0) && (exported > 0U);
}

static bool menu_ir_univ_sd_append_learned_code_(const char* abs_path, const menu_ir_univ_code_t* code,
                                                 const ir_raw_signal_t* raw, const char* signal_name)
{
    FILE* f;
    const uint8_t* address;
    const uint8_t* command;

    if((abs_path == NULL) || (abs_path[0] == '\0') || (code == NULL) ||
       (signal_name == NULL) || (signal_name[0] == '\0') || (raw != NULL) ||
       !ir_protocol_is_supported((ir_protocol_t)code->protocol))
    {
        return false;
    }

    f = fopen(abs_path, "a+");
    if(f == NULL) return false;
    rewind(f);
    uint32_t command_value = code->command;
    if(code->protocol == IR_PROTOCOL_NEC_EXT && menu_ir_univ_sd_read_header_(f, false))
    {
        command_value &= 0xFFU;
        command_value |= (command_value ^ 0xFFU) << 8U;
    }
    if(fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return false;
    }
    address = (const uint8_t*)&code->address;
    command = (const uint8_t*)&command_value;
    (void)fprintf(f,
                  "\nname: %s\ntype: parsed\nprotocol: %s\n"
                  "address: %02X %02X %02X %02X\n"
                  "command: %02X %02X %02X %02X\n#\n",
                  signal_name, ir_protocol_name((ir_protocol_t)code->protocol),
                  address[0], address[1], address[2], address[3],
                  command[0], command[1], command[2], command[3]);
    return fclose(f) == 0;
}

/**
 * @brief Internal helper for `menu_ir_univ_count_mapped`.
 *
 * @return uint8_t
 */
static uint8_t menu_ir_univ_count_mapped_(void)
{
    uint8_t count = 0U;

    for(uint8_t i = 0U; i < (uint8_t)(sizeof(s_menu_ir_univ_assign_buttons) / sizeof(s_menu_ir_univ_assign_buttons[0])); i++)
    {
        menu_ir_univ_code_t tmp;
        if(menu_ir_univ_load_code_for_button_(s_menu_ir_univ_assign_buttons[i], &tmp, NULL) == MENU_IR_UNIV_LOAD_OK)
        {
            count++;
        }
    }

    return count;
}

typedef enum
{
    MENU_IR_UNIV_SEND_OK = 0,
    MENU_IR_UNIV_SEND_NO_CODE,
    MENU_IR_UNIV_SEND_STORE_ERR,
    MENU_IR_UNIV_SEND_BAD_DATA,
    MENU_IR_UNIV_SEND_TX_INIT_FAILED,
    MENU_IR_UNIV_SEND_FAILED,
} menu_ir_univ_send_result_t;

/**
 * @brief Internal helper for `menu_ir_univ_send_for_button`.
 *
 * @param[in] transmitter Parameter passed to the helper.
 * @param[in] transmitter_ready Parameter passed to the helper.
 * @param[in] transmitter_cfg Parameter passed to the helper.
 * @param[in] button Parameter passed to the helper.
 * @return menu_ir_univ_send_result_t
 */
static menu_ir_univ_send_result_t menu_ir_univ_send_for_button_(ir_tx_handle_t* transmitter,
                                                                bool* transmitter_ready,
                                                                const ir_tx_config_t* transmitter_cfg,
                                                                uint8_t button)
{
    menu_ir_univ_code_t code;
    ir_raw_signal_t* raw = NULL;
    menu_ir_univ_load_result_t load_result;

    if((transmitter == NULL) || (transmitter_ready == NULL) || (transmitter_cfg == NULL))
    {
        return MENU_IR_UNIV_SEND_FAILED;
    }

    load_result = menu_ir_univ_load_code_for_button_(button, &code, &raw);
    if(load_result != MENU_IR_UNIV_LOAD_OK)
    {
        if(load_result == MENU_IR_UNIV_LOAD_NO_CODE)
        {
            return MENU_IR_UNIV_SEND_NO_CODE;
        }
        if(load_result == MENU_IR_UNIV_LOAD_STORE_ERR)
        {
            return MENU_IR_UNIV_SEND_STORE_ERR;
        }
        if(load_result == MENU_IR_UNIV_LOAD_BAD_DATA)
        {
            return MENU_IR_UNIV_SEND_BAD_DATA;
        }
        return MENU_IR_UNIV_SEND_FAILED;
    }

    if(!(*transmitter_ready))
    {
        esp_err_t err = ir_tx_init(transmitter, transmitter_cfg, "ir_univ_tx");
        if(err != ESP_OK)
        {
            MENU_IR_UNIV_PRINTF_E("IR TX init failed (gpio=%d): %s",
                                  transmitter_cfg->gpio,
                                  esp_err_to_name(err));
            free(raw);
            return MENU_IR_UNIV_SEND_TX_INIT_FAILED;
        }

        *transmitter_ready = true;
    }

    esp_err_t send_err = raw != NULL
        ? ir_tx_send_raw(transmitter, raw, ir_raw_signal_size(raw))
        : ir_tx_send(transmitter, (ir_protocol_t)code.protocol, code.address, code.command);
    free(raw);
    return (send_err == ESP_OK)
        ? MENU_IR_UNIV_SEND_OK
        : MENU_IR_UNIV_SEND_FAILED;
}

#if MENU_IR_UNIV_ENABLE_LOG
/* Keep lines short enough for a serial terminal. M is carrier present (RX low),
 * S is a space (RX high). Print before RX is freed or its buffer is rearmed. */
static void menu_ir_univ_log_capture_(const rmt_rx_done_event_data_t* rx,
                                      uint32_t clk_hz, size_t capacity)
{
    if(rx == NULL || rx->received_symbols == NULL || clk_hz == 0U) return;

    size_t timing_count = 0U;
    uint64_t total_us = 0U;
    printf("[IR RX] symbols=%u clock=%lu Hz buffer_full=%s\n",
           (unsigned)rx->num_symbols, (unsigned long)clk_hz,
           rx->num_symbols >= capacity ? "YES" : "no");
    printf("[IR RX] Times in us; M=pulse, S=space (includes final idle)\n");
    for(size_t i = 0U; i < rx->num_symbols * 2U; ++i)
    {
        const rmt_symbol_word_t* symbol = &rx->received_symbols[i / 2U];
        uint32_t ticks = (i % 2U) ? symbol->duration1 : symbol->duration0;
        bool space = (i % 2U) ? symbol->level1 : symbol->level0;
        if(ticks == 0U) continue;
        uint32_t us = (uint32_t)(((uint64_t)ticks * 1000000U) / clk_hz);
        if((timing_count % 8U) == 0U) printf("data[%04u]:", (unsigned)timing_count);
        printf(" %c:%lu", space ? 'S' : 'M', (unsigned long)us);
        ++timing_count;
        total_us += us;
        if((timing_count % 8U) == 0U) printf("\n");
    }
    if((timing_count % 8U) != 0U) printf("\n");
    printf("[IR RX] timings=%u total=%llu us\n",
           (unsigned)timing_count, (unsigned long long)total_us);
}
#endif

/* Apply this check to one frame, not the whole capture: the extended RX idle
 * window can collect several normal remote repeats in a single buffer. */
static bool menu_ir_univ_decoded_capture_complete_(const rmt_rx_done_event_data_t* rx,
                                                  ir_protocol_t protocol)
{
    size_t count = rx->num_symbols;
    while(count && rx->received_symbols[count - 1U].duration0 == 0U &&
          rx->received_symbols[count - 1U].duration1 == 0U) --count;
    switch(protocol)
    {
        case IR_PROTOCOL_NEC:
        case IR_PROTOCOL_NEC_EXT:
        case IR_PROTOCOL_SAMSUNG32: return count == 34U;
        case IR_PROTOCOL_NEC42:
        case IR_PROTOCOL_NEC42_EXT: return count == 44U;
        case IR_PROTOCOL_RCA: return count == 26U;
        case IR_PROTOCOL_PIONEER: return count == 34U || count == 35U;
        case IR_PROTOCOL_KASEIKYO: return count == 50U;
        case IR_PROTOCOL_SIRC: return count == 13U;
        case IR_PROTOCOL_SIRC15: return count == 16U;
        case IR_PROTOCOL_SIRC20: return count == 21U;
        case IR_PROTOCOL_RC5:
        case IR_PROTOCOL_RC5X: return count <= 15U;
        case IR_PROTOCOL_RC6: return count <= 24U;
        default: return false;
    }
}

/* Normalize from the captured mark/space timings, then decode every frame.
 * A gap >=10 ms separates supported remote repeats. Shorter A/C block gaps
 * remain inside their frame. Only collapse a capture when every frame is a
 * complete decoding of the same command (including NEC/Samsung short repeats).
 * An unknown block or a different command preserves the entire signal as RAW. */
static bool menu_ir_univ_decode_learned_(const ir_raw_signal_t* raw, ir_decoded_frame_t* out)
{
    const size_t capacity = (raw->count + 1U) / 2U;
    rmt_symbol_word_t* symbols = calloc(capacity, sizeof(*symbols));
    if(symbols == NULL) return false;
    ir_decoder_context_t context = {0};
    ir_decoded_frame_t first = {0};
    size_t start = 0U;
    bool valid = true;
    while(start < raw->count)
    {
        size_t end = start + 1U;
        while(end < raw->count && raw->timings_us[end] < 10000U) end += 2U;
        size_t count = (end - start + 1U) / 2U;
        memset(symbols, 0, count * sizeof(*symbols));
        for(size_t i = start; i < end; ++i)
        {
            /* The decoder uses microseconds at 1 MHz. Never truncate a long
             * RAW mark into the RMT symbol's 15-bit field. */
            if(raw->timings_us[i] > 32767U) { valid = false; break; }
            rmt_symbol_word_t* symbol = &symbols[(i - start) / 2U];
            if((i % 2U) == 0U) symbol->duration0 = raw->timings_us[i];
            else { symbol->level1 = 1U; symbol->duration1 = raw->timings_us[i]; }
        }
        if(!valid) break;
        rmt_rx_done_event_data_t frame_rx = {.received_symbols = symbols, .num_symbols = count};
        ir_decoded_frame_t frame = {0};
        if(!ir_decode_any_ex(symbols, count, 1000000U, &context, &frame))
        {
            valid = false;
            break;
        }
        bool short_repeat = frame.repeat && count == 2U &&
            (frame.protocol == IR_PROTOCOL_NEC || frame.protocol == IR_PROTOCOL_NEC_EXT ||
             frame.protocol == IR_PROTOCOL_NEC42 || frame.protocol == IR_PROTOCOL_NEC42_EXT ||
             frame.protocol == IR_PROTOCOL_SAMSUNG32);
        if(!short_repeat && !menu_ir_univ_decoded_capture_complete_(&frame_rx, frame.protocol))
        {
            valid = false;
            break;
        }
        if(start == 0U) first = frame;
        else if(frame.protocol != first.protocol || frame.address != first.address || frame.command != first.command)
        {
            valid = false;
            break;
        }
        start = end + 1U;
    }
    free(symbols);
    if(valid) *out = first;
    return valid;
}

/**
 * @brief Runs the internal task for this menu module.
 *
 * @param[in] arg Parameter passed to the helper.
 * @return void
 */
static void menu_ir_univ_task_(void* arg)
{
    menu_ir_univ_state_t s = {0};
    ir_rcv_handle_t receiver = {0};
    ir_tx_handle_t transmitter = {0};
    bool receiver_ready = false;
    bool transmitter_ready = false;
    ir_rcv_config_t receiver_cfg;
    ir_tx_config_t transmitter_cfg;
    TickType_t sd_last_refresh = xTaskGetTickCount();

    (void)arg;

    s.screen = MENU_IR_UNIV_SCREEN_MAIN;
    s.main_selected = 0U;
    s.assign_selected = 0U;
    s.learn_target_selected = 0U;
    s.learn_target = MENU_IR_UNIV_LEARN_TARGET_EMBEDDED;
    s.emulator_mapped_count = 0U;
    s.sd_selected = 0U;
    s.left_down = false;
    s.right_down = false;
    (void)memset(&s.pending_code, 0, sizeof(s.pending_code));
    menu_ir_univ_load_remote_name_(s.remote_name, sizeof(s.remote_name));

    s_menu_ir_univ_button_queue = xQueueCreate(MENU_IR_UNIV_BUTTON_QUEUE_DEPTH, sizeof(menu_ir_univ_button_msg_t));
    if(s_menu_ir_univ_button_queue == NULL)
    {
        menu_ir_univ_draw_status_("No queue", "Try again", " ");
        vTaskDelay(pdMS_TO_TICKS(MENU_IR_UNIV_ERROR_HOLD_MS));
        free(s_menu_ir_univ_sd_cmds);
        s_menu_ir_univ_sd_cmds = NULL;
        menu_ir_univ_exit_();
        s_menu_ir_univ_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    if(!s_menu_ir_univ_buttons_subscribed)
    {
        if(poom_sbus_subscribe_cb("input/button", menu_ir_univ_button_cb_, s_menu_ir_univ_sbus_user))
        {
            s_menu_ir_univ_buttons_subscribed = true;
        }
        else
        {
            menu_ir_univ_draw_status_("No input", "Try again", " ");
            vTaskDelay(pdMS_TO_TICKS(MENU_IR_UNIV_ERROR_HOLD_MS));
            free(s_menu_ir_univ_sd_cmds);
            s_menu_ir_univ_sd_cmds = NULL;
            menu_ir_univ_exit_();
            s_menu_ir_univ_task = NULL;
            vTaskDelete(NULL);
            return;
        }
    }

    receiver_cfg = ir_rcv_default_config();
    receiver_cfg.gpio = PIN_NUM_IR_RX;
    receiver_cfg.clk_hz = MENU_IR_UNIV_RX_CLK_HZ;
    receiver_cfg.pulse_max_ns = MENU_IR_UNIV_RX_IDLE_NS;
    receiver_cfg.buffer_symbols = MENU_IR_UNIV_RX_BUFFER_SYMBOLS;

    transmitter_cfg = ir_tx_default_config();
    transmitter_cfg.gpio = PIN_NUM_IR_TX;
    transmitter_cfg.clk_hz = MENU_IR_UNIV_NEC_CLK_HZ;
    transmitter_cfg.carrier_hz = MENU_IR_UNIV_NEC_CARRIER_HZ;
    transmitter_cfg.duty_cycle = MENU_IR_UNIV_NEC_DUTY_CYCLE;

    if(s_menu_ir_univ_sd_learn_path_pending)
    {
        s_menu_ir_univ_sd_learn_path_pending = false;
        s.learn_target = MENU_IR_UNIV_LEARN_TARGET_SD;
        s.screen = MENU_IR_UNIV_SCREEN_LEARN_WAIT_IR;
        menu_ir_univ_draw_status_("LEARN SD", "Press remote", "B:BACK");
    }
    else if(s_menu_ir_univ_sd_path_pending)
    {
        s_menu_ir_univ_sd_path_pending = false;
        if(menu_ir_univ_sd_load_file_(s_menu_ir_univ_sd_selected_path))
        {
            s.screen = MENU_IR_UNIV_SCREEN_SD_COMMANDS;
            s.sd_selected = 0U;
            s.sd_first_row = 0U;
            s.sd_text_started = xTaskGetTickCount();
            menu_ir_univ_draw_sd_commands_(&s);
        }
        else
        {
            s.screen = MENU_IR_UNIV_SCREEN_MAIN;
            menu_ir_univ_draw_status_("BAD IR FILE", " ", "B:BACK");
            vTaskDelay(pdMS_TO_TICKS(MENU_IR_UNIV_ERROR_HOLD_MS));
            menu_ir_univ_draw_main_(s.main_selected);
        }
    }
    else if(s_menu_ir_univ_sd_bad_ext_pending)
    {
        s_menu_ir_univ_sd_bad_ext_pending = false;
        s.screen = MENU_IR_UNIV_SCREEN_MAIN;
        menu_ir_univ_draw_status_("Select .IR", "file only", "B:BACK");
        vTaskDelay(pdMS_TO_TICKS(700U));

        menu_ir_univ_handover_exit_to_sd_browser_();
        s_menu_ir_univ_task = NULL;
        menu_ir_univ_launch_sd_browser_and_handover_();
        vTaskDelete(NULL);
    }
    else
    {
        menu_ir_univ_draw_main_(s.main_selected);
    }

    while(1)
    {
        if((s.screen != MENU_IR_UNIV_SCREEN_LEARN_SELECT_BUTTON) &&
           (s.screen != MENU_IR_UNIV_SCREEN_LEARN_NAME))
        {
            free(s.pending_raw);
            s.pending_raw = NULL;
        }
        menu_ir_univ_button_msg_t button_msg = {0};
        bool got_button = menu_ir_univ_pop_button_msg_(&button_msg, 50U);

        if(got_button && ((s.screen == MENU_IR_UNIV_SCREEN_LEARN_NAME) ||
                          (s.screen == MENU_IR_UNIV_SCREEN_NEW_REMOTE_NAME)))
        {
            /* Keyboard shortcuts: tap B deletes, hold B goes back, hold A is OK. */
            const uint8_t kb_key = poom_ui_keyboard_map_event(button_msg.button, button_msg.event);
            got_button = (kb_key != POOM_UI_KEYBOARD_KEY_NONE);
            button_msg.button = kb_key;
            button_msg.event = BUTTON_SINGLE_CLICK;
        }

        if(got_button)
        {
            if(button_msg.event == BUTTON_PRESS_DOWN)
            {
                if(button_msg.button == BUTTON_LEFT)
                {
                    s.left_down = true;
                }
                else if(button_msg.button == BUTTON_RIGHT)
                {
                    s.right_down = true;
                }
            }
            else if(button_msg.event == BUTTON_PRESS_UP)
            {
                if(button_msg.button == BUTTON_LEFT)
                {
                    s.left_down = false;
                }
                else if(button_msg.button == BUTTON_RIGHT)
                {
                    s.right_down = false;
                }
            }

            if(menu_ir_univ_is_exit_chord_active_(&s))
            {
                if(s.screen == MENU_IR_UNIV_SCREEN_MAIN)
                {
                    break;
                }

                if(receiver_ready)
                {
                    (void)ir_rcv_deinit(&receiver);
                    receiver_ready = false;
                }

                if(transmitter_ready)
                {
                    (void)ir_tx_deinit(&transmitter);
                    transmitter_ready = false;
                }

                s.screen = MENU_IR_UNIV_SCREEN_MAIN;
                s.left_down = false;
                s.right_down = false;
                (void)xQueueReset(s_menu_ir_univ_button_queue);
                menu_ir_univ_draw_main_(s.main_selected);
                continue;
            }
        }

        if(got_button && (s.screen == MENU_IR_UNIV_SCREEN_EMULATOR) &&
           (button_msg.button == BUTTON_B) && menu_ir_univ_is_long_press_event_(button_msg.event))
        {
            s.screen = MENU_IR_UNIV_SCREEN_MAIN;
            menu_ir_univ_draw_main_(s.main_selected);
            continue;
        }

        if(got_button && (button_msg.event == BUTTON_SINGLE_CLICK) && (button_msg.button == BUTTON_B) &&
           (s.screen != MENU_IR_UNIV_SCREEN_LEARN_NAME) &&
           (s.screen != MENU_IR_UNIV_SCREEN_NEW_REMOTE_NAME) &&
           (s.screen != MENU_IR_UNIV_SCREEN_EMULATOR))
        {
            if(s.screen == MENU_IR_UNIV_SCREEN_MAIN)
            {
                break;
            }

            if(s.screen == MENU_IR_UNIV_SCREEN_LEARN_SELECT_BUTTON)
            {
                s.screen = MENU_IR_UNIV_SCREEN_LEARN_WAIT_IR;
                menu_ir_univ_draw_status_("LEARN", "Press remote", "B:BACK");
                continue;
            }

            if(s.screen == MENU_IR_UNIV_SCREEN_SD_COMMANDS)
            {
                if(receiver_ready)
                {
                    (void)ir_rcv_deinit(&receiver);
                    receiver_ready = false;
                }

                if(transmitter_ready)
                {
                    (void)ir_tx_deinit(&transmitter);
                    transmitter_ready = false;
                }

                menu_ir_univ_handover_exit_to_sd_browser_();
                s_menu_ir_univ_task = NULL;
                s_menu_ir_univ_sd_select_for_learn = false;
                menu_ir_univ_launch_sd_browser_and_handover_();
                vTaskDelete(NULL);
            }

            if(receiver_ready)
            {
                (void)ir_rcv_deinit(&receiver);
                receiver_ready = false;
            }

            if(transmitter_ready)
            {
                (void)ir_tx_deinit(&transmitter);
                transmitter_ready = false;
            }

            s.screen = MENU_IR_UNIV_SCREEN_MAIN;
            s.left_down = false;
            s.right_down = false;
            (void)xQueueReset(s_menu_ir_univ_button_queue);
            menu_ir_univ_draw_main_(s.main_selected);
            continue;
        }

        if(s.screen == MENU_IR_UNIV_SCREEN_MAIN)
        {
            if(got_button && (button_msg.event == BUTTON_SINGLE_CLICK))
            {
                if(button_msg.button == BUTTON_UP)
                {
                    if(s.main_selected > 0U)
                    {
                        s.main_selected--;
                    }
                    menu_ir_univ_draw_main_(s.main_selected);
                }
                else if(button_msg.button == BUTTON_DOWN)
                {
                    if(s.main_selected < 3U)
                    {
                        s.main_selected++;
                    }
                    menu_ir_univ_draw_main_(s.main_selected);
                }
                else if(button_msg.button == BUTTON_A)
                {
                    if(s.main_selected == 0U)
                    {
                        s.learn_target_selected = 0U;
                        s.screen = MENU_IR_UNIV_SCREEN_LEARN_TARGET;
                        menu_ir_univ_draw_learn_target_(s.learn_target_selected);
                    }
                    else if(s.main_selected == 1U)
                    {
                        (void)snprintf(s.pending_name, sizeof(s.pending_name), "%s", "REMOTE");
                        poom_ui_keyboard_init(&s.keyboard, s.pending_name, sizeof(s.pending_name), "REMOTE NAME");
                        s.learn_target = MENU_IR_UNIV_LEARN_TARGET_EMBEDDED;
                        s.screen = MENU_IR_UNIV_SCREEN_NEW_REMOTE_NAME;
                        poom_ui_keyboard_draw(&s.keyboard);
                    }
                    else if(s.main_selected == 2U)
                    {
                        s.screen = MENU_IR_UNIV_SCREEN_EMULATOR;
                        s.emulator_mapped_count = menu_ir_univ_count_mapped_();
                        menu_ir_univ_draw_emulator_(s.remote_name, NULL, NULL, s.emulator_mapped_count);
                    }
                    else
                    {
                        s_menu_ir_univ_sd_select_for_learn = false;
                        menu_ir_univ_handover_exit_to_sd_browser_();
                        free(s_menu_ir_univ_sd_cmds);
                        s_menu_ir_univ_sd_cmds = NULL;
                        s_menu_ir_univ_sd_cmd_count = 0U;
                        s_menu_ir_univ_task = NULL;
                        menu_ir_univ_launch_sd_browser_and_handover_();
                        vTaskDelete(NULL);
                    }
                }
            }
        }
        else if(s.screen == MENU_IR_UNIV_SCREEN_LEARN_TARGET)
        {
            if(got_button && (button_msg.event == BUTTON_SINGLE_CLICK))
            {
                if(button_msg.button == BUTTON_UP)
                {
                    s.learn_target_selected = (s.learn_target_selected == 0U) ? 1U : 0U;
                    menu_ir_univ_draw_learn_target_(s.learn_target_selected);
                }
                else if(button_msg.button == BUTTON_DOWN)
                {
                    s.learn_target_selected = (s.learn_target_selected == 0U) ? 1U : 0U;
                    menu_ir_univ_draw_learn_target_(s.learn_target_selected);
                }
                else if(button_msg.button == BUTTON_A)
                {
                    if(s.learn_target_selected == 0U)
                    {
                        s.learn_target = MENU_IR_UNIV_LEARN_TARGET_EMBEDDED;
                        s.screen = MENU_IR_UNIV_SCREEN_LEARN_WAIT_IR;
                        menu_ir_univ_draw_status_("LEARN", "Embedded remote", "B:BACK");
                    }
                    else
                    {
                        s_menu_ir_univ_sd_select_for_learn = true;
                        menu_ir_univ_handover_exit_to_sd_browser_();
                        free(s_menu_ir_univ_sd_cmds);
                        s_menu_ir_univ_sd_cmds = NULL;
                        s_menu_ir_univ_sd_cmd_count = 0U;
                        s_menu_ir_univ_task = NULL;
                        menu_ir_univ_launch_sd_browser_and_handover_();
                        vTaskDelete(NULL);
                    }
                }
            }
        }
        else if(s.screen == MENU_IR_UNIV_SCREEN_LEARN_WAIT_IR)
        {
            if(!receiver_ready)
            {
                esp_err_t rx_err = ir_rcv_init(&receiver, &receiver_cfg, "ir_univ_rx");
                if(rx_err == ESP_OK)
                {
                    rx_err = ir_rcv_start(&receiver, &receiver_cfg);
                    if(rx_err != ESP_OK)
                    {
                        (void)ir_rcv_deinit(&receiver);
                    }
                }
                if(rx_err == ESP_OK)
                {
                    receiver_ready = true;
                }
                else
                {
                    MENU_IR_UNIV_PRINTF_E("IR RX start failed (gpio=%d): %s", receiver_cfg.gpio,
                                          esp_err_to_name(rx_err));
                    menu_ir_univ_draw_status_("IR RX start", "failed", "B:BACK");
                    vTaskDelay(pdMS_TO_TICKS(MENU_IR_UNIV_ERROR_HOLD_MS));
                    s.screen = MENU_IR_UNIV_SCREEN_MAIN;
                    menu_ir_univ_draw_main_(s.main_selected);
                    continue;
                }
            }

            /* A queue timeout is only a UI polling interval. Restarting RMT here
             * can discard the header or cut a frame that is still arriving. */
            rmt_rx_done_event_data_t rx = {0};
            if(ir_rcv_wait(&receiver, &rx, MENU_IR_UNIV_RCV_TIMEOUT_MS))
            {
                ir_decoded_frame_t frame = {0};
#if MENU_IR_UNIV_ENABLE_LOG
                menu_ir_univ_log_capture_(&rx, receiver_cfg.clk_hz, receiver.buffer_symbols);
#endif
#if MENU_IR_UNIV_RX_DUMP
                ir_rcv_dump(&receiver, &rx, MENU_IR_UNIV_RX_DUMP_SYMBOLS_MAX);
#endif
                /* Preserve the original decoder path for a single complete frame.
                 * Only normalize/split the capture if that path did not succeed. */
                bool decoded = rx.num_symbols < receiver.buffer_symbols &&
                    ir_decode_any(rx.received_symbols, rx.num_symbols, receiver_cfg.clk_hz, &frame) &&
                    menu_ir_univ_decoded_capture_complete_(&rx, frame.protocol);
                esp_err_t raw_err = ESP_OK;
                if(!decoded)
                {
                    raw_err = ir_raw_signal_from_capture(rx.received_symbols,
                        rx.num_symbols, receiver.buffer_symbols, receiver_cfg.clk_hz, &s.pending_raw);
                    if(raw_err == ESP_OK) decoded = menu_ir_univ_decode_learned_(s.pending_raw, &frame);
                }
                if(raw_err == ESP_OK)
                {
                    (void)ir_rcv_deinit(&receiver);
                    receiver_ready = false;
                    memset(&s.pending_code, 0, sizeof(s.pending_code));
                    if(decoded)
                    {
                        free(s.pending_raw);
                        s.pending_raw = NULL;
                        MENU_IR_UNIV_PRINTF_I("Decoded: %s addr=0x%08lX cmd=0x%08lX repeat=%u",
                                              ir_protocol_name(frame.protocol),
                                              (unsigned long)frame.address,
                                              (unsigned long)frame.command,
                                              (unsigned)frame.repeat);
                        s.pending_code.protocol = (uint8_t)frame.protocol;
                        s.pending_code.flags = frame.repeat ? 1U : 0U;
                        s.pending_code.address = frame.address;
                        s.pending_code.command = frame.command;
                    }
                    else
                    {
                        s.pending_code.protocol = MENU_IR_UNIV_PROTO_RAW;
                        MENU_IR_UNIV_PRINTF_I("RAW learned: %u timings; replay defaults 38000 Hz, 33%%",
                                              (unsigned)s.pending_raw->count);
                    }
                    (void)snprintf(s.pending_name, sizeof(s.pending_name), "%s", "SIGNAL");
                    poom_ui_keyboard_init(&s.keyboard, s.pending_name, sizeof(s.pending_name), "SIGNAL NAME");
                    s.screen = MENU_IR_UNIV_SCREEN_LEARN_NAME;
                    s.assign_selected = 0U;
                    poom_ui_keyboard_draw(&s.keyboard);
                }
                else
                {
                    /* Decode before rearming: RMT reuses the same buffer.
                     * Keep listening while updating the UI; do not sleep. */
                    const bool capture_full = rx.num_symbols >= receiver.buffer_symbols;
                    if(ir_rcv_start(&receiver, &receiver_cfg) != ESP_OK)
                    {
                        (void)ir_rcv_deinit(&receiver);
                        receiver_ready = false;
                    }
                    MENU_IR_UNIV_PRINTF_W("IR frame not decoded (%u symbols); listening again",
                                          (unsigned)rx.num_symbols);
                    menu_ir_univ_draw_status_("LEARN",
                        raw_err == ESP_ERR_NO_MEM ? "No RAM" :
                        capture_full ? "Too long: short press" : "Press again", "B:BACK");
                }
            }
        }
        else if(s.screen == MENU_IR_UNIV_SCREEN_LEARN_NAME)
        {
            if(got_button && (button_msg.event == BUTTON_SINGLE_CLICK))
            {
                if(button_msg.button == BUTTON_B)
                {
                    s.screen = MENU_IR_UNIV_SCREEN_LEARN_WAIT_IR;
                    menu_ir_univ_draw_status_("LEARN", "Press remote", "B:BACK");
                }
                else if(poom_ui_keyboard_handle_button(&s.keyboard, button_msg.button) == POOM_UI_KEYBOARD_ACTION_ACCEPT)
                {
                    if(s.pending_name[0] == '\0')
                    {
                        menu_ir_univ_draw_status_("Name empty", "", "B:BACK");
                    }
                    else if(s.learn_target == MENU_IR_UNIV_LEARN_TARGET_SD)
                    {
                        if(s.pending_raw != NULL)
                        {
                            /* The existing exact RAW blob belongs to the embedded
                             * profile.  Do not flatten or corrupt it for an .ir file. */
                            s.learn_target = MENU_IR_UNIV_LEARN_TARGET_EMBEDDED;
                            s.screen = MENU_IR_UNIV_SCREEN_LEARN_SELECT_BUTTON;
                            menu_ir_univ_draw_assign_list_(s.assign_selected, true);
                        }
                        else if(menu_ir_univ_sd_append_learned_code_(s_menu_ir_univ_sd_selected_path,
                                                                      &s.pending_code, NULL, s.pending_name))
                        {
                            menu_ir_univ_draw_status_("SAVED TO SD", s.pending_name, "B:BACK");
                            vTaskDelay(pdMS_TO_TICKS(MENU_IR_UNIV_STATUS_HOLD_MS));
                            s.screen = MENU_IR_UNIV_SCREEN_LEARN_WAIT_IR;
                            menu_ir_univ_draw_status_("LEARN SD", "Press remote", "B:BACK");
                        }
                        else
                        {
                            menu_ir_univ_draw_status_("SD SAVE FAIL", "", "B:BACK");
                            vTaskDelay(pdMS_TO_TICKS(MENU_IR_UNIV_STATUS_HOLD_MS));
                            poom_ui_keyboard_draw(&s.keyboard);
                        }
                    }
                    else
                    {
                        s.screen = MENU_IR_UNIV_SCREEN_LEARN_SELECT_BUTTON;
                        menu_ir_univ_draw_assign_list_(s.assign_selected, s.pending_raw != NULL);
                    }
                }
                else poom_ui_keyboard_draw(&s.keyboard);
            }
        }
        else if(s.screen == MENU_IR_UNIV_SCREEN_NEW_REMOTE_NAME)
        {
            if(got_button && (button_msg.event == BUTTON_SINGLE_CLICK))
            {
                if(button_msg.button == BUTTON_B)
                {
                    s.screen = MENU_IR_UNIV_SCREEN_MAIN;
                    menu_ir_univ_draw_main_(s.main_selected);
                }
                else if(poom_ui_keyboard_handle_button(&s.keyboard, button_msg.button) == POOM_UI_KEYBOARD_ACTION_ACCEPT)
                {
                    if(s.pending_name[0] == '\0')
                    {
                        menu_ir_univ_draw_status_("Name empty", "", "B:BACK");
                    }
                    else if((poom_secrets_init() != ESP_OK) ||
                            (poom_secrets_set_str("irp_name", s.pending_name) != ESP_OK))
                    {
                        menu_ir_univ_draw_status_("SAVE FAIL", "", "B:BACK");
                    }
                    else
                    {
                        /* The active remote is always usable from NVS.  If a card is
                         * present, preserve the previous one as a portable .ir file
                         * before reusing the six embedded button slots. */
                        (void)menu_ir_univ_export_active_profile_(s.remote_name);
                        menu_ir_univ_clear_embedded_remote_();
                        (void)snprintf(s.remote_name, sizeof(s.remote_name), "%s", s.pending_name);
                        s.screen = MENU_IR_UNIV_SCREEN_LEARN_WAIT_IR;
                        menu_ir_univ_draw_status_(s.remote_name, "Learn signal", "B:BACK");
                    }
                }
                else poom_ui_keyboard_draw(&s.keyboard);
            }
        }
        else if(s.screen == MENU_IR_UNIV_SCREEN_LEARN_SELECT_BUTTON)
        {
            if(got_button && (button_msg.event == BUTTON_SINGLE_CLICK))
            {
                const uint8_t assign_count = (uint8_t)(sizeof(s_menu_ir_univ_assign_buttons) / sizeof(s_menu_ir_univ_assign_buttons[0]));

                if(button_msg.button == BUTTON_UP)
                {
                    if(s.assign_selected == 0U)
                    {
                        s.assign_selected = (uint8_t)(assign_count - 1U);
                    }
                    else
                    {
                        s.assign_selected--;
                    }
                    menu_ir_univ_draw_assign_list_(s.assign_selected, s.pending_raw != NULL);
                }
                else if(button_msg.button == BUTTON_DOWN)
                {
                    s.assign_selected++;
                    if(s.assign_selected >= assign_count)
                    {
                        s.assign_selected = 0U;
                    }
                    menu_ir_univ_draw_assign_list_(s.assign_selected, s.pending_raw != NULL);
                }
                else if(button_msg.button == BUTTON_A)
                {
                    uint8_t target_button = s_menu_ir_univ_assign_buttons[s.assign_selected];
                    if(menu_ir_univ_save_code_for_button_(target_button, &s.pending_code, s.pending_raw))
                    {
                        const char* name_key = menu_ir_univ_button_name_key_(target_button);
                        if(name_key != NULL) (void)poom_secrets_set_str(name_key, s.pending_name);
                        (void)menu_ir_univ_export_active_profile_(s.remote_name);
                        menu_ir_univ_draw_status_("SAVED", s.pending_name, "B:BACK");
                    }
                    else
                    {
                        menu_ir_univ_draw_status_("SAVE FAIL", " ", "B:BACK");
                        vTaskDelay(pdMS_TO_TICKS(MENU_IR_UNIV_STATUS_HOLD_MS));
                        menu_ir_univ_draw_assign_list_(s.assign_selected, s.pending_raw != NULL);
                        continue;
                    }

                    vTaskDelay(pdMS_TO_TICKS(MENU_IR_UNIV_STATUS_HOLD_MS));
                    s.screen = MENU_IR_UNIV_SCREEN_LEARN_WAIT_IR;
                    menu_ir_univ_draw_status_("LEARN", "Press remote", "B:BACK");
                }
            }
        }
        else if(s.screen == MENU_IR_UNIV_SCREEN_EMULATOR)
        {
            if(got_button && (button_msg.event == BUTTON_SINGLE_CLICK))
            {
                char signal_name[MENU_IR_UNIV_SD_NAME_MAX + 1U];
                const char* button_name = menu_ir_univ_button_label_(button_msg.button);
                menu_ir_univ_send_result_t send_result =
                    menu_ir_univ_send_for_button_(&transmitter, &transmitter_ready, &transmitter_cfg, button_msg.button);

                if(send_result == MENU_IR_UNIV_SEND_OK)
                {
                    menu_ir_univ_load_button_name_(button_msg.button, signal_name, sizeof(signal_name));
                    menu_ir_univ_draw_emulator_(s.remote_name, button_name, signal_name,
                                                s.emulator_mapped_count);
                }
                else if(send_result == MENU_IR_UNIV_SEND_NO_CODE)
                {
                    menu_ir_univ_draw_status_(s.remote_name, "NOT SET", "B HOLD:BACK");
                }
                else if(send_result == MENU_IR_UNIV_SEND_STORE_ERR)
                {
                    menu_ir_univ_draw_status_(s.remote_name, "STORE ERR", "B HOLD:BACK");
                }
                else if(send_result == MENU_IR_UNIV_SEND_BAD_DATA)
                {
                    menu_ir_univ_draw_status_(s.remote_name, "BAD CODE", "B HOLD:BACK");
                }
                else if(send_result == MENU_IR_UNIV_SEND_TX_INIT_FAILED)
                {
                    menu_ir_univ_draw_status_(s.remote_name, "IR TX FAIL", "B HOLD:BACK");
                }
                else
                {
                    menu_ir_univ_draw_status_(s.remote_name, "SEND FAIL", "B HOLD:BACK");
                }
            }
        }
        else if(s.screen == MENU_IR_UNIV_SCREEN_SD_COMMANDS)
        {
            const TickType_t now = xTaskGetTickCount();
            if((s.sd_status != NULL) && ((now - s.sd_status_started) >= pdMS_TO_TICKS(MENU_IR_UNIV_STATUS_HOLD_MS)))
            {
                s.sd_status = NULL;
                s.sd_text_started = now;
            }
            if((now - sd_last_refresh) >= pdMS_TO_TICKS(MENU_IR_UNIV_GRID_REFRESH_MS))
            {
                menu_ir_univ_draw_sd_commands_(&s);
                sd_last_refresh = now;
            }
            if(got_button && (button_msg.event == BUTTON_SINGLE_CLICK))
            {
                if((button_msg.button == BUTTON_UP) || (button_msg.button == BUTTON_DOWN) ||
                   (button_msg.button == BUTTON_LEFT) || (button_msg.button == BUTTON_RIGHT))
                {
                    if(menu_ir_univ_sd_move_(&s, button_msg.button))
                    {
                        menu_ir_univ_draw_sd_commands_(&s);
                    }
                }
                else if(button_msg.button == BUTTON_A)
                {
                    if(s_menu_ir_univ_sd_cmd_count > 0U)
                    {
                        const ir_file_command_t* cmd = &s_menu_ir_univ_sd_cmds[s.sd_selected];

                        if(!transmitter_ready)
                        {
                            esp_err_t err = ir_tx_init(&transmitter, &transmitter_cfg, "ir_sd_tx");
                            if(err != ESP_OK)
                            {
                                s.sd_status = "TX ERROR";
                                s.sd_status_started = xTaskGetTickCount();
                                menu_ir_univ_draw_sd_commands_(&s);
                                continue;
                            }
                            transmitter_ready = true;
                        }

                        esp_err_t send_err = menu_ir_univ_sd_send_(&transmitter, cmd);

                        s.sd_status = (send_err == ESP_OK) ? "SENT" : "TX ERROR";
                        s.sd_status_started = xTaskGetTickCount();
                        menu_ir_univ_draw_sd_commands_(&s);
                    }
                }
            }
        }
    }

    if(receiver_ready)
    {
        (void)ir_rcv_deinit(&receiver);
    }

    if(transmitter_ready)
    {
        (void)ir_tx_deinit(&transmitter);
    }

    free(s.pending_raw);
    free(s_menu_ir_univ_sd_cmds);
    s_menu_ir_univ_sd_cmds = NULL;
    s_menu_ir_univ_sd_cmd_count = 0U;

    menu_ir_univ_exit_();
    s_menu_ir_univ_task = NULL;
    vTaskDelete(NULL);
}

void menu_ir_universal_show(void)
{
    if(s_menu_ir_univ_task != NULL)
    {
        return;
    }

    if(!s_menu_ir_univ_led_owned)
    {
        s_menu_ir_univ_restore_rainbow = poom_led_rainbow_deinit();
        s_menu_ir_univ_led_owned = true;
    }

    if(xTaskCreate(menu_ir_univ_task_,
                   "menu_ir_univ",
                   MENU_IR_UNIV_TASK_STACK_WORDS,
                   NULL,
                   MENU_IR_UNIV_TASK_PRIORITY,
                   &s_menu_ir_univ_task) != pdPASS)
    {
        s_menu_ir_univ_task = NULL;
        if(s_menu_ir_univ_led_owned)
        {
            poom_led_rainbow_init();
            if(s_menu_ir_univ_restore_rainbow)
            {
                (void)poom_led_rainbow_start();
            }
            s_menu_ir_univ_restore_rainbow = false;
            s_menu_ir_univ_led_owned = false;
        }
        menu_ir_univ_draw_status_("Task create", "failed", " ");
        vTaskDelay(pdMS_TO_TICKS(MENU_IR_UNIV_ERROR_HOLD_MS));
        const uint8_t token = 1U;
        (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0U);
    }
}

#endif
