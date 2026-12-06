// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_ping_sweep.c
 * @brief Bounded target and result tracking for sequential ZDO ping sweeps.
 *
 * Selects eligible nodes and records per-target progress and outcomes;
 * a missing response does not by itself prove a device is unreachable.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_ping_sweep.h"
#include "poom_zigbee_protocol.h"
#include <string.h>

void poom_zigbee_ping_sweep_prepare(poom_zigbee_ping_sweep_t* sweep,
                                    const poom_zigbee_node_t* nodes,
                                    size_t count,
                                    uint16_t pan_id,
                                    uint16_t own_address,
                                    uint8_t channel)
{
    if(!sweep)
        return;
    memset(sweep, 0, sizeof(*sweep));
    sweep->pan_id = pan_id;
    if(!nodes || channel < POOM_ZIGBEE_CHANNEL_MIN ||
       channel > POOM_ZIGBEE_CHANNEL_MAX)
        return;
    for(size_t i = 0;
        i < count && sweep->count < POOM_ZIGBEE_PING_SWEEP_MAX_TARGETS; i++)
    {
        const poom_zigbee_node_t* node = &nodes[i];
        if(node->pan_id != pan_id || node->channel != channel ||
           node->short_addr >= ZB_SHORT_ADDRESS_RESERVED_FIRST ||
           node->short_addr == own_address ||
           ((node->observed_protocols &
             POOM_ZIGBEE_PROTOCOL_LOWPAN_CANDIDATE) &&
            !(node->observed_protocols & POOM_ZIGBEE_PROTOCOL_ZIGBEE)))
            continue;
        bool duplicate = false;
        for(size_t j = 0; j < sweep->count; j++)
            if(sweep->entries[j].address == node->short_addr)
                duplicate = true;
        if(!duplicate)
            sweep->entries[sweep->count++].address = node->short_addr;
    }
}

void poom_zigbee_ping_sweep_record(poom_zigbee_ping_sweep_t* sweep,
                                   poom_zigbee_sweep_result_t result,
                                   uint8_t status,
                                   uint32_t rtt_ms)
{
    if(!sweep || sweep->completed >= sweep->count ||
       result < POOM_ZIGBEE_SWEEP_OK || result > POOM_ZIGBEE_SWEEP_SEND_ERROR)
        return;
    poom_zigbee_sweep_entry_t* entry = &sweep->entries[sweep->completed++];
    entry->result                    = result;
    entry->status                    = status;
    entry->rtt_ms                    = rtt_ms;
    if(result == POOM_ZIGBEE_SWEEP_OK)
        sweep->succeeded++;
}
