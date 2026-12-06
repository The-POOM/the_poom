// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_rejoin.c
 * @brief Passive rejoin evidence and laboratory policy evaluation.
 *
 * Classifies supplied observations of rejoin responses, security and
 * authentication; incomplete evidence produces an inconclusive result.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_rejoin.h"
#include "poom_zigbee_lab.h"
poom_zb_rejoin_verdict_t poom_zb_rejoin_evaluate(
    const poom_zb_rejoin_evidence_t* e,
    bool allow)
{
    if(!e)
        return POOM_ZB_REJOIN_UNKNOWN;
    const poom_zigbee_rejoin_observation_t observation = {
        .request_observed      = e->request_seen,
        .response_observed     = e->response_seen,
        .correlation_confirmed = e->correlated,
        .security_verified     = e->security_verified,
        .authenticated         = e->authenticated,
        .accepted              = e->accepted};
    const poom_zigbee_rejoin_policy_t policy = {.allow_unauthenticated = allow};
    switch(poom_zigbee_lab_rejoin_policy(&observation, &policy))
    {
        case POOM_ZIGBEE_REJOIN_PASS:
            return POOM_ZB_REJOIN_POLICY_OK;
        case POOM_ZIGBEE_REJOIN_FAIL:
            return POOM_ZB_REJOIN_POLICY_VIOLATION;
        default:
            return POOM_ZB_REJOIN_UNKNOWN;
    }
}

poom_zigbee_rejoin_result_t poom_zigbee_lab_rejoin_response(
    const poom_zigbee_rejoin_observation_t* observation)
{
    if(!observation || !observation->request_observed ||
       !observation->response_observed || !observation->correlation_confirmed)
        return POOM_ZIGBEE_REJOIN_INCONCLUSIVE;
    return POOM_ZIGBEE_REJOIN_PASS;
}

poom_zigbee_rejoin_result_t poom_zigbee_lab_rejoin_policy(
    const poom_zigbee_rejoin_observation_t* observation,
    const poom_zigbee_rejoin_policy_t* policy)
{
    if(!observation || !policy ||
       poom_zigbee_lab_rejoin_response(observation) !=
           POOM_ZIGBEE_REJOIN_PASS ||
       !observation->security_verified)
        return POOM_ZIGBEE_REJOIN_INCONCLUSIVE;
    if(observation->accepted && !observation->authenticated &&
       !policy->allow_unauthenticated)
        return POOM_ZIGBEE_REJOIN_FAIL;
    return POOM_ZIGBEE_REJOIN_PASS;
}

poom_zigbee_rejoin_result_t poom_zigbee_lab_rejoin_security(
    const poom_zigbee_rejoin_observation_t* observation)
{
    const poom_zigbee_rejoin_policy_t strict_policy = {.allow_unauthenticated =
                                                           false};
    return poom_zigbee_lab_rejoin_policy(observation, &strict_policy);
}
