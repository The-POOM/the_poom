// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file poom_lp_exit_watcher.h
 * @brief Quit-to-launcher for external games, run on the ESP32-C5/C6 LP core.
 *
 * The launcher starts a small watcher on the LP core just before it reboots
 * into a game in `ota_1`. The LP core keeps running while the game owns the HP
 * core, so the game needs no exit code of its own. Holding the exit combo for
 * POOM_LP_EXIT_WATCHER_HOLD_MS resets the chip; the bootloader then starts the
 * base app in `ota_0`, which stops the watcher.
 */

#ifndef POOM_LP_EXIT_WATCHER_H
#define POOM_LP_EXIT_WATCHER_H

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief How long the combo must be held continuously, in milliseconds. */
#ifndef POOM_LP_EXIT_WATCHER_HOLD_MS
#define POOM_LP_EXIT_WATCHER_HOLD_MS 2000
#endif

/** @brief Buttons that must all be held together (bsp_pong.h pins, GPIO 0-31
 * only). */
#ifndef POOM_LP_EXIT_WATCHER_COMBO_PINS
#define POOM_LP_EXIT_WATCHER_COMBO_PINS PIN_NUM_LEFT, PIN_NUM_A, PIN_NUM_B
#endif

/**
 * @brief Loads the watcher onto the LP core and starts it.
 *
 * Call right before restarting into the game.
 *
 * @return `ESP_OK` if the watcher loop is running.
 * @return `ESP_ERR_INVALID_STATE` if the LP RAM layout does not leave room for
 * it.
 * @return Another `esp_err_t` if loading or starting the LP core failed.
 */
esp_err_t poom_lp_exit_watcher_start(void);

/**
 * @brief Tells whether the last reset was the watcher's exit combo.
 *
 * The watcher marks its status block just before it resets the chip. Call this
 * before poom_lp_exit_watcher_stop(), which clears the mark.
 *
 * @return `true` if the user left a game with the exit combo.
 */
bool poom_lp_exit_watcher_fired(void);

/**
 * @brief Stops the watcher if it is running. Safe to call at every base-app
 * start.
 */
void poom_lp_exit_watcher_stop(void);

#ifdef __cplusplus
}
#endif

#endif /* POOM_LP_EXIT_WATCHER_H */
