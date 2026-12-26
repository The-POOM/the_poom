// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/** @file menu_ir_aircon.c
 * @brief Aircon discovery and the saved aircon remote screen.
 *
 * Discovery sends one safe state (on, cool, 24 C, fan 1) in every known
 * aircon protocol until the unit responds. A match is saved to the Remote
 * Suite folder as a small Flipper-style header that names the protocol; the
 * remote screen then builds every frame from the state shown on the display.
 * Read my remote shows the bytes the aircon's own remote sends, for comparison.
 */
#include "menu_ir_aircon.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "Arduboy2.h"
#include "button_driver.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "input_events.h"
#include "ir_aircon.h"
#include "ir_rcv.h"
#include "ir_tx.h"
#include "menu_ir_list_view.h"
#include "poom_sbus.h"
#include "poom_ui_keyboard.h"
#include "sd_card.h"

#define AC_SUITE_DIR SD_CARD_PATH "/ir/suite"
#define AC_PROTOCOL_PREFIX "# Aircon protocol: "
#define AC_NAME_SIZE 21U
#define AC_LINE_SIZE 96U
#define AC_RAW_SIZE (sizeof(ir_raw_signal_t) + IR_RAW_MAX_TIMINGS * sizeof(uint32_t))
#define AC_SWEEP_GAP_MS 1500U
#define AC_SLOW_GAP_MS 3000U
#define AC_EXIT_HOLD_MS 1000U
#define AC_PRESS_DOWN 0U
#define AC_PRESS_UP 1U

static void text_at(int16_t x, int16_t y, const char* text)
{
    poom_arduboy_set_cursor(x, y);
    poom_arduboy_print(text);
}

/** Read the protocol id and title from a saved aircon remote. */
static bool read_remote(const char* path, char* id, char* title)
{
    FILE* file = fopen(path, "rb");
    if(!file) return false;
    char line[AC_LINE_SIZE];
    bool marker = false;
    bool found = false;
    if(title) title[0] = '\0';
    for(unsigned row = 0; row < 8U && fgets(line, sizeof(line), file); ++row)
    {
        line[strcspn(line, "\r\n")] = '\0';
        if(row == 0U && strcmp(line, "Filetype: IR signals file") != 0) break;
        if(row == 2U && title && strncmp(line, "# ", 2) == 0)
            snprintf(title, AC_NAME_SIZE, "%.*s", (int)AC_NAME_SIZE - 1, line + 2);
        if(strcmp(line, MENU_IR_AIRCON_MARKER) == 0) marker = true;
        if(strncmp(line, AC_PROTOCOL_PREFIX, sizeof(AC_PROTOCOL_PREFIX) - 1U) == 0)
        {
            snprintf(id, IR_AIRCON_ID_SIZE, "%.*s", (int)IR_AIRCON_ID_SIZE - 1,
                     line + sizeof(AC_PROTOCOL_PREFIX) - 1U);
            found = true;
        }
    }
    fclose(file);
    return marker && found;
}

bool menu_ir_aircon_is_remote(const char* path)
{
    char id[IR_AIRCON_ID_SIZE];
    return path && read_remote(path, id, NULL);
}

#if defined(PIN_NUM_IR_TX)

typedef struct
{
    uint8_t button;
    uint8_t event;
} ac_key_t;

typedef struct
{
    ir_tx_handle_t tx;
    ir_raw_signal_t* raw;
} ac_session_t;

enum
{
    AC_NONE = -1,
    AC_STOPPED = -2,
    AC_TX_ERROR = -3,
};

/* The bus can retain a copy of a callback after unsubscribe, so the queue
 * has static lifetime and is reset on each use. */
static StaticQueue_t s_queue_storage;
static uint8_t s_queue_data[12 * sizeof(ac_key_t)];
static QueueHandle_t s_keys;

static void button_callback(const poom_sbus_msg_t* msg, void* context)
{
    if(!msg || msg->len < sizeof(button_event_msg_t)) return;
    button_event_msg_t event;
    memcpy(&event, msg->data, sizeof(event));
    if(event.event != AC_PRESS_DOWN && event.event != AC_PRESS_UP && event.event != BUTTON_SINGLE_CLICK)
        return;
    const ac_key_t key = {.button = event.button, .event = event.event};
    if(xQueueSend(context, &key, 0) != pdPASS && event.button == BUTTON_B)
    {
        xQueueReset(context);
        (void)xQueueSend(context, &key, 0);
    }
}

static bool input_begin(void)
{
    if(!s_keys) s_keys = xQueueCreateStatic(12, sizeof(ac_key_t), s_queue_data, &s_queue_storage);
    xQueueReset(s_keys);
    return poom_sbus_subscribe_cb("input/button", button_callback, s_keys);
}

static void input_end(void)
{
    poom_sbus_unsubscribe_cb("input/button", button_callback, s_keys);
}

/** Wait for a complete click (press then single-click event) and return its button. */
static uint8_t next_click(void)
{
    uint32_t armed = 0U;
    xQueueReset(s_keys);
    while(true)
    {
        ac_key_t key;
        if(xQueueReceive(s_keys, &key, portMAX_DELAY) != pdPASS || key.button > BUTTON_DOWN) continue;
        if(key.event == AC_PRESS_DOWN) armed |= 1U << key.button;
        else if(key.event == BUTTON_SINGLE_CLICK && (armed & (1U << key.button))) return key.button;
    }
}

/** Wait for the next press; used by the on-screen keyboard. */
static uint8_t next_press(void)
{
    ac_key_t key;
    do { xQueueReceive(s_keys, &key, portMAX_DELAY); } while(key.event != AC_PRESS_DOWN);
    return key.button;
}

static const char* array_label(const void* context, unsigned index)
{
    return ((const char* const*)context)[index];
}

/** Standard IR list; return the selected index or -1 on B. */
static int pick(const char* title, const char* const* labels, unsigned count, unsigned selected)
{
    if(!labels || count == 0U || selected >= count) return -1;
    unsigned first = selected >= MENU_IR_LIST_ROWS ? selected - MENU_IR_LIST_ROWS + 1U : 0U;
    uint32_t armed = 0U;
    TickType_t selection_tick = xTaskGetTickCount();
    xQueueReset(s_keys);
    while(true)
    {
        if(selected < first) first = selected;
        else if(selected - first >= MENU_IR_LIST_ROWS) first = selected - MENU_IR_LIST_ROWS + 1U;
        const uint32_t elapsed = (uint32_t)(xTaskGetTickCount() - selection_tick) * portTICK_PERIOD_MS;
        menu_ir_list_draw(title, count, selected, first, MENU_IR_LIST_ROWS, elapsed, array_label, labels);
        ac_key_t key;
        if(xQueueReceive(s_keys, &key, pdMS_TO_TICKS(MENU_IR_LIST_SCROLL_STEP_MS)) != pdPASS) continue;
        if(key.button > BUTTON_DOWN) continue;
        if(key.event == AC_PRESS_DOWN)
        {
            armed |= 1U << key.button;
            continue;
        }
        if(key.event != BUTTON_SINGLE_CLICK || !(armed & (1U << key.button))) continue;
        armed &= ~(1U << key.button);
        switch(key.button)
        {
            case BUTTON_UP:
                if(selected > 0U) { --selected; selection_tick = xTaskGetTickCount(); }
                break;
            case BUTTON_DOWN:
                if(selected + 1U < count) { ++selected; selection_tick = xTaskGetTickCount(); }
                break;
            case BUTTON_RIGHT:
            case BUTTON_A: xQueueReset(s_keys); return (int)selected;
            case BUTTON_B: xQueueReset(s_keys); return -1;
            default: break;
        }
    }
}

/** Show a three-line screen and return BUTTON_A or BUTTON_B. */
static uint8_t prompt(const char* title, const char* first, const char* second, const char* footer)
{
    menu_ir_list_header(title);
    text_at(0, 18, first);
    text_at(0, 30, second);
    text_at(0, 56, footer);
    poom_arduboy_display();
    uint8_t key;
    do { key = next_click(); } while(key != BUTTON_A && key != BUTTON_B);
    return key;
}

static esp_err_t send_state(ac_session_t* session, unsigned protocol, const ir_aircon_state_t* state)
{
    esp_err_t err = ir_aircon_build(protocol, state, session->raw);
    if(err == ESP_OK) err = ir_tx_send_raw(&session->tx, session->raw, ir_raw_signal_size(session->raw));
    return err;
}

/* ---- remote screen ---------------------------------------------------- */

enum { FOCUS_MODE, FOCUS_TEMP, FOCUS_FAN, FOCUS_VANE, FOCUS_SIDE, FOCUS_COUNT };

static const char* const s_mode_names[IR_AIRCON_MODE_COUNT] = {"COOL", "HEAT", "DRY", "FAN"};
static const char* const s_vane_names[IR_AIRCON_VANE_COUNT] = {
    "AUTO", "SWING", "FIXED", "TOP", "HIGH", "MIDDLE", "LOW", "BOTTOM",
};
static const char* const s_side_names[IR_AIRCON_SIDE_COUNT] = {
    "AUTO", "SWING", "FIXED", "FAR L", "LEFT", "MIDDLE", "RIGHT", "FAR R", "WIDE", "3D",
};

/** Count the airflow settings a protocol can send in one direction. */
static unsigned airflow_options(unsigned protocol, bool side)
{
    unsigned count = 0;
    const unsigned total = side ? IR_AIRCON_SIDE_COUNT : IR_AIRCON_VANE_COUNT;
    for(unsigned value = 0; value < total; ++value)
        if(side ? ir_aircon_side_supported(protocol, (uint8_t)value) : ir_aircon_vane_supported(protocol, (uint8_t)value))
            ++count;
    return count;
}

/** Airflow fields only show when the brand offers a choice. */
static bool focus_visible(unsigned protocol, unsigned focus)
{
    if(focus == FOCUS_VANE) return airflow_options(protocol, false) > 1U;
    if(focus == FOCUS_SIDE) return airflow_options(protocol, true) > 1U;
    return focus < FOCUS_COUNT;
}

static unsigned next_focus(unsigned protocol, unsigned focus, bool forward)
{
    do
    {
        focus = (focus + (forward ? 1U : FOCUS_COUNT - 1U)) % FOCUS_COUNT;
    } while(!focus_visible(protocol, focus));
    return focus;
}

/** Small two-headed arrow: up/down when `vertical`, otherwise left/right. */
static void draw_airflow_icon(int16_t x, int16_t y, bool vertical)
{
    if(vertical)
    {
        poom_arduboy_draw_line(x + 2, y, x + 2, y + 6, WHITE);
        poom_arduboy_draw_line(x, y + 2, x + 2, y, WHITE);
        poom_arduboy_draw_line(x + 4, y + 2, x + 2, y, WHITE);
        poom_arduboy_draw_line(x, y + 4, x + 2, y + 6, WHITE);
        poom_arduboy_draw_line(x + 4, y + 4, x + 2, y + 6, WHITE);
    }
    else
    {
        poom_arduboy_draw_line(x, y + 3, x + 6, y + 3, WHITE);
        poom_arduboy_draw_line(x, y + 3, x + 2, y + 1, WHITE);
        poom_arduboy_draw_line(x, y + 3, x + 2, y + 5, WHITE);
        poom_arduboy_draw_line(x + 6, y + 3, x + 4, y + 1, WHITE);
        poom_arduboy_draw_line(x + 6, y + 3, x + 4, y + 5, WHITE);
    }
}

static void draw_mode_icon(uint8_t mode, int16_t cx, int16_t cy)
{
    switch(mode)
    {
        case IR_AIRCON_MODE_HEAT:
            poom_arduboy_draw_circle(cx, cy, 3, WHITE);
            poom_arduboy_draw_line(cx, cy - 5, cx, cy - 7, WHITE);
            poom_arduboy_draw_line(cx, cy + 5, cx, cy + 7, WHITE);
            poom_arduboy_draw_line(cx - 5, cy, cx - 7, cy, WHITE);
            poom_arduboy_draw_line(cx + 5, cy, cx + 7, cy, WHITE);
            poom_arduboy_draw_line(cx - 4, cy - 4, cx - 5, cy - 5, WHITE);
            poom_arduboy_draw_line(cx + 4, cy - 4, cx + 5, cy - 5, WHITE);
            poom_arduboy_draw_line(cx - 4, cy + 4, cx - 5, cy + 5, WHITE);
            poom_arduboy_draw_line(cx + 4, cy + 4, cx + 5, cy + 5, WHITE);
            break;
        case IR_AIRCON_MODE_DRY:
            poom_arduboy_draw_circle(cx, cy + 2, 4, WHITE);
            poom_arduboy_draw_line(cx, cy - 7, cx - 4, cy + 1, WHITE);
            poom_arduboy_draw_line(cx, cy - 7, cx + 4, cy + 1, WHITE);
            break;
        case IR_AIRCON_MODE_FAN:
            poom_arduboy_fill_triangle(cx, cy, cx - 2, cy - 7, cx + 3, cy - 6, WHITE);
            poom_arduboy_fill_triangle(cx, cy, cx + 7, cy + 1, cx + 3, cy + 6, WHITE);
            poom_arduboy_fill_triangle(cx, cy, cx - 4, cy + 6, cx - 7, cy + 1, WHITE);
            poom_arduboy_draw_circle(cx, cy, 1, WHITE);
            break;
        default:
            poom_arduboy_draw_line(cx, cy - 7, cx, cy + 7, WHITE);
            poom_arduboy_draw_line(cx - 6, cy - 4, cx + 6, cy + 4, WHITE);
            poom_arduboy_draw_line(cx - 6, cy + 4, cx + 6, cy - 4, WHITE);
            poom_arduboy_draw_line(cx - 2, cy - 7, cx, cy - 5, WHITE);
            poom_arduboy_draw_line(cx + 2, cy - 7, cx, cy - 5, WHITE);
            poom_arduboy_draw_line(cx - 2, cy + 7, cx, cy + 5, WHITE);
            poom_arduboy_draw_line(cx + 2, cy + 7, cx, cy + 5, WHITE);
            break;
    }
}

static void draw_remote(unsigned protocol, const char* title, const ir_aircon_state_t* state, unsigned focus,
                        const char* status)
{
    char heading[AC_NAME_SIZE];
    snprintf(heading, sizeof(heading), "%s", title);
    menu_ir_list_header(heading);

    /* Mode: icon over its name. */
    draw_mode_icon(state->mode, 19, 22);
    const char* mode = s_mode_names[state->mode < IR_AIRCON_MODE_COUNT ? state->mode : 0];
    text_at((int16_t)(19 - (int16_t)strlen(mode) * 3), 35, mode);

    /* Temperature: large digits with a small degree sign. */
    char temp[4];
    snprintf(temp, sizeof(temp), "%u", (unsigned)state->temp);
    poom_arduboy_set_text_size(3);
    text_at(42, 16, temp);
    poom_arduboy_set_text_size(1);
    poom_arduboy_draw_circle(81, 17, 1, WHITE);
    text_at(84, 16, "C");

    /* Fan: one bar per speed, rising in height, filled up to the level. */
    const unsigned levels = ir_aircon_protocol_fan_levels(protocol);
    const int16_t step = levels <= 3U ? 9 : (levels == 4U ? 8 : 7);
    const int16_t left = (int16_t)(92 + (36 - ((int16_t)levels * step - 3)) / 2);
    for(unsigned bar = 0; bar < levels; ++bar)
    {
        const int16_t x = (int16_t)(left + (int16_t)bar * step);
        const int16_t height = (int16_t)(18 * (bar + 1U) / levels);
        const int16_t y = (int16_t)(32 - height);
        if(state->fan != IR_AIRCON_FAN_AUTO && bar < state->fan)
            poom_arduboy_fill_rect(x, y, step - 3, height, WHITE);
        else
            poom_arduboy_draw_rect(x, y, step - 3, height, WHITE);
    }
    text_at(state->fan == IR_AIRCON_FAN_AUTO ? 98 : 101, 35,
            state->fan == IR_AIRCON_FAN_AUTO ? "AUTO" : "FAN");

    /* Airflow: up/down on the left, left/right on the right. */
    if(focus_visible(protocol, FOCUS_VANE))
    {
        draw_airflow_icon(3, 46, true);
        text_at(11, 46, s_vane_names[state->vane < IR_AIRCON_VANE_COUNT ? state->vane : 0]);
    }
    if(focus_visible(protocol, FOCUS_SIDE))
    {
        draw_airflow_icon(67, 46, false);
        text_at(77, 46, s_side_names[state->side < IR_AIRCON_SIDE_COUNT ? state->side : 0]);
    }

    static const int16_t boxes[FOCUS_COUNT][4] = {
        {0, 13, 38, 31}, {38, 13, 54, 31}, {92, 13, 36, 31}, {0, 44, 64, 11}, {64, 44, 64, 11},
    };
    poom_arduboy_draw_rect(boxes[focus][0], boxes[focus][1], boxes[focus][2], boxes[focus][3], WHITE);

    text_at(0, 56, "A:SEND B:OFF");
    if(status) text_at((int16_t)(128 - 6 * (int16_t)strlen(status)), 56, status);
    poom_arduboy_display();
}

/** Step to the next airflow setting the protocol supports, wrapping round. */
static uint8_t next_airflow(unsigned protocol, bool side, uint8_t value, bool up)
{
    const unsigned total = side ? IR_AIRCON_SIDE_COUNT : IR_AIRCON_VANE_COUNT;
    for(unsigned tries = 0; tries < total; ++tries)
    {
        value = (uint8_t)((value + (up ? 1U : total - 1U)) % total);
        if(side ? ir_aircon_side_supported(protocol, value) : ir_aircon_vane_supported(protocol, value)) break;
    }
    return value;
}

static void adjust(unsigned protocol, ir_aircon_state_t* state, unsigned focus, bool up, uint8_t min_temp)
{
    switch(focus)
    {
        case FOCUS_MODE:
            state->mode = (uint8_t)((state->mode + (up ? 1U : IR_AIRCON_MODE_COUNT - 1U)) % IR_AIRCON_MODE_COUNT);
            break;
        case FOCUS_TEMP:
            if(up && state->temp < IR_AIRCON_MAX_TEMP) ++state->temp;
            if(!up && state->temp > min_temp) --state->temp;
            break;
        case FOCUS_VANE: state->vane = next_airflow(protocol, false, state->vane, up); break;
        case FOCUS_SIDE: state->side = next_airflow(protocol, true, state->side, up); break;
        default:
        {
            /* Order: 1 .. top speed, then AUTO. Up raises the speed, down lowers it. */
            const unsigned levels = ir_aircon_protocol_fan_levels(protocol);
            unsigned position = state->fan == IR_AIRCON_FAN_AUTO ? levels : state->fan - 1U;
            if(position > levels) position = levels;
            if(up && position < levels) ++position;
            if(!up && position > 0U) --position;
            state->fan = position == levels ? IR_AIRCON_FAN_AUTO : (uint8_t)(position + 1U);
            break;
        }
    }
}

/** Run the remote screen until B is held. */
static void remote_screen(ac_session_t* session, unsigned protocol, const char* title)
{
    ir_aircon_state_t state = ir_aircon_protocol_start_state(protocol);
    const uint8_t min_temp = ir_aircon_protocol_min_temp(protocol);
    if(state.temp < min_temp) state.temp = min_temp;
    unsigned focus = FOCUS_TEMP;
    const char* status = NULL;
    bool b_down = false;
    TickType_t b_started = 0;
    const TickType_t hold = pdMS_TO_TICKS(AC_EXIT_HOLD_MS);
    xQueueReset(s_keys);
    while(true)
    {
        draw_remote(protocol, title, &state, focus, status);
        TickType_t wait = portMAX_DELAY;
        if(b_down)
        {
            const TickType_t elapsed = xTaskGetTickCount() - b_started;
            if(elapsed >= hold) break;
            wait = hold - elapsed;
        }
        ac_key_t key;
        if(xQueueReceive(s_keys, &key, wait) != pdPASS)
        {
            if(b_down) break;
            continue;
        }
        if(key.button == BUTTON_B)
        {
            if(key.event == AC_PRESS_DOWN)
            {
                b_down = true;
                b_started = xTaskGetTickCount();
            }
            else if(key.event == AC_PRESS_UP && b_down)
            {
                b_down = false;
                if(xTaskGetTickCount() - b_started >= hold) break;
                ir_aircon_state_t off = state;
                off.power = false;
                status = send_state(session, protocol, &off) == ESP_OK ? "OFF" : "FAILED";
            }
            continue;
        }
        if(key.event != AC_PRESS_DOWN) continue;
        switch(key.button)
        {
            case BUTTON_LEFT: focus = next_focus(protocol, focus, false); break;
            case BUTTON_RIGHT: focus = next_focus(protocol, focus, true); break;
            case BUTTON_UP:
            case BUTTON_DOWN:
                adjust(protocol, &state, focus, key.button == BUTTON_UP, min_temp);
                status = "CHANGED";
                break;
            case BUTTON_A:
                state.power = true;
                status = send_state(session, protocol, &state) == ESP_OK ? "SENT" : "FAILED";
                break;
            default: break;
        }
    }
    xQueueReset(s_keys);
}

static bool session_begin(ac_session_t* session)
{
    session->raw = malloc(AC_RAW_SIZE);
    if(!session->raw) return false;
    ir_tx_config_t config = ir_tx_default_config();
    config.gpio = PIN_NUM_IR_TX;
    if(ir_tx_init(&session->tx, &config, "ir_aircon") == ESP_OK) return true;
    free(session->raw);
    session->raw = NULL;
    return false;
}

static void session_end(ac_session_t* session)
{
    ir_tx_deinit(&session->tx);
    free(session->raw);
    session->raw = NULL;
}

void menu_ir_aircon_open(const char* path, const char* title)
{
    char id[IR_AIRCON_ID_SIZE];
    char saved_title[AC_NAME_SIZE];
    if(!input_begin()) return;
    const int protocol = read_remote(path, id, saved_title) ? ir_aircon_protocol_find(id) : -1;
    ac_session_t session = {0};
    if(protocol < 0)
        prompt("AIRCON REMOTE", "Unknown aircon type", "Update the firmware", "A:OK        B:BACK");
    else if(!session_begin(&session))
        prompt("AIRCON REMOTE", "IR transmitter busy", "", "A:OK        B:BACK");
    else
    {
        remote_screen(&session, (unsigned)protocol, saved_title[0] ? saved_title : title);
        session_end(&session);
    }
    input_end();
}

/* ---- discovery -------------------------------------------------------- */

/** Send one protocol on request and ask whether the unit responded.
 * @return 1 for yes, 0 for no, AC_STOPPED on cancel, AC_TX_ERROR on failure. */
static int verify(ac_session_t* session, unsigned protocol)
{
    static const char* const answers[] = {"YES", "REPEAT", "NO"};
    const ir_aircon_state_t state = ir_aircon_protocol_start_state(protocol);
    char title[AC_NAME_SIZE];
    snprintf(title, sizeof(title), "TEST %s", ir_aircon_protocol_name(protocol));
    while(true)
    {
        if(prompt(title, "Sends COOL 24C FAN 1", "Watch the aircon", "A:SEND       B:SKIP") == BUTTON_B)
            return 0;
        do
        {
            if(send_state(session, protocol, &state) != ESP_OK) return AC_TX_ERROR;
            const int answer = pick("DID AIRCON RESPOND?", answers, 3, 1);
            if(answer < 0) return AC_STOPPED;
            if(answer == 0) return 1;
            if(answer == 2) return 0;
        } while(true);
    }
}

static void draw_sweep(unsigned index, unsigned count, const char* hint)
{
    char text[24];
    menu_ir_list_header("AIRCON SWEEP");
    snprintf(text, sizeof(text), "Brand: %s", ir_aircon_protocol_name(index));
    text_at(0, 14, text);
    snprintf(text, sizeof(text), "Testing %u/%u", index + 1U, count);
    text_at(0, 25, text);
    text_at(0, 35, hint);
    poom_arduboy_draw_rect(0, 45, 128, 7, WHITE);
    poom_arduboy_fill_rect(1, 46, (int16_t)(126U * (index + 1U) / count), 5, WHITE);
    text_at(0, 56, "A:HIT         B:STOP");
    poom_arduboy_display();
}

/** Return BUTTON_A, BUTTON_B or UINT8_MAX if no press arrived in time. */
static uint8_t wait_press(TickType_t timeout)
{
    const TickType_t start = xTaskGetTickCount();
    while(true)
    {
        const TickType_t elapsed = xTaskGetTickCount() - start;
        if(elapsed >= timeout) return UINT8_MAX;
        ac_key_t key;
        if(xQueueReceive(s_keys, &key, timeout - elapsed) != pdPASS) return UINT8_MAX;
        if(key.event == AC_PRESS_DOWN && (key.button == BUTTON_A || key.button == BUTTON_B))
            return key.button;
    }
}

/** Send every protocol in turn. A press of A tests the last two one by one. */
static int sweep(ac_session_t* session, uint32_t gap_ms)
{
    const unsigned count = ir_aircon_protocol_count();
    xQueueReset(s_keys);
    for(unsigned index = 0; index < count; ++index)
    {
        draw_sweep(index, count, "Beep or turn on? A");
        const ir_aircon_state_t state = ir_aircon_protocol_start_state(index);
        if(send_state(session, index, &state) != ESP_OK) return AC_TX_ERROR;
        const uint8_t key = wait_press(pdMS_TO_TICKS(gap_ms));
        if(key == BUTTON_B) return AC_STOPPED;
        if(key != BUTTON_A) continue;
        for(unsigned back = 0; back < 2U && back <= index; ++back)
        {
            const int result = verify(session, index - back);
            if(result == 1) return (int)(index - back);
            if(result < 0) return result;
        }
        xQueueReset(s_keys);
    }
    return AC_NONE;
}

static int pick_brand(ac_session_t* session)
{
    const unsigned count = ir_aircon_protocol_count();
    const char* names[16];
    for(unsigned i = 0; i < count && i < 16U; ++i) names[i] = ir_aircon_protocol_name(i);
    unsigned selected = 0;
    while(true)
    {
        const int brand = pick("PICK AIRCON BRAND", names, count < 16U ? count : 16U, selected);
        if(brand < 0) return AC_STOPPED;
        selected = (unsigned)brand;
        const int result = verify(session, (unsigned)brand);
        if(result == 1) return brand;
        if(result < 0) return result;
    }
}

/** Write a saved aircon remote into the Remote Suite folder. */
static bool save_remote(const char* name, unsigned protocol)
{
    char filename[AC_NAME_SIZE];
    char title[AC_NAME_SIZE];
    unsigned i;
    for(i = 0; name[i] && i + 1U < sizeof(filename); ++i)
    {
        const unsigned char c = (unsigned char)name[i];
        filename[i] = isalnum(c) || c == '_' || c == '-' ? (char)c : '_';
        title[i] = isprint(c) ? (char)c : '_';
    }
    filename[i] = '\0';
    title[i] = '\0';
    if(!i || sd_card_create_dir("/ir/suite") != ESP_OK) return false;

    char path[sizeof(AC_SUITE_DIR) + sizeof(filename) + 4U];
    char temp[sizeof(path)];
    snprintf(path, sizeof(path), AC_SUITE_DIR "/%s.ir", filename);
    snprintf(temp, sizeof(temp), AC_SUITE_DIR "/%s.tmp", filename);
    struct stat info;
    if(stat(path, &info) == 0) return false;
    unlink(temp);
    const int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if(fd < 0) return false;
    FILE* out = fdopen(fd, "wb");
    if(!out)
    {
        close(fd);
        unlink(temp);
        return false;
    }
    bool ok = fprintf(out, "Filetype: IR signals file\nVersion: 1\n# %s\n" MENU_IR_AIRCON_MARKER "\n"
                      AC_PROTOCOL_PREFIX "%s\n", title, ir_aircon_protocol_id(protocol)) > 0;
    if(fclose(out) != 0) ok = false;
    if(ok && rename(temp, path) == 0) return true;
    unlink(temp);
    return false;
}

static void save_match(ac_session_t* session, unsigned protocol)
{
    char line[24];
    snprintf(line, sizeof(line), "Brand: %s", ir_aircon_protocol_name(protocol));
    if(prompt("AIRCON FOUND", line, "Save as a remote?", "A:SAVE       B:BACK") == BUTTON_B) return;

    char name[AC_NAME_SIZE];
    snprintf(name, sizeof(name), "%s", ir_aircon_protocol_name(protocol));
    poom_ui_keyboard_t keyboard;
    poom_ui_keyboard_init(&keyboard, name, sizeof(name), "REMOTE NAME");
    xQueueReset(s_keys);
    while(true)
    {
        poom_ui_keyboard_draw(&keyboard);
        const uint8_t key = next_press();
        if(key == BUTTON_B) return;
        if(poom_ui_keyboard_handle_button(&keyboard, key) != POOM_UI_KEYBOARD_ACTION_ACCEPT || !*name) continue;
        if(save_remote(name, protocol)) break;
        if(prompt("SAVE FAILED", "Name used or SD error", "Try another name", "A:OK        B:BACK") == BUTTON_B)
            return;
        xQueueReset(s_keys);
    }
    static const char* const done[] = {"Open remote", "Done"};
    if(pick("REMOTE SAVED", done, 2, 0) == 0) remote_screen(session, protocol, name);
}

/* ---- read my remote ---------------------------------------------------- */
/*
 * Captures one press of the aircon's own remote and shows its bytes, so a
 * brand that half-works (for example a lamp that stays off) can be compared
 * with what the POOM sends. Each read is also appended to AC_READ_LOG.
 */
#if defined(PIN_NUM_IR_RX)

#define AC_READ_LOG SD_CARD_PATH "/ir/aircon_reads.txt"
#define AC_READ_LINES 40U
#define AC_READ_COLUMNS 22U
#define AC_READ_ROWS 5U
#define AC_READ_LONG_US 2500U /* Longer marks or spaces start a new block. */
#define AC_READ_ONE_US 800U   /* Longer spaces after a short mark are a 1. */

typedef struct
{
    char lines[AC_READ_LINES][AC_READ_COLUMNS];
    unsigned count;
} ac_read_text_t;

static void read_add_line(ac_read_text_t* text, const char* line)
{
    if(text->count < AC_READ_LINES) snprintf(text->lines[text->count++], AC_READ_COLUMNS, "%s", line);
}

/** Name the remotes we can already tell apart by their fixed opening bytes. */
static const char* read_guess(const uint8_t* bytes, unsigned length)
{
    if(length >= 4U && bytes[0] == 0x52 && bytes[1] == 0xAE && bytes[2] == 0xC3)
    {
        if(bytes[3] == 0x1A) return "Mitsu Heavy";
        if(bytes[3] == 0x26) return "Mitsu Heavy 2";
    }
    return NULL;
}

static void read_add_block(ac_read_text_t* text, const uint8_t* bytes, unsigned bits)
{
    if(bits < 8U) return;
    const unsigned length = (bits + 7U) / 8U;
    char line[40];
    const char* guess = read_guess(bytes, length);
    if(guess) snprintf(line, sizeof(line), "%s %ub", guess, bits);
    else snprintf(line, sizeof(line), "%u bits", bits);
    read_add_line(text, line);
    for(unsigned i = 0; i < length; i += 6U)
    {
        unsigned used = 0;
        for(unsigned j = i; j < length && j < i + 6U; ++j)
            used += (unsigned)snprintf(line + used, sizeof(line) - used, j == i ? "%02X" : " %02X", bytes[j]);
        read_add_line(text, line);
    }
}

/** Turn RAW timings into hex bytes, least significant bit first, one block per header. */
static void read_decode(const ir_raw_signal_t* raw, ac_read_text_t* text)
{
    uint8_t bytes[64];
    unsigned bits = 0;
    memset(bytes, 0, sizeof(bytes));
    text->count = 0;
    for(size_t i = 0; i + 1U < raw->count; i += 2U)
    {
        const uint32_t mark = raw->timings_us[i];
        const uint32_t space = raw->timings_us[i + 1U];
        if(mark >= AC_READ_LONG_US || space >= AC_READ_LONG_US)
        {
            read_add_block(text, bytes, bits);
            bits = 0;
            memset(bytes, 0, sizeof(bytes));
            continue;
        }
        if(bits < sizeof(bytes) * 8U)
        {
            if(space > AC_READ_ONE_US) bytes[bits / 8U] |= (uint8_t)(1U << (bits % 8U));
            ++bits;
        }
    }
    read_add_block(text, bytes, bits);
    if(text->count == 0U) read_add_line(text, "No data bits found");
}

static bool read_save(const ac_read_text_t* text, const ir_raw_signal_t* raw)
{
    sd_card_begin();
    if(sd_card_is_not_mounted() && sd_card_mount() != ESP_OK) return false;
    if(sd_card_create_dir("/ir") != ESP_OK) return false;
    FILE* file = fopen(AC_READ_LOG, "a");
    if(!file) return false;
    fprintf(file, "# Aircon remote read\n");
    for(unsigned i = 0; i < text->count; ++i) fprintf(file, "%s\n", text->lines[i]);
    fprintf(file, "raw:");
    for(size_t i = 0; i < raw->count; ++i) fprintf(file, " %lu", (unsigned long)raw->timings_us[i]);
    fprintf(file, "\n\n");
    return fclose(file) == 0;
}

static void read_draw(const ac_read_text_t* text, unsigned top, bool saved)
{
    menu_ir_list_header(saved ? "REMOTE READ: SAVED" : "REMOTE READ");
    for(unsigned row = 0; row < AC_READ_ROWS && top + row < text->count; ++row)
        text_at(0, (int16_t)(13 + row * 9), text->lines[top + row]);
    text_at(0, 56, text->count > AC_READ_ROWS ? "A:AGAIN B:BACK UP/DN" : "A:AGAIN B:BACK");
    poom_arduboy_display();
}

/** Show one read until A (read again) or B (back). Return true for A. */
static bool read_show(const ac_read_text_t* text, bool saved)
{
    unsigned top = 0;
    while(true)
    {
        read_draw(text, top, saved);
        const uint8_t key = next_press();
        if(key == BUTTON_A) return true;
        if(key == BUTTON_B) return false;
        if(key == BUTTON_DOWN && top + AC_READ_ROWS < text->count) ++top;
        if(key == BUTTON_UP && top > 0U) --top;
    }
}

static void read_my_remote(void)
{
    /* Only held while this screen is open; PSRAM is enough for display text. */
    ac_read_text_t* text = heap_caps_calloc(1, sizeof(*text), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!text) text = heap_caps_calloc(1, sizeof(*text), MALLOC_CAP_8BIT);
    if(!text)
    {
        prompt("READ MY REMOTE", "Not enough memory", "", "A:OK        B:BACK");
        return;
    }
    ir_rcv_config_t config = ir_rcv_default_config();
    config.gpio = PIN_NUM_IR_RX;
    config.clk_hz = 500000U;
    config.pulse_max_ns = 60000000U;
    config.buffer_symbols = IR_RAW_MAX_TIMINGS / 2U + 1U;
    while(true)
    {
        ir_rcv_handle_t receiver = {0};
        if(ir_rcv_init(&receiver, &config, "ir_aircon_rx") != ESP_OK) break;
        if(ir_rcv_start(&receiver, &config) != ESP_OK)
        {
            ir_rcv_deinit(&receiver);
            break;
        }
        menu_ir_list_header("READ MY REMOTE");
        text_at(0, 16, "Aim your aircon's");
        text_at(0, 26, "remote at the POOM");
        text_at(0, 36, "and press ON");
        text_at(0, 56, "B:BACK");
        poom_arduboy_display();
        xQueueReset(s_keys);
        ir_raw_signal_t* raw = NULL;
        bool stop = false;
        while(!raw && !stop)
        {
            rmt_rx_done_event_data_t rx = {0};
            if(ir_rcv_wait(&receiver, &rx, 200U))
            {
                /* A short burst is noise or a partial press; keep listening. */
                if(rx.num_symbols < 20U ||
                   ir_raw_signal_from_capture(rx.received_symbols, rx.num_symbols, receiver.buffer_symbols,
                                              config.clk_hz, &raw) != ESP_OK)
                {
                    raw = NULL;
                    if(ir_rcv_start(&receiver, &config) != ESP_OK) stop = true;
                }
            }
            ac_key_t key;
            while(xQueueReceive(s_keys, &key, 0) == pdPASS)
                if(key.button == BUTTON_B && key.event == AC_PRESS_DOWN) stop = true;
        }
        ir_rcv_deinit(&receiver);
        if(!raw) break;
        read_decode(raw, text);
        const bool saved = read_save(text, raw);
        free(raw);
        if(!read_show(text, saved)) break;
    }
    heap_caps_free(text);
    xQueueReset(s_keys);
}

#else

static void read_my_remote(void)
{
    prompt("READ MY REMOTE", "No IR receiver", "", "A:OK        B:BACK");
}

#endif

void menu_ir_aircon_discover(void)
{
    if(!input_begin()) return;
    ac_session_t session = {0};
    if(!session_begin(&session))
    {
        prompt("AIRCON DISCOVERY", "IR transmitter busy", "", "A:OK        B:BACK");
        input_end();
        return;
    }
    static const char* const options[] = {"Sweep all brands", "Pick my brand", "Read my remote"};
    static const char* const retry[] = {"SLOW RETRY", "RESTART", "PICK MY BRAND"};
    unsigned selected = 0;
    while(true)
    {
        const int choice = pick("AIRCON DISCOVERY", options, 3, selected);
        if(choice < 0) break;
        selected = (unsigned)choice;
        if(choice == 2)
        {
            read_my_remote();
            continue;
        }
        int found = AC_STOPPED;
        if(choice == 1) found = pick_brand(&session);
        else if(prompt("AIRCON DISCOVERY", "Point POOM at aircon", "Sends COOL 24C FAN 1",
                       "A:START      B:BACK") == BUTTON_A)
        {
            uint32_t gap = AC_SWEEP_GAP_MS;
            while(true)
            {
                found = sweep(&session, gap);
                if(found != AC_NONE) break;
                const int action = pick("NO AIRCON MATCH", retry, 3, 0);
                if(action < 0) { found = AC_STOPPED; break; }
                if(action == 2) { found = pick_brand(&session); break; }
                gap = action == 0 ? AC_SLOW_GAP_MS : AC_SWEEP_GAP_MS;
            }
        }
        if(found == AC_TX_ERROR)
            prompt("AIRCON DISCOVERY", "IR transmission fail", "", "A:OK        B:BACK");
        else if(found >= 0)
            save_match(&session, (unsigned)found);
    }
    session_end(&session);
    input_end();
}

#else

void menu_ir_aircon_discover(void)
{
}

void menu_ir_aircon_open(const char* path, const char* title)
{
    (void)path;
    (void)title;
}

#endif
