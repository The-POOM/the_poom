// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_security.h
 * @brief Passive security observations and NWK security header layout.
 *
 * Defines visible security indicators and offsets for supported NWK frames;
 * these observations alone do not prove that traffic is authenticated.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once
#include "poom_zigbee_parser.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Passive association and security observations. */
typedef struct
{
    bool association_open;
    bool security_enabled;
    bool suspicious_join;
} poom_zigbee_security_status_t;
/** @brief Update security flags from a parsed frame. */
void poom_zigbee_security_observe(const poom_zb_frame_info_t* frame,
                                  poom_zigbee_security_status_t* status);

/** @brief Parsed offsets and fields of a Zigbee NWK security header. */
typedef struct
{
    size_t aux_offset, aux_length;
    uint8_t control, key_sequence;
    bool extended_nonce;
} poom_zigbee_nwk_security_layout_t;
/** @brief Parse NWK security layout without decrypting or authenticating. */
bool poom_zigbee_security_nwk_layout(const uint8_t* nwk, size_t length,
                                      poom_zigbee_nwk_security_layout_t* out);

#ifdef __cplusplus
}
#endif
