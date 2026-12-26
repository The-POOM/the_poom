// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Draw the animated POOM reader and contactless card artwork. */
void menu_nfc_card_art_draw(int16_t x, int16_t y, unsigned frame);

#ifdef __cplusplus
}
#endif
