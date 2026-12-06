// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_protocol.h
 * @brief Named IEEE 802.15.4 and Zigbee protocol constants.
 *
 * Collects MAC, NWK, APS, ZDO and ZCL field masks, identifiers and lengths
 * used to interpret supported on-air formats.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once

/* IEEE 802.15.4-2006 MAC and Zigbee PRO protocol constants.
 * The bit positions below are the on-air little-endian Frame Control fields.
 */
#define ZB_MAC_CHANNEL_MIN                  11U
#define ZB_MAC_CHANNEL_MAX                  26U
#define ZB_MAC_FCF_FRAME_TYPE_MASK          0x0007U
#define ZB_MAC_FCF_SECURITY_ENABLED         0x0008U
#define ZB_MAC_FCF_ACK_REQUEST              0x0020U
#define ZB_MAC_FCF_PAN_ID_COMPRESSION       0x0040U
#define ZB_MAC_FCF_FRAME_VERSION_MASK       0x3000U
#define ZB_MAC_FCF_FRAME_VERSION_LEGACY     0x0000U
#define ZB_MAC_FCF_FRAME_VERSION_2006       0x1000U
#define ZB_MAC_FCF_DEST_ADDR_MODE_SHIFT     10U
#define ZB_MAC_FCF_SRC_ADDR_MODE_SHIFT      14U
#define ZB_MAC_FCF_FRAME_PENDING            0x0010U
#define ZB_MAC_ADDR_MODE_NONE               0U
#define ZB_MAC_ADDR_MODE_RESERVED           1U
#define ZB_MAC_ADDR_MODE_SHORT              2U
#define ZB_MAC_ADDR_MODE_EXTENDED           3U
#define ZB_MAC_FRAME_BEACON                 0U
#define ZB_MAC_FRAME_DATA                   1U
#define ZB_MAC_FRAME_ACK                    2U
#define ZB_MAC_FRAME_COMMAND                3U
#define ZB_MAC_COMMAND_ASSOCIATION_REQUEST  1U
#define ZB_MAC_COMMAND_ASSOCIATION_RESPONSE 2U
#define ZB_MAC_COMMAND_DATA_REQUEST         4U
#define ZB_MAC_ASSOCIATION_REQUEST_FCF \
    0xC823U /* command, short dst, extended src */
#define ZB_MAC_BEACON_REQUEST_FCF      0x0803U /* command, short dst, no source */
#define ZB_MAC_COMMAND_PAYLOAD_OFFSET  3U
#define ZB_MAC_MIN_HEADER_LENGTH       3U
#define ZB_MAC_SHORT_ADDRESS_LENGTH    2U
#define ZB_MAC_EXTENDED_ADDRESS_LENGTH 8U
#define ZB_MAC_SEQUENCE_LENGTH         1U
#define ZB_MAC_FCS_LENGTH              2U

/* RFC 4944 section 5.1 and RFC 6282 section 3.1: 6LoWPAN dispatch. */
#define ZB_LOWPAN_IPHC_DISPATCH_MASK 0xE0U
#define ZB_LOWPAN_IPHC_DISPATCH      0x60U
#define ZB_LOWPAN_MESH_DISPATCH_MASK 0xC0U
#define ZB_LOWPAN_MESH_DISPATCH      0x80U
#define ZB_LOWPAN_IPHC_MIN_LENGTH    2U
#define ZB_LOWPAN_MESH_MIN_LENGTH    5U
#define ZB_LOWPAN_MESH_ORIGIN_SHORT  0x20U
#define ZB_LOWPAN_MESH_DEST_SHORT    0x10U
#define ZB_LOWPAN_MESH_HOPS_MASK     0x0FU
#define ZB_LOWPAN_MESH_DEEP_HOPS     0x0FU

/* Zigbee NWK Frame Control, Zigbee PRO 3.3.1. */
#define ZB_NWK_FRAME_TYPE_MASK            0x0003U
#define ZB_NWK_FRAME_DATA                 0U
#define ZB_NWK_FRAME_COMMAND              1U
#define ZB_NWK_SECURITY_ENABLED           0x0200U
#define ZB_NWK_DISCOVER_ROUTE             0x0040U
#define ZB_NWK_PROTOCOL_VERSION_2         0x0008U
#define ZB_NWK_MULTICAST                  0x0100U
#define ZB_NWK_SOURCE_ROUTE               0x0400U
#define ZB_NWK_EXTENDED_SOURCE            0x0800U
#define ZB_NWK_EXTENDED_DESTINATION       0x1000U
#define ZB_NWK_BASE_HEADER_LENGTH         8U
#define ZB_NWK_AUX_SECURITY_HEADER_LENGTH 14U
#define ZB_NWK_SECURITY_LEVEL_MASK        0x07U
#define ZB_NWK_SECURITY_LEVEL_ENC_MIC_32  5U
#define ZB_NWK_SECURITY_KEY_ID_SHIFT      3U
#define ZB_NWK_SECURITY_KEY_ID_MASK       0x18U
#define ZB_NWK_SECURITY_KEY_ID_NETWORK    1U
#define ZB_NWK_SECURITY_EXTENDED_NONCE    0x20U
#define ZB_NWK_MIC_32_LENGTH              4U
#define ZB_NWK_SOURCE_ROUTE_PREFIX_LENGTH 2U
#define ZB_NWK_SECURITY_BASE_LENGTH        6U /* control, counter, key sequence */
#define ZB_NWK_COMMAND_ID_REJOIN_REQUEST  6U
#define ZB_NWK_COMMAND_ID_REJOIN_RESPONSE 7U
#define ZB_REJOIN_MAC_CAP_ALLOCATE_ADDRESS 0x80U /* IEEE 802.15.4 MAC capability. */
#define ZB_REJOIN_DIRECT_RADIUS            1U
#define ZB_REJOIN_REQUEST_FRAME_LENGTH     33U /* MAC + NWK + source EUI + command. */

/* Zigbee APS/ZDO, Zigbee PRO 2.4 and ZDP 2.4. */
#define ZB_APS_FRAME_DATA                 0U
#define ZB_APS_UNICAST_ZDO_FCF_MASK      0xBFU /* excludes ACK request */
#define ZB_APS_ZDO_HEADER_LENGTH          8U
#define ZB_ZDO_REQUEST_ADDRESS_LENGTH     3U /* transaction + NWK address */
#define ZB_ZDO_REQUEST_ENDPOINT_LENGTH    1U
#define ZB_APS_SECURITY_ENABLED           0x20U
#define ZB_ZDO_ENDPOINT                   0U
#define ZB_APPLICATION_ENDPOINT_MAX       240U
#define ZB_ZDO_PROFILE_ID                 0x0000U
#define ZB_ZDO_NODE_DESCRIPTOR_REQUEST    0x0002U
#define ZB_ZDO_NODE_DESCRIPTOR_RESPONSE   0x8002U
#define ZB_ZDO_SIMPLE_DESCRIPTOR_REQUEST  0x0004U
#define ZB_ZDO_SIMPLE_DESCRIPTOR_RESPONSE 0x8004U
#define ZB_ZDO_ACTIVE_ENDPOINT_REQUEST    0x0005U
#define ZB_ZDO_ACTIVE_ENDPOINT_RESPONSE   0x8005U
#define ZB_ZDO_NODE_DESCRIPTOR_LENGTH     13U
#define ZB_ZDO_STATUS_SUCCESS             0x00U
#define ZB_ZDO_RESPONSE_PREFIX_LENGTH     4U
#define ZB_ZDO_SIMPLE_DESCRIPTOR_MINIMUM  8U /* fixed fields and both counts */
#define ZB_ZCL_DOOR_LOCK_CLUSTER          0x0101U
#define ZB_ZCL_ON_OFF_CLUSTER             0x0006U
#define ZB_ZCL_ON_OFF_ATTRIBUTE           0x0000U
#define ZB_ZCL_ON_OFF_OFF_COMMAND         0x00U
#define ZB_ZCL_ON_OFF_ON_COMMAND          0x01U
#define ZB_ZCL_READ_ATTRIBUTES_COMMAND    0x00U
#define ZB_ZCL_READ_ATTRIBUTES_RESPONSE   0x01U
#define ZB_ZCL_BOOLEAN_TYPE               0x10U
#define ZB_ZCL_ON_OFF_READ_RESPONSE_LENGTH 5U
#define ZB_ZCL_FRAME_GLOBAL               0U
#define ZB_ZCL_FRAME_CLUSTER_SPECIFIC     1U
#define ZB_ZCL_UNLOCK_DOOR_COMMAND        0x01U
#define ZB_ZCL_DEFAULT_RESPONSE_COMMAND   0x0BU
#define ZB_ZCL_HEADER_LENGTH              3U
#define ZB_UNLOCK_MAX_PIN_LENGTH          8U
#define ZB_UNLOCK_SOURCE_ENDPOINT         1U
#define ZB_NWK_DEFAULT_RADIUS             30U
#define ZB_APS_TX_BUFFER_LENGTH           32U
#define ZB_ZCL_PIN_MAX_LENGTH             254U /* ZCL octet string; 0xFF denotes invalid. */
#define ZB_MAC_BEACON_ASSOCIATION_PERMIT  0x80U

#define ZB_SHORT_ADDRESS_BROADCAST      0xFFFFU
#define ZB_COORDINATOR_SHORT_ADDRESS    0x0000U
#define ZB_SHORT_ADDRESS_UNKNOWN        0xFFFEU
#define ZB_SHORT_ADDRESS_RESERVED_FIRST 0xFFF8U
#define ZB_PAN_ID_BROADCAST             0xFFFFU

#define ZB_EUI64_LENGTH          8U
#define ZB_AES_BLOCK_LENGTH      16U
#define ZB_CCM_NONCE_LENGTH      13U
#define ZB_CCM_AAD_BUFFER_LENGTH 125U
#define ZB_AES_KEY_BITS          128U
#define ZB_FRAME_COUNTER_LENGTH  4U
#define ZB_PING_TIMEOUT_MS       3000U
#define ZB_JOIN_TIMEOUT_MS       8000U
#define ZB_JOIN_POLL_INTERVAL_MS 300U
