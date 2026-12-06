// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_find_lock.c
 * @brief Sequential endpoint and Door Lock discovery state machine.
 *
 * Coordinates descriptor requests and records endpoints, profiles and
 * cluster matches; a match alone does not establish access or lock state.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_find_lock.h"
#include "poom_zigbee_protocol.h"
#include <string.h>

void poom_zigbee_find_lock_prepare(poom_zigbee_find_lock_t* scan,
                                   const poom_zigbee_node_t* nodes,
                                   size_t count,
                                   uint16_t pan,
                                   uint16_t own_address,
                                   uint8_t channel)
{
    if(!scan)
        return;
    memset(scan, 0, sizeof(*scan));
    poom_zigbee_ping_sweep_prepare(&scan->targets, nodes, count, pan,
                                   own_address, channel);
}

bool poom_zigbee_find_lock_next(const poom_zigbee_find_lock_t* scan,
                                uint16_t* target,
                                poom_zigbee_request_t* request,
                                uint8_t* endpoint)
{
    if(!scan || !target || !request || !endpoint ||
       scan->targets.completed >= scan->targets.count)
        return false;
    *target  = scan->targets.entries[scan->targets.completed].address;
    *request = scan->reading_descriptors ? POOM_ZIGBEE_REQUEST_SIMPLE_DESCRIPTOR
                                         : POOM_ZIGBEE_REQUEST_ACTIVE_ENDPOINTS;
    *endpoint =
        scan->reading_descriptors ? scan->endpoints[scan->endpoint_index] : 0U;
    return true;
}

/**
 * Classify the current target, update sweep counters and advance to the next.
 * @param scan Active scan with a current target; modified in place.
 */
static void finish_(poom_zigbee_find_lock_t* scan)
{
    poom_zigbee_lock_node_t* node = &scan->nodes[scan->targets.completed];
    node->result                  = node->server_seen ? POOM_ZIGBEE_LOCK_FOUND
                                    : node->incomplete ? POOM_ZIGBEE_LOCK_INCOMPLETE
                                    : node->client_seen ? POOM_ZIGBEE_LOCK_CLIENT_ONLY
                                                        : POOM_ZIGBEE_LOCK_NOT_FOUND;
    if(node->server_seen)
        scan->targets.succeeded++;
    scan->targets.completed++;
    scan->reading_descriptors = false;
    scan->endpoint_count = scan->endpoint_index = 0U;
}

bool poom_zigbee_find_lock_consume(poom_zigbee_find_lock_t* scan,
                                   const poom_zigbee_ping_status_t* status)
{
    uint16_t target;
    uint8_t endpoint;
    poom_zigbee_request_t request;
    if(!status ||
       !poom_zigbee_find_lock_next(scan, &target, &request, &endpoint) ||
       status->pan_id != scan->targets.pan_id || status->target != target ||
       status->request != request || status->endpoint != endpoint ||
       status->phase == POOM_ZIGBEE_PING_WAIT ||
       status->phase == POOM_ZIGBEE_PING_IDLE)
        return false;
    poom_zigbee_lock_node_t* node = &scan->nodes[scan->targets.completed];
    bool ok                       = status->phase == POOM_ZIGBEE_PING_DONE &&
              status->status == ZB_ZDO_STATUS_SUCCESS;
    if(!scan->reading_descriptors)
    {
        if(!ok ||
           status->endpoint_count > POOM_ZIGBEE_DISCOVERY_MAX_ENDPOINTS ||
           status->endpoint_count > status->endpoint_total)
        {
            node->incomplete = true;
            finish_(scan);
            return true;
        }
        node->incomplete     = status->endpoint_count != status->endpoint_total;
        scan->endpoint_count = status->endpoint_count;
        memcpy(scan->endpoints, status->endpoints, scan->endpoint_count);
        if(!scan->endpoint_count)
            finish_(scan);
        else
            scan->reading_descriptors = true;
        return true;
    }
    if(!ok || status->descriptor.endpoint != endpoint)
        node->incomplete = true;
    else
    {
        if(scan->descriptor_count < POOM_ZIGBEE_DISCOVERY_MAX_DESCRIPTORS)
        {
            poom_zigbee_discovered_descriptor_t* entry =
                &scan->descriptors[scan->descriptor_count++];
            entry->target = target;
            entry->descriptor = status->descriptor;
        }
        else
            scan->descriptors_truncated = true;
        node->server_seen |= status->descriptor.door_lock_server;
        node->client_seen |= status->descriptor.door_lock_client;
        if((status->descriptor.door_lock_server || status->descriptor.door_lock_client) &&
           node->match_count < POOM_ZIGBEE_LOCK_MAX_MATCHES)
        {
            poom_zigbee_lock_match_t* match =
                &node->matches[node->match_count++];
            *match = (poom_zigbee_lock_match_t) {
                endpoint, status->descriptor.profile_id,
                status->descriptor.door_lock_server,
                status->descriptor.door_lock_client};
        }
        else if(status->descriptor.door_lock_server || status->descriptor.door_lock_client)
        {
            node->matches_truncated = true;
        }
    }
    if(++scan->endpoint_index >= scan->endpoint_count)
        finish_(scan);
    return true;
}
