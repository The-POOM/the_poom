// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_lab.h
 * @brief Passive protocol parsers and defensive laboratory evaluators.
 *
 * Contains descriptor structures and ACK/rejoin evidence and verdict
 * types. Results depend on the completeness of supplied observations.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Parsed ZDO node descriptor.
 * @details Parsers accept ZDO response payloads beginning with the transaction
 * sequence; they do not decrypt or authenticate frames. */
typedef struct
{
    uint8_t logical_type; /**< Zigbee logical device type. */
    bool complex_descriptor_available; /**< Complex Descriptor availability flag. */
    bool user_descriptor_available; /**< User Descriptor availability flag. */
    uint8_t mac_capability; /**< MAC capability flags. */
    uint16_t manufacturer_code; /**< Zigbee manufacturer code. */
    uint8_t max_buffer_size; /**< Reported maximum buffer size in bytes. */
    uint16_t max_in_transfer_size; /**< Maximum incoming transfer size in bytes. */
    uint16_t server_mask; /**< Server capability mask. */
    uint16_t max_out_transfer_size; /**< Maximum outgoing transfer size in bytes. */
    uint8_t descriptor_capability; /**< Descriptor capability flags. */
} poom_zigbee_node_descriptor_t;

/** @brief Parse a successful Node_Desc_rsp into @p descriptor. */
bool poom_zigbee_lab_parse_node_descriptor(
    const uint8_t* zdo_response,
    size_t length,
    poom_zigbee_node_descriptor_t* descriptor);

/** @brief Copy up to @p capacity active endpoints; return number copied. */
size_t poom_zigbee_lab_parse_active_endpoints(const uint8_t* zdo_response,
                                              size_t length,
                                              uint8_t* endpoints,
                                              size_t capacity);

/** Maximum cluster IDs retained per direction; total counts remain available. */
#define POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT 4U
/** @brief Parsed Simple Descriptor and Door Lock client/server observations. */
typedef struct
{
    uint8_t endpoint; /**< Endpoint number. */
    uint16_t profile_id; /**< Application profile identifier. */
    uint16_t device_id; /**< Application device identifier. */
    uint8_t device_version; /**< Application device version. */
    bool has_door_lock_cluster; /**< Door Lock in either cluster list. */
    bool door_lock_server; /**< Door Lock appears in the input cluster list. */
    bool door_lock_client; /**< Door Lock appears in the output cluster list. */
    bool on_off_server; /**< On/Off appears in the input cluster list. */
    uint8_t input_cluster_total; /**< Number advertised by the descriptor. */
    uint8_t output_cluster_total; /**< Number advertised by the descriptor. */
    uint16_t input_clusters[POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT]; /**< First input IDs. */
    uint16_t output_clusters[POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT]; /**< First output IDs. */
} poom_zigbee_simple_descriptor_t;

/** @brief Parse a successful Simple_Desc_rsp into @p descriptor. */
bool poom_zigbee_lab_parse_simple_descriptor(
    const uint8_t* zdo_response,
    size_t length,
    poom_zigbee_simple_descriptor_t* descriptor);

/** @brief Observed facts used to evaluate one ACK correlation. */
typedef struct
{
    bool request_observed;
    bool ack_observed;
    bool same_channel;
    bool sequence_comparable;
    uint8_t request_sequence;
    uint8_t ack_sequence;
    uint32_t delay_us;
} poom_zigbee_ack_observation_t;

/** @brief Verdict of an ACK observation. */
typedef enum
{
    POOM_ZIGBEE_ACK_PASS,
    POOM_ZIGBEE_ACK_MISSING,
    POOM_ZIGBEE_ACK_MISMATCH,
    POOM_ZIGBEE_ACK_TIMING_OUTSIDE_WINDOW,
    POOM_ZIGBEE_ACK_INCONCLUSIVE
} poom_zigbee_ack_result_t;

/** @brief Accumulated ACK observation counters. */
typedef struct
{
    uint32_t matched;
    uint32_t missing;
    uint32_t mismatch;
    uint32_t inconclusive;
} poom_zigbee_ack_report_t;

/** @brief Evaluate whether the observed ACK correlates to the request. */
poom_zigbee_ack_result_t poom_zigbee_lab_ack_integrity(
    const poom_zigbee_ack_observation_t* observation);
/** @brief Evaluate an ACK against a caller-supplied timing window in microseconds. */
poom_zigbee_ack_result_t poom_zigbee_lab_ack_timing(
    const poom_zigbee_ack_observation_t* observation,
    uint32_t minimum_delay_us,
    uint32_t maximum_delay_us);
/** @brief Incorporate one ACK observation into the supplied report. */
void poom_zigbee_lab_ack_consistency(
    poom_zigbee_ack_report_t* report,
    const poom_zigbee_ack_observation_t* observation);

/** @brief Correlation and security evidence for a rejoin observation. */
typedef struct
{
    bool request_observed;
    bool response_observed;
    bool correlation_confirmed;
    bool authenticated;
    bool accepted;
    bool security_verified;
} poom_zigbee_rejoin_observation_t;

/** @brief Policy used when evaluating unauthenticated rejoins. */
typedef struct
{
    bool allow_unauthenticated;
} poom_zigbee_rejoin_policy_t;

/** @brief Pass, fail or inconclusive laboratory result. */
typedef enum
{
    POOM_ZIGBEE_REJOIN_PASS,
    POOM_ZIGBEE_REJOIN_FAIL,
    POOM_ZIGBEE_REJOIN_INCONCLUSIVE
} poom_zigbee_rejoin_result_t;

/** @brief Evaluate whether the observed rejoin request received a response. */
poom_zigbee_rejoin_result_t poom_zigbee_lab_rejoin_response(
    const poom_zigbee_rejoin_observation_t* observation);
/** @brief Evaluate observed rejoin evidence against @p policy. */
poom_zigbee_rejoin_result_t poom_zigbee_lab_rejoin_policy(
    const poom_zigbee_rejoin_observation_t* observation,
    const poom_zigbee_rejoin_policy_t* policy);
/** @brief Evaluate the security evidence associated with a rejoin. */
poom_zigbee_rejoin_result_t poom_zigbee_lab_rejoin_security(
    const poom_zigbee_rejoin_observation_t* observation);

#ifdef __cplusplus
}
#endif
