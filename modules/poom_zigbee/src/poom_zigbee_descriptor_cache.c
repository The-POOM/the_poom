// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_descriptor_cache.c
 * @brief Node descriptor comparison and bounded cache updates.
 *
 * Tracks descriptor snapshots by PAN and address and reports changes in
 * the supported descriptor fields.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_descriptor_cache.h"

/**
 * Compare the supported fields of two node descriptors, ignoring padding.
 * @param a First non-null descriptor.
 * @param b Second non-null descriptor.
 * @return True if all compared fields match.
 */
static bool equal_(const poom_zigbee_node_descriptor_t* a,
                   const poom_zigbee_node_descriptor_t* b)
{
    return a->logical_type == b->logical_type &&
           a->complex_descriptor_available == b->complex_descriptor_available &&
           a->user_descriptor_available == b->user_descriptor_available &&
           a->mac_capability == b->mac_capability &&
           a->manufacturer_code == b->manufacturer_code &&
           a->max_buffer_size == b->max_buffer_size &&
           a->max_in_transfer_size == b->max_in_transfer_size &&
           a->server_mask == b->server_mask &&
           a->max_out_transfer_size == b->max_out_transfer_size &&
           a->descriptor_capability == b->descriptor_capability;
}

poom_zigbee_descriptor_change_t poom_zigbee_descriptor_cache_update(
    poom_zigbee_descriptor_entry_t* entries,
    size_t capacity,
    uint16_t pan_id,
    uint16_t address,
    const poom_zigbee_node_descriptor_t* descriptor)
{
    if(!entries || !descriptor)
        return POOM_ZIGBEE_DESCRIPTOR_FULL;
    size_t empty = capacity;
    for(size_t i = 0; i < capacity; i++)
    {
        if(!entries[i].valid)
        {
            if(empty == capacity)
                empty = i;
            continue;
        }
        if(entries[i].pan_id == pan_id && entries[i].address == address)
        {
            bool same             = equal_(&entries[i].descriptor, descriptor);
            entries[i].descriptor = *descriptor;
            return same ? POOM_ZIGBEE_DESCRIPTOR_UNCHANGED
                        : POOM_ZIGBEE_DESCRIPTOR_CHANGED;
        }
    }
    if(empty == capacity)
        return POOM_ZIGBEE_DESCRIPTOR_FULL;
    entries[empty] =
        (poom_zigbee_descriptor_entry_t) {.pan_id     = pan_id,
                                          .address    = address,
                                          .valid      = true,
                                          .descriptor = *descriptor};
    return POOM_ZIGBEE_DESCRIPTOR_NEW;
}
