// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_parser.c
 * @brief IEEE 802.15.4, Zigbee and candidate 6LoWPAN frame parsing.
 *
 * Extracts supported addressing, beacon and visible NWK fields with length
 * checks; 6LoWPAN candidates do not confirm Thread or Matter.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_parser.h"

#include <string.h>

#include "poom_zigbee_protocol.h"

/** Read a little-endian 16-bit value. @param p At least two readable bytes. @return Decoded value. */
static uint16_t le16_(const uint8_t* p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
/** Read a little-endian 64-bit value. @param p At least eight readable bytes. @return Decoded value. */
static uint64_t le64_(const uint8_t* p)
{
    uint64_t v = 0;
    for(uint8_t i = 0; i < 8; i++)
        v |= (uint64_t)p[i] << (8U * i);
    return v;
}
bool poom_zigbee_parse_lowpan_mesh(const uint8_t* payload, size_t length,
                                   poom_zigbee_lowpan_mesh_t* out)
{
    if(!payload || !out || length == 0U ||
       (payload[0] & ZB_LOWPAN_MESH_DISPATCH_MASK) != ZB_LOWPAN_MESH_DISPATCH)
        return false;
    poom_zigbee_lowpan_mesh_t mesh = {0};
    mesh.origin_length = (payload[0] & ZB_LOWPAN_MESH_ORIGIN_SHORT)
                             ? ZB_MAC_SHORT_ADDRESS_LENGTH : ZB_EUI64_LENGTH;
    mesh.destination_length = (payload[0] & ZB_LOWPAN_MESH_DEST_SHORT)
                                  ? ZB_MAC_SHORT_ADDRESS_LENGTH : ZB_EUI64_LENGTH;
    mesh.hops_left = payload[0] & ZB_LOWPAN_MESH_HOPS_MASK;
    size_t offset = 1U;
    if(mesh.hops_left == ZB_LOWPAN_MESH_DEEP_HOPS)
    {
        if(offset >= length)
            return false;
        mesh.hops_left = payload[offset++];
    }
    if(length - offset < (size_t)mesh.origin_length + mesh.destination_length)
        return false;
    memcpy(mesh.origin, payload + offset, mesh.origin_length);
    offset += mesh.origin_length;
    memcpy(mesh.destination, payload + offset, mesh.destination_length);
    *out = mesh;
    return true;
}
bool poom_zigbee_parse_frame(const uint8_t* f,
                             size_t n,
                             poom_zb_frame_info_t* out)
{
    if(!f || !out || n < ZB_MAC_MIN_HEADER_LENGTH)
        return false;
    memset(out, 0, sizeof(*out));
    uint16_t fc           = le16_(f);
    out->mac_sequence     = f[ZB_MAC_MIN_HEADER_LENGTH - 1U];
    out->has_mac_sequence = true;
    out->ack_requested    = (fc & ZB_MAC_FCF_ACK_REQUEST) != 0U;
    switch(fc & ZB_MAC_FCF_FRAME_TYPE_MASK)
    {
        case ZB_MAC_FRAME_BEACON:
            out->type = POOM_ZB_FRAME_BEACON;
            break;
        case ZB_MAC_FRAME_DATA:
            out->type = POOM_ZB_FRAME_DATA;
            break;
        case ZB_MAC_FRAME_ACK:
            out->type = POOM_ZB_FRAME_ACK;
            break;
        case ZB_MAC_FRAME_COMMAND:
            out->type = POOM_ZB_FRAME_COMMAND;
            break;
        default:
            return false;
    }
    const uint16_t frame_version = fc & ZB_MAC_FCF_FRAME_VERSION_MASK;
    if(frame_version != ZB_MAC_FCF_FRAME_VERSION_LEGACY &&
       frame_version != ZB_MAC_FCF_FRAME_VERSION_2006)
        return false;
    out->security_enabled = (fc & ZB_MAC_FCF_SECURITY_ENABLED) != 0U;
    uint8_t dm = (uint8_t)((fc >> ZB_MAC_FCF_DEST_ADDR_MODE_SHIFT) & 3U);
    uint8_t sm = (uint8_t)((fc >> ZB_MAC_FCF_SRC_ADDR_MODE_SHIFT) & 3U);
    size_t o   = ZB_MAC_MIN_HEADER_LENGTH;
    if(dm == ZB_MAC_ADDR_MODE_RESERVED || sm == ZB_MAC_ADDR_MODE_RESERVED)
        return false;
    if(dm)
    {
        if(o + ZB_MAC_SHORT_ADDRESS_LENGTH > n)
            return false;
        out->dst_pan_id  = le16_(&f[o]);
        out->has_dst_pan = true;
        out->pan_id      = out->dst_pan_id;
        o += ZB_MAC_SHORT_ADDRESS_LENGTH;
        if(dm == ZB_MAC_ADDR_MODE_SHORT)
        {
            if(o + ZB_MAC_SHORT_ADDRESS_LENGTH > n)
                return false;
            out->dst_short     = le16_(&f[o]);
            out->has_dst_short = true;
            o += ZB_MAC_SHORT_ADDRESS_LENGTH;
        }
        else
        {
            if(o + ZB_MAC_EXTENDED_ADDRESS_LENGTH > n)
                return false;
            out->dst_eui64     = le64_(&f[o]);
            out->has_dst_eui64 = true;
            o += ZB_MAC_EXTENDED_ADDRESS_LENGTH;
        }
    }
    if(sm)
    {
        if(!(fc & ZB_MAC_FCF_PAN_ID_COMPRESSION))
        {
            if(o + ZB_MAC_SHORT_ADDRESS_LENGTH > n)
                return false;
            out->pan_id      = le16_(&f[o]);
            out->has_src_pan = true;
            o += ZB_MAC_SHORT_ADDRESS_LENGTH;
        }
        else if(out->has_dst_pan)
            out->has_src_pan = true;
        if(sm == ZB_MAC_ADDR_MODE_SHORT)
        {
            if(o + ZB_MAC_SHORT_ADDRESS_LENGTH > n)
                return false;
            out->src_short     = le16_(&f[o]);
            out->has_src_short = true;
            o += ZB_MAC_SHORT_ADDRESS_LENGTH;
        }
        else
        {
            if(o + ZB_MAC_EXTENDED_ADDRESS_LENGTH > n)
                return false;
            out->src_eui64     = le64_(&f[o]);
            out->has_src_eui64 = true;
            o += ZB_MAC_EXTENDED_ADDRESS_LENGTH;
        }
    }
    if(out->type == POOM_ZB_FRAME_COMMAND && !out->security_enabled && o < n)
        out->mac_command = f[o];
    if(out->type == POOM_ZB_FRAME_BEACON && o + 2U < n)
    {
        out->association_permit =
            (f[o + 1U] & ZB_MAC_BEACON_ASSOCIATION_PERMIT) != 0U;
        /* MAC beacon: superframe(2), GTS(1), pending(1), Zigbee beacon. */
        size_t beacon = o + 4U;
        if(beacon + 1U + ZB_MAC_EXTENDED_ADDRESS_LENGTH <= n)
        {
            out->extended_pan_id     = le64_(f + beacon + 1U);
            out->has_extended_pan_id = true;
        }
    }
    if(out->type == POOM_ZB_FRAME_DATA && !out->security_enabled &&
       o + ZB_NWK_BASE_HEADER_LENGTH <= n)
    {
        uint16_t nf = le16_(f + o);
        if(((nf >> 2) & 15U) == 2U &&
           (nf & ZB_NWK_FRAME_TYPE_MASK) <= ZB_NWK_FRAME_COMMAND)
        {
            out->is_zigbee        = true;
            out->nwk_dst          = le16_(f + o + 2);
            out->nwk_src          = le16_(f + o + 4);
            out->security_enabled = (nf & ZB_NWK_SECURITY_ENABLED) != 0U;
            size_t no             = o + ZB_NWK_BASE_HEADER_LENGTH;
            if(nf & ZB_NWK_EXTENDED_SOURCE)
                no += ZB_MAC_EXTENDED_ADDRESS_LENGTH;
            if(nf & ZB_NWK_EXTENDED_DESTINATION)
                no += ZB_MAC_EXTENDED_ADDRESS_LENGTH;
            if(nf & ZB_NWK_MULTICAST)
                no += 1U;
            if(nf & ZB_NWK_SOURCE_ROUTE)
            {
                if(no > n || n - no < ZB_NWK_SOURCE_ROUTE_PREFIX_LENGTH)
                    goto nwk_done;
                uint8_t count = f[no];
                size_t route_length = ZB_NWK_SOURCE_ROUTE_PREFIX_LENGTH +
                                      (size_t)count * ZB_MAC_SHORT_ADDRESS_LENGTH;
                if(route_length > n - no)
                    goto nwk_done;
                out->has_source_route = true;
                out->route_relay_total = count;
                out->route_relay_index = f[no + 1U];
                out->route_relay_count = count < POOM_ZIGBEE_MAX_ROUTE_RELAYS
                                             ? count : POOM_ZIGBEE_MAX_ROUTE_RELAYS;
                for(size_t i = 0; i < out->route_relay_count; ++i)
                    out->route_relays[i] = le16_(f + no +
                        ZB_NWK_SOURCE_ROUTE_PREFIX_LENGTH +
                        i * ZB_MAC_SHORT_ADDRESS_LENGTH);
                no += route_length;
            }
            if((nf & ZB_NWK_FRAME_TYPE_MASK) == ZB_NWK_FRAME_COMMAND &&
               !out->security_enabled && no < n)
                out->nwk_command = f[no];
        nwk_done:;
        }
    }
    if(out->type == POOM_ZB_FRAME_DATA &&
       (fc & ZB_MAC_FCF_SECURITY_ENABLED) == 0U && o < n)
    {
        const size_t payload_length = n - o;
        const uint8_t dispatch      = f[o];
        out->is_lowpan_candidate =
            (payload_length >= ZB_LOWPAN_IPHC_MIN_LENGTH &&
             (dispatch & ZB_LOWPAN_IPHC_DISPATCH_MASK) ==
                 ZB_LOWPAN_IPHC_DISPATCH) ||
            (payload_length >= ZB_LOWPAN_MESH_MIN_LENGTH &&
             (dispatch & ZB_LOWPAN_MESH_DISPATCH_MASK) ==
                 ZB_LOWPAN_MESH_DISPATCH);
        if(out->is_lowpan_candidate)
            out->has_lowpan_mesh = poom_zigbee_parse_lowpan_mesh(
                f + o, payload_length, &out->lowpan_mesh);
    }
    return out->has_src_short || out->has_src_eui64 ||
           out->type == POOM_ZB_FRAME_BEACON || out->type == POOM_ZB_FRAME_ACK;
}

bool poom_zigbee_parse_association_response(const uint8_t* f,
                                            size_t n,
                                            uint16_t pan,
                                            uint16_t parent,
                                            const uint8_t eui[8],
                                            uint16_t* short_address,
                                            uint8_t* status)
{
    if(!f || !eui || !short_address || !status || n < ZB_MAC_MIN_HEADER_LENGTH)
        return false;
    uint16_t fc = le16_(f);
    unsigned dm = (fc >> ZB_MAC_FCF_DEST_ADDR_MODE_SHIFT) & 3U;
    unsigned sm = (fc >> ZB_MAC_FCF_SRC_ADDR_MODE_SHIFT) & 3U;
    if((fc & ZB_MAC_FCF_FRAME_TYPE_MASK) != ZB_MAC_FRAME_COMMAND ||
       (fc & ZB_MAC_FCF_SECURITY_ENABLED) != 0U ||
       dm != ZB_MAC_ADDR_MODE_EXTENDED || sm != ZB_MAC_ADDR_MODE_SHORT)
        return false;
    size_t o = ZB_MAC_MIN_HEADER_LENGTH;
    if(o + ZB_MAC_SHORT_ADDRESS_LENGTH + ZB_MAC_EXTENDED_ADDRESS_LENGTH > n ||
       le16_(f + o) != pan)
        return false;
    o += ZB_MAC_SHORT_ADDRESS_LENGTH;
    if(memcmp(f + o, eui, ZB_MAC_EXTENDED_ADDRESS_LENGTH) != 0)
        return false;
    o += ZB_MAC_EXTENDED_ADDRESS_LENGTH;
    if(!(fc & ZB_MAC_FCF_PAN_ID_COMPRESSION))
    {
        if(o + ZB_MAC_SHORT_ADDRESS_LENGTH > n || le16_(f + o) != pan)
            return false;
        o += ZB_MAC_SHORT_ADDRESS_LENGTH;
    }
    if(o + ZB_MAC_SHORT_ADDRESS_LENGTH + 4U > n || le16_(f + o) != parent)
        return false;
    o += ZB_MAC_SHORT_ADDRESS_LENGTH;
    if(f[o] != ZB_MAC_COMMAND_ASSOCIATION_RESPONSE)
        return false;
    *short_address = le16_(f + o + 1);
    *status        = f[o + 3];
    return true;
}
