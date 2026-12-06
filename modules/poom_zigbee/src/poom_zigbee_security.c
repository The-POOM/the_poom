// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_security.c
 * @brief Passive security observation and NWK security header layout.
 *
 * Identifies supported fields and visible security indicators; observations
 * alone do not establish authentication or a security vulnerability.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_security.h"

#include "poom_zigbee_protocol.h"

bool poom_zigbee_security_nwk_layout(const uint8_t* nwk, size_t length,
                                      poom_zigbee_nwk_security_layout_t* out)
{
    if(!nwk || !out || length < ZB_NWK_BASE_HEADER_LENGTH)
        return false;
    uint16_t fc = (uint16_t)nwk[0] | ((uint16_t)nwk[1] << 8);
    if(!(fc & ZB_NWK_SECURITY_ENABLED))
        return false;
    size_t offset = ZB_NWK_BASE_HEADER_LENGTH;
    if(fc & ZB_NWK_EXTENDED_DESTINATION)
        offset += ZB_EUI64_LENGTH;
    if(fc & ZB_NWK_EXTENDED_SOURCE)
        offset += ZB_EUI64_LENGTH;
    if(fc & ZB_NWK_MULTICAST)
        offset++;
    if(offset > length)
        return false;
    if(fc & ZB_NWK_SOURCE_ROUTE)
    {
        if(length - offset < ZB_NWK_SOURCE_ROUTE_PREFIX_LENGTH)
            return false;
        size_t route_length = ZB_NWK_SOURCE_ROUTE_PREFIX_LENGTH +
                              (size_t)nwk[offset] * ZB_MAC_SHORT_ADDRESS_LENGTH;
        if(route_length > length - offset)
            return false;
        offset += route_length;
    }
    if(length - offset < ZB_NWK_SECURITY_BASE_LENGTH)
        return false;
    uint8_t control = nwk[offset];
    if((control & ZB_NWK_SECURITY_KEY_ID_MASK) !=
       (ZB_NWK_SECURITY_KEY_ID_NETWORK << ZB_NWK_SECURITY_KEY_ID_SHIFT))
        return false;
    bool extended = (control & ZB_NWK_SECURITY_EXTENDED_NONCE) != 0U;
    size_t aux_length = ZB_NWK_SECURITY_BASE_LENGTH +
                        (extended ? ZB_EUI64_LENGTH : 0U);
    if(length - offset < aux_length)
        return false;
    *out = (poom_zigbee_nwk_security_layout_t) {
        .aux_offset = offset, .aux_length = aux_length, .control = control,
        .key_sequence = nwk[offset + aux_length - 1U], .extended_nonce = extended};
    return true;
}

void poom_zigbee_security_observe(const poom_zb_frame_info_t* f,
                                  poom_zigbee_security_status_t* s)
{
    if(!f || !s)
        return;
    if(f->type == POOM_ZB_FRAME_BEACON && f->association_permit)
        s->association_open = true;
    if(f->security_enabled)
        s->security_enabled = true;
    if((f->type == POOM_ZB_FRAME_COMMAND &&
        f->mac_command == ZB_MAC_COMMAND_ASSOCIATION_REQUEST) ||
       (f->is_zigbee && f->nwk_command == ZB_NWK_COMMAND_ID_REJOIN_REQUEST))
        s->suspicious_join = true;
}
