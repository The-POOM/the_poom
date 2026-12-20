// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/** @file menu_ir_aircon.c
 * @brief Aircon discovery and the saved aircon remote screen.
 *
 * Discovery sends one safe state (on, cool, 24 C, fan 1) in every known
 * aircon protocol until the unit responds. A match is saved to the Remote
 * Suite folder as a small Flipper-style header that names the protocol; the
 * remote screen then builds every frame from the state shown on the display.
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
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "input_events.h"
#include "ir_aircon.h"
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

enum { FOCUS_MODE, FOCUS_TEMP, FOCUS_FAN, FOCUS_COUNT };

static const char* const s_mode_names[IR_AIRCON_MODE_COUNT] = {"COOL", "HEAT", "DRY", "FAN"};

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

static void draw_remote(const char* title, const ir_aircon_state_t* state, unsigned focus, const char* status)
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

    /* Fan: three bars of rising height, filled up to the level. */
    for(unsigned bar = 0; bar < 3U; ++bar)
    {
        const int16_t x = (int16_t)(97 + bar * 9);
        const int16_t height = (int16_t)(6 + bar * 6);
        const int16_t y = (int16_t)(32 - height);
        if(state->fan != IR_AIRCON_FAN_AUTO && bar < state->fan)
            poom_arduboy_fill_rect(x, y, 6, height, WHITE);
        else
            poom_arduboy_draw_rect(x, y, 6, height, WHITE);
    }
    text_at(state->fan == IR_AIRCON_FAN_AUTO ? 97 : 100, 35,
            state->fan == IR_AIRCON_FAN_AUTO ? "AUTO" : "FAN");

    static const int16_t boxes[FOCUS_COUNT][2] = {{0, 38}, {38, 54}, {92, 36}};
    poom_arduboy_draw_rect(boxes[focus][0], 13, boxes[focus][1], 32, WHITE);

    text_at(0, 47, "A:SEND B:OFF");
    if(status) text_at((int16_t)(128 - 6 * (int16_t)strlen(status)), 47, status);
    text_at(0, 56, "HOLD B:EXIT");
    poom_arduboy_display();
}

static void adjust(ir_aircon_state_t* state, unsigned focus, bool up, uint8_t min_temp)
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
        default:
        {
            /* Order: 1, 2, 3, AUTO. Up raises the speed, down lowers it. */
            static const uint8_t order[] = {IR_AIRCON_FAN_1, IR_AIRCON_FAN_2, IR_AIRCON_FAN_3, IR_AIRCON_FAN_AUTO};
            unsigned position = 0;
            while(position + 1U < sizeof(order) && order[position] != state->fan) ++position;
            if(up && position + 1U < sizeof(order)) ++position;
            if(!up && position > 0U) --position;
            state->fan = order[position];
            break;
        }
    }
}

/** Run the remote screen until B is held. */
static void remote_screen(ac_session_t* session, unsigned protocol, const char* title)
{
    ir_aircon_state_t state = ir_aircon_safe_state();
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
        draw_remote(title, &state, focus, status);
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
            case BUTTON_LEFT: focus = (focus + FOCUS_COUNT - 1U) % FOCUS_COUNT; break;
            case BUTTON_RIGHT: focus = (focus + 1U) % FOCUS_COUNT; break;
            case BUTTON_UP:
            case BUTTON_DOWN:
                adjust(&state, focus, key.button == BUTTON_UP, min_temp);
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
    const ir_aircon_state_t state = ir_aircon_safe_state();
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
    const ir_aircon_state_t state = ir_aircon_safe_state();
    xQueueReset(s_keys);
    for(unsigned index = 0; index < count; ++index)
    {
        draw_sweep(index, count, "Beep or turn on? A");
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
    static const char* const options[] = {"Sweep all brands", "Pick my brand"};
    static const char* const retry[] = {"SLOW RETRY", "RESTART", "PICK MY BRAND"};
    unsigned selected = 0;
    while(true)
    {
        const int choice = pick("AIRCON DISCOVERY", options, 2, selected);
        if(choice < 0) break;
        selected = (unsigned)choice;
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
