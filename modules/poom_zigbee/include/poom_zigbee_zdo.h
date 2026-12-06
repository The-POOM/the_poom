// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_zdo.h
 * @brief Zigbee Device Object response parser.
 *
 * Defines a response view and helpers to compare its transaction and
 * address; the view refers to caller-owned input data.
 * @note Intended for research and testing on authorized systems only.
 */
#ifndef POOM_ZIGBEE_ZDO_OBSERVER_H
#define POOM_ZIGBEE_ZDO_OBSERVER_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/** @brief ZDO response fields and borrowed view into the input buffer. */
typedef struct
{
    uint8_t transaction, status;
    uint16_t address;
    const uint8_t* body;
    size_t body_len;
} poom_zb_zdo_response_t;
/** @brief Parse a decoded ZDO response containing sequence, status and address;
 * body points into p and remains valid only while p remains valid. */
bool poom_zb_zdo_parse_response(const uint8_t* p,
                                size_t n,
                                poom_zb_zdo_response_t* out);
/** @brief Check transaction sequence and target address against a response. */
bool poom_zb_zdo_matches(const poom_zb_zdo_response_t* r,
                         uint8_t transaction,
                         uint16_t address);
#ifdef __cplusplus
}
#endif
#endif
