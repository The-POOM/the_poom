// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file menu_midi.c
 * @brief POOM MIDI performance, settings and calibration screens.
 *
 * Button and status callbacks run on the SBUS dispatcher. The motion worker
 * owns the IMU and MIDI output; this menu only sends commands and draws state.
 */
#include "menu_midi.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Arduboy2.h"
#include "button_driver.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "input_events.h"
#include "poom_motion_midi.h"
#include "poom_sbus.h"
#include "poom_ui_menu.h"

#define MENU_MIDI_RESUME_TOPIC      "poom/menu/resume"
#define MENU_MIDI_VISIBLE_ROWS      (5U)
#define MENU_MIDI_MELODY_SETTINGS   (5U)
#define MENU_MIDI_DRUM_SETTINGS     (3U)
#define MENU_MIDI_LIST_FIRST_Y      (12)
#define MENU_MIDI_LIST_ROW_STEP     (9)
#define MENU_MIDI_LIST_VALUE_RIGHT  (120)
#define MENU_MIDI_LIST_CHAR_WIDTH   (6)
#define MENU_MIDI_HIT_DISPLAY_MS    (700U)
#define MENU_MIDI_NOTE_COUNT        (12U)
#define MENU_MIDI_LEVEL_COUNT       (3U)
#define MENU_MIDI_MAX_OCTAVE        (8U)
#define MENU_MIDI_VELOCITY_MAX      (127U)
#define MENU_MIDI_VELOCITY_SEGMENTS (7U)
#define MENU_MIDI_DRUM_CONTENT_X    (4)
#define MENU_MIDI_VELOCITY_X        MENU_MIDI_DRUM_CONTENT_X
#define MENU_MIDI_VELOCITY_Y        (44)
#define MENU_MIDI_VELOCITY_WIDTH    (8)
#define MENU_MIDI_VELOCITY_HEIGHT   (6)
#define MENU_MIDI_VELOCITY_STEP     (10)
#define MENU_MIDI_CAL_X             (10)
#define MENU_MIDI_CAL_Y             (29)
#define MENU_MIDI_CAL_WIDTH         (108)
#define MENU_MIDI_CAL_HEIGHT        (9)
#define MENU_MIDI_PERCENT_MAX       (100U)

typedef enum
{
    MENU_MIDI_VIEW_MAIN,
    MENU_MIDI_VIEW_PERFORMANCE,
    MENU_MIDI_VIEW_SETTINGS
} menu_midi_view_t;

typedef enum
{
    MENU_MIDI_MAIN_DRUM,
    MENU_MIDI_MAIN_MELODY,
    MENU_MIDI_MAIN_CALIBRATION,
    MENU_MIDI_MAIN_COUNT
} menu_midi_main_item_t;

typedef enum
{
    MENU_MIDI_A_IDLE,
    MENU_MIDI_A_HELD_PERFORMANCE,
    MENU_MIDI_A_RELEASED_PERFORMANCE
} menu_midi_a_state_t;

static const char* const s_main_items[]    = {"DRUM", "MELODY", "CALIBRATION"};
static const char* const s_drum_settings[] = {"SOUND", "SENSITIVITY",
                                              "RESPONSE"};
static const char* const s_melody_settings[] = {"SCALE", "ROOT", "OCTAVE",
                                                "VELOCITY", "STYLE"};
static const char* const s_drum_names[]      = {
         "KICK", "SNARE", "HIHAT CLOSED", "HIHAT OPEN", "TOM", "CRASH"};
static const char* const s_note_names[]  = {"C",  "C#", "D",  "D#", "E",  "F",
                                            "F#", "G",  "G#", "A",  "A#", "B"};
static const char* const s_scale_names[] = {"PENTA MAJ", "PENTA MIN", "MAJOR",
                                            "MINOR"};
static const char* const s_levels[]      = {"LOW", "NORMAL", "HIGH"};
static const char* const s_dynamics[]    = {"SOFT", "NORMAL", "STRONG"};

static bool s_active;
static bool s_buttons_subscribed;
static bool s_status_subscribed;
static bool s_calibrating;
static bool s_calibration_pending;
static bool s_start_failed;
static uint8_t s_a_state;
static bool s_hit_valid;
static uint8_t s_main_selected;
static uint8_t s_setting_selected;
static uint32_t s_last_hit;
static uint32_t s_hit_display_until;
static menu_midi_view_t s_view;
static poom_midi_config_t s_config;
static poom_midi_status_t s_status;

static void menu_midi_on_button_(const poom_sbus_msg_t* msg, void* user);
static void menu_midi_on_status_(const poom_sbus_msg_t* msg, void* user);

/**
 * @brief Return the current FreeRTOS time in milliseconds, modulo 2^32.
 * @return Monotonic tick time in milliseconds.
 */
static uint32_t menu_midi_now_ms_(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}
/**
 * @brief Check whether the selected instrument is melodic.
 * @return True for MELODY, false for DRUM.
 */
static bool menu_midi_is_melody_(void)
{
    return s_config.mode == POOM_MIDI_MELODY;
}

/**
 * @brief Return the number of editable settings for the selected instrument.
 * @return Number of settings displayed in the list.
 */
static size_t menu_midi_setting_count_(void)
{
    return menu_midi_is_melody_() ? MENU_MIDI_MELODY_SETTINGS
                                  : MENU_MIDI_DRUM_SETTINGS;
}

/**
 * @brief Return one setting value for the active instrument.
 * @param[in] index Setting index for the active instrument.
 * @param[out] number Buffer used for the octave, when needed.
 * @param[in] number_size Octave buffer capacity including its terminator.
 * @return Static value text or the caller-owned octave buffer.
 */
static const char* menu_midi_setting_value_(size_t index,
                                            char* number,
                                            size_t number_size)
{
    if(menu_midi_is_melody_())
    {
        switch(index)
        {
            case 0U:
                return ((unsigned)s_config.scale <
                        sizeof(s_scale_names) / sizeof(s_scale_names[0]))
                           ? s_scale_names[s_config.scale]
                           : "?";
            case 1U:
                return (s_config.tonic < MENU_MIDI_NOTE_COUNT)
                           ? s_note_names[s_config.tonic]
                           : "?";
            case 2U:
                (void)snprintf(number, number_size, "%u",
                               (unsigned)s_config.octave);
                return number;
            case 3U:
                return (s_config.intensity < MENU_MIDI_LEVEL_COUNT)
                           ? s_dynamics[s_config.intensity]
                           : "?";
            case 4U:
                return s_config.moving_note ? "MOVING" : "FIXED";
            default:
                return "?";
        }
    }
    else
    {
        switch(index)
        {
            case 0U:
                return (s_config.drum <
                        sizeof(s_drum_names) / sizeof(s_drum_names[0]))
                           ? s_drum_names[s_config.drum]
                           : "?";
            case 1U:
                return (s_config.sensitivity < MENU_MIDI_LEVEL_COUNT)
                           ? s_levels[s_config.sensitivity]
                           : "?";
            case 2U:
                return (s_config.response < MENU_MIDI_LEVEL_COUNT)
                           ? s_dynamics[s_config.response]
                           : "?";
            default:
                return "?";
        }
    }
}

/**
 * @brief Draw the selected instrument's editable settings using the POOM list.
 */
static void menu_midi_draw_settings_(void)
{
    const size_t count = menu_midi_setting_count_();
    const char* const* items =
        menu_midi_is_melody_() ? s_melody_settings : s_drum_settings;
    char number[4];

    /* Draw values first so the shared list inverts both columns on selection.
     * Coordinates match the five-row poom_ui_list_draw() layout. */
    for(size_t i = 0U; i < count; i++)
    {
        const char* value = menu_midi_setting_value_(i, number, sizeof(number));
        const int16_t width =
            (int16_t)(strlen(value) * MENU_MIDI_LIST_CHAR_WIDTH);
        poom_arduboy_set_cursor(
            (int16_t)(MENU_MIDI_LIST_VALUE_RIGHT - width),
            (int16_t)(MENU_MIDI_LIST_FIRST_Y + i * MENU_MIDI_LIST_ROW_STEP));
        (void)poom_arduboy_print(value);
    }

    const poom_ui_list_t list = {
        .items        = items,
        .count        = count,
        .selected     = s_setting_selected,
        .visible_rows = MENU_MIDI_VISIBLE_ROWS,
    };
    poom_ui_list_draw(&list);
}

/**
 * @brief Draw the drum sound, status and most recent MIDI hit velocity.
 */
static void menu_midi_draw_drum_(void)
{
    const size_t sound =
        (s_config.drum < sizeof(s_drum_names) / sizeof(s_drum_names[0]))
            ? s_config.drum
            : 0U;
    const bool show_hit =
        s_hit_valid &&
        ((int32_t)(s_hit_display_until - menu_midi_now_ms_()) > 0);
    const unsigned velocity = (s_status.velocity <= MENU_MIDI_VELOCITY_MAX)
                                  ? s_status.velocity
                                  : MENU_MIDI_VELOCITY_MAX;
    char line[20];

    poom_ui_text_draw(MENU_MIDI_DRUM_CONTENT_X, 13, s_drum_names[sound], WHITE);
    poom_ui_text_draw(MENU_MIDI_DRUM_CONTENT_X, 22,
                      s_status.sensor_wait
                          ? "WAIT IMU"
                          : (!s_status.connected
                                 ? "PAIRING"
                                 : (s_status.enabled ? "ARMED" : "PAUSED")),
                      WHITE);
    if(show_hit)
    {
        (void)snprintf(line, sizeof(line), "VEL: %u", velocity);
    }
    else
    {
        (void)snprintf(line, sizeof(line), "VEL: --");
    }
    poom_ui_text_draw(MENU_MIDI_DRUM_CONTENT_X, 32, line, WHITE);

    const unsigned filled = show_hit ? (velocity * MENU_MIDI_VELOCITY_SEGMENTS +
                                        MENU_MIDI_VELOCITY_MAX - 1U) /
                                           MENU_MIDI_VELOCITY_MAX
                                     : 0U;
    for(unsigned i = 0U; i < MENU_MIDI_VELOCITY_SEGMENTS; i++)
    {
        const int16_t x =
            (int16_t)(MENU_MIDI_VELOCITY_X + i * MENU_MIDI_VELOCITY_STEP);
        poom_arduboy_draw_rect(x, MENU_MIDI_VELOCITY_Y,
                               MENU_MIDI_VELOCITY_WIDTH,
                               MENU_MIDI_VELOCITY_HEIGHT, WHITE);
        if(i < filled)
        {
            poom_arduboy_fill_rect((int16_t)(x + 1),
                                   (int16_t)(MENU_MIDI_VELOCITY_Y + 1),
                                   MENU_MIDI_VELOCITY_WIDTH - 2,
                                   MENU_MIDI_VELOCITY_HEIGHT - 2, WHITE);
        }
    }
}

/**
 * @brief Draw the selected or sounding melody note and its current settings.
 */
static void menu_midi_draw_melody_(void)
{
    char text[12];
    const size_t scale = ((unsigned)s_config.scale <
                          sizeof(s_scale_names) / sizeof(s_scale_names[0]))
                             ? (size_t)s_config.scale
                             : 0U;
    const size_t root =
        (s_config.tonic < MENU_MIDI_NOTE_COUNT) ? s_config.tonic : 0U;

    if(s_status.sensor_wait)
    {
        (void)snprintf(text, sizeof(text), "--");
    }
    else
    {
        (void)snprintf(text, sizeof(text), "%s%d",
                       s_note_names[s_status.note % MENU_MIDI_NOTE_COUNT],
                       (int)s_status.note / (int)MENU_MIDI_NOTE_COUNT - 1);
    }
    poom_arduboy_set_text_size(2);
    poom_arduboy_set_cursor(4, 18);
    (void)poom_arduboy_print(text);
    poom_arduboy_set_text_size(1);

    poom_ui_text_draw(54, 14, s_scale_names[scale], WHITE);
    (void)snprintf(text, sizeof(text), "ROOT %s", s_note_names[root]);
    poom_arduboy_set_cursor(54, 22);
    (void)poom_arduboy_print(text);
    poom_ui_text_draw(54, 33,
                      s_status.sensor_wait
                          ? "WAIT IMU"
                          : (!s_status.connected
                                 ? "PAIRING"
                                 : (s_status.playing ? "NOTE ON" : "READY")),
                      WHITE);
    poom_ui_text_draw(54, 43, s_config.moving_note ? "MOVING" : "FIXED", WHITE);
}

/**
 * @brief Render the active MIDI screen using shared POOM header and controls.
 */
static void menu_midi_render_(void)
{
    poom_ui_frame_t frame;
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    poom_ui_frame_init(&frame);

    if(s_start_failed || s_status.error)
    {
        poom_ui_frame_header(&frame, "MIDI ERROR");
        poom_ui_text_draw(4, 19, "MIDI / IMU ERROR", WHITE);
        poom_ui_text_draw(4, 30, "CHECK DEVICE", WHITE);
        poom_ui_frame_controls(&frame, NULL, "RETRY", "EXIT");
    }
    else if(s_calibrating)
    {
        const unsigned percent =
            (s_status.calibration_percent <= MENU_MIDI_PERCENT_MAX)
                ? s_status.calibration_percent
                : MENU_MIDI_PERCENT_MAX;
        char text[8];
        poom_ui_frame_header(&frame, "CALIBRATION");
        poom_ui_text_draw(
            4, 16, s_status.sensor_wait ? "WAIT FOR IMU" : "HOLD STILL", WHITE);
        poom_arduboy_draw_rect(MENU_MIDI_CAL_X, MENU_MIDI_CAL_Y,
                               MENU_MIDI_CAL_WIDTH, MENU_MIDI_CAL_HEIGHT,
                               WHITE);
        poom_arduboy_fill_rect(MENU_MIDI_CAL_X + 1, MENU_MIDI_CAL_Y + 1,
                               (int16_t)((MENU_MIDI_CAL_WIDTH - 2U) * percent /
                                         MENU_MIDI_PERCENT_MAX),
                               MENU_MIDI_CAL_HEIGHT - 2, WHITE);
        (void)snprintf(text, sizeof(text), "%u%%", percent);
        poom_ui_text_draw(4, 44, text, WHITE);
        poom_ui_frame_controls(&frame, NULL, NULL, "EXIT");
    }
    else if(s_view == MENU_MIDI_VIEW_MAIN)
    {
        const poom_ui_list_t list = {
            .items        = s_main_items,
            .count        = MENU_MIDI_MAIN_COUNT,
            .selected     = s_main_selected,
            .visible_rows = MENU_MIDI_VISIBLE_ROWS,
        };
        poom_ui_frame_header(&frame, "POOM MIDI");
        frame.right = s_status.connected ? "BLE" : "PAIR";
        poom_ui_list_draw(&list);
        poom_ui_frame_controls(&frame, "CHOOSE", "SELECT", "EXIT");
    }
    else if(s_view == MENU_MIDI_VIEW_SETTINGS)
    {
        poom_ui_frame_header(&frame, menu_midi_is_melody_() ? "MELODY SETTINGS"
                                                            : "DRUM SETTINGS");
        menu_midi_draw_settings_();
        poom_ui_frame_controls(&frame, "<|EDIT", NULL, "BACK");
    }
    else
    {
        poom_ui_frame_header(&frame, menu_midi_is_melody_() ? "MIDI / MELODY"
                                                            : "MIDI / DRUM");
        frame.right = s_status.connected ? "BLE" : "PAIR";
        if(menu_midi_is_melody_())
        {
            menu_midi_draw_melody_();
        }
        else
        {
            menu_midi_draw_drum_();
        }
        poom_ui_frame_controls(&frame, "<SET",
                               menu_midi_is_melody_()
                                   ? "HOLD"
                                   : (s_status.enabled ? "PAUSE" : "ARM"),
                               "BACK");
    }

    poom_ui_frame_finish(&frame);
    poom_arduboy_display();
}

/**
 * @brief Release MIDI resources and return to the POOM launcher.
 */
static void menu_midi_exit_(void)
{
    s_active = false;
    if(s_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", menu_midi_on_button_,
                                       NULL);
        s_buttons_subscribed = false;
    }
    if(s_status_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb(POOM_MIDI_STATUS_TOPIC,
                                       menu_midi_on_status_, NULL);
        s_status_subscribed = false;
    }
    poom_motion_midi_stop();
    const uint8_t token = 1U;
    (void)poom_sbus_publish(MENU_MIDI_RESUME_TOPIC, &token, sizeof(token), 0);
}

/**
 * @brief Clamp an editable unsigned value after a one-step adjustment.
 * @param[in] value Current value.
 * @param[in] direction Negative for previous, positive for next.
 * @param[in] maximum Largest allowed value.
 * @return Adjusted value within range.
 */
static uint8_t menu_midi_adjust_(uint8_t value, int direction, uint8_t maximum)
{
    const int next = (int)value + direction;
    return (uint8_t)((next < 0) ? 0 : ((next > maximum) ? maximum : next));
}

/**
 * @brief Update the selected setting and send it to the motion worker.
 * @param[in] direction Negative for previous, positive for next.
 */
static void menu_midi_adjust_setting_(int direction)
{
    if(menu_midi_is_melody_())
    {
        switch(s_setting_selected)
        {
            case 0U:
                s_config.scale = (poom_midi_scale_t)menu_midi_adjust_(
                    (uint8_t)s_config.scale, direction,
                    (uint8_t)POOM_MIDI_MINOR);
                break;
            case 1U:
                s_config.tonic = menu_midi_adjust_(s_config.tonic, direction,
                                                   MENU_MIDI_NOTE_COUNT - 1U);
                break;
            case 2U:
                s_config.octave = menu_midi_adjust_(s_config.octave, direction,
                                                    MENU_MIDI_MAX_OCTAVE);
                break;
            case 3U:
                s_config.intensity = menu_midi_adjust_(
                    s_config.intensity, direction, MENU_MIDI_LEVEL_COUNT - 1U);
                break;
            case 4U:
                s_config.moving_note = direction > 0;
                break;
            default:
                return;
        }
    }
    else
    {
        switch(s_setting_selected)
        {
            case 0U:
                s_config.drum = menu_midi_adjust_(
                    s_config.drum, direction,
                    (uint8_t)(sizeof(s_drum_names) / sizeof(s_drum_names[0]) -
                              1U));
                s_hit_valid = false;
                break;
            case 1U:
                s_config.sensitivity =
                    menu_midi_adjust_(s_config.sensitivity, direction,
                                      MENU_MIDI_LEVEL_COUNT - 1U);
                break;
            case 2U:
                s_config.response = menu_midi_adjust_(
                    s_config.response, direction, MENU_MIDI_LEVEL_COUNT - 1U);
                break;
            default:
                return;
        }
    }
    poom_motion_midi_set_config(&s_config);
}

/**
 * @brief Stop any sounding note and disarm DRUM before leaving performance.
 */
static void menu_midi_pause_performance_(void)
{
    poom_motion_midi_pause();
    s_status.playing = false;
    s_status.enabled = false;
}

/**
 * @brief Start calibration after silencing the current MIDI output.
 */
static void menu_midi_begin_calibration_(void)
{
    poom_motion_midi_calibrate();
    s_status.calibrated          = false;
    s_status.calibration_percent = 0U;
    s_calibrating                = true;
    s_calibration_pending        = true;
}

/**
 * @brief Process button input without changing MIDI from the display context.
 * @param[in] msg SBUS button event.
 * @param[in] user Unused subscriber context.
 */
static void menu_midi_on_button_(const poom_sbus_msg_t* msg, void* user)
{
    (void)user;
    if(!s_active || (msg == NULL) || (msg->len < sizeof(button_event_msg_t)))
    {
        return;
    }

    button_event_msg_t event;
    (void)memcpy(&event, msg->data, sizeof(event));

    /* Release must work even after a screen change or loss of the sensor. */
    if((event.button == BUTTON_A) && (event.event == BUTTON_PRESS_UP))
    {
        if(s_a_state == MENU_MIDI_A_HELD_PERFORMANCE)
        {
            s_a_state = MENU_MIDI_A_RELEASED_PERFORMANCE;
            poom_motion_midi_gate(false);
        }
        return;
    }

    /* A performance press can emit a delayed click after changing screens. */
    if((event.button == BUTTON_A) && (event.event == BUTTON_SINGLE_CLICK) &&
       (s_a_state == MENU_MIDI_A_RELEASED_PERFORMANCE))
    {
        s_a_state = MENU_MIDI_A_IDLE;
        return;
    }
    if((event.button == BUTTON_A) && (event.event == BUTTON_PRESS_DOWN) &&
       ((s_view != MENU_MIDI_VIEW_PERFORMANCE) || s_calibrating ||
        s_start_failed || s_status.error))
    {
        s_a_state = MENU_MIDI_A_IDLE;
        return;
    }

    if((event.event == BUTTON_PRESS_DOWN) &&
       (s_view == MENU_MIDI_VIEW_PERFORMANCE) && !s_calibrating &&
       !s_start_failed && !s_status.error)
    {
        if(event.button == BUTTON_A)
        {
            if(s_a_state != MENU_MIDI_A_HELD_PERFORMANCE)
            {
                s_a_state = MENU_MIDI_A_HELD_PERFORMANCE;
                if(menu_midi_is_melody_())
                {
                    poom_motion_midi_gate(true);
                }
                else
                {
                    poom_motion_midi_toggle_drums();
                }
                menu_midi_render_();
            }
        }
        else if((event.button == BUTTON_B) || (event.button == BUTTON_LEFT) ||
                (event.button == BUTTON_RIGHT))
        {
            menu_midi_pause_performance_();
            menu_midi_render_();
        }
        return;
    }

    if(event.event != BUTTON_SINGLE_CLICK)
    {
        return;
    }
    if(event.button == BUTTON_B)
    {
        if(s_calibrating || s_start_failed || s_status.error ||
           (s_view == MENU_MIDI_VIEW_MAIN))
        {
            menu_midi_exit_();
            return;
        }
        if(s_view == MENU_MIDI_VIEW_SETTINGS)
        {
            s_view = MENU_MIDI_VIEW_PERFORMANCE;
        }
        else
        {
            s_view = MENU_MIDI_VIEW_MAIN;
        }
        menu_midi_render_();
        return;
    }
    if(s_start_failed || s_status.error)
    {
        if(event.button == BUTTON_A)
        {
            if(s_start_failed)
            {
                s_start_failed = !poom_motion_midi_start();
                if(!s_start_failed)
                {
                    s_status.error               = false;
                    s_status.calibrated          = false;
                    s_status.calibration_percent = 0U;
                    s_calibrating                = true;
                    s_calibration_pending        = false;
                }
            }
            else
            {
                s_status.error = false;
                menu_midi_begin_calibration_();
            }
            menu_midi_render_();
        }
        return;
    }
    if(s_calibrating)
    {
        return;
    }

    if(s_view == MENU_MIDI_VIEW_MAIN)
    {
        if((event.button == BUTTON_UP) && (s_main_selected > 0U))
        {
            s_main_selected--;
        }
        else if((event.button == BUTTON_DOWN) &&
                (s_main_selected + 1U < MENU_MIDI_MAIN_COUNT))
        {
            s_main_selected++;
        }
        else if(event.button == BUTTON_A)
        {
            if((s_main_selected == MENU_MIDI_MAIN_DRUM) ||
               (s_main_selected == MENU_MIDI_MAIN_MELODY))
            {
                const poom_midi_mode_t mode =
                    (s_main_selected == MENU_MIDI_MAIN_DRUM) ? POOM_MIDI_DRUM
                                                             : POOM_MIDI_MELODY;
                menu_midi_pause_performance_();
                if(s_config.mode != mode)
                {
                    s_config.mode = mode;
                    poom_motion_midi_set_config(&s_config);
                }
                s_hit_valid = false;
                s_view      = MENU_MIDI_VIEW_PERFORMANCE;
            }
            else if(s_main_selected == MENU_MIDI_MAIN_CALIBRATION)
            {
                menu_midi_begin_calibration_();
            }
        }
    }
    else if(s_view == MENU_MIDI_VIEW_PERFORMANCE)
    {
        if((event.button == BUTTON_LEFT) || (event.button == BUTTON_RIGHT))
        {
            s_setting_selected = 0U;
            s_view             = MENU_MIDI_VIEW_SETTINGS;
        }
    }
    else if(s_view == MENU_MIDI_VIEW_SETTINGS)
    {
        const size_t count = menu_midi_setting_count_();
        if((event.button == BUTTON_UP) && (s_setting_selected > 0U))
        {
            s_setting_selected--;
        }
        else if((event.button == BUTTON_DOWN) &&
                ((size_t)s_setting_selected + 1U < count))
        {
            s_setting_selected++;
        }
        else if(event.button == BUTTON_LEFT)
        {
            menu_midi_adjust_setting_(-1);
        }
        else if(event.button == BUTTON_RIGHT)
        {
            menu_midi_adjust_setting_(1);
        }
    }
    menu_midi_render_();
}

/**
 * @brief Update the UI from a worker status notification.
 * @param[in] msg SBUS status notification.
 * @param[in] user Unused subscriber context.
 */
static void menu_midi_on_status_(const poom_sbus_msg_t* msg, void* user)
{
    (void)msg;
    (void)user;
    if(!s_active)
    {
        return;
    }

    poom_midi_status_t status;
    poom_motion_midi_get_status(&status);
    /* Wait for the worker to acknowledge a requested calibration. */
    if(s_calibration_pending && status.calibrated && !status.error)
    {
        return;
    }
    s_calibration_pending = false;
    const bool changed =
        (status.connected != s_status.connected) ||
        (status.calibrated != s_status.calibrated) ||
        (status.enabled != s_status.enabled) ||
        (status.playing != s_status.playing) ||
        (status.error != s_status.error) ||
        (status.sensor_wait != s_status.sensor_wait) ||
        (status.calibration_percent != s_status.calibration_percent) ||
        (status.note != s_status.note) ||
        (status.velocity != s_status.velocity) ||
        (status.hit_count != s_status.hit_count);
    s_status = status;
    if(s_status.calibrated)
    {
        s_calibrating = false;
    }
    else if(!s_status.error)
    {
        s_calibrating = true;
    }
    if(s_status.hit_count != s_last_hit)
    {
        s_last_hit          = s_status.hit_count;
        s_hit_valid         = true;
        s_hit_display_until = menu_midi_now_ms_() + MENU_MIDI_HIT_DISPLAY_MS;
    }
    const bool expired =
        s_hit_valid &&
        ((int32_t)(s_hit_display_until - menu_midi_now_ms_()) <= 0);
    if(expired)
    {
        s_hit_valid = false;
    }
    if(changed || expired)
    {
        menu_midi_render_();
    }
}

/**
 * @brief Initialize the MIDI menu and start the motion MIDI worker.
 */
void menu_midi_init(void)
{
    s_active              = true;
    s_main_selected       = 0U;
    s_setting_selected    = 0U;
    s_view                = MENU_MIDI_VIEW_MAIN;
    s_a_state             = MENU_MIDI_A_IDLE;
    s_start_failed        = false;
    s_calibration_pending = false;
    s_calibrating         = true;
    s_hit_valid           = false;
    s_last_hit            = 0U;
    s_hit_display_until   = 0U;
    (void)memset(&s_status, 0, sizeof(s_status));
    poom_motion_midi_get_config(&s_config);

    s_buttons_subscribed =
        poom_sbus_subscribe_cb("input/button", menu_midi_on_button_, NULL);
    s_status_subscribed = poom_sbus_subscribe_cb(POOM_MIDI_STATUS_TOPIC,
                                                 menu_midi_on_status_, NULL);
    if(!s_buttons_subscribed || !s_status_subscribed)
    {
        menu_midi_exit_();
        return;
    }
    menu_midi_render_();
    s_start_failed = !poom_motion_midi_start();
    if(s_start_failed)
    {
        menu_midi_render_();
    }
}
