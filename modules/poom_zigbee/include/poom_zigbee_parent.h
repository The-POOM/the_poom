// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_parent.h
 * @brief Selection of a recently observed association-permitting parent.
 *
 * Declares selection from live beacon records using freshness and permit
 * information; it does not itself associate with a network.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once
#include "poom_zigbee.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Pick the newest eligible live beacon; imported historical beacons do not
 * count. Age arithmetic is valid for intervals less than half a timer wrap. */
bool poom_zigbee_parent_select(const poom_zigbee_node_t* nodes,
                               size_t count,
                               uint32_t now_ms,
                               uint32_t max_age_ms,
                               size_t* selected_index);

#ifdef __cplusplus
}
#endif
