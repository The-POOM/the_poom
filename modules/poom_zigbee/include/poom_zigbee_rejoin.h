// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_rejoin.h
 * @brief Rejoin evidence evaluation and authorized unsecured request testing.
 *
 * Defines evidence, verdicts and request building/transmission APIs; an
 * observed or transmitted request does not prove a rejoin succeeded.
 * @note Intended for research and testing on authorized systems only.
 */
#ifndef POOM_ZIGBEE_REJOIN_MONITOR_H
#define POOM_ZIGBEE_REJOIN_MONITOR_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
/** @brief Verdict from observed rejoin evidence. */
typedef enum
{
    POOM_ZB_REJOIN_UNKNOWN,
    POOM_ZB_REJOIN_POLICY_OK,
    POOM_ZB_REJOIN_POLICY_VIOLATION
} poom_zb_rejoin_verdict_t;
/** @brief Observed facts and validity flags used by the rejoin evaluator. */
typedef struct
{
    bool request_seen, response_seen, correlated, security_verified,
        authenticated, accepted;
} poom_zb_rejoin_evidence_t;
/** @brief Evaluate evidence against the unauthenticated rejoin policy. */
poom_zb_rejoin_verdict_t poom_zb_rejoin_evaluate(
    const poom_zb_rejoin_evidence_t* e,
    bool allow_unauthenticated);

/**
 * @brief Build an unsecured NWK Rejoin Request for an authorized test.
 * @param pan_id Destination PAN.
 * @param parent Parent short address.
 * @param source_eui Source EUI-64 in on-air byte order.
 * @param mac_sequence MAC sequence number supplied by the caller.
 * @param nwk_sequence NWK sequence number supplied by the caller.
 * @param out Caller buffer receiving MAC bytes without PHY length or FCS.
 * @param capacity Size of @p out in bytes; at least 33.
 * @return Frame length on success, or 0 for invalid arguments or insufficient space.
 * @note Constructing this frame does not change the radio address, transmit,
 * authenticate a response, or establish that a rejoin is accepted.
 */
size_t poom_zigbee_rejoin_build_unsecured(uint16_t pan_id, uint16_t parent,
                                           const uint8_t source_eui[8],
                                           uint8_t mac_sequence,
                                           uint8_t nwk_sequence,
                                           uint8_t* out, size_t capacity);
/**
 * @brief Transmit an unsecured rejoin request on the fixed scanner channel.
 * @param pan_id Destination PAN.
 * @param parent Parent short address.
 * @param source_eui Source EUI-64 in on-air order.
 * @param mac_sequence MAC sequence number.
 * @param nwk_sequence NWK sequence number.
 * @return Radio submission result, not a rejoin verdict.
 * @warning This does not override the receiver's EUI-64. A response addressed
 * to another identity may not be acknowledged; no response is not a verdict.
 * Transmits on air; use only in networks you are authorized to test.
 */
esp_err_t poom_zigbee_rejoin_send_unsecured(uint16_t pan_id, uint16_t parent,
                                            const uint8_t source_eui[8],
                                            uint8_t mac_sequence,
                                            uint8_t nwk_sequence);
#ifdef __cplusplus
}
#endif
#endif
