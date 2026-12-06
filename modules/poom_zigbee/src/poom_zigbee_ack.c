// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_ack.c
 * @brief ACK observation and laboratory evaluation.
 *
 * Correlates requests and ACKs by sequence, channel and time, maintains
 * bounded counters, and evaluates caller-provided evidence and test targets.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_ack.h"
#include "poom_zigbee_lab.h"
#include "poom_zigbee_protocol.h"
#include <string.h>

bool poom_zb_ack_test_matches(const poom_zb_frame_info_t* frame,
                              uint16_t pan, uint16_t target)
{
    return frame && frame->type == POOM_ZB_FRAME_DATA &&
           frame->has_mac_sequence && frame->ack_requested &&
           frame->has_dst_pan && frame->dst_pan_id == pan &&
           frame->has_dst_short && frame->dst_short == target;
}
void poom_zb_ack_reset(poom_zb_ack_monitor_t* m)
{
    if(m)
        memset(m, 0, sizeof(*m));
}
void poom_zb_ack_expire(poom_zb_ack_monitor_t* m, uint32_t now, uint32_t window)
{
    if(!m || !window)
        return;
    for(unsigned i = 0; i < POOM_ZB_ACK_PENDING_CAPACITY; i++)
        if(m->slot[i].pending && now - m->slot[i].timestamp_us > window)
        {
            m->slot[i].pending = false;
            m->stats.unobserved++;
        }
}
void poom_zb_ack_observe(poom_zb_ack_monitor_t* m,
                         bool ack,
                         bool request,
                         uint8_t seq,
                         uint8_t ch,
                         uint32_t now,
                         uint32_t window)
{
    if(!m || ch < ZB_MAC_CHANNEL_MIN || ch > ZB_MAC_CHANNEL_MAX)
        return;
    if(!window)
    {
        m->stats.timing_unknown++;
        return;
    }
    poom_zb_ack_expire(m, now, window);
    if(ack)
    {
        unsigned count = 0;
        for(unsigned i = 0; i < POOM_ZB_ACK_PENDING_CAPACITY; i++)
            if(m->slot[i].pending && m->slot[i].sequence == seq &&
               m->slot[i].channel == ch)
                count++;
        if(count == 1)
            m->stats.matched++;
        else
            m->stats.ambiguous++;
        for(unsigned i = 0; i < POOM_ZB_ACK_PENDING_CAPACITY; i++)
            if(m->slot[i].pending && m->slot[i].sequence == seq &&
               m->slot[i].channel == ch)
                m->slot[i].pending = false;
    }
    else if(request)
    {
        for(unsigned i = 0; i < POOM_ZB_ACK_PENDING_CAPACITY; i++)
            if(!m->slot[i].pending)
            {
                m->slot[i] = (poom_zb_ack_pending_t) {true, seq, ch, now};
                return;
            }
        m->stats.ambiguous++;
    }
}

poom_zigbee_ack_result_t poom_zigbee_lab_ack_integrity(
    const poom_zigbee_ack_observation_t* observation)
{
    if(!observation || !observation->request_observed)
        return POOM_ZIGBEE_ACK_INCONCLUSIVE;
    if(!observation->ack_observed)
        return POOM_ZIGBEE_ACK_MISSING;
    if(!observation->same_channel || !observation->sequence_comparable)
        return POOM_ZIGBEE_ACK_INCONCLUSIVE;
    return observation->request_sequence == observation->ack_sequence
               ? POOM_ZIGBEE_ACK_PASS
               : POOM_ZIGBEE_ACK_MISMATCH;
}

poom_zigbee_ack_result_t poom_zigbee_lab_ack_timing(
    const poom_zigbee_ack_observation_t* observation,
    uint32_t minimum_delay_us,
    uint32_t maximum_delay_us)
{
    if(minimum_delay_us > maximum_delay_us)
        return POOM_ZIGBEE_ACK_INCONCLUSIVE;
    poom_zigbee_ack_result_t integrity =
        poom_zigbee_lab_ack_integrity(observation);
    if(integrity != POOM_ZIGBEE_ACK_PASS)
        return integrity;
    return observation->delay_us >= minimum_delay_us &&
                   observation->delay_us <= maximum_delay_us
               ? POOM_ZIGBEE_ACK_PASS
               : POOM_ZIGBEE_ACK_TIMING_OUTSIDE_WINDOW;
}

void poom_zigbee_lab_ack_consistency(
    poom_zigbee_ack_report_t* report,
    const poom_zigbee_ack_observation_t* observation)
{
    if(!report)
        return;
    switch(poom_zigbee_lab_ack_integrity(observation))
    {
        case POOM_ZIGBEE_ACK_PASS:
            report->matched++;
            break;
        case POOM_ZIGBEE_ACK_MISSING:
            report->missing++;
            break;
        case POOM_ZIGBEE_ACK_MISMATCH:
            report->mismatch++;
            break;
        default:
            report->inconclusive++;
            break;
    }
}
