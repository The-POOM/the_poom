// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "menu_control_music.h"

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

#ifndef BUTTON_PRESS_DOWN
#define BUTTON_PRESS_DOWN (0U)
#endif

#ifndef BUTTON_PRESS_UP
#define BUTTON_PRESS_UP (1U)
#endif

#define MENU_CONTROL_TRACK_X (3)
#define MENU_CONTROL_TRACK_WIDTH (20)
#define MENU_CONTROL_PLAY_X (25)
#define MENU_CONTROL_PAUSE_X (43)
#define MENU_CONTROL_PLAY_WIDTH (17)
#define MENU_CONTROL_NEXT_X (62)
#define MENU_CONTROL_VOLUME_X (87)
#define MENU_CONTROL_VOLUME_WIDTH (37)
/* Content is lifted three pixels by poom_ui_frame_finish(). */
#define MENU_CONTROL_TOP_Y (15)
#define MENU_CONTROL_MAIN_HEIGHT (38)
#define MENU_CONTROL_VOLUME_HEIGHT (18)
#define MENU_CONTROL_VOLUME_DOWN_Y (35)
#define MENU_CONTROL_ICON_TOP_OFFSET (9)
#define MENU_CONTROL_ARROW_Y_OFFSET (28)
#define MENU_CONTROL_LABEL_Y_OFFSET (26)
#define MENU_CONTROL_STATUS_X (88)
#define MENU_CONTROL_STATUS_Y (3)
#define MENU_CONTROL_STATUS_RADIUS (2)
#define MENU_CONTROL_BUTTON_MASK(button) (1U << (button))
#define MENU_CONTROL_EXIT_MASK (MENU_CONTROL_BUTTON_MASK(BUTTON_LEFT) | MENU_CONTROL_BUTTON_MASK(BUTTON_RIGHT))

static bool s_menu_control_music_connected = false;
static bool s_menu_control_music_buttons_subscribed = false;
static uint8_t s_menu_control_music_pressed = 0U;
static char s_menu_control_music_sbus_user[] = "menu_control_music";

static void menu_control_music_draw_(void);
static void menu_control_music_exit_(void);
static void menu_control_music_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx);

/**
 * @brief Internal helper for `menu_control_music_on_connection`.
 *
 * @param[in] connected Parameter passed to the helper.
 * @return void
 */
static void menu_control_music_on_connection_(bool connected)
{
    s_menu_control_music_connected = connected;
    menu_control_music_draw_();
}

/**
 * @brief Draw a small directional arrow inside a control.
 * @param[in] x Arrow center X.
 * @param[in] y Arrow center Y.
 * @param[in] button Direction represented by the arrow.
 * @param[in] color Foreground color.
 */
static void menu_control_music_draw_arrow_(int16_t x, int16_t y, uint8_t button, uint8_t color)
{
    if ((button == BUTTON_LEFT) || (button == BUTTON_RIGHT))
    {
        const int16_t tip = (int16_t)(x + ((button == BUTTON_LEFT) ? -3 : 3));
        const int16_t tail = (int16_t)(x + ((button == BUTTON_LEFT) ? 3 : -3));
        poom_arduboy_draw_line(tail, y, tip, y, color);
        poom_arduboy_draw_line(tip, y, (int16_t)(tip + ((button == BUTTON_LEFT) ? 2 : -2)), (int16_t)(y - 2), color);
        poom_arduboy_draw_line(tip, y, (int16_t)(tip + ((button == BUTTON_LEFT) ? 2 : -2)), (int16_t)(y + 2), color);
    }
    else
    {
        const int16_t tip = (int16_t)(y + ((button == BUTTON_UP) ? -3 : 3));
        const int16_t tail = (int16_t)(y + ((button == BUTTON_UP) ? 3 : -3));
        poom_arduboy_draw_line(x, tail, x, tip, color);
        poom_arduboy_draw_line(x, tip, (int16_t)(x - 2), (int16_t)(tip + ((button == BUTTON_UP) ? 2 : -2)), color);
        poom_arduboy_draw_line(x, tip, (int16_t)(x + 2), (int16_t)(tip + ((button == BUTTON_UP) ? 2 : -2)), color);
    }
}

/**
 * @brief Draw one media control and highlight it while its button is held.
 * @param[in] button Physical button mapped to this control.
 * @param[in] x Left edge of the control.
 * @param[in] y Top edge before the shared frame's content lift.
 * @param[in] width Control width.
 * @param[in] height Control height.
 */
static void menu_control_music_draw_button_(uint8_t button, int16_t x, int16_t y, int16_t width, int16_t height)
{
    const bool pressed = (s_menu_control_music_pressed & MENU_CONTROL_BUTTON_MASK(button)) != 0U;
    const uint8_t color = pressed ? BLACK : WHITE;
    if (pressed)
    {
        poom_arduboy_fill_rect(x, y, width, height, WHITE);
    }
    else
    {
        poom_arduboy_draw_rect(x, y, width, height, WHITE);
    }

    if ((button == BUTTON_UP) || (button == BUTTON_DOWN))
    {
        /* Speaker, volume sign and physical direction. */
        poom_arduboy_fill_rect((int16_t)(x + 4), (int16_t)(y + 7), 3, 5, color);
        poom_arduboy_fill_triangle((int16_t)(x + 6), (int16_t)(y + 7), (int16_t)(x + 11),
                                   (int16_t)(y + 3), (int16_t)(x + 11), (int16_t)(y + 14), color);
        poom_arduboy_draw_line((int16_t)(x + 17), (int16_t)(y + 9), (int16_t)(x + 23), (int16_t)(y + 9), color);
        if (button == BUTTON_UP)
        {
            poom_arduboy_draw_line((int16_t)(x + 20), (int16_t)(y + 6), (int16_t)(x + 20), (int16_t)(y + 12), color);
        }
        menu_control_music_draw_arrow_((int16_t)(x + 30), (int16_t)(y + 9), button, color);
        return;
    }

    const int16_t icon_y = (int16_t)(y + MENU_CONTROL_ICON_TOP_OFFSET);
    if (button == BUTTON_B)
    {
        poom_arduboy_fill_rect((int16_t)(x + 5), icon_y, 2, 12, color);
        poom_arduboy_fill_rect((int16_t)(x + 10), icon_y, 2, 12, color);
    }
    else if (button == BUTTON_LEFT)
    {
        poom_arduboy_fill_rect((int16_t)(x + 4), icon_y, 2, 12, color);
        poom_arduboy_fill_triangle((int16_t)(x + 7), (int16_t)(icon_y + 5), (int16_t)(x + 15), icon_y,
                                   (int16_t)(x + 15), (int16_t)(icon_y + 11), color);
    }
    else
    {
        poom_arduboy_fill_triangle((int16_t)(x + 5), icon_y, (int16_t)(x + 5), (int16_t)(icon_y + 11),
                                   (int16_t)(x + 13), (int16_t)(icon_y + 5), color);
        if (button == BUTTON_RIGHT)
        {
            poom_arduboy_fill_rect((int16_t)(x + 15), icon_y, 2, 12, color);
        }
    }
    if ((button == BUTTON_LEFT) || (button == BUTTON_RIGHT))
    {
        menu_control_music_draw_arrow_((int16_t)(x + width / 2), (int16_t)(y + MENU_CONTROL_ARROW_Y_OFFSET), button, color);
    }
    else if ((button == BUTTON_A) || (button == BUTTON_B))
    {
        const char *label = (button == BUTTON_A) ? "A" : "B";
        poom_ui_text_draw((int16_t)(x + (width - poom_ui_text_width(label)) / 2),
                          (int16_t)(y + MENU_CONTROL_LABEL_Y_OFFSET), label, color);
    }
}

/** @brief Draw the BLE media controls using the shared POOM frame. */
static void menu_control_music_draw_(void)
{
    poom_ui_frame_t frame;
    poom_arduboy_clear();
    poom_ui_frame_init(&frame);
    poom_ui_frame_header(&frame, "MEDIA");
    frame.right = s_menu_control_music_connected ? "BLE" : "PAIRING";

    menu_control_music_draw_button_(BUTTON_LEFT, MENU_CONTROL_TRACK_X, MENU_CONTROL_TOP_Y,
                                    MENU_CONTROL_TRACK_WIDTH, MENU_CONTROL_MAIN_HEIGHT);
    menu_control_music_draw_button_(BUTTON_A, MENU_CONTROL_PLAY_X, MENU_CONTROL_TOP_Y,
                                    MENU_CONTROL_PLAY_WIDTH, MENU_CONTROL_MAIN_HEIGHT);
    menu_control_music_draw_button_(BUTTON_B, MENU_CONTROL_PAUSE_X, MENU_CONTROL_TOP_Y,
                                    MENU_CONTROL_PLAY_WIDTH, MENU_CONTROL_MAIN_HEIGHT);
    menu_control_music_draw_button_(BUTTON_RIGHT, MENU_CONTROL_NEXT_X, MENU_CONTROL_TOP_Y,
                                    MENU_CONTROL_TRACK_WIDTH, MENU_CONTROL_MAIN_HEIGHT);
    menu_control_music_draw_button_(BUTTON_UP, MENU_CONTROL_VOLUME_X, MENU_CONTROL_TOP_Y,
                                    MENU_CONTROL_VOLUME_WIDTH, MENU_CONTROL_VOLUME_HEIGHT);
    menu_control_music_draw_button_(BUTTON_DOWN, MENU_CONTROL_VOLUME_X, MENU_CONTROL_VOLUME_DOWN_Y,
                                    MENU_CONTROL_VOLUME_WIDTH, MENU_CONTROL_VOLUME_HEIGHT);

    poom_ui_frame_controls(&frame, "<EXIT", NULL, NULL);
    poom_ui_frame_finish(&frame);
    poom_arduboy_draw_circle(MENU_CONTROL_STATUS_X, MENU_CONTROL_STATUS_Y, MENU_CONTROL_STATUS_RADIUS, BLACK);
    if (s_menu_control_music_connected)
    {
        poom_arduboy_fill_rect(MENU_CONTROL_STATUS_X - 1, MENU_CONTROL_STATUS_Y - 1, 3, 3, BLACK);
    }
    poom_arduboy_display();
}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @return void
 */
static void menu_control_music_exit_(void)
{
    poom_ble_keyboard_stop();
    s_menu_control_music_connected = false;

    if (s_menu_control_music_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", menu_control_music_button_cb_, s_menu_control_music_sbus_user);
        s_menu_control_music_buttons_subscribed = false;
    }

    s_menu_control_music_pressed = 0U;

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
static void menu_control_music_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx)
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
        s_menu_control_music_pressed |= (uint8_t)MENU_CONTROL_BUTTON_MASK(ev.button);
        if ((s_menu_control_music_pressed & MENU_CONTROL_EXIT_MASK) == MENU_CONTROL_EXIT_MASK)
        {
            menu_control_music_exit_();
            return;
        }

        menu_control_music_draw_();
    }
    else if (ev.event == BUTTON_PRESS_UP)
    {
        s_menu_control_music_pressed &= (uint8_t)~MENU_CONTROL_BUTTON_MASK(ev.button);
        menu_control_music_draw_();
    }
}

void menu_control_init(void)
{
    poom_ble_keyboard_set_connection_callback(menu_control_music_on_connection_);

    s_menu_control_music_connected = poom_ble_keyboard_is_connected();
    s_menu_control_music_pressed = 0U;

    if (!s_menu_control_music_buttons_subscribed)
    {
        if (poom_sbus_subscribe_cb("input/button", menu_control_music_button_cb_, s_menu_control_music_sbus_user))
        {
            s_menu_control_music_buttons_subscribed = true;
        }
        else
        {
            menu_control_music_draw_();
            const uint8_t token = 1;
            (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
            return;
        }
    }

    poom_ble_keyboard_set_keyboard_mode(false);
    poom_ble_keyboard_start();

    menu_control_music_draw_();
}
