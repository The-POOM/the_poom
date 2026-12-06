// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 THE POOM
/** @file menu_zigbee_isolation.c
 * @brief UI for the bounded Zigbee ACK transmission test.
 * @note Intended only for research and authorized testing.
 */
#include "menu_zigbee_isolation.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Arduboy2.h"
#include "button_driver.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "input_events.h"
#include "poom_sbus.h"
#include "poom_zigbee.h"

#define POOM_MENU_RESUME_TOPIC "poom/menu/resume"
#define ISOLATION_TICK_MS      (180U)
#define ISOLATION_STACK        (6144U)
#define ISOLATION_PRIORITY     (5U)
#define ISOLATION_NODES        (48U)
#define ISOLATION_QUEUE_LEN    (8U)

#ifndef BUTTON_SINGLE_CLICK
#define BUTTON_SINGLE_CLICK (4U)
#endif

typedef struct
{
    bool active;
    bool subscribed;
    bool radio_started;
    bool test_running;
    bool confirm_test;
    esp_err_t error;
    poom_zigbee_node_t nodes[ISOLATION_NODES];
    size_t node_count;
    size_t selected;
    QueueHandle_t buttons;
} isolation_state_t;

static isolation_state_t* s_isolation;
static portMUX_TYPE s_button_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_accept_buttons;
static const char s_isolation_user[] = "menu_zigbee_isolation";

static void isolation_button_cb_(const poom_sbus_msg_t* msg, void* user);

/** @brief Render the current ACK laboratory state.
 * @param state Active session and node snapshot.
 */
static void isolation_draw_(const isolation_state_t* state)
{
    char line[32];
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    poom_arduboy_set_cursor(16, 2);
    (void)poom_arduboy_print(F("ZB ACK TEST"));
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, 11, INVERT);

    if (state->confirm_test) {
        poom_arduboy_set_cursor(3, 16);
        (void)poom_arduboy_print(F("TRANSMIT ACKS?"));
        (void)snprintf(line, sizeof(line), "PAN %04X NODE %04X",
                       state->nodes[state->selected].pan_id,
                       state->nodes[state->selected].short_addr);
        poom_arduboy_set_cursor(3, 28);
        (void)poom_arduboy_print(line);
        poom_arduboy_set_cursor(3, 40);
        (void)poom_arduboy_print(F("AUTHORIZED TEST ONLY"));
    } else if (!state->radio_started) {
        poom_arduboy_set_cursor(3, 16);
        (void)poom_arduboy_print(F("RADIO START FAILED"));
        (void)snprintf(line, sizeof(line), "ERR: 0x%X", (unsigned)state->error);
        poom_arduboy_set_cursor(3, 28);
        (void)poom_arduboy_print(line);
        poom_arduboy_set_cursor(3, 40);
        (void)poom_arduboy_print(F("A:RETRY"));
    } else if (state->test_running) {
        poom_zigbee_ack_test_status_t status;
        poom_zigbee_ack_test_get_status(&status);
        poom_arduboy_set_cursor(3, 16);
        (void)poom_arduboy_print(status.active ? F("TEST ARMED") : F("TEST STOPPED"));
        (void)snprintf(line, sizeof(line), "PAN %04X NODE %04X",
                       status.pan_id, status.target);
        poom_arduboy_set_cursor(3, 27);
        (void)poom_arduboy_print(line);
        (void)snprintf(line, sizeof(line), "MATCH %lu TX %lu",
                       (unsigned long)status.matched, (unsigned long)status.sent);
        poom_arduboy_set_cursor(3, 38);
        (void)poom_arduboy_print(line);
        (void)snprintf(line, sizeof(line), "FAIL %lu LIMIT %lu",
                       (unsigned long)status.failed, (unsigned long)status.limited);
        poom_arduboy_set_cursor(3, 48);
        (void)poom_arduboy_print(line);
    } else if (state->error != ESP_OK) {
        poom_arduboy_set_cursor(3, 16);
        (void)poom_arduboy_print(F("TEST START FAILED"));
        (void)snprintf(line, sizeof(line), "ERR: 0x%X", (unsigned)state->error);
        poom_arduboy_set_cursor(3, 28);
        (void)poom_arduboy_print(line);
    } else if (state->node_count == 0U) {
        poom_arduboy_set_cursor(3, 16);
        (void)poom_arduboy_print(F("NO NODES YET"));
        (void)snprintf(line, sizeof(line), "FRAMES: %lu",
                       (unsigned long)poom_zigbee_recon_packet_count());
        poom_arduboy_set_cursor(3, 28);
        (void)poom_arduboy_print(line);
        poom_arduboy_set_cursor(3, 40);
        (void)poom_arduboy_print(F("WAIT FOR TRAFFIC"));
    } else {
        const poom_zigbee_node_t* node = &state->nodes[state->selected];
        poom_arduboy_set_cursor(3, 16);
        (void)poom_arduboy_print(F("UP/DOWN: NODE"));
        (void)snprintf(line, sizeof(line), "%04X CH%u",
                       node->short_addr, node->channel);
        poom_arduboy_set_cursor(3, 27);
        (void)poom_arduboy_print(line);
        (void)snprintf(line, sizeof(line), "PAN %04X RSSI %d",
                       node->pan_id, node->rssi);
        poom_arduboy_set_cursor(3, 38);
        (void)poom_arduboy_print(line);
        (void)snprintf(line, sizeof(line), "NODE %u/%u",
                       (unsigned)(state->selected + 1U),
                       (unsigned)state->node_count);
        poom_arduboy_set_cursor(3, 48);
        (void)poom_arduboy_print(line);
    }

    poom_arduboy_fill_rect(0, 54, ARDUBOY_WIDTH, 10, BLACK);
    poom_arduboy_set_cursor(0, 56);
    (void)poom_arduboy_print(state->confirm_test ? F("A:CONFIRM B:CANCEL") :
                              state->test_running ? F("B:EXIT") : F("A:TEST  B:EXIT"));
    poom_arduboy_display();
}

/** @brief Stop owned resources, release the session and restore the menu. */
static void isolation_exit_(void)
{
    isolation_state_t* state = s_isolation;
    if (state == NULL) return;
    state->active = false;
    portENTER_CRITICAL(&s_button_lock);
    s_accept_buttons = false;
    portEXIT_CRITICAL(&s_button_lock);
    if (state->test_running) poom_zigbee_ack_test_stop();
    if (state->radio_started) poom_zigbee_recon_stop();
    if (state->subscribed) {
        (void)poom_sbus_unsubscribe_cb("input/button", isolation_button_cb_,
                                       (void*)s_isolation_user);
    }
    if (state->buttons != NULL) vQueueDelete(state->buttons);
    s_isolation = NULL;
    free(state);
    const uint8_t token = 1U;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
}

/** @brief Queue button clicks while the session accepts input.
 * @param msg Input event published by the button driver.
 * @param user Unused subscriber context.
 */
static void isolation_button_cb_(const poom_sbus_msg_t* msg, void* user)
{
    (void)user;
    if (msg == NULL || msg->len < sizeof(button_event_msg_t)) return;
    button_event_msg_t event;
    memcpy(&event, msg->data, sizeof(event));
    portENTER_CRITICAL(&s_button_lock);
    if (event.event == BUTTON_SINGLE_CLICK && s_accept_buttons)
    {
        isolation_state_t* state = s_isolation;
        if (state != NULL && state->buttons != NULL)
            (void)xQueueSend(state->buttons, &event.button, 0U);
    }
    portEXIT_CRITICAL(&s_button_lock);
}

/** @brief Run discovery and the confirmed, bounded ACK test.
 * @param arg Unused task argument.
 */
static void isolation_task_(void* arg)
{
    (void)arg;
    isolation_state_t* state = s_isolation;
    state->error = poom_zigbee_recon_start(0U);
    state->radio_started = (state->error == ESP_OK);
    while (state != NULL && state->active) {
        uint8_t button;
        if (xQueueReceive(state->buttons, &button,
                          pdMS_TO_TICKS(ISOLATION_TICK_MS)) == pdTRUE) {
            if (button == BUTTON_B) {
                if (state->confirm_test) {
                    state->confirm_test = false;
                    continue;
                }
                isolation_exit_();
                break;
            }
            if (button == BUTTON_A && !state->radio_started) {
                state->error = poom_zigbee_recon_start(0U);
                state->radio_started = (state->error == ESP_OK);
            } else if (button == BUTTON_A && state->confirm_test &&
                       !state->test_running && state->node_count > 0U) {
                state->confirm_test = false;
                const poom_zigbee_node_t* node = &state->nodes[state->selected];
                state->error = poom_zigbee_ack_test_start(
                    node->pan_id, node->short_addr, node->channel);
                state->test_running = (state->error == ESP_OK);
            } else if (button == BUTTON_A && !state->test_running &&
                       state->node_count > 0U) {
                state->confirm_test = true;
            } else if (button == BUTTON_UP && !state->test_running && !state->confirm_test &&
                       state->selected > 0U) {
                --state->selected;
            } else if (button == BUTTON_DOWN && !state->test_running && !state->confirm_test &&
                       state->selected + 1U < state->node_count) {
                ++state->selected;
            }
        }
        if (state->radio_started && !state->test_running && !state->confirm_test) {
            state->node_count = poom_zigbee_recon_copy_nodes(
                state->nodes, ISOLATION_NODES);
            if (state->node_count == 0U) state->selected = 0U;
            else if (state->selected >= state->node_count)
                state->selected = state->node_count - 1U;
        }
        isolation_draw_(state);
    }
    vTaskDelete(NULL);
}

void menu_zigbee_isolation_show(void)
{
    if (s_isolation != NULL) return;
    isolation_state_t* state = heap_caps_calloc(
        1U, sizeof(*state), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (state == NULL) {
        const uint8_t token = 1U;
        (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
        return;
    }
    s_isolation = state;
    state->buttons = xQueueCreate(ISOLATION_QUEUE_LEN, sizeof(uint8_t));
    if (state->buttons == NULL ||
        !poom_sbus_subscribe_cb("input/button", isolation_button_cb_,
                                (void*)s_isolation_user)) {
        isolation_exit_();
        return;
    }
    state->subscribed = true;
    state->active = true;
    portENTER_CRITICAL(&s_button_lock);
    s_accept_buttons = true;
    portEXIT_CRITICAL(&s_button_lock);
    if (xTaskCreate(isolation_task_, "menu_zigbee_isolation", ISOLATION_STACK,
                    NULL, ISOLATION_PRIORITY, NULL) != pdPASS)
        isolation_exit_();
}
