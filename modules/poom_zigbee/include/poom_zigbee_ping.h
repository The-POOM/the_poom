// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_ping.h
 * @brief Encrypted ZDO node and endpoint descriptor requests.
 *
 * Defines request phases and status for ping, endpoint and cluster discovery
 * and supported Door Lock operations. Active commands can affect devices.
 * @note Intended for research and testing on authorized systems only.
 * @note Only one request may be pending; start from an internal-stack task.
 */
#pragma once
#include "esp_err.h"
#include "poom_zigbee_lab.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Lifecycle state of a ZDO request. */
typedef enum
{
    POOM_ZIGBEE_PING_IDLE,
    POOM_ZIGBEE_PING_WAIT,
    POOM_ZIGBEE_PING_DONE,
    POOM_ZIGBEE_PING_TIMEOUT,
    POOM_ZIGBEE_PING_FAILED
} poom_zigbee_ping_phase_t;

#define POOM_ZIGBEE_DISCOVERY_MAX_ENDPOINTS 32U
/** @brief Supported ZDO request types. */
typedef enum
{
    POOM_ZIGBEE_REQUEST_NODE_DESCRIPTOR,
    POOM_ZIGBEE_REQUEST_ACTIVE_ENDPOINTS,
    POOM_ZIGBEE_REQUEST_SIMPLE_DESCRIPTOR,
    POOM_ZIGBEE_REQUEST_UNLOCK_DOOR,
    POOM_ZIGBEE_REQUEST_READ_ON_OFF,
    POOM_ZIGBEE_REQUEST_SET_ON_OFF
} poom_zigbee_request_t;

/** @brief Thread-safe snapshot of the current or most recent ZDO request. */
typedef struct
{
    poom_zigbee_ping_phase_t phase; /**< Current request phase. */
    uint16_t target;               /**< Destination short address. */
    uint16_t pan_id;               /**< Associated PAN identifier. */
    uint16_t manufacturer;         /**< Manufacturer code for a node descriptor. */
    uint16_t profile_id;           /**< Application profile for an unlock request. */
    uint32_t rtt_ms;               /**< Elapsed time to the authenticated response. */
    uint8_t status;                /**< Returned ZDO status; UINT8_MAX until received. */
    uint8_t logical_type;          /**< Logical type from a successful node descriptor. */
    uint8_t mac_capability;        /**< MAC capability from a successful node descriptor. */
    poom_zigbee_request_t request; /**< Type of the pending or completed request. */
    uint8_t endpoint;              /**< Requested endpoint for Simple_Desc. */
    uint8_t endpoint_count;        /**< Number of endpoints copied into @ref endpoints. */
    uint8_t endpoint_total;        /**< Number reported by the remote device. */
    uint8_t endpoints[POOM_ZIGBEE_DISCOVERY_MAX_ENDPOINTS]; /**< Bounded endpoint list. */
    poom_zigbee_simple_descriptor_t descriptor; /**< Successful Simple_Desc result. */
    poom_zigbee_node_descriptor_t node_descriptor; /**< Successful Node_Desc result. */
    bool on_off; /**< Authenticated On/Off value after a successful read. */
} poom_zigbee_ping_status_t;

/** @brief Send an encrypted ZDO Node Descriptor request.
 * @param pan_id Associated PAN identifier.
 * @param target Unicast short address of the target.
 * @return ESP_OK if transmitted, otherwise an argument, state or radio error.
 * @details Requires MAC association,
 * a network key, and a fixed channel. A successful MAC association alone does
 * not establish Zigbee network membership. Each outgoing frame counter is
 * committed to NVS before transmission. Call from a task with internal stack.
 */
esp_err_t poom_zigbee_ping_start(uint16_t pan_id, uint16_t target);
/** @brief Send an Active_EP or Simple_Desc request using the shared ping slot.
 * @param pan_id Associated PAN identifier.
 * @param target Unicast short address.
 * @param request ZDO request type.
 * @param endpoint Target endpoint for Simple_Desc, otherwise 0.
 * @return ESP_OK if transmitted, otherwise an argument, state or radio error.
 */
esp_err_t poom_zigbee_discovery_start(uint16_t pan_id, uint16_t target,
                                       poom_zigbee_request_t request,
                                       uint8_t endpoint);
/**
 * @brief Send a network-encrypted Door Lock Unlock command and await a response.
 * @param pan_id Associated PAN identifier.
 * @param target Destination short address.
 * @param endpoint Door Lock server endpoint.
 * @param profile_id Profile advertised by that endpoint.
 * @param pin Optional PIN bytes; NULL omits the PIN field.
 * @param pin_length PIN length, at most 8 bytes.
 * @return ESP_OK when submitted, not when the lock has acted; inspect ping status.
 * @warning This can physically open a lock. Use only with authorization. A
 * timeout does not establish that the command was ignored.
 */
esp_err_t poom_zigbee_unlock_start(uint16_t pan_id, uint16_t target,
                                    uint8_t endpoint, uint16_t profile_id,
                                    const uint8_t* pin, size_t pin_length);
/** @brief Request the On/Off attribute from an authorized device.
 * @param pan_id Target PAN identifier.
 * @param target Target short address.
 * @param endpoint Target application endpoint.
 * @param profile_id Target application profile.
 * @return ESP_OK if sent; otherwise a validation, security or radio error.
 */
esp_err_t poom_zigbee_on_off_read_start(uint16_t pan_id, uint16_t target,
                                        uint8_t endpoint, uint16_t profile_id);
/** @brief Send an On or Off command to an authorized device.
 * @param pan_id Target PAN identifier.
 * @param target Target short address.
 * @param endpoint Target application endpoint.
 * @param profile_id Target application profile.
 * @param on True to turn on; false to turn off.
 * @return ESP_OK if transmitted, not proof that the device changed state.
 */
esp_err_t poom_zigbee_on_off_set_start(uint16_t pan_id, uint16_t target,
                                       uint8_t endpoint, uint16_t profile_id,
                                       bool on);
/** @brief Copy current request state into @p status. */
void poom_zigbee_ping_get_status(poom_zigbee_ping_status_t* status);
/** @return True while a request is being prepared, sent or awaiting response. */
bool poom_zigbee_ping_is_busy(void);
/** @brief Cancel a pending request only if PAN and target match. */
bool poom_zigbee_ping_cancel(uint16_t pan_id, uint16_t target);

/** @brief Feed a received frame, excluding the length byte and FCS. Internal worker hook. */
void poom_zigbee_ping_observe(const uint8_t* frame, size_t length);
/** @brief Advance the timeout of the pending request. Internal worker hook. */
void poom_zigbee_ping_update(void);
/** @brief Clear request state. Internal lifecycle hook. */
void poom_zigbee_ping_reset(void);

#ifdef __cplusplus
}
#endif
