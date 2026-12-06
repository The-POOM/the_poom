// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_parent.c
 * @brief Selection of an observed association-permitting parent.
 *
 * Picks a candidate from recent live beacon observations; selection does
 * not establish that a subsequent association will succeed.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_parent.h"
#include "poom_zigbee_protocol.h"

bool poom_zigbee_parent_select(const poom_zigbee_node_t* nodes,
                               size_t count,
                               uint32_t now_ms,
                               uint32_t max_age_ms,
                               size_t* selected_index)
{
    if(!nodes || !selected_index || max_age_ms > UINT32_MAX / 2U)
        return false;
    bool found        = false;
    uint32_t best_age = 0;
    for(size_t i = 0; i < count; i++)
    {
        const poom_zigbee_node_t* node = &nodes[i];
        uint32_t age                   = now_ms - node->last_beacon_ms;
        if(!node->beacon_observed || !node->association_open ||
           node->pan_id == ZB_PAN_ID_BROADCAST ||
           node->short_addr >= ZB_SHORT_ADDRESS_RESERVED_FIRST ||
           node->last_beacon_channel < POOM_ZIGBEE_CHANNEL_MIN ||
           node->last_beacon_channel > POOM_ZIGBEE_CHANNEL_MAX ||
           age > max_age_ms ||
           ((node->observed_protocols &
             POOM_ZIGBEE_PROTOCOL_LOWPAN_CANDIDATE) &&
            !(node->observed_protocols & POOM_ZIGBEE_PROTOCOL_ZIGBEE)))
            continue;
        if(!found || age < best_age)
        {
            *selected_index = i;
            best_age        = age;
            found           = true;
        }
    }
    return found;
}
