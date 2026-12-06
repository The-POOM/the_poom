// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_find_lock.h
 * @brief Sequential endpoint and Door Lock cluster discovery state machine.
 *
 * Defines scan progress, bounded descriptor storage and cluster matches.
 * A discovered cluster does not prove that a lock is accessible.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once
#include "poom_zigbee_ping.h"
#include "poom_zigbee_ping_sweep.h"

#ifdef __cplusplus
extern "C" {
#endif

#define POOM_ZIGBEE_LOCK_MAX_MATCHES 8U
#define POOM_ZIGBEE_DISCOVERY_MAX_DESCRIPTORS 32U
/** @brief Outcome of examining a host's endpoints. */
typedef enum
{
    POOM_ZIGBEE_LOCK_PENDING,
    POOM_ZIGBEE_LOCK_FOUND,
    POOM_ZIGBEE_LOCK_CLIENT_ONLY,
    POOM_ZIGBEE_LOCK_NOT_FOUND,
    POOM_ZIGBEE_LOCK_INCOMPLETE
} poom_zigbee_lock_result_t;

/** @brief Endpoint and profile advertising a Door Lock server or client. */
typedef struct
{
    uint8_t endpoint; /**< Endpoint advertising the cluster. */
    uint16_t profile_id; /**< Application profile of this endpoint. */
    bool server; /**< The input cluster list advertises Door Lock. */
    bool client; /**< The output cluster list advertises Door Lock. */
} poom_zigbee_lock_match_t;

/** @brief Bounded matches and completeness flags for one host. */
typedef struct
{
    poom_zigbee_lock_result_t result; /**< Outcome of scanning this host. */
    bool incomplete; /**< At least one response was missing or incomplete. */
    bool matches_truncated; /**< More matching endpoints existed than could be stored. */
    bool server_seen; /**< At least one Door Lock server cluster was observed. */
    bool client_seen; /**< At least one Door Lock client cluster was observed. */
    uint8_t match_count; /**< Number of stored match records. */
    poom_zigbee_lock_match_t matches[POOM_ZIGBEE_LOCK_MAX_MATCHES]; /**< Stored matches. */
} poom_zigbee_lock_node_t;

/** @brief Simple descriptor received from one discovered endpoint. */
typedef struct
{
    uint16_t target; /**< Short address of the responding node. */
    poom_zigbee_simple_descriptor_t descriptor; /**< Parsed bounded descriptor. */
} poom_zigbee_discovered_descriptor_t;

/** @brief Caller-owned scan state; place this relatively large object in PSRAM. */
typedef struct
{
    poom_zigbee_ping_sweep_t targets; /**< Snapshot of eligible targets and progress. */
    poom_zigbee_lock_node_t nodes[POOM_ZIGBEE_PING_SWEEP_MAX_TARGETS]; /**< Per-host results. */
    uint8_t endpoints[POOM_ZIGBEE_DISCOVERY_MAX_ENDPOINTS]; /**< Current host's endpoint list. */
    uint8_t endpoint_count; /**< Number of copied endpoints for the current host. */
    uint8_t endpoint_index; /**< Index of the endpoint being queried. */
    bool reading_descriptors; /**< True while requesting Simple Descriptors. */
    uint8_t descriptor_count; /**< Number of retained endpoint descriptors. */
    bool descriptors_truncated; /**< Additional descriptors did not fit. */
    poom_zigbee_discovered_descriptor_t descriptors[POOM_ZIGBEE_DISCOVERY_MAX_DESCRIPTORS]; /**< Bounded scan-wide cache. */
} poom_zigbee_find_lock_t;

/**
 * @brief Initialize a scan using unique observed nodes on a PAN and channel.
 * @param scan Caller-owned state to initialize.
 * @param nodes Source inventory snapshot; may be NULL for an empty scan.
 * @param count Number of source records.
 * @param pan Associated PAN identifier.
 * @param own_address Local short address, excluded from targets.
 * @param channel Fixed IEEE 802.15.4 channel.
 */
void poom_zigbee_find_lock_prepare(poom_zigbee_find_lock_t* scan,
                                   const poom_zigbee_node_t* nodes,
                                   size_t count,
                                   uint16_t pan,
                                   uint16_t own_address,
                                   uint8_t channel);
/**
 * @brief Get the next endpoint/descriptor request without sending it.
 * @param scan Initialized scan state.
 * @param target Output target short address.
 * @param request Output request type.
 * @param endpoint Output endpoint, or zero for an Active_EP request.
 * @return True when a request remains; false when complete or invalid.
 */
bool poom_zigbee_find_lock_next(const poom_zigbee_find_lock_t* scan,
                                uint16_t* target,
                                poom_zigbee_request_t* request,
                                uint8_t* endpoint);
/** @brief Submit the terminal status of the exact request returned by next().
 * @return True when consumed; false if the status does not match.
 */
bool poom_zigbee_find_lock_consume(poom_zigbee_find_lock_t* scan,
                                   const poom_zigbee_ping_status_t* status);

#ifdef __cplusplus
}
#endif
