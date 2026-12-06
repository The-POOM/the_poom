// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_zcl.c
 * @brief Zigbee Cluster Library header and Door Lock command helpers.
 *
 * Parses ZCL headers and unlock responses and builds unlock payloads; a
 * transmitted unlock command may physically open a lock.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_zcl.h"
#include "poom_zigbee_protocol.h"
#include <string.h>
bool poom_zb_zcl_parse_header(const uint8_t* p,
                              size_t n,
                              poom_zb_zcl_header_t* out)
{
    if(!p || !out || n < 3 || (p[0] & 3) > 1)
        return false;
    poom_zb_zcl_header_t h  = {0};
    h.frame_type            = p[0] & 3;
    h.manufacturer_specific = (p[0] & 4) != 0;
    h.server_to_client      = (p[0] & 8) != 0;
    size_t i                = 1;
    if(h.manufacturer_specific)
    {
        if(n < 5)
            return false;
        h.manufacturer = (uint16_t)(p[1] | ((uint16_t)p[2] << 8));
        i += 2;
    }
    h.transaction    = p[i++];
    h.command        = p[i++];
    h.payload_offset = i;
    *out             = h;
    return true;
}

size_t poom_zigbee_zcl_build_unlock(uint8_t transaction, const uint8_t* pin,
                                     size_t pin_length, uint8_t* out, size_t capacity)
{
    if(!out || (!pin && pin_length) || pin_length > ZB_ZCL_PIN_MAX_LENGTH)
        return 0U;
    size_t required = ZB_ZCL_HEADER_LENGTH + (pin ? 1U + pin_length : 0U);
    if(capacity < required)
        return 0U;
    out[0] = ZB_ZCL_FRAME_CLUSTER_SPECIFIC;
    out[1] = transaction;
    out[2] = ZB_ZCL_UNLOCK_DOOR_COMMAND;
    if(pin)
    {
        out[ZB_ZCL_HEADER_LENGTH] = (uint8_t)pin_length;
        memcpy(out + ZB_ZCL_HEADER_LENGTH + 1U, pin, pin_length);
    }
    return required;
}

bool poom_zigbee_zcl_parse_unlock_response(const uint8_t* frame, size_t length,
                                             uint8_t transaction, uint8_t* status)
{
    poom_zb_zcl_header_t header;
    if(!status || !poom_zb_zcl_parse_header(frame, length, &header) ||
       !header.server_to_client || header.transaction != transaction)
        return false;
    size_t offset = header.payload_offset;
    if(header.frame_type == ZB_ZCL_FRAME_CLUSTER_SPECIFIC &&
       header.command == ZB_ZCL_UNLOCK_DOOR_COMMAND && offset < length)
        *status = frame[offset];
    else if(header.frame_type == ZB_ZCL_FRAME_GLOBAL &&
            header.command == ZB_ZCL_DEFAULT_RESPONSE_COMMAND &&
            length - offset >= 2U && frame[offset] == ZB_ZCL_UNLOCK_DOOR_COMMAND)
        *status = frame[offset + 1U];
    else
        return false;
    return true;
}

bool poom_zigbee_zcl_parse_on_off_response(const uint8_t* frame, size_t length,
                                            uint8_t transaction, bool* on)
{
    poom_zb_zcl_header_t header;
    if(!on || !poom_zb_zcl_parse_header(frame, length, &header) ||
       header.frame_type != ZB_ZCL_FRAME_GLOBAL || !header.server_to_client ||
       header.manufacturer_specific || header.transaction != transaction ||
       header.command != ZB_ZCL_READ_ATTRIBUTES_RESPONSE ||
       length - header.payload_offset < ZB_ZCL_ON_OFF_READ_RESPONSE_LENGTH)
        return false;
    const uint8_t* value = frame + header.payload_offset;
    const uint16_t attribute = (uint16_t)value[0] | ((uint16_t)value[1] << 8U);
    if(attribute != ZB_ZCL_ON_OFF_ATTRIBUTE || value[2] != ZB_ZDO_STATUS_SUCCESS ||
       value[3] != ZB_ZCL_BOOLEAN_TYPE || value[4] > 1U)
        return false;
    *on = value[4] != 0U;
    return true;
}
