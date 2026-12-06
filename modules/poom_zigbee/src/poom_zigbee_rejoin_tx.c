// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_rejoin_tx.c
 * @brief Build and send an unsecured NWK rejoin request for authorized tests.
 *
 * Encodes the MAC and NWK fields for a caller-supplied parent and EUI-64;
 * transmission does not prove that a device rejoined or acquired a key.
 * @warning Active transmission can affect a network. Use only with authorization.
 */
#include "poom_zigbee_rejoin.h"
#include "poom_zigbee.h"
#include "poom_zigbee_protocol.h"
#include <string.h>

/** Write an IEEE 802.15.4 or Zigbee little-endian 16-bit field.
 * @param out Two writable bytes. @param value Value to encode. */
static void put16_(uint8_t* out, uint16_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8U);
}

size_t poom_zigbee_rejoin_build_unsecured(uint16_t pan_id, uint16_t parent,
                                           const uint8_t source_eui[8],
                                           uint8_t mac_sequence,
                                           uint8_t nwk_sequence,
                                           uint8_t* out, size_t capacity)
{
    if(!source_eui || !out || capacity < ZB_REJOIN_REQUEST_FRAME_LENGTH ||
       pan_id == ZB_PAN_ID_BROADCAST || parent >= ZB_SHORT_ADDRESS_RESERVED_FIRST)
        return 0U;
    const uint16_t mac = ZB_MAC_FRAME_DATA | ZB_MAC_FCF_ACK_REQUEST |
                         ZB_MAC_FCF_PAN_ID_COMPRESSION |
                         (ZB_MAC_ADDR_MODE_SHORT << ZB_MAC_FCF_DEST_ADDR_MODE_SHIFT) |
                         (ZB_MAC_ADDR_MODE_EXTENDED << ZB_MAC_FCF_SRC_ADDR_MODE_SHIFT);
    const uint16_t nwk = ZB_NWK_FRAME_COMMAND | ZB_NWK_PROTOCOL_VERSION_2 |
                         ZB_NWK_EXTENDED_SOURCE;
    size_t offset = 0U;
    put16_(out + offset, mac);
    offset += ZB_MAC_SHORT_ADDRESS_LENGTH;
    out[offset++] = mac_sequence;
    put16_(out + offset, pan_id);
    offset += ZB_MAC_SHORT_ADDRESS_LENGTH;
    put16_(out + offset, parent);
    offset += ZB_MAC_SHORT_ADDRESS_LENGTH;
    memcpy(out + offset, source_eui, ZB_EUI64_LENGTH);
    offset += ZB_EUI64_LENGTH;
    put16_(out + offset, nwk);
    offset += ZB_MAC_SHORT_ADDRESS_LENGTH;
    put16_(out + offset, parent);
    offset += ZB_MAC_SHORT_ADDRESS_LENGTH;
    put16_(out + offset, ZB_SHORT_ADDRESS_BROADCAST);
    offset += ZB_MAC_SHORT_ADDRESS_LENGTH;
    out[offset++] = ZB_REJOIN_DIRECT_RADIUS;
    out[offset++] = nwk_sequence;
    memcpy(out + offset, source_eui, ZB_EUI64_LENGTH);
    offset += ZB_EUI64_LENGTH;
    out[offset++] = ZB_NWK_COMMAND_ID_REJOIN_REQUEST;
    out[offset++] = ZB_REJOIN_MAC_CAP_ALLOCATE_ADDRESS;
    return offset;
}

esp_err_t poom_zigbee_rejoin_send_unsecured(uint16_t pan_id, uint16_t parent,
                                            const uint8_t source_eui[8],
                                            uint8_t mac_sequence,
                                            uint8_t nwk_sequence)
{
    uint8_t frame[ZB_REJOIN_REQUEST_FRAME_LENGTH];
    size_t length = poom_zigbee_rejoin_build_unsecured(
        pan_id, parent, source_eui, mac_sequence, nwk_sequence, frame, sizeof(frame));
    if(!length)
        return ESP_ERR_INVALID_ARG;
    return poom_zigbee_recon_send_frame(frame, length);
}
