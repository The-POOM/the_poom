// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file poom_wifi_save_where.h
 * @brief Shared "save Wi-Fi profile to internal memory or SD card" dialog.
 *
 * Every screen that can save a Wi-Fi profile asks the user where to keep it,
 * with the same wording and warnings, by embedding this dialog:
 *
 *   1. poom_wifi_save_where_begin() when the app is about to save;
 *   2. poom_wifi_save_where_draw() while the app shows the dialog;
 *   3. poom_wifi_save_where_button() for each single-click button (B too);
 *      once it returns POOM_WIFI_SAVE_WHERE_INTERNAL or _SD, call
 *      poom_wifi_profile_store_add_or_update() with that location.
 *
 * The dialog checks the SD card itself before offering it, and shows a
 * plain-text warning before an SD save. It holds no globals, so any app (and
 * any future app) can use it without extra wiring.
 */

#ifndef POOM_WIFI_SAVE_WHERE_H
#define POOM_WIFI_SAVE_WHERE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/** @brief Result of feeding one button press to the dialog. */
typedef enum
{
    POOM_WIFI_SAVE_WHERE_PENDING = 0, /**< still asking; keep showing it  */
    POOM_WIFI_SAVE_WHERE_INTERNAL,    /**< save to internal memory        */
    POOM_WIFI_SAVE_WHERE_SD,          /**< save to the SD card            */
    POOM_WIFI_SAVE_WHERE_CANCEL,      /**< B on the first screen          */
} poom_wifi_save_where_result_t;

/** @brief Dialog state, owned by the calling app. */
typedef struct
{
    uint8_t step;          /**< internal: choose / SD warning / no card */
    uint8_t sel;           /**< poom_wifi_profile_loc_t highlighted     */
    const char *cancel;    /**< footer label for B, e.g. "B:SKIP"       */
} poom_wifi_save_where_t;

/**
 * @brief Starts the dialog.
 *
 * @param[out] dlg          Dialog state.
 * @param[in]  default_loc  Highlighted choice (poom_wifi_profile_loc_t), e.g.
 *                          poom_wifi_profile_store_location_of() for the SSID.
 * @param[in]  cancel_label Footer text for B on the first screen ("B:BACK" or
 *                          "B:SKIP"); NULL means "B:BACK".
 */
void poom_wifi_save_where_begin(poom_wifi_save_where_t *dlg, uint8_t default_loc,
                                const char *cancel_label);

/** @brief Draws the dialog full screen and pushes it to the display. */
void poom_wifi_save_where_draw(const poom_wifi_save_where_t *dlg);

/**
 * @brief Handles one single-click button (BUTTON_A..BUTTON_DOWN).
 *
 * May briefly mount the SD card to check it is there, so call it from a task
 * or button callback that may block for a moment.
 */
poom_wifi_save_where_result_t poom_wifi_save_where_button(poom_wifi_save_where_t *dlg,
                                                          uint8_t button);

#ifdef __cplusplus
}
#endif

#endif /* POOM_WIFI_SAVE_WHERE_H */
