// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/** @file menu_ir_list_view.c
 * @brief Shared POOM-style list rendering for IR applications.
 */
#include "menu_ir_list_view.h"

#include <stddef.h>
#include <string.h>

#include "Arduboy2.h"

#define MENU_IR_LIST_TEXT_CHARS 19U
#define MENU_IR_LIST_SCROLL_GAP 3U
#define MENU_IR_LIST_ROW_Y 14
#define MENU_IR_LIST_ROW_HEIGHT 10
#define MENU_IR_LIST_HIGHLIGHT_HEIGHT 9
#define MENU_IR_LIST_TEXT_X 2
#define MENU_IR_LIST_HEADER_HEIGHT 11
#define MENU_IR_LIST_FOOTER_Y 56
#define MENU_IR_LIST_FONT_WIDTH 6U

void menu_ir_list_header(const char* title)
{
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    const size_t width = strlen(title) * MENU_IR_LIST_FONT_WIDTH;
    const int16_t x = width < ARDUBOY_WIDTH ? (int16_t)((ARDUBOY_WIDTH - width) / 2U) : 0;
    poom_arduboy_set_cursor(x, 2);
    poom_arduboy_print(title);
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, MENU_IR_LIST_HEADER_HEIGHT, INVERT);
}

void menu_ir_list_draw(const char* title, unsigned count,
                       unsigned selected, unsigned first, unsigned visible_rows,
                       uint32_t elapsed_ms, menu_ir_list_label_fn_t label,
                       const void* context)
{
    menu_ir_list_draw_ex(title, count, selected, first, visible_rows, elapsed_ms, label,
                         context, "A:SELECT", "B:BACK", false);
}

void menu_ir_list_draw_ex(const char* title, unsigned count, unsigned selected,
                          unsigned first, unsigned visible_rows, uint32_t elapsed_ms,
                          menu_ir_list_label_fn_t label, const void* context,
                          const char* footer_left, const char* footer_right, bool marked)
{
    menu_ir_list_header(title);
    for(unsigned row = 0U; row < visible_rows && first + row < count; ++row)
    {
        const unsigned index = first + row;
        const char* name = label(context, index);
        const size_t length = strlen(name);
        const size_t cycle = length + MENU_IR_LIST_SCROLL_GAP;
        const bool marker = marked && index == selected;
        char text[MENU_IR_LIST_TEXT_CHARS + 1U];
        size_t written = 0U;
        if(marker)
        {
            text[written++] = '>';
            text[written++] = ' ';
        }
        const size_t start = written;
        const size_t room = MENU_IR_LIST_TEXT_CHARS - start;
        const size_t phase = index == selected && length > room
                                 ? (elapsed_ms / MENU_IR_LIST_SCROLL_STEP_MS) % cycle : 0U;
        while(written < MENU_IR_LIST_TEXT_CHARS)
        {
            const size_t source = phase + written - start;
            if(phase == 0U && source >= length)
                break;
            const size_t position = source % cycle;
            text[written++] = position < length ? name[position] : ' ';
        }
        text[written] = '\0';
        const int16_t y = (int16_t)(MENU_IR_LIST_ROW_Y + row * MENU_IR_LIST_ROW_HEIGHT);
        poom_arduboy_set_cursor(MENU_IR_LIST_TEXT_X, y);
        poom_arduboy_print(text);
        if(index == selected)
            poom_arduboy_fill_rect(0, y - 1, ARDUBOY_WIDTH,
                                   MENU_IR_LIST_HIGHLIGHT_HEIGHT, INVERT);
    }
    if(first > 0U)
        poom_arduboy_fill_triangle(124, 12, 120, 16, 127, 16, WHITE);
    if(first + visible_rows < count)
        poom_arduboy_fill_triangle(120, 48, 127, 48, 124, 52, WHITE);
    if(footer_left)
    {
        poom_arduboy_set_cursor(0, MENU_IR_LIST_FOOTER_Y);
        poom_arduboy_print(footer_left);
    }
    if(footer_right)
    {
        const size_t width = strlen(footer_right) * MENU_IR_LIST_FONT_WIDTH;
        const size_t left_width = footer_left ? strlen(footer_left) * MENU_IR_LIST_FONT_WIDTH : 0U;
        const bool fits_column = width <= ARDUBOY_WIDTH - 72U && left_width < 72U;
        poom_arduboy_set_cursor(fits_column ? 72 : (int16_t)(ARDUBOY_WIDTH - width), MENU_IR_LIST_FOOTER_Y);
        poom_arduboy_print(footer_right);
    }
    poom_arduboy_display();
}
