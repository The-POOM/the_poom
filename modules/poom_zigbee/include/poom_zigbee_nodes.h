// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_nodes.h
 * @brief Observed host links and timing-based device candidates.
 *
 * Provides link snapshots and timing-derived lock candidates based on
 * data requests; heuristic candidates are not confirmed device identities.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once

#include <stddef.h>

#include "esp_err.h"
#include "poom_zigbee.h"
#include "poom_zigbee_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Timing-based candidate; this is not a confirmed device type. */
typedef struct
{
    uint16_t pan_id; /**< Observed source PAN identifier. */
    uint16_t short_addr; /**< Observed source short address. */
    uint32_t data_requests; /**< Number of MAC Data Request commands observed. */
    uint32_t mean_interval_ms; /**< Mean interval between polls in milliseconds. */
    uint32_t variance_ms2; /**< Poll interval variance in milliseconds squared. */
    bool candidate; /**< Timing matches the heuristic, not a confirmed lock. */
} poom_zigbee_lock_candidate_t;

/** @brief Initialize the tables before feeding frames. The caller
 * must serialize reset, observation and copy operations with each other. */
esp_err_t poom_zigbee_nodes_init(void);
/** @brief Clear observation tables; caller must serialize access. */
void poom_zigbee_nodes_reset(void);
/** @brief Observe a directed link; caller must serialize access. */
void poom_zigbee_nodes_observe(const poom_zb_frame_info_t* frame,
                               int8_t rssi,
                               uint8_t lqi,
                               uint8_t channel,
                               uint32_t now_ms);
/** @brief Copy observed links; caller must serialize access. */
size_t poom_zigbee_nodes_copy_links(poom_zigbee_link_t* out, size_t capacity);
/** @brief Observe a MAC data request; caller must serialize access. */
void poom_zigbee_nodes_observe_data_request(const poom_zb_frame_info_t* frame,
                                            uint32_t timestamp_ms);
/** @brief Copy timing observations; caller must serialize access. */
size_t poom_zigbee_nodes_copy_lock_candidates(poom_zigbee_lock_candidate_t* out,
                                              size_t capacity);
/** @brief Thread-safe candidate snapshot for consumers of the recon worker. */
size_t poom_zigbee_recon_copy_lock_candidates(poom_zigbee_lock_candidate_t* out,
                                               size_t capacity);

#ifdef __cplusplus
}
#endif
