// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file poom_ui_menu.h
 * @brief Shared POOM menu chrome and navigation drawing helpers.
 */

#ifndef POOM_UI_MENU_H
#define POOM_UI_MENU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "Arduboy2.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One glyph in the compact five-pixel-high POOM UI font. */
typedef struct
{
    char character;
    uint8_t width;
    uint8_t rows[5];
} poom_ui_glyph_t;

/** @brief Per-frame header/footer configuration. The caller owns all strings. */
typedef struct
{
    const char *title;
    const char *right;
    int page;
    int pages;
    const char *control_ud;
    const char *control_a;
    const char *control_r;
    const char *control_b;
} poom_ui_frame_t;

/** @brief A vertical selectable list. The caller owns the item strings. */
typedef struct
{
    const char *const *items;
    size_t count;
    size_t selected;
    size_t visible_rows;
} poom_ui_list_t;

/** @brief Reset a frame configuration to its default state. */
void poom_ui_frame_init(poom_ui_frame_t *frame);

/** @brief Set the title and clear page/status/control fields. */
void poom_ui_frame_header(poom_ui_frame_t *frame, const char *title);

/** @brief Set the page indicator shown in the header. */
void poom_ui_frame_page(poom_ui_frame_t *frame, int page, int pages);

/** @brief Set the three bottom control labels. NULL hides a control. */
void poom_ui_frame_controls(poom_ui_frame_t *frame, const char *ud, const char *a, const char *b);

/** @brief Set bottom controls including an optional right-button action. */
void poom_ui_frame_controls_ex(poom_ui_frame_t *frame,
                               const char *ud,
                               const char *a,
                               const char *r,
                               const char *b);

/**
 * @brief Finish a screen with the shared header, footer and one-pixel frame.
 *
 * The screen content must already be drawn into the framebuffer. This function
 * reserves the top seven rows for the title and the bottom rows for controls.
 */
void poom_ui_frame_finish(poom_ui_frame_t *frame);

/** @brief Draw a five-pixel-high POOM text string, including key icons. */
void poom_ui_text_draw(int16_t x, int16_t y, const char *text, uint8_t color);

/** @brief Measure a POOM text string, including inline key icons. */
int16_t poom_ui_text_width(const char *text);

/** @brief Find a glyph for scaled/custom rendering. Returns NULL if unsupported. */
const poom_ui_glyph_t *poom_ui_glyph_get(char character);

/** @brief Draw a selectable list in the original standard POOM font and its moving scrollbar. */
void poom_ui_list_draw(const poom_ui_list_t *list);

/** @brief Draw compact horizontal tabs in the shared content area. */
void poom_ui_tabs_draw(const char *const *items,
                       size_t count,
                       size_t selected,
                       int16_t y);

/** @brief Draw the shared vertical scrollbar for a custom list. */
void poom_ui_scrollbar_draw(size_t first, size_t visible, size_t total);

/** @brief Move a list selection with optional wrapping. */
size_t poom_ui_list_step(size_t selected, size_t count, int delta, bool wrap);

/** @brief Compose an optional horizontal framebuffer transition. */
void poom_ui_slide_compose(const uint8_t *from, float progress, int direction);

#ifdef __cplusplus
}
#endif

#endif /* POOM_UI_MENU_H */
