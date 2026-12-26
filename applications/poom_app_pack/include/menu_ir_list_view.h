// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file menu_ir_list_view.h
 * @brief Shared POOM-style list rendering for the IR applications.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>


#define MENU_IR_LIST_ROWS 3U
#define MENU_IR_LIST_SCROLL_STEP_MS 350U

typedef const char* (*menu_ir_list_label_fn_t)(const void* context, unsigned index);

/** Draw a centered POOM header after clearing the screen.
 * @param title Null-terminated screen title.
 */
void menu_ir_list_header(const char* title);

/** Render a bounded list with a highlighted row and scrolling selected label.
 * @param title Screen title.
 * @param count Total number of items.
 * @param selected Selected item, less than count.
 * @param first Index of the first visible item.
 * @param visible_rows Number of rows to display (up to four on the OLED).
 * @param elapsed_ms Milliseconds since the selection last changed.
 * @param label Function returning a non-null label for an item.
 * @param context Opaque label-provider context.
 */
void menu_ir_list_draw(const char* title, unsigned count,
                                      unsigned selected, unsigned first,
                                      unsigned visible_rows,
                                      uint32_t elapsed_ms, menu_ir_list_label_fn_t label,
                                      const void* context);

/** Like menu_ir_list_draw, with custom footer labels and an optional move marker.
 * @param footer_left Left footer label, or NULL for none.
 * @param footer_right Right footer label, or NULL for none.
 * @param marked When true the selected row shows a ">" marker, as in the main
 *               menu while an item is being moved.
 */
void menu_ir_list_draw_ex(const char* title, unsigned count, unsigned selected,
                          unsigned first, unsigned visible_rows, uint32_t elapsed_ms,
                          menu_ir_list_label_fn_t label, const void* context,
                          const char* footer_left, const char* footer_right, bool marked);
