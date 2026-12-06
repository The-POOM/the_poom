// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_passive_join.c
 * @brief Passive, time-bounded association evidence and key correlation.
 */
#include "poom_zigbee_passive_join.h"

#define ZB_UNASSIGNED_ADDRESS 0xfffeU
#define ZB_ASSOCIATION_SUCCESS 0U

void poom_zigbee_passive_join_expire(poom_zigbee_passive_join_tracker_t* tracker,
                                     uint32_t now_ms)
{
    if(!tracker)
        return;
    for(size_t i = 0; i < POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY; ++i)
        if(tracker->entries[i].active &&
           now_ms - tracker->entries[i].observed_ms > POOM_ZIGBEE_PASSIVE_JOIN_TIMEOUT_MS)
            tracker->entries[i].active = false;
}

void poom_zigbee_passive_join_observe(poom_zigbee_passive_join_tracker_t* tracker,
                                      const poom_zb_frame_info_t* frame,
                                      const uint8_t* raw, size_t length,
                                      uint32_t now_ms, bool transport_key_decoded)
{
    if(!tracker || !frame || !raw)
        return;
    poom_zigbee_passive_join_expire(tracker, now_ms);
    if(frame->type == POOM_ZB_FRAME_COMMAND && frame->has_dst_eui64 &&
       frame->has_src_short && frame->has_src_pan && frame->has_dst_pan &&
       frame->pan_id == frame->dst_pan_id)
    {
        uint8_t eui[8];
        for(size_t i = 0; i < sizeof(eui); ++i)
            eui[i] = (uint8_t)(frame->dst_eui64 >> (8U * i));
        uint16_t address;
        uint8_t status;
        if(poom_zigbee_parse_association_response(raw, length, frame->pan_id,
                                                   frame->src_short, eui,
                                                   &address, &status) &&
           status == ZB_ASSOCIATION_SUCCESS && address < ZB_UNASSIGNED_ADDRESS)
        {
            size_t slot = POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY;
            uint32_t oldest_age = 0U;
            for(size_t i = 0; i < POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY; ++i)
            {
                poom_zigbee_passive_join_t* entry = &tracker->entries[i];
                if(entry->active && entry->pan_id == frame->pan_id && entry->eui64 == frame->dst_eui64)
                {
                    slot = i;
                    break;
                }
                if(!entry->active)
                    slot = i;
                else if(slot == POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY ||
                        (tracker->entries[slot].active && now_ms - entry->observed_ms > oldest_age))
                {
                    slot = i;
                    oldest_age = now_ms - entry->observed_ms;
                }
            }
            tracker->entries[slot] = (poom_zigbee_passive_join_t){
                .active = true, .pan_id = frame->pan_id, .short_address = address,
                .parent_address = frame->src_short, .eui64 = frame->dst_eui64,
                .observed_ms = now_ms};
        }
    }
    if(transport_key_decoded && frame->type == POOM_ZB_FRAME_DATA && frame->is_zigbee &&
       frame->nwk_dst < ZB_UNASSIGNED_ADDRESS)
        for(size_t i = 0; i < POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY; ++i)
        {
            poom_zigbee_passive_join_t* entry = &tracker->entries[i];
            if(entry->active && entry->pan_id == frame->pan_id &&
               entry->short_address == frame->nwk_dst)
                entry->transport_key_observed = true;
        }
}
