// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Opens RF GEIGER: every received Wi-Fi frame may produce a Geiger
 * click, more likely the stronger it is.
 *
 * UP/DOWN range, LEFT/RIGHT sensitivity, A sound/LED mode (saved),
 * B band (2.4+5 / 2.4 / 5 GHz), hold B to quit.
 */
void menu_rf_geiger_show(void);

#ifdef __cplusplus
}
#endif
