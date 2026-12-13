// SPDX-License-Identifier: GPL-3.0-or-later
/** @file menu_wifi_csi.c
 * @brief Passive AP selection and CSI-based RF motion estimation interface.
 *
 * A worker owns the PSRAM-backed session and receiver. A separate scan task
 * reports completion through the event queue before the session is released.
 */
#include "menu_wifi_csi.h"

#include "Arduboy2.h"
#include "button_driver.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "input_events.h"
#include "poom_sbus.h"
#include "poom_wifi_csi.h"
#include "poom_wifi_ctrl.h"
#include "poom_wifi_scanner.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CSI_VISIBLE_APS           4U
#define CSI_AP_LABEL_CHARS        13U
#define CSI_AP_SCROLL_MS          250U
#define CSI_AP_SCROLL_GAP         3U
#define CSI_STOP_ATTEMPTS         500U
#define CSI_STOP_POLL_MS          10U
#define CSI_SCAN_DWELL_MS         100U
#define CSI_SCAN_STACK            4096U
#define CSI_SCAN_PRIORITY         4U
#define CSI_EVENT_WAIT_MS         30U
#define CSI_RETRY_DELAY_MS        250U
#define CSI_QUEUE_LENGTH          12U
#define CSI_TASK_STACK            6144U
#define CSI_TASK_PRIORITY         4U
#define CSI_SSID_MAX_BYTES        32U
#define CSI_ASCII_MIN             32U
#define CSI_ASCII_LIMIT           127U
#define CSI_HISTORY_GAP           UINT8_MAX
#define CSI_PERCENT_MAX           100U
#define CSI_GRAPH_LEFT            2
#define CSI_GRAPH_WIDTH           124
#define CSI_GRAPH_BOTTOM          52
#define CSI_GRAPH_BAR_HEIGHT      26U
#define CSI_GRAPH_BAR_WIDTH       3
#define CSI_GRAPH_GRID_TOP        27
#define CSI_GRAPH_GRID_STEP       8
#define CSI_GRAPH_GRID_DOT_STEP   4
#define CSI_GRAPH_SAMPLES_PER_BAR 2U
#define CSI_GRAPH_DENSITY_LOW_MAX 33U
#define CSI_GRAPH_DENSITY_MID_MAX 66U
#define CSI_RENDER_MS             100U
#define CSI_CAL_BAR_X             10
#define CSI_CAL_BAR_Y             28
#define CSI_CAL_BAR_WIDTH         108
#define CSI_CAL_BAR_HEIGHT        10

typedef enum
{
    CSI_SCAN,
    CSI_APS,
    CSI_RUN,
    CSI_ERROR
} csi_view_t;
typedef struct
{
    bool scan_done;
    uint8_t button;
    esp_err_t error;
} csi_event_t;
typedef struct
{
    poom_wifi_csi_t* receiver;
    QueueHandle_t events;
    wifi_ap_record_t aps[POOM_WIFI_SCANNER_MAX_AP];
    poom_csi_status_t status;
    uint16_t count;
    uint16_t selected;
    uint32_t selected_ms;
    csi_view_t view;
    esp_err_t error;
    bool scanning;
    bool cancel;
    bool subscribed;
    bool diagnostics;
} csi_ui_t;
static csi_ui_t* s_ui;
static portMUX_TYPE s_input_lock = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t s_input_queue;
static bool s_stop_requested;
static const char s_user[] = "wifi_csi_ui";
/** @brief Check whether a CSI UI session is active or tearing down.
 * @return True while the session owns its UI resources.
 */
bool menu_wifi_csi_is_active(void)
{
    portENTER_CRITICAL(&s_input_lock);
    const bool active = s_ui != NULL;
    portEXIT_CRITICAL(&s_input_lock);
    return active;
}
/** @brief Request shutdown and wait up to approximately five seconds.
 * @return True if the session was released; false if it remains active.
 */
bool menu_wifi_csi_stop(void)
{
    portENTER_CRITICAL(&s_input_lock);
    s_stop_requested = true;
    portEXIT_CRITICAL(&s_input_lock);
    for(unsigned i = 0; i < CSI_STOP_ATTEMPTS && menu_wifi_csi_is_active(); ++i)
    {
        vTaskDelay(pdMS_TO_TICKS(CSI_STOP_POLL_MS));
    }
    return !menu_wifi_csi_is_active();
}
/** @brief Return control to the application launcher. */
static void wifi_csi_resume_menu_(void)
{
    const uint8_t token = 1;
    (void)poom_sbus_publish("poom/menu/resume", &token, 1, 0);
}
/** @brief Draw a clipped line using the standard display font.
 * @param y Vertical display position in pixels.
 * @param text NUL-terminated text to display.
 */
static void wifi_csi_draw_line_(unsigned y, const char* text)
{
    char trim[22];
    snprintf(trim, sizeof(trim), "%.21s", text);
    poom_arduboy_set_cursor(0, y);
    (void)poom_arduboy_print(trim);
}
/** @brief Read task time in milliseconds, modulo 2^32.
 * @return Current FreeRTOS tick count converted to milliseconds.
 */
static uint32_t wifi_csi_now_ms_(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}
/** @brief Format and scroll the selected AP name within its display column.
 * @param s Active UI session containing the selection timestamp.
 * @param ap Scanned access point whose SSID is displayed.
 * @param selected Whether this row is selected.
 * @param out Destination buffer with at least one byte of capacity.
 * @param out_len Destination capacity in bytes.
 */
static void wifi_csi_format_ap_label_(const csi_ui_t* s,
                                      const wifi_ap_record_t* ap,
                                      bool selected,
                                      char* out,
                                      size_t out_len)
{
    char name[CSI_SSID_MAX_BYTES + 1U];
    size_t length = 0U;
    while(length < CSI_SSID_MAX_BYTES && ap->ssid[length])
    {
        const uint8_t c = ap->ssid[length];
        name[length] =
            (c >= CSI_ASCII_MIN && c < CSI_ASCII_LIMIT) ? (char)c : '?';
        ++length;
    }
    name[length] = '\0';
    if(!length)
    {
        (void)snprintf(name, sizeof(name), "<hidden>");
        length = strlen(name);
    }
    if(!selected || length <= CSI_AP_LABEL_CHARS)
    {
        (void)snprintf(out, out_len, "%.*s", CSI_AP_LABEL_CHARS, name);
        return;
    }
    const size_t cycle = length + CSI_AP_SCROLL_GAP;
    const size_t phase =
        ((wifi_csi_now_ms_() - s->selected_ms) / CSI_AP_SCROLL_MS) % cycle;
    size_t used = 0U;
    while(used < CSI_AP_LABEL_CHARS && used + 1U < out_len)
    {
        const size_t source = (phase + used) % cycle;
        out[used++]         = source < length ? name[source] : ' ';
    }
    out[used] = '\0';
}
/** @brief Enqueue a single-click event while the session accepts input.
 * @param msg Bus message containing the button event.
 * @param user Unused subscriber context.
 * @note A full queue drops the click; the callback never blocks on input.
 */
static void wifi_csi_button_cb_(const poom_sbus_msg_t* msg, void* user)
{
    (void)user;
    if(!msg || msg->len < sizeof(button_event_msg_t))
    {
        return;
    }
    button_event_msg_t button;
    memcpy(&button, msg->data, sizeof(button));
    if(button.event != BUTTON_SINGLE_CLICK)
    {
        return;
    }
    const csi_event_t event = {.button = button.button};
    portENTER_CRITICAL(&s_input_lock);
    if(s_input_queue)
    {
        (void)xQueueSend(s_input_queue, &event, 0);
    }
    portEXIT_CRITICAL(&s_input_lock);
}
/** @brief Read scan cancellation and external stop requests under the lock.
 * @param s Active session shared by the worker and scan task.
 * @return True if either cancellation source is set.
 */
static bool wifi_csi_cancelled_(csi_ui_t* s)
{
    portENTER_CRITICAL(&s_input_lock);
    bool value = s->cancel || s_stop_requested;
    portEXIT_CRITICAL(&s_input_lock);
    return value;
}
/** @brief Perform a passive scan and notify the session-owning worker.
 * @param arg Active session, valid until the completion event is received.
 * @note The blocking completion send is the scan task's lifetime barrier.
 */
static void wifi_csi_scan_task_(void* arg)
{
    csi_ui_t* s                     = arg;
    const wifi_scan_config_t config = {.show_hidden = true,
                                       .scan_type   = WIFI_SCAN_TYPE_PASSIVE,
                                       .scan_time.passive = CSI_SCAN_DWELL_MS};
    esp_err_t error                 = wifi_csi_cancelled_(s)
                                          ? ESP_ERR_INVALID_STATE
                                          : poom_wifi_scanner_scan_configured(&config);
    s->count                        = 0;
    if(error == ESP_OK)
    {
        const poom_wifi_scanner_ap_records_t* found =
            poom_wifi_scanner_get_ap_records();
        for(uint16_t i = 0;
            i < found->count && s->count < POOM_WIFI_SCANNER_MAX_AP; ++i)
        {
            if(poom_wifi_ctrl_channel_is_valid(found->records[i].primary))
            {
                s->aps[s->count++] = found->records[i];
            }
        }
    }
    const QueueHandle_t queue = s->events;
    const csi_event_t event   = {.scan_done = true, .error = error};
    /* Completion is the lifetime barrier. No session accesses after this send.
     */
    (void)xQueueSend(queue, &event, portMAX_DELAY);
    vTaskDelete(NULL);
}
/** @brief Stop the current receiver and start a fresh passive AP scan.
 * @param s Worker-owned session updated with scan state or an error.
 */
static void wifi_csi_begin_scan_(csi_ui_t* s)
{
    s->error = poom_wifi_csi_stop(&s->receiver);
    if(s->error != ESP_OK)
    {
        s->view = CSI_ERROR;
        return;
    }
    s->view        = CSI_SCAN;
    s->selected    = 0;
    s->selected_ms = wifi_csi_now_ms_();
    s->count       = 0;
    s->scanning    = true;
    portENTER_CRITICAL(&s_input_lock);
    s->cancel = false;
    portEXIT_CRITICAL(&s_input_lock);
    if(xTaskCreate(wifi_csi_scan_task_, "csi_ap_scan", CSI_SCAN_STACK, s,
                   CSI_SCAN_PRIORITY, NULL) != pdPASS)
    {
        s->scanning = false;
        s->error    = ESP_ERR_NO_MEM;
        s->view     = CSI_ERROR;
    }
}
/** @brief Describe an RF motion state without implying human presence.
 * @param state State reported by the CSI model.
 * @return Static display label, including a fallback for unknown states.
 */
static const char* wifi_csi_state_label_(poom_csi_state_t state)
{
    switch(state)
    {
        case POOM_CSI_CALIBRATING:
            return "CALIBRATING";
        case POOM_CSI_INSUFFICIENT:
            return "LOW SAMPLES";
        case POOM_CSI_STILL:
            return "RF STILL";
        case POOM_CSI_POSSIBLE:
            return "RF CHANGE";
        case POOM_CSI_MOTION:
            return "RF MOTION EST";
        default:
            return "UNKNOWN STATE";
    }
}

/** @brief Render averaged history bars using the Spectrum dither pattern.
 * @param status Current CSI status with oldest-to-newest history samples.
 * @note Each bar covers two samples; a missing sample leaves a gap.
 */
static void wifi_csi_draw_history_(const poom_csi_status_t* status)
{
    const size_t count = sizeof(status->history) / sizeof(status->history[0]);
    const size_t bars  = count / CSI_GRAPH_SAMPLES_PER_BAR;
    for(int16_t y = CSI_GRAPH_GRID_TOP; y < CSI_GRAPH_BOTTOM;
        y += CSI_GRAPH_GRID_STEP)
    {
        for(int16_t x = CSI_GRAPH_LEFT; x < CSI_GRAPH_LEFT + CSI_GRAPH_WIDTH;
            x += CSI_GRAPH_GRID_DOT_STEP)
        {
            poom_arduboy_draw_pixel(x, y, WHITE);
        }
    }
    poom_arduboy_draw_fast_hline(CSI_GRAPH_LEFT, CSI_GRAPH_BOTTOM + 1,
                                 CSI_GRAPH_WIDTH, WHITE);
    for(size_t i = 0U; i < bars; ++i)
    {
        const size_t index   = i * CSI_GRAPH_SAMPLES_PER_BAR;
        const uint8_t first  = status->history[index];
        const uint8_t second = status->history[index + 1U];
        if(first == CSI_HISTORY_GAP || second == CSI_HISTORY_GAP)
        {
            continue;
        }
        const unsigned a = first > CSI_PERCENT_MAX ? CSI_PERCENT_MAX : first;
        const unsigned b = second > CSI_PERCENT_MAX ? CSI_PERCENT_MAX : second;
        const unsigned score = (a + b) / CSI_GRAPH_SAMPLES_PER_BAR;
        if(score == 0U)
        {
            continue;
        }
        const uint8_t density = score <= CSI_GRAPH_DENSITY_LOW_MAX   ? 1U
                                : score <= CSI_GRAPH_DENSITY_MID_MAX ? 2U
                                                                     : 3U;
        const unsigned height =
            (score * CSI_GRAPH_BAR_HEIGHT + CSI_PERCENT_MAX - 1U) /
            CSI_PERCENT_MAX;
        const int16_t x =
            CSI_GRAPH_LEFT + (int16_t)(i * CSI_GRAPH_WIDTH / bars);
        const int16_t top = CSI_GRAPH_BOTTOM + 1 - (int16_t)height;
        for(int16_t column = 0; column < CSI_GRAPH_BAR_WIDTH; ++column)
        {
            poom_arduboy_draw_dither_vline(x + column, top, CSI_GRAPH_BOTTOM,
                                           density, WHITE);
        }
        poom_arduboy_draw_pixel(x + CSI_GRAPH_BAR_WIDTH / 2, top, WHITE);
    }
}

/** @brief Draw calibration, motion history, or the CSI diagnostics view.
 * @param s Active session and latest CSI status.
 */
static void wifi_csi_draw_measurement_(const csi_ui_t* s)
{
    const poom_csi_status_t* status = &s->status;
    char text[32];
    if(s->diagnostics)
    {
        snprintf(text, sizeof(text), "CH%u %ddBm %u/s", status->channel,
                 status->rssi, status->samples_per_second);
        wifi_csi_draw_line_(14, text);
        snprintf(text, sizeof(text), "AMP:%u PHASE:%u", status->amplitude,
                 status->phase);
        wifi_csi_draw_line_(24, text);
        snprintf(text, sizeof(text), "CORR:%u QUALITY:%u", status->correlation,
                 status->reliability);
        wifi_csi_draw_line_(34, text);
        snprintf(text, sizeof(text), "RX:%lu DROP:%lu",
                 (unsigned long)status->accepted,
                 (unsigned long)status->dropped);
        wifi_csi_draw_line_(44, text);
    }
    else if(!status->calibrated)
    {
        const unsigned progress = status->calibration > CSI_PERCENT_MAX
                                      ? CSI_PERCENT_MAX
                                      : status->calibration;
        poom_arduboy_set_cursor(31, 16);
        (void)poom_arduboy_print("CALIBRATING");
        poom_arduboy_draw_rect(CSI_CAL_BAR_X, CSI_CAL_BAR_Y, CSI_CAL_BAR_WIDTH,
                               CSI_CAL_BAR_HEIGHT, WHITE);
        const int16_t fill_width =
            (int16_t)((CSI_CAL_BAR_WIDTH - 2U) * progress / CSI_PERCENT_MAX);
        if(fill_width > 0)
        {
            poom_arduboy_fill_rect(CSI_CAL_BAR_X + 1, CSI_CAL_BAR_Y + 1,
                                   fill_width, CSI_CAL_BAR_HEIGHT - 2, WHITE);
        }
        snprintf(text, sizeof(text), "%u%%", progress);
        poom_arduboy_set_cursor(
            (int16_t)((ARDUBOY_WIDTH - strlen(text) * 6U) / 2U), 40);
        (void)poom_arduboy_print(text);
        poom_arduboy_draw_tiny_text(20, 50,
                                    progress == CSI_PERCENT_MAX
                                        ? "NEED MORE SAMPLES"
                                        : "KEEP POOM/ROOM STILL",
                                    WHITE);
    }
    else
    {
        wifi_csi_draw_line_(14, wifi_csi_state_label_(status->state));
        if(status->state == POOM_CSI_INSUFFICIENT)
        {
            snprintf(text, sizeof(text), "--");
        }
        else
        {
            snprintf(text, sizeof(text), "%u", status->score);
        }
        poom_arduboy_set_cursor((int16_t)(ARDUBOY_WIDTH - strlen(text) * 6U),
                                14);
        (void)poom_arduboy_print(text);
        wifi_csi_draw_history_(status);
    }
    snprintf(text, sizeof(text), "Q:%u", status->reliability);
    poom_arduboy_draw_tiny_text(2, 58, text, WHITE);
    poom_arduboy_draw_tiny_text(
        42, 58, s->diagnostics ? "R:GRAPH A:CAL B:STOP" : "R:DIAG A:CAL B:STOP",
        WHITE);
}

/** @brief Render the scan, selection, error, or CSI measurement screen.
 * @param s Active UI session and most recent receiver status.
 */
static void wifi_csi_draw_(const csi_ui_t* s)
{
    char text[64];
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    poom_arduboy_set_cursor(25, 2);
    (void)poom_arduboy_print(F("CSI RF MOTION"));
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, 11, INVERT);
    if(s->view == CSI_SCAN)
    {
        poom_arduboy_set_cursor(22, 26);
        (void)poom_arduboy_print(s->cancel ? F("Finishing scan...")
                                           : F("Scanning..."));
        poom_arduboy_set_cursor(22, 36);
        (void)poom_arduboy_print(F("Please wait"));
        poom_arduboy_set_cursor(72, 56);
        (void)poom_arduboy_print(F("B:BACK"));
    }
    else if(s->view == CSI_ERROR)
    {
        wifi_csi_draw_line_(19, "COULD NOT START");
        wifi_csi_draw_line_(28, esp_err_to_name(s->error));
        poom_arduboy_set_cursor(0, 56);
        (void)poom_arduboy_print(F("A:RESCAN"));
        poom_arduboy_set_cursor(82, 56);
        (void)poom_arduboy_print(F("B:BACK"));
    }
    else if(s->view == CSI_APS)
    {
        if(!s->count)
        {
            poom_arduboy_set_cursor(22, 26);
            (void)poom_arduboy_print(F("No AP found"));
            poom_arduboy_set_cursor(28, 40);
            (void)poom_arduboy_print(F("A:RESCAN"));
            poom_arduboy_set_cursor(72, 56);
            (void)poom_arduboy_print(F("B:BACK"));
        }
        else
        {
            const uint16_t first =
                (s->selected / CSI_VISIBLE_APS) * CSI_VISIBLE_APS;
            for(uint16_t i = first; i < s->count && i < first + CSI_VISIBLE_APS;
                ++i)
            {
                const wifi_ap_record_t* ap = &s->aps[i];
                const int16_t y            = (int16_t)(14 + (i - first) * 10U);
                wifi_csi_format_ap_label_(s, ap, i == s->selected, text,
                                          sizeof(text));
                poom_arduboy_set_cursor(2, y);
                (void)poom_arduboy_print(text);
                snprintf(text, sizeof(text), "%ddBm", ap->rssi);
                poom_arduboy_set_cursor(84, y);
                (void)poom_arduboy_print(text);
                if(i == s->selected)
                {
                    poom_arduboy_fill_rect(0, y - 1, ARDUBOY_WIDTH, 9, INVERT);
                }
            }
            if(first)
            {
                poom_arduboy_fill_triangle(124, 11, 120, 15, 127, 15, WHITE);
            }
            if(first + CSI_VISIBLE_APS < s->count)
            {
                poom_arduboy_fill_triangle(120, 50, 127, 50, 124, 54, WHITE);
            }
            poom_arduboy_set_cursor(0, 56);
            (void)poom_arduboy_print(F("A:SELECT"));
            poom_arduboy_set_cursor(82, 56);
            (void)poom_arduboy_print(F("B:BACK"));
        }
    }
    else
    {
        wifi_csi_draw_measurement_(s);
    }
    poom_arduboy_display();
}
/** @brief Own the scan, receiver, input loop, and session teardown.
 * @param arg PSRAM-backed session, released by this task before exit.
 * @note Radio teardown is retried until the controller reports success.
 */
static void wifi_csi_task_(void* arg)
{
    csi_ui_t* s  = arg;
    bool running = true;
    wifi_csi_begin_scan_(s);
    uint32_t last_draw_ms = wifi_csi_now_ms_() - CSI_RENDER_MS;
    while(running)
    {
        if(wifi_csi_cancelled_(s))
        {
            if(s->scanning)
            {
                (void)esp_wifi_scan_stop();
            }
            else
            {
                break;
            }
        }
        if(s->receiver)
        {
            poom_wifi_csi_poll(s->receiver, &s->status);
        }
        csi_event_t event;
        const bool received =
            xQueueReceive(s->events, &event,
                          pdMS_TO_TICKS(CSI_EVENT_WAIT_MS)) == pdTRUE;
        if(received)
        {
            if(event.scan_done)
            {
                s->scanning = false;
                if(wifi_csi_cancelled_(s))
                {
                    running = false;
                }
                else if(event.error != ESP_OK)
                {
                    s->error = event.error;
                    s->view  = CSI_ERROR;
                }
                else
                {
                    s->view        = CSI_APS;
                    s->selected_ms = wifi_csi_now_ms_();
                }
            }
            else if(s->scanning)
            {
                if(event.button == BUTTON_B)
                {
                    portENTER_CRITICAL(&s_input_lock);
                    s->cancel = true;
                    portEXIT_CRITICAL(&s_input_lock);
                    (void)esp_wifi_scan_stop();
                }
            }
            else if(event.button == BUTTON_B)
            {
                running = false;
            }
            else if(s->view == CSI_RUN)
            {
                if(event.button == BUTTON_A)
                {
                    poom_wifi_csi_recalibrate(s->receiver);
                }
                else if(event.button == BUTTON_RIGHT)
                {
                    s->diagnostics = !s->diagnostics;
                }
            }
            else if(s->view == CSI_ERROR || !s->count)
            {
                if(event.button == BUTTON_A)
                {
                    wifi_csi_begin_scan_(s);
                }
            }
            else if(event.button == BUTTON_UP || event.button == BUTTON_DOWN)
            {
                s->selected =
                    (s->selected +
                     (event.button == BUTTON_UP ? s->count - 1U : 1U)) %
                    s->count;
                s->selected_ms = wifi_csi_now_ms_();
            }
            else if(event.button == BUTTON_A)
            {
                const wifi_ap_record_t* a = &s->aps[s->selected];
                s->error =
                    poom_wifi_csi_start(&s->receiver, a->bssid, a->primary);
                s->view = s->error == ESP_OK ? CSI_RUN : CSI_ERROR;
                if(s->receiver)
                {
                    poom_wifi_csi_poll(s->receiver, &s->status);
                }
            }
        }
        const uint32_t now = wifi_csi_now_ms_();
        if(running && (received || now - last_draw_ms >= CSI_RENDER_MS))
        {
            wifi_csi_draw_(s);
            last_draw_ms = now;
        }
    }
    esp_err_t stop_error;
    do
    {
        stop_error = poom_wifi_csi_stop(&s->receiver);
        if(stop_error == ESP_OK)
        {
            stop_error = poom_wifi_ctrl_deinit();
        }
        if(stop_error != ESP_OK)
        {
            poom_arduboy_clear();
            wifi_csi_draw_line_(0, "RADIO STOP FAILED");
            wifi_csi_draw_line_(19, esp_err_to_name(stop_error));
            wifi_csi_draw_line_(37, "RETRYING TEARDOWN");
            poom_arduboy_display();
            vTaskDelay(pdMS_TO_TICKS(CSI_RETRY_DELAY_MS));
        }
    } while(stop_error != ESP_OK);
    (void)poom_wifi_scanner_clear_ap_records();
    portENTER_CRITICAL(&s_input_lock);
    s_input_queue = NULL;
    portEXIT_CRITICAL(&s_input_lock);
    if(s->subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", wifi_csi_button_cb_,
                                       (void*)s_user);
    }
    vQueueDelete(s->events);
    portENTER_CRITICAL(&s_input_lock);
    s_ui = NULL;
    portEXIT_CRITICAL(&s_input_lock);
    free(s);
    wifi_csi_resume_menu_();
    vTaskDelete(NULL);
}
/** @brief Allocate a CSI session in PSRAM and start its UI worker. */
void menu_wifi_csi_show(void)
{
    if(menu_wifi_csi_is_active())
    {
        return;
    }
    csi_ui_t* s =
        heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!s)
    {
        wifi_csi_resume_menu_();
        return;
    }
    portENTER_CRITICAL(&s_input_lock);
    s_ui             = s;
    s_stop_requested = false;
    portEXIT_CRITICAL(&s_input_lock);
    s->events = xQueueCreate(CSI_QUEUE_LENGTH, sizeof(csi_event_t));
    if(s->events)
    {
        portENTER_CRITICAL(&s_input_lock);
        s_input_queue = s->events;
        portEXIT_CRITICAL(&s_input_lock);
        s->subscribed = poom_sbus_subscribe_cb(
            "input/button", wifi_csi_button_cb_, (void*)s_user);
        if(s->subscribed &&
           xTaskCreate(wifi_csi_task_, "wifi_csi_ui", CSI_TASK_STACK, s,
                       CSI_TASK_PRIORITY, NULL) == pdPASS)
        {
            return;
        }
    }
    portENTER_CRITICAL(&s_input_lock);
    s_input_queue = NULL;
    portEXIT_CRITICAL(&s_input_lock);
    if(s->subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", wifi_csi_button_cb_,
                                       (void*)s_user);
    }
    if(s->events)
    {
        vQueueDelete(s->events);
    }
    free(s);
    portENTER_CRITICAL(&s_input_lock);
    s_ui = NULL;
    portEXIT_CRITICAL(&s_input_lock);
    wifi_csi_resume_menu_();
}
