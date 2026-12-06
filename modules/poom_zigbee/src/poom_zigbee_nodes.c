// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_nodes.c
 * @brief Observed MAC links and timing-based lock candidates.
 *
 * Maintains bounded link records and data-request timing observations;
 * heuristic candidates are not proof of a device type or vulnerability.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_nodes.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "poom_zigbee_protocol.h"

#define ZB_MAX_LINKS                 32U
#define ZB_MAX_LOCK_TRACKERS         32U
#define ZB_LOCK_MIN_INTERVALS        4U
#define ZB_LOCK_MAX_VARIANCE_MS2     5000U
#define ZB_LOCK_MAX_MEAN_INTERVAL_MS 500U
typedef struct
{
    poom_zigbee_lock_candidate_t public_data;
    uint32_t last_seen_ms;
    uint64_t interval_sum_ms;
    uint64_t interval_square_sum_ms2;
} lock_tracker_t;
static poom_zigbee_link_t* s_links;
static lock_tracker_t* s_lock_trackers;
/**
 * Allocate zeroed 8-bit-accessible memory, preferring PSRAM and falling back
 * to internal RAM. The caller owns the returned allocation and must free it.
 * @param count Number of elements.
 * @param size Size of each element in bytes.
 * @return Allocated memory, or NULL if both allocations fail.
 */
static void* calloc_external_(size_t count, size_t size)
{
    void* memory =
        heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!memory)
        memory = heap_caps_calloc(count, size,
                                  MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return memory;
}
esp_err_t poom_zigbee_nodes_init(void)
{
    if(s_links && s_lock_trackers)
        return ESP_OK;
    poom_zigbee_link_t* links = calloc_external_(ZB_MAX_LINKS, sizeof(*links));
    lock_tracker_t* trackers =
        calloc_external_(ZB_MAX_LOCK_TRACKERS, sizeof(*trackers));
    if(!links || !trackers)
    {
        free(links);
        free(trackers);
        return ESP_ERR_NO_MEM;
    }
    s_links         = links;
    s_lock_trackers = trackers;
    return ESP_OK;
}
void poom_zigbee_nodes_reset(void)
{
    if(!s_links || !s_lock_trackers)
        return;
    memset(s_links, 0, ZB_MAX_LINKS * sizeof(*s_links));
    memset(s_lock_trackers, 0, ZB_MAX_LOCK_TRACKERS * sizeof(*s_lock_trackers));
}

void poom_zigbee_nodes_observe_data_request(const poom_zb_frame_info_t* frame,
                                            uint32_t timestamp_ms)
{
    if(!s_lock_trackers || !frame || frame->type != POOM_ZB_FRAME_COMMAND ||
       frame->mac_command != ZB_MAC_COMMAND_DATA_REQUEST ||
       !frame->has_src_short || !frame->has_src_pan ||
       frame->pan_id == ZB_PAN_ID_BROADCAST ||
       frame->src_short >= ZB_SHORT_ADDRESS_RESERVED_FIRST)
        return;
    size_t slot = ZB_MAX_LOCK_TRACKERS;
    for(size_t i = 0; i < ZB_MAX_LOCK_TRACKERS; i++)
    {
        if(s_lock_trackers[i].public_data.data_requests != 0U &&
           s_lock_trackers[i].public_data.pan_id == frame->pan_id &&
           s_lock_trackers[i].public_data.short_addr == frame->src_short)
        {
            slot = i;
            break;
        }
        if(slot == ZB_MAX_LOCK_TRACKERS &&
           s_lock_trackers[i].public_data.data_requests == 0U)
            slot = i;
    }
    if(slot == ZB_MAX_LOCK_TRACKERS)
        return;
    lock_tracker_t* tracker = &s_lock_trackers[slot];
    if(tracker->public_data.data_requests != 0U)
    {
        uint32_t interval = timestamp_ms - tracker->last_seen_ms;
        tracker->interval_sum_ms += interval;
        tracker->interval_square_sum_ms2 += (uint64_t)interval * interval;
        uint32_t count = tracker->public_data.data_requests;
        tracker->public_data.mean_interval_ms =
            (uint32_t)(tracker->interval_sum_ms / count);
        uint64_t mean          = tracker->interval_sum_ms / count;
        uint64_t second_moment = tracker->interval_square_sum_ms2 / count;
        tracker->public_data.variance_ms2 =
            second_moment > mean * mean
                ? (uint32_t)(second_moment - mean * mean)
                : 0U;
        tracker->public_data.candidate =
            count >= ZB_LOCK_MIN_INTERVALS &&
            tracker->public_data.mean_interval_ms <=
                ZB_LOCK_MAX_MEAN_INTERVAL_MS &&
            tracker->public_data.variance_ms2 <= ZB_LOCK_MAX_VARIANCE_MS2;
    }
    tracker->public_data.pan_id     = frame->pan_id;
    tracker->public_data.short_addr = frame->src_short;
    tracker->public_data.data_requests++;
    tracker->last_seen_ms = timestamp_ms;
}

size_t poom_zigbee_nodes_copy_lock_candidates(poom_zigbee_lock_candidate_t* out,
                                              size_t capacity)
{
    if(!s_lock_trackers || !out || capacity == 0U)
        return 0U;
    size_t copied = 0U;
    for(size_t i = 0; i < ZB_MAX_LOCK_TRACKERS && copied < capacity; i++)
    {
        if(s_lock_trackers[i].public_data.data_requests != 0U)
            out[copied++] = s_lock_trackers[i].public_data;
    }
    return copied;
}
void poom_zigbee_nodes_observe(const poom_zb_frame_info_t* frame,
                               int8_t rssi,
                               uint8_t lqi,
                               uint8_t channel,
                               uint32_t now_ms)
{
    if(!s_links || !frame || !frame->has_src_short || !frame->has_dst_short ||
       !frame->has_src_pan || !frame->has_dst_pan ||
       frame->pan_id != frame->dst_pan_id ||
       frame->src_short >= ZB_SHORT_ADDRESS_RESERVED_FIRST ||
       frame->dst_short >= ZB_SHORT_ADDRESS_RESERVED_FIRST)
        return;
    size_t slot = ZB_MAX_LINKS;
    for(size_t i = 0; i < ZB_MAX_LINKS; i++)
    {
        if(s_links[i].frames && s_links[i].pan_id == frame->pan_id &&
           s_links[i].source == frame->src_short &&
           s_links[i].destination == frame->dst_short)
        {
            slot = i;
            break;
        }
        if(!s_links[i].frames && slot == ZB_MAX_LINKS)
            slot = i;
    }
    if(slot < ZB_MAX_LINKS)
    {
        poom_zigbee_link_t* link = &s_links[slot];
        link->pan_id             = frame->pan_id;
        link->source             = frame->src_short;
        link->destination        = frame->dst_short;
        if(link->frames != UINT32_MAX)
            link->frames++;
        link->rssi         = rssi;
        link->lqi          = lqi;
        link->channel      = channel;
        link->last_seen_ms = now_ms;
        if(frame->is_zigbee && frame->has_source_route)
        {
            link->has_source_route = true;
            link->route_nwk_source = frame->nwk_src;
            link->route_nwk_destination = frame->nwk_dst;
            link->route_relay_total = frame->route_relay_total;
            link->route_relay_count = frame->route_relay_count;
            link->route_relay_index = frame->route_relay_index;
            memcpy(link->route_relays, frame->route_relays,
                   sizeof(link->route_relays));
        }
        if(frame->has_lowpan_mesh)
        {
            link->has_lowpan_mesh = true;
            link->lowpan_mesh = frame->lowpan_mesh;
        }
    }
}
size_t poom_zigbee_nodes_copy_links(poom_zigbee_link_t* out, size_t capacity)
{
    size_t n = 0;
    if(!s_links || !out)
        return 0;
    for(size_t i = 0; i < ZB_MAX_LINKS && n < capacity; i++)
        if(s_links[i].frames)
            out[n++] = s_links[i];
    return n;
}
