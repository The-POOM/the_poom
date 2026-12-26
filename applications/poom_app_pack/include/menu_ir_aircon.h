// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file menu_ir_aircon.h
 * @brief Aircon discovery and the saved aircon remote screen.
 *
 * Both entry points subscribe to button input themselves, so the caller must
 * release its own `input/button` subscription before calling them.
 */
#pragma once

#include <stdbool.h>

#define MENU_IR_AIRCON_MARKER "# POOM AIRCON v1"

/** Sweep known aircon brands with one safe state, then save the match. */
void menu_ir_aircon_discover(void);

/** Return true when the Remote Suite file at `path` is a saved aircon remote. */
bool menu_ir_aircon_is_remote(const char* path);

/** Show the aircon remote screen for a saved aircon remote until Hold B. */
void menu_ir_aircon_open(const char* path, const char* title);
