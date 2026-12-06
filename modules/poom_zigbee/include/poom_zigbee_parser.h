// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_parser.h
 * @brief Bounds-checked parsing of IEEE 802.15.4 and Zigbee frames.
 *
 * Defines frame categories, addresses, protocol flags, and parsed fields
 * for supported frames and candidate 6LoWPAN mesh headers.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Maximum number of source-route relays copied from an observed frame. */
#define POOM_ZIGBEE_MAX_ROUTE_RELAYS 4U

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Parsed MAC frame category. */
typedef enum
{
    POOM_ZB_FRAME_UNKNOWN = 0,
    POOM_ZB_FRAME_BEACON,
    POOM_ZB_FRAME_DATA,
    POOM_ZB_FRAME_ACK,
    POOM_ZB_FRAME_COMMAND
} poom_zb_frame_type_t;
/** @brief RFC 4944 section 5.2 mesh addressing fields, in wire byte order. */
typedef struct
{
    uint8_t origin[8]; /**< Originator address; use @ref origin_length bytes. */
    uint8_t destination[8]; /**< Final address; use @ref destination_length bytes. */
    uint8_t origin_length; /**< Address size: 2 or 8 bytes. */
    uint8_t destination_length; /**< Address size: 2 or 8 bytes. */
    uint8_t hops_left; /**< Remaining hops, including the extended form. */
} poom_zigbee_lowpan_mesh_t;
/** @brief Parsed frame metadata; fields are meaningful only when their flags are set. */
typedef struct
{
    poom_zb_frame_type_t type; /**< MAC frame category. */
    uint16_t pan_id;           /**< Source PAN, or destination PAN if compressed. */
    uint16_t src_short;        /**< Source short address when present. */
    uint16_t dst_short;        /**< Destination short address when present. */
    uint64_t extended_pan_id;  /**< Extended PAN identifier from a beacon. */
    uint64_t src_eui64;        /**< Source EUI-64 when present. */
    uint64_t dst_eui64;        /**< Destination EUI-64 when present. */
    uint16_t dst_pan_id;       /**< Destination PAN when present. */
    bool has_src_short; /**< Source short address is present. */
    bool has_src_eui64; /**< Source extended address is present. */
    bool has_extended_pan_id; /**< Extended PAN identifier is present. */
    bool association_permit; /**< Beacon advertises MAC association permit. */
    uint8_t mac_sequence; /**< MAC sequence number when present. */
    bool has_mac_sequence; /**< MAC sequence number is present. */
    bool ack_requested; /**< MAC ACK request flag is set. */
    uint8_t nwk_command; /**< Visible NWK command identifier, when available. */
    uint8_t mac_command; /**< Visible MAC command identifier, when available. */
    bool is_zigbee; /**< Whether a Zigbee NWK signature was observed. */
    bool is_lowpan_candidate; /**< Heuristic only; not proof of Thread or Matter. */
    bool security_enabled; /**< MAC or Zigbee NWK security was observed. */
    bool has_dst_short; /**< Destination short address is present. */
    bool has_dst_eui64; /**< Destination extended address is present. */
    bool has_src_pan; /**< Source PAN identifier is present or compressed. */
    bool has_dst_pan; /**< Destination PAN identifier is present. */
    uint16_t nwk_src; /**< Zigbee NWK source address when identified. */
    uint16_t nwk_dst; /**< Zigbee NWK destination address when identified. */
    bool has_source_route; /**< Complete source-route subframe was observed. */
    uint8_t route_relay_total; /**< Relay count advertised on the wire. */
    uint8_t route_relay_count; /**< Number copied to @ref route_relays. */
    uint8_t route_relay_index; /**< Relay index advertised on the wire. */
    uint16_t route_relays[POOM_ZIGBEE_MAX_ROUTE_RELAYS]; /**< First relays in wire order. */
    bool has_lowpan_mesh; /**< A complete candidate mesh header was parsed. */
    poom_zigbee_lowpan_mesh_t lowpan_mesh; /**< Candidate mesh header, not proof of Thread. */
} poom_zb_frame_info_t;
/**
 * @brief Parse a candidate 6LoWPAN mesh header as specified by RFC 4944 §5.2.
 * @param payload Unencrypted bytes beginning at the mesh dispatch.
 * @param length Bytes available in @p payload.
 * @param out Caller-owned output; unchanged if parsing fails.
 * @return True if the complete mesh header is present. This is not protocol authentication.
 */
bool poom_zigbee_parse_lowpan_mesh(const uint8_t* payload, size_t length,
                                   poom_zigbee_lowpan_mesh_t* out);
/**
 * @brief Parse a MAC frame and visible Zigbee metadata without decrypting it.
 * @param frame Bytes excluding the radio length byte and FCS.
 * @param length Number of bytes available at @p frame.
 * @param out Caller-owned parsed metadata.
 * @return True for a supported, well-formed frame.
 */
bool poom_zigbee_parse_frame(const uint8_t* frame,
                             size_t length,
                             poom_zb_frame_info_t* out);

/** @brief Parse an unencrypted MAC association response for the expected EUI.
 * @param frame Bytes excluding radio length byte and FCS.
 * @param length Frame length in bytes.
 * @param pan Expected PAN identifier.
 * @param parent Expected parent short address.
 * @param eui Expected destination EUI-64 in wire byte order.
 * @param short_address Output assigned short address.
 * @param status Output MAC association status.
 * @return True when the response matches and is well formed.
 */
bool poom_zigbee_parse_association_response(const uint8_t* frame,
                                            size_t length,
                                            uint16_t pan,
                                            uint16_t parent,
                                            const uint8_t eui[8],
                                            uint16_t* short_address,
                                            uint8_t* status);

#ifdef __cplusplus
}
#endif
