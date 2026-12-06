// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_ping_sweep.h
 * @brief Bounded snapshot and results for sequential ZDO ping sweeps.
 *
 * Defines eligible targets, per-target outcomes and progress for a scan;
 * the caller drives the actual requests using the ping API.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once
#include "poom_zigbee.h"

#ifdef __cplusplus
extern "C" {
#endif

#define POOM_ZIGBEE_PING_SWEEP_MAX_TARGETS 48U

/** @brief Per-target result of a sequential ping sweep. */
typedef enum
{
    POOM_ZIGBEE_SWEEP_PENDING,
    POOM_ZIGBEE_SWEEP_WAIT,
    POOM_ZIGBEE_SWEEP_OK,
    POOM_ZIGBEE_SWEEP_ZDO_ERROR,
    POOM_ZIGBEE_SWEEP_TIMEOUT,
    POOM_ZIGBEE_SWEEP_SEND_ERROR
} poom_zigbee_sweep_result_t;

/** @brief Result for one target short address. */
typedef struct
{
    uint16_t address; /**< Target short address. */
    uint8_t status; /**< ZDO response status, when received. */
    poom_zigbee_sweep_result_t result; /**< Per-target progress or outcome. */
    uint32_t rtt_ms; /**< Response time in milliseconds. */
} poom_zigbee_sweep_entry_t;

/** @brief Caller-owned bounded snapshot of sweep targets and progress. */
typedef struct
{
    uint16_t pan_id; /**< PAN shared by all targets. */
    size_t count; /**< Total number of targets. */
    size_t completed; /**< Number of targets with terminal results. */
    size_t succeeded; /**< Number of successful responses. */
    poom_zigbee_sweep_entry_t entries[POOM_ZIGBEE_PING_SWEEP_MAX_TARGETS]; /**< Target results. */
} poom_zigbee_ping_sweep_t;

/** @brief Snapshot unique, unicast candidates on the associated PAN and channel.
 * 6LoWPAN-only observations are not evidence of a Zigbee node. */
void poom_zigbee_ping_sweep_prepare(poom_zigbee_ping_sweep_t* sweep,
                                    const poom_zigbee_node_t* nodes,
                                    size_t count,
                                    uint16_t pan_id,
                                    uint16_t own_address,
                                    uint8_t channel);
/** @brief Record the terminal result for the current target and advance. */
void poom_zigbee_ping_sweep_record(poom_zigbee_ping_sweep_t* sweep,
                                   poom_zigbee_sweep_result_t result,
                                   uint8_t status,
                                   uint32_t rtt_ms);

#ifdef __cplusplus
}
#endif
