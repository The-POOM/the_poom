// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_ack.h
 * @brief Correlation of observed IEEE 802.15.4 acknowledgement frames.
 *
 * Defines pending-request entries, ACK correlation counters and matching
 * helpers. An unobserved ACK is not proof that it was not transmitted.
 * @note Intended for research and testing on authorized systems only.
 */
#ifndef POOM_ZIGBEE_ACK_MONITOR_H
#define POOM_ZIGBEE_ACK_MONITOR_H
#include <stdbool.h>
#include <stdint.h>
#include "poom_zigbee_parser.h"
#ifdef __cplusplus
extern "C" {
#endif
#define POOM_ZB_ACK_PENDING_CAPACITY 16U
/** @brief Counts of correlated, unobserved and ambiguous ACKs. */
typedef struct
{
    uint32_t matched, unobserved, ambiguous, timing_unknown;
} poom_zb_ack_stats_t;
/** @brief One pending ACK correlation entry. */
typedef struct
{
    bool pending;
    uint8_t sequence, channel;
    uint32_t timestamp_us;
} poom_zb_ack_pending_t;
/** @brief Bounded monitor and its cumulative counters. */
typedef struct
{
    poom_zb_ack_pending_t slot[POOM_ZB_ACK_PENDING_CAPACITY];
    poom_zb_ack_stats_t stats;
} poom_zb_ack_monitor_t;
/** @brief Reset monitor. Single consumer; timestamps use a monotonic RX clock. */
void poom_zb_ack_reset(poom_zb_ack_monitor_t* m);
/** @brief Expire requests older than @p window microseconds at @p now. */
void poom_zb_ack_expire(poom_zb_ack_monitor_t* m,
                        uint32_t now,
                        uint32_t window);
/** @brief Observe an ACK or ACK-requesting frame on a channel. */
void poom_zb_ack_observe(poom_zb_ack_monitor_t* m,
                         bool is_ack,
                         bool requests_ack,
                         uint8_t seq,
                         uint8_t channel,
                         uint32_t now,
                         uint32_t window);
/**
 * @brief Match a legacy data frame requesting an ACK to a unicast target.
 * @param frame Parsed frame, or NULL.
 * @param pan Destination PAN identifier.
 * @param target Destination short address.
 * @return True when all required address and ACK fields match.
 */
bool poom_zb_ack_test_matches(const poom_zb_frame_info_t* frame,
                              uint16_t pan, uint16_t target);
#ifdef __cplusplus
}
#endif
#endif
