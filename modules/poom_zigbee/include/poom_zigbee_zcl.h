// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_zcl.h
 * @brief Zigbee Cluster Library header parser.
 *
 * Defines decoded ZCL header fields and helpers for building unlock
 * payloads and parsing supported responses.
 * @note Intended for research and testing on authorized systems only.
 */
#ifndef POOM_ZIGBEE_ZCL_OBSERVER_H
#define POOM_ZIGBEE_ZCL_OBSERVER_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/** @brief Decoded ZCL header and payload offset into the input buffer. */
typedef struct
{
    uint8_t frame_type, transaction, command;
    bool manufacturer_specific, server_to_client;
    uint16_t manufacturer;
    size_t payload_offset;
} poom_zb_zcl_header_t;
/** @brief Parse @p n bytes at @p p into @p out; return false if malformed. */
bool poom_zb_zcl_parse_header(const uint8_t* p,
                              size_t n,
                              poom_zb_zcl_header_t* out);
/**
 * @brief Encode a Door Lock Unlock Door command, without APS or NWK headers.
 * @param transaction ZCL transaction sequence number.
 * @param pin Optional PIN bytes, or NULL for no PIN parameter.
 * @param pin_length Number of PIN bytes; at most 254, zero if @p pin is NULL.
 * @param out Destination buffer, unchanged on failure.
 * @param capacity Size of @p out in bytes.
 * @return Encoded length, or zero for invalid arguments or insufficient space.
 * @note Encoding does not transmit; sending the command can physically open a lock.
 */
size_t poom_zigbee_zcl_build_unlock(uint8_t transaction, const uint8_t* pin,
                                     size_t pin_length, uint8_t* out, size_t capacity);
/**
 * @brief Parse a matching server-to-client Unlock Door or Default Response.
 * @param frame ZCL bytes; the caller must separately verify source, endpoint,
 * cluster, profile and transport authentication.
 * @param length Number of available bytes.
 * @param transaction Expected ZCL sequence number.
 * @param status Output ZCL status, unchanged if parsing fails.
 * @return True only for a well-formed response to the expected command.
 */
bool poom_zigbee_zcl_parse_unlock_response(const uint8_t* frame, size_t length,
                                             uint8_t transaction, uint8_t* status);
/** @brief Parse an OnOff Read Attributes response.
 * @param frame ZCL bytes; the caller verifies source, endpoint and authentication.
 * @param length Available byte count.
 * @param transaction Expected ZCL transaction sequence.
 * @param[out] on Boolean attribute value, unchanged if parsing fails.
 * @return True for a matching, successful Boolean response.
 */
bool poom_zigbee_zcl_parse_on_off_response(const uint8_t* frame, size_t length,
                                            uint8_t transaction, bool* on);
#ifdef __cplusplus
}
#endif
#endif
