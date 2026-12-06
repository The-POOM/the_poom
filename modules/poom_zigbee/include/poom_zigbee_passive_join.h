// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_passive_join.h
 * @brief Bounded, passive association and Transport Key correlation.
 * Observations are not authenticated proof of network membership.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "poom_zigbee_parser.h"
#ifdef __cplusplus
extern "C" {
#endif

#define POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY 8U
#define POOM_ZIGBEE_PASSIVE_JOIN_TIMEOUT_MS 30000U

/** @brief Recently observed successful MAC association. */
typedef struct
{
    bool active; /**< Entry has not expired. */
    bool transport_key_observed; /**< A decodable Transport Key targeted this short address. */
    uint16_t pan_id; /**< Association PAN. */
    uint16_t short_address; /**< Address assigned in the association response. */
    uint16_t parent_address; /**< Responding parent's short address. */
    uint64_t eui64; /**< Destination EUI-64 of the association response. */
    uint32_t observed_ms; /**< Association observation time, milliseconds since boot. */
} poom_zigbee_passive_join_t;

/** @brief Caller-owned bounded state; synchronize access externally. */
typedef struct
{
    poom_zigbee_passive_join_t entries[POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY];
} poom_zigbee_passive_join_tracker_t;

/** @brief Expire observations older than the timeout, handling timer wrap. */
void poom_zigbee_passive_join_expire(poom_zigbee_passive_join_tracker_t* tracker,
                                     uint32_t now_ms);
/** @brief Observe a parsed frame and correlate a successfully decoded Transport Key.
 * @param tracker Caller-owned tracker.
 * @param frame Parsed MAC/NWK fields.
 * @param raw Frame bytes without FCS.
 * @param length Number of raw bytes.
 * @param now_ms Monotonic milliseconds, modulo 2^32.
 * @param transport_key_decoded True only when this frame yielded a supported key.
 */
void poom_zigbee_passive_join_observe(poom_zigbee_passive_join_tracker_t* tracker,
                                      const poom_zb_frame_info_t* frame,
                                      const uint8_t* raw, size_t length,
                                      uint32_t now_ms, bool transport_key_decoded);
/** @brief Copy current unexpired session observations to caller-owned storage.
 * @param out Destination array.
 * @param capacity Number of entries available in @p out.
 * @return Number copied; zero when the scanner is stopped or no entries exist.
 */
size_t poom_zigbee_recon_copy_passive_joins(poom_zigbee_passive_join_t* out,
                                            size_t capacity);
#ifdef __cplusplus
}
#endif
