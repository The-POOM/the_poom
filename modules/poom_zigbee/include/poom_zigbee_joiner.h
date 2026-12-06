// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/**
 * @file poom_zigbee_joiner.h
 * @brief C names for the MAC association joiner.
 *
 * Exposes association start, status and abort wrappers over the shared
 * reconnaissance runtime; MAC association is not a full Zigbee join.
 * @note Intended for research and testing on authorized systems only.
 *
 * This interface does not perform a complete Zigbee network join. It uses the
 * same singleton and asynchronous association state as poom_zigbee.h.
 */
#pragma once
#include "poom_zigbee.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Joiner phase, represented by the existing MAC association enum. */
typedef poom_zigbee_join_phase_t poom_zigbee_joiner_phase_t;
/** @brief Joiner status snapshot. */
typedef poom_zigbee_join_status_t poom_zigbee_joiner_status_t;

/**
 * @brief Start MAC association on the current fixed channel.
 * @param parent_short_addr Parent short address.
 * @param parent_pan Parent PAN identifier.
 * @return ESP_OK if the request was transmitted; completion is asynchronous.
 * @note Argument order is parent address then PAN, matching the joiner API;
 *       poom_zigbee_join_start() uses the reverse order.
 */
static inline esp_err_t poom_zigbee_joiner_start(uint16_t parent_short_addr,
                                                 uint16_t parent_pan)
{
    return poom_zigbee_join_start(parent_pan, parent_short_addr);
}

/** @brief Abort a pending attempt. */
static inline void poom_zigbee_joiner_abort(void)
{
    poom_zigbee_join_abort();
}

/** @brief Copy the current joiner status into @p status. */
static inline void poom_zigbee_joiner_get_status(poom_zigbee_joiner_status_t* status)
{
    poom_zigbee_join_get_status(status);
}

#ifdef __cplusplus
}
#endif
