// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "menu_plot.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "Arduboy2.h"
#include "button_driver.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "input_events.h"
#include "poom_ble_plot.h"
#include "poom_imu_plot.h"
#include "poom_imu_stream.h"
#include "poom_led_rainbow.h"
#include "poom_sbus.h"
#include "poom_ui_menu.h"

#define POOM_MENU_RESUME_TOPIC "poom/menu/resume"
#define MENU_PLOT_REFRESH_MS (60U)
#define MENU_PLOT_STACK (4096U)
#define MENU_PLOT_PRIO (4U)
#define MENU_PLOT_DEVICE_NAME "PPLOT"
#define MENU_PLOT_SAMPLE_MAX_AGE_MS (600U)
#define MENU_PLOT_AXIS_COUNT (3U)
#define MENU_PLOT_AXIS_FIRST_Y (21)
#define MENU_PLOT_AXIS_ROW_STEP (10)
#define MENU_PLOT_FONT_CHAR_WIDTH (6)
#define MENU_PLOT_VALUE_LIMIT (9999)
#define MENU_PLOT_LEFT_AXIS_X (4)
#define MENU_PLOT_LEFT_VALUE_RIGHT (60)
#define MENU_PLOT_RIGHT_AXIS_X (67)
#define MENU_PLOT_RIGHT_VALUE_RIGHT (124)
#define MENU_PLOT_UNIT_Y (12)
#define MENU_PLOT_TILT_CX (103)
#define MENU_PLOT_TILT_CY (34)
#define MENU_PLOT_TILT_R (13)
#define MENU_PLOT_TILT_DOT_RADIUS (1)
#define MENU_PLOT_TILT_MG_PER_PIXEL (100)
#define MENU_PLOT_GYRO_BAR_SCALE_DPS (250)
#define MENU_PLOT_GYRO_BAR_X (17)
#define MENU_PLOT_GYRO_BAR_WIDTH (63)
#define MENU_PLOT_GYRO_BAR_HEIGHT (8)
#define MENU_PLOT_GYRO_BAR_HALF ((MENU_PLOT_GYRO_BAR_WIDTH - 3) / 2)
#define MENU_PLOT_STATUS_RIGHT_X (125)
#define MENU_PLOT_STATUS_RADIUS (2)
#define MENU_PLOT_STATUS_GAP (3)
#define MENU_PLOT_STATUS_Y (3)

#ifndef BUTTON_SINGLE_CLICK
#define BUTTON_SINGLE_CLICK 4
#endif

static bool s_plot_active = false;
static bool s_plot_buttons_subscribed = false;
static volatile bool s_plot_exit_requested = false;
static TaskHandle_t s_plot_task = NULL;
static imuplot_mode_t s_plot_mode = IMUPLOT_ACCEL_ONLY;

static void menu_plot_on_button_(const poom_sbus_msg_t *msg, void *user);
static void menu_plot_task_(void *arg);
static void menu_plot_exit_(void);

/**
 * @brief Internal helper for `menu_plot_round_i32`.
 *
 * @param[in] v Parameter passed to the helper.
 * @return int32_t
 */
static int32_t menu_plot_round_i32_(float v)
{
    if (v >= 0.0f)
    {
        return (int32_t)(v + 0.5f);
    }

    return (int32_t)(v - 0.5f);
}

/**
 * @brief Returns the display label for the current state.
 *
 * @param[in] mode Parameter passed to the helper.
 * @return const char *
 */
static const char *menu_plot_mode_label_(imuplot_mode_t mode)
{
    switch (mode)
    {
        case IMUPLOT_ACCEL_ONLY:
            return "PLOT / ACC";

        case IMUPLOT_GYRO_ONLY:
            return "PLOT / GYR";

        case IMUPLOT_ACCEL_GYRO:
            return "PLOT / 6AX";

        default:
            return "PLOT";
    }
}

/**
 * @brief Internal helper for `menu_plot_series_count`.
 *
 * @param[in] mode Parameter passed to the helper.
 * @return uint8_t
 */
static uint8_t menu_plot_series_count_(imuplot_mode_t mode)
{
    return (mode == IMUPLOT_ACCEL_GYRO) ? 6U : 3U;
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] ax_mg Parameter passed to the helper.
 * @param[in] ay_mg Parameter passed to the helper.
 * @param[in] valid Whether the acceleration sample is recent.
 * @return void
 */
static void menu_plot_draw_tilt_indicator_(int32_t ax_mg, int32_t ay_mg, bool valid)
{
    poom_arduboy_draw_circle(MENU_PLOT_TILT_CX, MENU_PLOT_TILT_CY, MENU_PLOT_TILT_R, WHITE);
    poom_arduboy_draw_fast_hline(MENU_PLOT_TILT_CX - MENU_PLOT_TILT_R,
                                 MENU_PLOT_TILT_CY,
                                 (2 * MENU_PLOT_TILT_R) + 1,
                                 WHITE);
    poom_arduboy_draw_fast_vline(MENU_PLOT_TILT_CX,
                                 MENU_PLOT_TILT_CY - MENU_PLOT_TILT_R,
                                 (2 * MENU_PLOT_TILT_R) + 1,
                                 WHITE);
    if (valid)
    {
        const int32_t dot_limit = MENU_PLOT_TILT_R - MENU_PLOT_TILT_DOT_RADIUS - 1;
        int32_t dx = ax_mg / MENU_PLOT_TILT_MG_PER_PIXEL;
        int32_t dy = -(ay_mg / MENU_PLOT_TILT_MG_PER_PIXEL);
        if (dx > dot_limit)
        {
            dx = dot_limit;
        }
        if (dx < -dot_limit)
        {
            dx = -dot_limit;
        }
        if (dy > dot_limit)
        {
            dy = dot_limit;
        }
        if (dy < -dot_limit)
        {
            dy = -dot_limit;
        }
        while ((dx * dx + dy * dy) > (dot_limit * dot_limit))
        {
            if (dx > 0)
            {
                --dx;
            }
            else if (dx < 0)
            {
                ++dx;
            }
            if (dy > 0)
            {
                --dy;
            }
            else if (dy < 0)
            {
                ++dy;
            }
        }
        poom_arduboy_fill_rect((int16_t)(MENU_PLOT_TILT_CX + dx - MENU_PLOT_TILT_DOT_RADIUS),
                               (int16_t)(MENU_PLOT_TILT_CY + dy - MENU_PLOT_TILT_DOT_RADIUS),
                               2 * MENU_PLOT_TILT_DOT_RADIUS + 1,
                               2 * MENU_PLOT_TILT_DOT_RADIUS + 1, WHITE);
    }
}

/**
 * @brief Internal helper for `menu_plot_prepare_values`.
 *
 * @param[in] data Parameter passed to the helper.
 * @param[in] mode Parameter passed to the helper.
 * @param[in] out_values Parameter passed to the helper.
 * @return size_t
 */
static size_t menu_plot_prepare_values_(const poom_imu_data_t *data,
                                        imuplot_mode_t mode,
                                        float *out_values)
{
    if ((data == NULL) || (out_values == NULL))
    {
        return 0U;
    }

    if (mode == IMUPLOT_GYRO_ONLY)
    {
        out_values[0] = data->angular_rate_mdps[0] / 1000.0f;
        out_values[1] = data->angular_rate_mdps[1] / 1000.0f;
        out_values[2] = data->angular_rate_mdps[2] / 1000.0f;
        return 3U;
    }

    out_values[0] = data->acceleration_mg[0] / 1000.0f;
    out_values[1] = data->acceleration_mg[1] / 1000.0f;
    out_values[2] = data->acceleration_mg[2] / 1000.0f;

    if (mode == IMUPLOT_ACCEL_GYRO)
    {
        out_values[3] = data->angular_rate_mdps[0] / 1000.0f;
        out_values[4] = data->angular_rate_mdps[1] / 1000.0f;
        out_values[5] = data->angular_rate_mdps[2] / 1000.0f;
        return 6U;
    }

    return 3U;
}

/**
 * @brief Draw a right-aligned axis value, or a placeholder for stale data.
 * @param[in] right Right edge of the value column.
 * @param[in] y Row position before the shared frame layout.
 * @param[in] value Rounded sensor value.
 * @param[in] valid Whether this channel has a recent sample.
 */
static void menu_plot_draw_value_(int16_t right, int16_t y, int32_t value, bool valid)
{
    char text[12];
    if (!valid)
    {
        (void)snprintf(text, sizeof(text), "--");
    }
    else if ((value > MENU_PLOT_VALUE_LIMIT) || (value < -MENU_PLOT_VALUE_LIMIT))
    {
        (void)snprintf(text, sizeof(text), "OVER");
    }
    else
    {
        (void)snprintf(text, sizeof(text), "%+ld", (long)value);
    }
    poom_arduboy_set_cursor((int16_t)(right - (int16_t)(strlen(text) * MENU_PLOT_FONT_CHAR_WIDTH)), y);
    (void)poom_arduboy_print(text);
}

/**
 * @brief Draw an axis label and its value in a single column.
 * @param[in] x Horizontal position of the axis label.
 * @param[in] right Right edge of the value column.
 * @param[in] y Row position before the shared frame layout.
 * @param[in] axis X, Y or Z label.
 * @param[in] value Rounded sensor value.
 * @param[in] valid Whether this channel has a recent sample.
 */
static void menu_plot_draw_axis_(int16_t x, int16_t right, int16_t y,
                                 const char *axis, int32_t value, bool valid)
{
    poom_ui_text_draw(x, (int16_t)(y + 1), axis, WHITE);
    menu_plot_draw_value_(right, y, value, valid);
}

/**
 * @brief Draw a signed gyroscope bar clipped to the displayed visual scale.
 * @param[in] y Row position before the shared frame layout.
 * @param[in] value Angular rate in degrees per second.
 * @param[in] valid Whether this channel has a recent sample.
 */
static void menu_plot_draw_gyro_bar_(int16_t y, int32_t value, bool valid)
{
    const int16_t center = MENU_PLOT_GYRO_BAR_X + MENU_PLOT_GYRO_BAR_WIDTH / 2;
    poom_arduboy_draw_rect(MENU_PLOT_GYRO_BAR_X, y, MENU_PLOT_GYRO_BAR_WIDTH,
                           MENU_PLOT_GYRO_BAR_HEIGHT, WHITE);
    poom_arduboy_draw_fast_vline(center, (int16_t)(y + 1), MENU_PLOT_GYRO_BAR_HEIGHT - 2, WHITE);
    if (!valid)
    {
        return;
    }
    if (value > MENU_PLOT_GYRO_BAR_SCALE_DPS)
    {
        value = MENU_PLOT_GYRO_BAR_SCALE_DPS;
    }
    if (value < -MENU_PLOT_GYRO_BAR_SCALE_DPS)
    {
        value = -MENU_PLOT_GYRO_BAR_SCALE_DPS;
    }
    const int32_t magnitude = (value < 0) ? -value : value;
    int16_t width = (int16_t)(magnitude * MENU_PLOT_GYRO_BAR_HALF / MENU_PLOT_GYRO_BAR_SCALE_DPS);
    if ((magnitude > 0) && (width == 0))
    {
        width = 1;
    }
    if (width > 0)
    {
        const int16_t start = (value < 0) ? (int16_t)(center - width) : (int16_t)(center + 1);
        poom_arduboy_fill_rect(start, (int16_t)(y + 2), width, MENU_PLOT_GYRO_BAR_HEIGHT - 4, WHITE);
    }
}

/**
 * @brief Render the selected IMU view and BLE connection state.
 * @param[in] data Last sensor sample, or NULL before the first read.
 * @param[in] mode Selected view and stream mode.
 * @param[in] ble_connected Whether a BLE client is connected.
 * @param[in] accel_valid Whether acceleration has a recent sample.
 * @param[in] gyro_valid Whether angular rate has a recent sample.
 */
static void menu_plot_render_(const poom_imu_data_t *data, imuplot_mode_t mode,
                              bool ble_connected, bool accel_valid, bool gyro_valid)
{
    static const char *const axes[MENU_PLOT_AXIS_COUNT] = {"X", "Y", "Z"};
    int32_t acceleration[MENU_PLOT_AXIS_COUNT] = {0};
    int32_t angular_rate[MENU_PLOT_AXIS_COUNT] = {0};
    if (data == NULL)
    {
        accel_valid = false;
        gyro_valid = false;
    }
    else
    {
        for (size_t i = 0U; i < MENU_PLOT_AXIS_COUNT; ++i)
        {
            if (accel_valid)
            {
                acceleration[i] = menu_plot_round_i32_(data->acceleration_mg[i]);
            }
            if (gyro_valid)
            {
                angular_rate[i] = menu_plot_round_i32_(data->angular_rate_mdps[i] / 1000.0f);
            }
        }
    }

    poom_ui_frame_t frame;
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    poom_ui_frame_init(&frame);
    poom_ui_frame_header(&frame, menu_plot_mode_label_(mode));
    const char *ble_status = ble_connected ? "BLE" : "PAIRING";
    frame.right = ble_status;

    if (mode == IMUPLOT_GYRO_ONLY)
    {
        char scale_label[20];
        (void)snprintf(scale_label, sizeof(scale_label), "GYR DPS +/-%u",
                       (unsigned)MENU_PLOT_GYRO_BAR_SCALE_DPS);
        poom_ui_text_draw(MENU_PLOT_LEFT_AXIS_X, MENU_PLOT_UNIT_Y, scale_label, WHITE);
        for (size_t i = 0U; i < MENU_PLOT_AXIS_COUNT; ++i)
        {
            const int16_t y = (int16_t)(MENU_PLOT_AXIS_FIRST_Y + i * MENU_PLOT_AXIS_ROW_STEP);
            poom_ui_text_draw(MENU_PLOT_LEFT_AXIS_X, (int16_t)(y + 1), axes[i], WHITE);
            menu_plot_draw_gyro_bar_(y, angular_rate[i], gyro_valid);
            menu_plot_draw_value_(MENU_PLOT_RIGHT_VALUE_RIGHT, y, angular_rate[i], gyro_valid);
        }
    }
    else
    {
        poom_ui_text_draw(MENU_PLOT_LEFT_AXIS_X, MENU_PLOT_UNIT_Y, "ACC MG", WHITE);
        if (mode == IMUPLOT_ACCEL_GYRO)
        {
            poom_ui_text_draw(MENU_PLOT_RIGHT_AXIS_X, MENU_PLOT_UNIT_Y, "GYR DPS", WHITE);
        }
        for (size_t i = 0U; i < MENU_PLOT_AXIS_COUNT; ++i)
        {
            const int16_t y = (int16_t)(MENU_PLOT_AXIS_FIRST_Y + i * MENU_PLOT_AXIS_ROW_STEP);
            menu_plot_draw_axis_(MENU_PLOT_LEFT_AXIS_X, MENU_PLOT_LEFT_VALUE_RIGHT, y,
                                 axes[i], acceleration[i], accel_valid);
            if (mode == IMUPLOT_ACCEL_GYRO)
            {
                menu_plot_draw_axis_(MENU_PLOT_RIGHT_AXIS_X, MENU_PLOT_RIGHT_VALUE_RIGHT, y,
                                     axes[i], angular_rate[i], gyro_valid);
            }
        }
        if (mode == IMUPLOT_ACCEL_ONLY)
        {
            menu_plot_draw_tilt_indicator_(acceleration[0], acceleration[1], accel_valid);
        }
    }

    poom_ui_frame_controls_ex(&frame, "ACC/GYR", NULL, "6AX", "BACK");
    poom_ui_frame_finish(&frame);
    const int16_t status_x = (int16_t)(MENU_PLOT_STATUS_RIGHT_X - poom_ui_text_width(ble_status) -
                                       MENU_PLOT_STATUS_RADIUS - MENU_PLOT_STATUS_GAP);
    poom_arduboy_draw_circle(status_x, MENU_PLOT_STATUS_Y, MENU_PLOT_STATUS_RADIUS, BLACK);
    if (ble_connected)
    {
        poom_arduboy_fill_rect((int16_t)(status_x - 1), MENU_PLOT_STATUS_Y - 1, 3, 3, BLACK);
    }
    poom_arduboy_display();
}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @return void
 */
static void menu_plot_exit_(void)
{
    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();

    s_plot_active = false;
    s_plot_exit_requested = false;

    poom_ble_plot_stop();
    poom_led_rainbow_stop();

    if (s_plot_task != NULL)
    {
        if (s_plot_task != current_task)
        {
            TaskHandle_t task = s_plot_task;
            s_plot_task = NULL;
            vTaskDelete(task);
        }
        else
        {
            s_plot_task = NULL;
        }
    }

    if (s_plot_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", menu_plot_on_button_, "menu_plot");
        s_plot_buttons_subscribed = false;
    }

    const uint8_t token = 1;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
}

/**
 * @brief Handles button events for this menu module.
 *
 * @param[in] msg Parameter passed to the helper.
 * @param[in] user Parameter passed to the helper.
 * @return void
 */
static void menu_plot_on_button_(const poom_sbus_msg_t *msg, void *user)
{
    (void)user;

    if (!s_plot_active)
    {
        return;
    }

    if ((msg == NULL) || (msg->len < sizeof(button_event_msg_t)))
    {
        return;
    }

    button_event_msg_t ev;
    memcpy(&ev, msg->data, sizeof(ev));

    if (ev.event != BUTTON_SINGLE_CLICK)
    {
        return;
    }

    if (ev.button == BUTTON_B)
    {
        s_plot_exit_requested = true;
        return;
    }

    if (ev.button == BUTTON_UP)
    {
        s_plot_mode = IMUPLOT_ACCEL_ONLY;
    }
    else if (ev.button == BUTTON_DOWN)
    {
        s_plot_mode = IMUPLOT_GYRO_ONLY;
    }
    else if (ev.button == BUTTON_RIGHT)
    {
        s_plot_mode = IMUPLOT_ACCEL_GYRO;
    }
    else
    {
        return;
    }

    (void)poom_ble_plot_set_series_count(menu_plot_series_count_(s_plot_mode));
}

/**
 * @brief Runs the internal task for this menu module.
 *
 * @param[in] arg Parameter passed to the helper.
 * @return void
 */
static void menu_plot_task_(void *arg)
{
    poom_imu_data_t data = {0};
    TickType_t last_accel = 0;
    TickType_t last_gyro = 0;
    bool seen_accel = false;
    bool seen_gyro = false;

    (void)arg;

    (void)poom_ble_plot_set_series_count(menu_plot_series_count_(s_plot_mode));

    while (s_plot_active)
    {
        bool ble_connected;
        bool sample_ready;

        if (s_plot_exit_requested)
        {
            menu_plot_exit_();
            break;
        }

        sample_ready = poom_imu_stream_read_data(&data);
        ble_connected = poom_ble_plot_is_connected();
        const TickType_t now = xTaskGetTickCount();
        if (data.acceleration_fresh)
        {
            last_accel = now;
            seen_accel = true;
        }
        if (data.angular_rate_fresh)
        {
            last_gyro = now;
            seen_gyro = true;
        }
        const bool accel_valid = seen_accel &&
            ((TickType_t)(now - last_accel) <= pdMS_TO_TICKS(MENU_PLOT_SAMPLE_MAX_AGE_MS));
        const bool gyro_valid = seen_gyro &&
            ((TickType_t)(now - last_gyro) <= pdMS_TO_TICKS(MENU_PLOT_SAMPLE_MAX_AGE_MS));
        const imuplot_mode_t mode = s_plot_mode;

        menu_plot_render_(&data, mode, ble_connected, accel_valid, gyro_valid);

        if (sample_ready && ble_connected)
        {
            float values[6];
            size_t count = menu_plot_prepare_values_(&data, mode, values);
            if (count > 0U)
            {
                (void)poom_ble_plot_send_line(values, count);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(MENU_PLOT_REFRESH_MS));
    }

    s_plot_task = NULL;
    vTaskDelete(NULL);
}

void menu_plot_init(void)
{
    s_plot_active = true;
    s_plot_exit_requested = false;
    s_plot_mode = IMUPLOT_ACCEL_ONLY;

    if (!s_plot_buttons_subscribed)
    {
        if (poom_sbus_subscribe_cb("input/button", menu_plot_on_button_, "menu_plot"))
        {
            s_plot_buttons_subscribed = true;
        }
        else
        {
            s_plot_active = false;
            const uint8_t token = 1;
            (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
            return;
        }
    }

    poom_imu_stream_init();
    if (poom_ble_plot_init(MENU_PLOT_DEVICE_NAME) == 0)
    {
        poom_ble_plot_set_format(',', 2);
    }

    menu_plot_render_(NULL, s_plot_mode, false, false, false);

    if (xTaskCreate(menu_plot_task_,
                    "menu_plot",
                    MENU_PLOT_STACK,
                    NULL,
                    MENU_PLOT_PRIO,
                    &s_plot_task) != pdPASS)
    {
        menu_plot_exit_();
    }
}
