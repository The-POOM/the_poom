// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_descriptor_cache.h
 * @brief Comparison of observed Zigbee node descriptors.
 *
 * Defines bounded snapshots and change results for descriptors identified
 * by PAN and short address; cached values reflect reported observations.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once
#include "poom_zigbee_lab.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One cached descriptor identified by PAN and short address. */
typedef struct
{
    uint16_t pan_id, address;
    bool valid;
    poom_zigbee_node_descriptor_t descriptor;
} poom_zigbee_descriptor_entry_t;

/** @brief Comparison result after updating a descriptor. */
typedef enum
{
    POOM_ZIGBEE_DESCRIPTOR_NEW,
    POOM_ZIGBEE_DESCRIPTOR_UNCHANGED,
    POOM_ZIGBEE_DESCRIPTOR_CHANGED,
    POOM_ZIGBEE_DESCRIPTOR_FULL
} poom_zigbee_descriptor_change_t;

/** @brief Compare and update a descriptor in caller-owned, synchronized storage.
 * @return New, unchanged, changed, or full if no slot is available.
 */
poom_zigbee_descriptor_change_t poom_zigbee_descriptor_cache_update(
    poom_zigbee_descriptor_entry_t* entries,
    size_t capacity,
    uint16_t pan_id,
    uint16_t address,
    const poom_zigbee_node_descriptor_t* descriptor);

#ifdef __cplusplus
}
#endif
