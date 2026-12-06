// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_zdo.c
 * @brief Zigbee Device Object response and descriptor parsing.
 *
 * Parses response prefixes, node descriptors, active endpoints and simple
 * descriptors, including bounded cluster lists and Door Lock observations.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_zdo.h"
#include "poom_zigbee_lab.h"
#include "poom_zigbee_protocol.h"
#include <string.h>
bool poom_zb_zdo_parse_response(const uint8_t* p,
                                size_t n,
                                poom_zb_zdo_response_t* out)
{
    if(!p || !out || n < 4)
        return false;
    *out = (poom_zb_zdo_response_t) {
        p[0], p[1], (uint16_t)(p[2] | ((uint16_t)p[3] << 8)), p + 4, n - 4};
    return true;
}
bool poom_zb_zdo_matches(const poom_zb_zdo_response_t* r, uint8_t t, uint16_t a)
{
    return r && r->transaction == t && r->address == a;
}

/** Read a little-endian 16-bit field. @param bytes At least two readable bytes. @return Decoded value. */
static uint16_t le16_(const uint8_t* bytes)
{
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

bool poom_zigbee_lab_parse_node_descriptor(
    const uint8_t* zdo_response,
    size_t length,
    poom_zigbee_node_descriptor_t* descriptor)
{
    if(!zdo_response || !descriptor ||
       length < ZB_ZDO_RESPONSE_PREFIX_LENGTH + ZB_ZDO_NODE_DESCRIPTOR_LENGTH ||
       zdo_response[1] != ZB_ZDO_STATUS_SUCCESS)
        return false;
    const uint8_t* data      = zdo_response + ZB_ZDO_RESPONSE_PREFIX_LENGTH;
    descriptor->logical_type = data[0] & 0x07U;
    descriptor->complex_descriptor_available = (data[0] & 0x08U) != 0U;
    descriptor->user_descriptor_available    = (data[0] & 0x10U) != 0U;
    descriptor->mac_capability               = data[2];
    descriptor->manufacturer_code            = le16_(data + 3U);
    descriptor->max_buffer_size              = data[5];
    descriptor->max_in_transfer_size         = le16_(data + 6U);
    descriptor->server_mask                  = le16_(data + 8U);
    descriptor->max_out_transfer_size        = le16_(data + 10U);
    descriptor->descriptor_capability        = data[12];
    return true;
}

size_t poom_zigbee_lab_parse_active_endpoints(const uint8_t* zdo_response,
                                              size_t length,
                                              uint8_t* endpoints,
                                              size_t capacity)
{
    if(!zdo_response || !endpoints || capacity == 0U || length < 5U ||
       zdo_response[1] != ZB_ZDO_STATUS_SUCCESS)
        return 0U;
    size_t count = zdo_response[4];
    if(length < 5U + count)
        return 0U;
    if(count > capacity)
        count = capacity;
    for(size_t i = 0; i < count; i++)
        endpoints[i] = zdo_response[5U + i];
    return count;
}

bool poom_zigbee_lab_parse_simple_descriptor(
    const uint8_t* zdo_response,
    size_t length,
    poom_zigbee_simple_descriptor_t* descriptor)
{
    if(!zdo_response || !descriptor || length < 5U ||
       zdo_response[1] != ZB_ZDO_STATUS_SUCCESS)
        return false;
    size_t descriptor_length = zdo_response[4];
    if(descriptor_length < ZB_ZDO_SIMPLE_DESCRIPTOR_MINIMUM ||
       length < 5U + descriptor_length)
        return false;
    const uint8_t* data               = zdo_response + 5U;
    descriptor->endpoint              = data[0];
    descriptor->profile_id            = le16_(data + 1U);
    descriptor->device_id             = le16_(data + 3U);
    descriptor->device_version        = data[5] & 0x0FU;
    descriptor->has_door_lock_cluster = false;
    descriptor->door_lock_server      = false;
    descriptor->door_lock_client      = false;
    descriptor->on_off_server         = false;
    memset(descriptor->input_clusters, 0, sizeof(descriptor->input_clusters));
    memset(descriptor->output_clusters, 0, sizeof(descriptor->output_clusters));
    size_t offset                     = 7U;
    size_t input_count                = data[6];
    descriptor->input_cluster_total   = (uint8_t)input_count;
    for(size_t i = 0; i < input_count; i++, offset += 2U)
    {
        if(offset + 2U > descriptor_length)
            return false;
        if(i < POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT)
            descriptor->input_clusters[i] = le16_(data + offset);
        if(le16_(data + offset) == ZB_ZCL_DOOR_LOCK_CLUSTER)
        {
            descriptor->has_door_lock_cluster = true;
            descriptor->door_lock_server = true;
        }
        if(le16_(data + offset) == ZB_ZCL_ON_OFF_CLUSTER)
            descriptor->on_off_server = true;
    }
    if(offset >= descriptor_length)
        return false;
    size_t output_count = data[offset++];
    descriptor->output_cluster_total = (uint8_t)output_count;
    for(size_t i = 0; i < output_count; i++, offset += 2U)
    {
        if(offset + 2U > descriptor_length)
            return false;
        if(i < POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT)
            descriptor->output_clusters[i] = le16_(data + offset);
        if(le16_(data + offset) == ZB_ZCL_DOOR_LOCK_CLUSTER)
        {
            descriptor->has_door_lock_cluster = true;
            descriptor->door_lock_client = true;
        }
    }
    return true;
}
