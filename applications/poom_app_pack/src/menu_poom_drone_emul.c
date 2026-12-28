// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "menu_poom_drone_emul.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Arduboy2.h"
#include "button_driver.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "input_events.h"
#include "poom_drone.h"
#include "poom_drone_emul.h"
#include "poom_sbus.h"
#include "poom_ui_menu.h"

#define POOM_MENU_RESUME_TOPIC "poom/menu/resume"

#define MENU_DRONE_EMUL_REFRESH_MS (250U)
#define MENU_DRONE_EMUL_STACK (3072U)
#define MENU_DRONE_EMUL_PRIO (4U)

#define MENU_DRONE_EMUL_MIN_COUNT (1)
#define MENU_DRONE_EMUL_MAX_COUNT (16)
#define MENU_DRONE_EMUL_VALUE_RIGHT_X (117)
#define MENU_DRONE_EMUL_LIST_FIRST_Y (12)
#define MENU_DRONE_EMUL_LIST_ROW_STEP (9)
#define MENU_DRONE_EMUL_LIST_VISIBLE_ROWS (5U)
#define MENU_DRONE_EMUL_FONT_CHAR_WIDTH (6)
#define MENU_DRONE_EMUL_INFO_X (5)
#define MENU_DRONE_EMUL_LOCATION_Y (34)
#define MENU_DRONE_EMUL_STATUS_Y (44)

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

static bool s_menu_active = false;
static bool s_buttons_subscribed = false;
static bool s_exit_requested = false;
static bool s_action_requested = false;
static bool s_input_dirty = false;
static TaskHandle_t s_menu_task = NULL;
static char s_sbus_user[] = "menu_poom_drone_emul";
static char s_status[22] = "";
static uint8_t s_selected = 0;

typedef enum
{
    MENU_ITEM_QTY = 0,
    MENU_ITEM_BLE,
    MENU_ITEM_COUNT,
} menu_item_t;

static void menu_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx);
static void menu_task_(void *arg);
static void menu_exit_(void);

/**
 * @brief Renders the current menu state.
 *
 * @return void
 */
static void menu_request_render_from_input_(void)
{
    s_input_dirty = true;
    if (s_menu_task != NULL)
    {
        (void)xTaskNotifyGive(s_menu_task);
    }
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] running Parameter passed to the helper.
 * @param[in] status_text Parameter passed to the helper.
 * @return void
 */
static void menu_draw_(bool running, const char *status_text)
{
    double lat = 0;
    double lon = 0;
    (void)poom_drone_emul_get_location(&lat, &lon);
    uint8_t count = 0;
    (void)poom_drone_emul_get_count(&count);
    bool ble = false;
    (void)poom_drone_emul_get_ble_enabled(&ble);

    char line_loc[32];
    char line_qty[12];
    const char *line_ble = ble ? "ON" : "OFF";
    static const char *const items[] = {"DRONES", "BLE"};
    const poom_ui_list_t list = {
        .items = items,
        .count = MENU_ITEM_COUNT,
        .selected = s_selected,
        .visible_rows = MENU_DRONE_EMUL_LIST_VISIBLE_ROWS,
    };
    poom_ui_frame_t frame;

    (void)snprintf(line_qty, sizeof(line_qty), "%02u", (unsigned)count);
    (void)snprintf(line_loc, sizeof(line_loc), "LOC: %.2f, %.2f", lat, lon);

    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);

    poom_ui_frame_init(&frame);
    poom_ui_frame_header(&frame, "DRONE EMUL");
    frame.right = running ? "RUN" : "IDLE";

    /* Draw values before the list so selection inverts the entire row. */
    poom_arduboy_set_cursor((int16_t)(MENU_DRONE_EMUL_VALUE_RIGHT_X -
                                      strlen(line_qty) * MENU_DRONE_EMUL_FONT_CHAR_WIDTH),
                            MENU_DRONE_EMUL_LIST_FIRST_Y);
    (void)poom_arduboy_print(line_qty);
    poom_arduboy_set_cursor((int16_t)(MENU_DRONE_EMUL_VALUE_RIGHT_X -
                                      strlen(line_ble) * MENU_DRONE_EMUL_FONT_CHAR_WIDTH),
                            MENU_DRONE_EMUL_LIST_FIRST_Y + MENU_DRONE_EMUL_LIST_ROW_STEP);
    (void)poom_arduboy_print(line_ble);
    poom_ui_list_draw(&list);
    poom_ui_text_draw(MENU_DRONE_EMUL_INFO_X, MENU_DRONE_EMUL_LOCATION_Y, line_loc, WHITE);
    if ((status_text != NULL) && (status_text[0] != '\0'))
    {
        poom_ui_text_draw(MENU_DRONE_EMUL_INFO_X, MENU_DRONE_EMUL_STATUS_Y, status_text, WHITE);
    }
    poom_ui_frame_controls_ex(&frame, "SEL", running ? "STOP" : "START", "EDIT", "BACK");
    poom_ui_frame_finish(&frame);
    poom_arduboy_display();
}

/**
 * @brief Start or stop the emulator and record the result for the display.
 */
static void menu_toggle_running_(void)
{
    if (poom_drone_emul_is_running())
    {
        const esp_err_t err = poom_drone_emul_stop();
        (void)snprintf(s_status, sizeof(s_status), "%s", (err == ESP_OK) ? "Stopped" : "Stop failed");
        return;
    }
    if (poom_drone_is_running())
    {
        (void)snprintf(s_status, sizeof(s_status), "Stop scan first");
        return;
    }
    poom_drone_emul_config_t cfg;
    poom_drone_emul_config_default(&cfg);
    const esp_err_t err = poom_drone_emul_start(&cfg);
    (void)snprintf(s_status, sizeof(s_status), "%s", (err == ESP_OK) ? "Running" : "Start failed");
}

/**
 * @brief Adjust the selected setting using a directional button.
 * @param[in] delta Direction of adjustment, negative or positive.
 */
static void menu_apply_lr_(int delta)
{
    if (delta == 0)
    {
        return;
    }

    if (s_selected == MENU_ITEM_QTY)
    {
        uint8_t count = 0;
        (void)poom_drone_emul_get_count(&count);
        int next = (int)count + delta;
        if (next < MENU_DRONE_EMUL_MIN_COUNT)
        {
            next = MENU_DRONE_EMUL_MIN_COUNT;
        }
        if (next > MENU_DRONE_EMUL_MAX_COUNT)
        {
            next = MENU_DRONE_EMUL_MAX_COUNT;
        }
        const esp_err_t err = poom_drone_emul_set_count((uint8_t)next);
        (void)snprintf(s_status, sizeof(s_status), "%s", (err == ESP_OK) ? "" : "Count failed");
        return;
    }

    if (s_selected == MENU_ITEM_BLE)
    {
        bool ble = false;
        (void)poom_drone_emul_get_ble_enabled(&ble);
        ble = !ble;
        const esp_err_t err = poom_drone_emul_set_ble_enabled(ble);
        (void)snprintf(s_status, sizeof(s_status), "%s", (err == ESP_OK) ? "" : "BLE failed");
        return;
    }

}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @return void
 */
static void menu_exit_(void)
{
    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();

    s_menu_active = false;
    s_exit_requested = false;

    (void)poom_drone_emul_stop();

    if (s_menu_task != NULL)
    {
        if (s_menu_task != current_task)
        {
            TaskHandle_t task = s_menu_task;
            s_menu_task = NULL;
            vTaskDelete(task);
        }
        else
        {
            s_menu_task = NULL;
        }
    }

    if (s_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", menu_button_cb_, s_sbus_user);
        s_buttons_subscribed = false;
    }

    const uint8_t token = 1;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
}

/**
 * @brief Runs the internal task for this menu module.
 *
 * @param[in] arg Parameter passed to the helper.
 * @return void
 */
static void menu_task_(void *arg)
{
    (void)arg;

    bool last_draw_running = false;
    char last_draw_status[22] = {0};

    menu_request_render_from_input_();

    while (s_menu_active)
    {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(MENU_DRONE_EMUL_REFRESH_MS));

        if (s_exit_requested)
        {
            menu_exit_();
            break;
        }

        if (s_action_requested)
        {
            menu_toggle_running_();
            s_action_requested = false;
            s_input_dirty = true;
        }

        const bool running = poom_drone_emul_is_running();
        if (s_input_dirty || (running != last_draw_running) ||
            (strncmp(last_draw_status, s_status, sizeof(last_draw_status)) != 0))
        {
            menu_draw_(running, s_status);
            s_input_dirty = false;
            last_draw_running = running;
            (void)snprintf(last_draw_status, sizeof(last_draw_status), "%s", s_status);
        }
    }

    s_menu_task = NULL;
    vTaskDelete(NULL);
}

/**
 * @brief Handles button events for this menu module.
 *
 * @param[in] msg Parameter passed to the helper.
 * @param[in] user_ctx Parameter passed to the helper.
 * @return void
 */
static void menu_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx)
{
    (void)user_ctx;

    if ((msg == NULL) || (msg->len < sizeof(button_event_msg_t)))
    {
        return;
    }

    button_event_msg_t ev;
    (void)memcpy(&ev, msg->data, sizeof(ev));
    if (ev.event != BUTTON_SINGLE_CLICK)
    {
        return;
    }

    if (ev.button == BTN_B)
    {
        s_exit_requested = true;
        menu_request_render_from_input_();
        return;
    }
    if (s_action_requested)
    {
        return;
    }
    if (ev.button == BTN_A)
    {
        s_action_requested = true;
        menu_request_render_from_input_();
        return;
    }
    if (ev.button == BTN_UP)
    {
        if (s_selected > 0)
        {
            s_selected--;
        }
        menu_request_render_from_input_();
        return;
    }
    if (ev.button == BTN_DOWN)
    {
        if (s_selected < (MENU_ITEM_COUNT - 1))
        {
            s_selected++;
        }
        menu_request_render_from_input_();
        return;
    }
    if (ev.button == BTN_LEFT)
    {
        menu_apply_lr_(-1);
        menu_request_render_from_input_();
        return;
    }
    if (ev.button == BTN_RIGHT)
    {
        menu_apply_lr_(+1);
        menu_request_render_from_input_();
        return;
    }
}

void menu_poom_drone_emul_show(void)
{
    s_menu_active = true;
    s_exit_requested = false;
    s_action_requested = false;
    s_input_dirty = false;
    s_selected = MENU_ITEM_QTY;
    s_status[0] = '\0';

    if (!s_buttons_subscribed)
    {
        if (poom_sbus_subscribe_cb("input/button", menu_button_cb_, s_sbus_user))
        {
            s_buttons_subscribed = true;
        }
        else
        {
            s_menu_active = false;
            menu_draw_(false, "Button sub err");

            const uint8_t token = 1;
            (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
            return;
        }
    }

    if (s_menu_task == NULL)
    {
        (void)xTaskCreate(menu_task_, "menu_drone_emul", MENU_DRONE_EMUL_STACK, NULL, MENU_DRONE_EMUL_PRIO, &s_menu_task);
    }
}
