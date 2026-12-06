// SPDX-License-Identifier: GPL-3.0-or-later
/* Native bounded AD decoder. Identifier/name rules adapted from JustCallMeKoko
 * ESP32 Marauder ef9a4bbb; see MARAUDER_PASSIVE_BLE.md for provenance. */
#ifndef POOM_BLE_RECON_PARSER_H
#define POOM_BLE_RECON_PARSER_H

#include "poom_ble_detector.h"

/**
 * @brief Decode advertisement and scan-response fields into a detector record.
 * @param[in] adv Advertisement bytes, or NULL when absent.
 * @param[in] adv_len Number of advertisement bytes.
 * @param[in] response Scan-response bytes, or NULL when absent.
 * @param[in] response_len Number of scan-response bytes.
 * @param[in,out] record Destination record; the name may be updated from fields or signatures.
 */
void poom_ble_recon_decode_parts(const uint8_t *adv, size_t adv_len,
                                 const uint8_t *response, size_t response_len,
                                 poom_ble_detector_record_t *record);

#endif
