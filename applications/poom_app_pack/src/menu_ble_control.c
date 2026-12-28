// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "menu_ble_control.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "Arduboy2.h"
#include "button_driver.h"
#include "input_events.h"
#include "poom_ble_keyboard.h"
#include "poom_sbus.h"
#include "poom_ui_menu.h"

#define POOM_MENU_RESUME_TOPIC "poom/menu/resume"

#ifndef BUTTON_SINGLE_CLICK
#define BUTTON_SINGLE_CLICK (4U)
#endif

#ifndef BUTTON_PRESS_DOWN
#define BUTTON_PRESS_DOWN (0U)
#endif

#ifndef BUTTON_PRESS_UP
#define BUTTON_PRESS_UP (1U)
#endif

#define MENU_BLE_CONTROL_BUTTON_MASK(button) (1U << (button))
#define MENU_BLE_CONTROL_EXIT_MASK (MENU_BLE_CONTROL_BUTTON_MASK(BUTTON_LEFT) | MENU_BLE_CONTROL_BUTTON_MASK(BUTTON_RIGHT))
#define MENU_BLE_CONTROL_BUTTON_WIDTH (38)
#define MENU_BLE_CONTROL_BUTTON_HEIGHT (19)
#define MENU_BLE_CONTROL_COLUMN_LEFT_X (4)
#define MENU_BLE_CONTROL_COLUMN_CENTER_X (45)
#define MENU_BLE_CONTROL_COLUMN_RIGHT_X (86)
#define MENU_BLE_CONTROL_ROW_TOP_Y (12)
#define MENU_BLE_CONTROL_ROW_BOTTOM_Y (33)
#define MENU_BLE_CONTROL_ARROW_RADIUS (4)
#define MENU_BLE_CONTROL_ARROW_WING (2)
#define MENU_BLE_CONTROL_GLYPH_SCALE (2)
#define MENU_BLE_CONTROL_GLYPH_ROWS (5U)
#define MENU_BLE_CONTROL_STATUS_Y (3)
#define MENU_BLE_CONTROL_STATUS_RADIUS (2)
#define MENU_BLE_CONTROL_STATUS_GAP (3)
#define MENU_BLE_CONTROL_HEADER_RIGHT_X (125)
#define MENU_BLE_CONTROL_PAIRING_LINE1_Y (26)
#define MENU_BLE_CONTROL_PAIRING_LINE2_Y (35)

static bool s_menu_ble_control_connected = false;
static uint8_t s_menu_ble_control_pressed = 0U;
static bool s_menu_ble_control_buttons_subscribed = false;
static char s_menu_ble_control_sbus_user[] = "menu_ble_control";

static void menu_ble_control_draw_(void);
static void menu_ble_control_exit_(void);
static void menu_ble_control_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx);

/** @brief Update the display when the HID connection changes. */
static void menu_ble_control_on_connection_(bool value)
{
    s_menu_ble_control_connected = value;
    if (!value)
    {
        s_menu_ble_control_pressed = 0U;
    }
    menu_ble_control_draw_();
}

/**
 * @brief Draw an arrow identifying a physical direction button.
 * @param[in] x Horizontal center.
 * @param[in] y Vertical center.
 * @param[in] button Direction represented by the arrow.
 * @param[in] color Foreground color.
 */
static void menu_ble_control_draw_arrow_(int16_t x, int16_t y, uint8_t button, uint8_t color)
{
    if ((button == BUTTON_LEFT) || (button == BUTTON_RIGHT))
    {
        const int16_t direction = (button == BUTTON_LEFT) ? -1 : 1;
        const int16_t tip = (int16_t)(x + MENU_BLE_CONTROL_ARROW_RADIUS * direction);
        const int16_t wing = (int16_t)(tip - MENU_BLE_CONTROL_ARROW_WING * direction);
        poom_arduboy_draw_line((int16_t)(x - MENU_BLE_CONTROL_ARROW_RADIUS * direction), y, tip, y, color);
        poom_arduboy_draw_line(tip, y, wing, (int16_t)(y - MENU_BLE_CONTROL_ARROW_WING), color);
        poom_arduboy_draw_line(tip, y, wing, (int16_t)(y + MENU_BLE_CONTROL_ARROW_WING), color);
    }
    else
    {
        const int16_t direction = (button == BUTTON_UP) ? -1 : 1;
        const int16_t tip = (int16_t)(y + MENU_BLE_CONTROL_ARROW_RADIUS * direction);
        const int16_t wing = (int16_t)(tip - MENU_BLE_CONTROL_ARROW_WING * direction);
        poom_arduboy_draw_line(x, (int16_t)(y - MENU_BLE_CONTROL_ARROW_RADIUS * direction), x, tip, color);
        poom_arduboy_draw_line(x, tip, (int16_t)(x - MENU_BLE_CONTROL_ARROW_WING), wing, color);
        poom_arduboy_draw_line(x, tip, (int16_t)(x + MENU_BLE_CONTROL_ARROW_WING), wing, color);
    }
}

/**
 * @brief Draw a control and invert it while its physical button is held.
 * @param[in] button Physical button represented by this control.
 * @param[in] x Left edge.
 * @param[in] y Top edge before the shared frame layout.
 * @param[in] width Control width.
 * @param[in] height Control height.
 */
static void menu_ble_control_draw_button_(uint8_t button, int16_t x, int16_t y, int16_t width, int16_t height)
{
    const bool pressed = (s_menu_ble_control_pressed & MENU_BLE_CONTROL_BUTTON_MASK(button)) != 0U;
    const uint8_t color = pressed ? BLACK : WHITE;
    if (pressed)
    {
        poom_arduboy_fill_rect(x, y, width, height, WHITE);
    }
    else
    {
        poom_arduboy_draw_rect(x, y, width, height, WHITE);
    }
    if ((button != BUTTON_A) && (button != BUTTON_B))
    {
        menu_ble_control_draw_arrow_((int16_t)(x + width / 2), (int16_t)(y + height / 2), button, color);
        return;
    }
    const poom_ui_glyph_t* glyph = poom_ui_glyph_get((button == BUTTON_A) ? 'A' : 'B');
    if (glyph == NULL)
    {
        return;
    }
    const int16_t gx = (int16_t)(x + (width - glyph->width * MENU_BLE_CONTROL_GLYPH_SCALE) / 2);
    const int16_t gy = (int16_t)(y + (height - MENU_BLE_CONTROL_GLYPH_ROWS * MENU_BLE_CONTROL_GLYPH_SCALE) / 2);
    for (uint8_t row = 0U; row < MENU_BLE_CONTROL_GLYPH_ROWS; ++row)
    {
        for (uint8_t col = 0U; col < glyph->width; ++col)
        {
            if (((glyph->rows[row] >> col) & 1U) != 0U)
            {
                poom_arduboy_fill_rect((int16_t)(gx + col * MENU_BLE_CONTROL_GLYPH_SCALE),
                                       (int16_t)(gy + row * MENU_BLE_CONTROL_GLYPH_SCALE),
                                       MENU_BLE_CONTROL_GLYPH_SCALE, MENU_BLE_CONTROL_GLYPH_SCALE, color);
            }
        }
    }
}

/** @brief Draw the pairing screen or live controls in the shared POOM frame. */
static void menu_ble_control_draw_(void)
{
    poom_ui_frame_t frame;
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    poom_ui_frame_init(&frame);
    poom_ui_frame_header(&frame, "TINY CONTROL");
    frame.right = s_menu_ble_control_connected ? "BLE" : "PAIRING";
    if (s_menu_ble_control_connected)
    {
        menu_ble_control_draw_button_(BUTTON_LEFT, MENU_BLE_CONTROL_COLUMN_LEFT_X, MENU_BLE_CONTROL_ROW_TOP_Y,
                                      MENU_BLE_CONTROL_BUTTON_WIDTH, MENU_BLE_CONTROL_BUTTON_HEIGHT);
        menu_ble_control_draw_button_(BUTTON_UP, MENU_BLE_CONTROL_COLUMN_CENTER_X, MENU_BLE_CONTROL_ROW_TOP_Y,
                                      MENU_BLE_CONTROL_BUTTON_WIDTH, MENU_BLE_CONTROL_BUTTON_HEIGHT);
        menu_ble_control_draw_button_(BUTTON_RIGHT, MENU_BLE_CONTROL_COLUMN_RIGHT_X, MENU_BLE_CONTROL_ROW_TOP_Y,
                                      MENU_BLE_CONTROL_BUTTON_WIDTH, MENU_BLE_CONTROL_BUTTON_HEIGHT);
        menu_ble_control_draw_button_(BUTTON_B, MENU_BLE_CONTROL_COLUMN_LEFT_X, MENU_BLE_CONTROL_ROW_BOTTOM_Y,
                                      MENU_BLE_CONTROL_BUTTON_WIDTH, MENU_BLE_CONTROL_BUTTON_HEIGHT);
        menu_ble_control_draw_button_(BUTTON_DOWN, MENU_BLE_CONTROL_COLUMN_CENTER_X, MENU_BLE_CONTROL_ROW_BOTTOM_Y,
                                      MENU_BLE_CONTROL_BUTTON_WIDTH, MENU_BLE_CONTROL_BUTTON_HEIGHT);
        menu_ble_control_draw_button_(BUTTON_A, MENU_BLE_CONTROL_COLUMN_RIGHT_X, MENU_BLE_CONTROL_ROW_BOTTOM_Y,
                                      MENU_BLE_CONTROL_BUTTON_WIDTH, MENU_BLE_CONTROL_BUTTON_HEIGHT);
    }
    else
    {
        const char* line1 = "SELECT POOM_HID";
        const char* line2 = "IN BLUETOOTH SETTINGS";
        poom_ui_text_draw((int16_t)((ARDUBOY_WIDTH - poom_ui_text_width(line1)) / 2),
                          MENU_BLE_CONTROL_PAIRING_LINE1_Y, line1, WHITE);
        poom_ui_text_draw((int16_t)((ARDUBOY_WIDTH - poom_ui_text_width(line2)) / 2),
                          MENU_BLE_CONTROL_PAIRING_LINE2_Y, line2, WHITE);
    }
    poom_ui_frame_controls(&frame, "<EXIT", NULL, NULL);
    poom_ui_frame_finish(&frame);
    const int16_t status_x = (int16_t)(MENU_BLE_CONTROL_HEADER_RIGHT_X - poom_ui_text_width(frame.right) -
                                       MENU_BLE_CONTROL_STATUS_RADIUS - MENU_BLE_CONTROL_STATUS_GAP);
    poom_arduboy_draw_circle(status_x, MENU_BLE_CONTROL_STATUS_Y,
                             MENU_BLE_CONTROL_STATUS_RADIUS, BLACK);
    if (s_menu_ble_control_connected)
    {
        poom_arduboy_fill_rect((int16_t)(status_x - 1), MENU_BLE_CONTROL_STATUS_Y - 1, 3, 3, BLACK);
    }
    poom_arduboy_display();
}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @return void
 */
static void menu_ble_control_exit_(void)
{
    poom_ble_keyboard_stop();
    s_menu_ble_control_connected = false;
    s_menu_ble_control_pressed = 0U;

    if (s_menu_ble_control_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", menu_ble_control_button_cb_, s_menu_ble_control_sbus_user);
        s_menu_ble_control_buttons_subscribed = false;
    }

    const uint8_t token = 1;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
}

/**
 * @brief Handles button events for this menu module.
 *
 * @param[in] msg Parameter passed to the helper.
 * @param[in] user_ctx Parameter passed to the helper.
 * @return void
 */
static void menu_ble_control_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx)
{
    (void)user_ctx;

    if ((msg == NULL) || (msg->len < sizeof(button_event_msg_t)))
    {
        return;
    }

    button_event_msg_t ev;
    (void)memcpy(&ev, msg->data, sizeof(ev));
    if (ev.button > BUTTON_DOWN)
    {
        return;
    }

    if (ev.event == BUTTON_PRESS_DOWN)
    {
        s_menu_ble_control_pressed |= (uint8_t)MENU_BLE_CONTROL_BUTTON_MASK(ev.button);
        if ((s_menu_ble_control_pressed & MENU_BLE_CONTROL_EXIT_MASK) == MENU_BLE_CONTROL_EXIT_MASK)
        {
            menu_ble_control_exit_();
            return;
        }
        menu_ble_control_draw_();
    }
    else if (ev.event == BUTTON_PRESS_UP)
    {
        s_menu_ble_control_pressed &= (uint8_t)~MENU_BLE_CONTROL_BUTTON_MASK(ev.button);
        menu_ble_control_draw_();
    }
}

void menu_control_display(void)
{
    poom_ble_keyboard_set_connection_callback(menu_ble_control_on_connection_);
    s_menu_ble_control_connected = poom_ble_keyboard_is_connected();
    s_menu_ble_control_pressed = 0U;

    if (!s_menu_ble_control_buttons_subscribed)
    {
        if (poom_sbus_subscribe_cb("input/button", menu_ble_control_button_cb_, s_menu_ble_control_sbus_user))
        {
            s_menu_ble_control_buttons_subscribed = true;
        }
        else
        {
            menu_ble_control_draw_();
            const uint8_t token = 1;
            (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
            return;
        }
    }

    menu_ble_control_draw_();
}
