// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_join_internal.h
 * @brief Private hooks between reconnaissance and the MAC association worker.
 *
 * Declares frame observation, periodic update and reset hooks; these are
 * internal lifecycle operations, not a public join API.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* Called by the recon owner and receive worker. */
void poom_zigbee_join_observe_(const uint8_t* frame, size_t length);
void poom_zigbee_join_update_(void);
void poom_zigbee_join_reset_(void);
