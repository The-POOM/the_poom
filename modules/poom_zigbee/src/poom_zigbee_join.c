// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_join.c
 * @brief IEEE 802.15.4 MAC association and polling state machine.
 *
 * Builds association and data-request commands, tracks responses and
 * timeouts, and exposes status; this is not a complete Zigbee network join.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee.h"
#include "poom_zigbee_join_internal.h"

#include <string.h>

#include "esp_ieee802154.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "poom_scanner_core.h"
#include "poom_zigbee_parser.h"
#include "poom_zigbee_protocol.h"

#if defined(CONFIG_IDF_TARGET_ESP32C5) || defined(CONFIG_IDF_TARGET_ESP32C6)
#define ZB_JOIN_ASSOCIATION_COMMAND         ZB_MAC_COMMAND_ASSOCIATION_REQUEST
#define ZB_JOIN_DATA_REQUEST_COMMAND        ZB_MAC_COMMAND_DATA_REQUEST
#define ZB_JOIN_CAPABILITY_ALLOCATE_ADDRESS 0x80U
#define ZB_JOIN_POLL_TIMEOUT_MS             ZB_JOIN_TIMEOUT_MS

static portMUX_TYPE s_join_lock = portMUX_INITIALIZER_UNLOCKED;

typedef struct
{
    poom_zigbee_join_status_t status;
    uint8_t eui[ZB_EUI64_LENGTH], sequence;
    uint32_t started_ms, last_poll_ms;
} zb_join_t;
static zb_join_t s_join;
/** @return Monotonic milliseconds truncated to 32 bits; wraps approximately every 49 days. */
static uint32_t now_ms_(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}
/** Write a little-endian 16-bit field. @param out At least two writable bytes. @param value Value to encode. */
static void put16_(uint8_t* out, uint16_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
}
/**
 * Transmit an IEEE 802.15.4 association or data-request MAC command.
 * @param command MAC command identifier; association includes a capability byte.
 * @param join Non-null snapshot of the join state and addressing information.
 * @return Scanner transmit result.
 */
static esp_err_t join_send_(uint8_t command, const zb_join_t* join)
{
    const uint16_t fcf = ZB_MAC_ASSOCIATION_REQUEST_FCF;
    uint8_t frame[19]  = {(uint8_t)fcf, (uint8_t)(fcf >> 8), join->sequence};
    put16_(frame + 3, join->status.pan_id);
    put16_(frame + 5, join->status.parent);
    frame[7] = frame[8] = (uint8_t)ZB_SHORT_ADDRESS_BROADCAST;
    memcpy(frame + 9, join->eui, 8);
    frame[17] = command;
    if(command == ZB_JOIN_ASSOCIATION_COMMAND)
        frame[18] = ZB_JOIN_CAPABILITY_ALLOCATE_ADDRESS;
    return poom_scanner_core_ieee802154_transmit(
        frame, command == ZB_JOIN_ASSOCIATION_COMMAND ? 19U : 18U);
}
void poom_zigbee_join_observe_(const uint8_t* frame, size_t n)
{
    zb_join_t snapshot;
    portENTER_CRITICAL(&s_join_lock);
    snapshot = s_join;
    portEXIT_CRITICAL(&s_join_lock);
    if(snapshot.status.phase != POOM_ZIGBEE_JOIN_WAIT)
        return;
    uint16_t address;
    uint8_t status;
    if(!poom_zigbee_parse_association_response(frame, n, snapshot.status.pan_id,
                                               snapshot.status.parent,
                                               snapshot.eui, &address, &status))
        return;
    portENTER_CRITICAL(&s_join_lock);
    if(s_join.status.phase == POOM_ZIGBEE_JOIN_WAIT &&
       s_join.started_ms == snapshot.started_ms &&
       s_join.status.parent == snapshot.status.parent &&
       s_join.status.pan_id == snapshot.status.pan_id)
    {
        s_join.status.short_address = address;
        s_join.status.status        = status;
        s_join.status.phase =
            status ? POOM_ZIGBEE_JOIN_FAILED : POOM_ZIGBEE_JOIN_ASSOCIATED;
    }
    portEXIT_CRITICAL(&s_join_lock);
}
void poom_zigbee_join_update_(void)
{
    zb_join_t snapshot;
    uint32_t now = now_ms_();
    bool poll    = false;
    portENTER_CRITICAL(&s_join_lock);
    if(s_join.status.phase == POOM_ZIGBEE_JOIN_WAIT)
    {
        if((uint32_t)(now - s_join.started_ms) >= ZB_JOIN_POLL_TIMEOUT_MS)
        {
            s_join.status.phase  = POOM_ZIGBEE_JOIN_FAILED;
            s_join.status.status = 0xff;
        }
        else if((uint32_t)(now - s_join.last_poll_ms) >=
                ZB_JOIN_POLL_INTERVAL_MS)
        {
            s_join.last_poll_ms = now;
            s_join.sequence++;
            snapshot = s_join;
            poll     = true;
        }
    }
    portEXIT_CRITICAL(&s_join_lock);
    if(poll)
        (void)join_send_(ZB_JOIN_DATA_REQUEST_COMMAND, &snapshot);
}
esp_err_t poom_zigbee_join_start(uint16_t pan_id, uint16_t parent)
{
    if(!poom_zigbee_recon_is_running())
        return ESP_ERR_INVALID_STATE;
    if(pan_id == ZB_PAN_ID_BROADCAST ||
       parent >= ZB_SHORT_ADDRESS_RESERVED_FIRST)
        return ESP_ERR_INVALID_ARG;
    zb_join_t join = {0};
    if(esp_ieee802154_get_extended_address(join.eui) != ESP_OK)
        return ESP_FAIL;
    join.status =
        (poom_zigbee_join_status_t) {.phase         = POOM_ZIGBEE_JOIN_WAIT,
                                     .parent        = parent,
                                     .pan_id        = pan_id,
                                     .short_address = ZB_SHORT_ADDRESS_UNKNOWN,
                                     .status        = UINT8_MAX};
    join.started_ms = join.last_poll_ms = now_ms_();
    portENTER_CRITICAL(&s_join_lock);
    if(s_join.status.phase == POOM_ZIGBEE_JOIN_WAIT ||
       s_join.status.phase == POOM_ZIGBEE_JOIN_ASSOCIATED)
    {
        portEXIT_CRITICAL(&s_join_lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_join = join;
    portEXIT_CRITICAL(&s_join_lock);
    esp_err_t result = join_send_(ZB_JOIN_ASSOCIATION_COMMAND, &join);
    if(result != ESP_OK)
    {
        portENTER_CRITICAL(&s_join_lock);
        if(s_join.status.phase == POOM_ZIGBEE_JOIN_WAIT)
            s_join.status.phase = POOM_ZIGBEE_JOIN_FAILED;
        portEXIT_CRITICAL(&s_join_lock);
    }
    return result;
}
void poom_zigbee_join_abort(void)
{
    portENTER_CRITICAL(&s_join_lock);
    if(s_join.status.phase == POOM_ZIGBEE_JOIN_WAIT)
        s_join.status.phase = POOM_ZIGBEE_JOIN_IDLE;
    portEXIT_CRITICAL(&s_join_lock);
}
void poom_zigbee_join_get_status(poom_zigbee_join_status_t* status)
{
    if(!status)
        return;
    portENTER_CRITICAL(&s_join_lock);
    *status = s_join.status;
    portEXIT_CRITICAL(&s_join_lock);
}

void poom_zigbee_join_reset_(void)
{
    portENTER_CRITICAL(&s_join_lock);
    memset(&s_join, 0, sizeof(s_join));
    portEXIT_CRITICAL(&s_join_lock);
}
#else
esp_err_t poom_zigbee_join_start(uint16_t p, uint16_t a)
{
    (void)p;
    (void)a;
    return ESP_ERR_NOT_SUPPORTED;
}
void poom_zigbee_join_abort(void)
{
}
void poom_zigbee_join_get_status(poom_zigbee_join_status_t* s)
{
    if(s)
        memset(s, 0, sizeof(*s));
}

#endif
