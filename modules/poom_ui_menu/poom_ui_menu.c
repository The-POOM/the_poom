// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "poom_ui_menu.h"

#include <ctype.h>
#include <string.h>

#define POOM_UI_HEADER_HEIGHT (7)
#define POOM_UI_CONTENT_LIFT (3)
#define POOM_UI_FOOTER_Y (55)
#define POOM_UI_SCROLL_TOP (11)
#define POOM_UI_SCROLL_HEIGHT (45)

static const poom_ui_glyph_t s_font[] = {
    {'A', 3, {2, 5, 7, 5, 5}},   {'B', 3, {3, 5, 3, 5, 3}},   {'C', 3, {6, 1, 1, 1, 6}},
    {'D', 3, {3, 5, 5, 5, 3}},   {'E', 3, {7, 1, 3, 1, 7}},   {'F', 3, {7, 1, 3, 1, 1}},
    {'G', 4, {14, 1, 13, 9, 14}}, {'H', 3, {5, 5, 7, 5, 5}},  {'I', 3, {7, 2, 2, 2, 7}},
    {'J', 3, {4, 4, 4, 5, 2}},   {'K', 3, {5, 3, 1, 3, 5}},   {'L', 3, {1, 1, 1, 1, 7}},
    {'M', 5, {17, 27, 21, 17, 17}}, {'N', 5, {17, 19, 21, 25, 17}}, {'O', 3, {2, 5, 5, 5, 2}},
    {'P', 3, {3, 5, 3, 1, 1}},   {'Q', 4, {6, 9, 9, 5, 10}},  {'R', 3, {3, 5, 3, 5, 5}},
    {'S', 3, {6, 1, 2, 4, 3}},   {'T', 3, {7, 2, 2, 2, 2}},   {'U', 3, {5, 5, 5, 5, 7}},
    {'V', 5, {17, 17, 10, 10, 4}}, {'W', 5, {17, 17, 21, 27, 17}}, {'X', 3, {5, 5, 2, 5, 5}},
    {'Y', 3, {5, 5, 2, 2, 2}},   {'Z', 3, {7, 4, 2, 1, 7}},
    {'0', 3, {2, 5, 5, 5, 2}},   {'1', 3, {2, 3, 2, 2, 7}},   {'2', 3, {3, 4, 2, 1, 7}},
    {'3', 3, {3, 4, 2, 4, 3}},   {'4', 3, {5, 5, 7, 4, 4}},   {'5', 3, {7, 1, 3, 4, 3}},
    {'6', 3, {6, 1, 3, 5, 2}},   {'7', 3, {7, 4, 2, 2, 2}},   {'8', 3, {2, 5, 2, 5, 2}},
    {'9', 3, {2, 5, 6, 4, 3}},   {':', 1, {0, 1, 0, 1, 0}},   {'.', 1, {0, 0, 0, 0, 1}},
    {'-', 3, {0, 0, 7, 0, 0}},   {'%', 3, {5, 4, 2, 1, 5}},   {'/', 3, {4, 4, 2, 1, 1}},
    {'!', 1, {1, 1, 1, 0, 1}},   {'+', 3, {0, 2, 7, 2, 0}},   {',', 1, {0, 0, 0, 1, 1}},
    {';', 1, {0, 1, 0, 1, 1}},   {'\'', 1, {1, 1, 0, 0, 0}}, {'(', 2, {2, 1, 1, 1, 2}},
    {')', 2, {1, 2, 2, 2, 1}},  {'_', 3, {0, 0, 0, 0, 7}},   {'?', 3, {3, 4, 2, 0, 2}},
};

const poom_ui_glyph_t *poom_ui_glyph_get(char character)
{
    const char c = (char)toupper((unsigned char)character);
    for (size_t i = 0; i < sizeof(s_font) / sizeof(s_font[0]); ++i)
    {
        if (s_font[i].character == c)
        {
            return &s_font[i];
        }
    }
    return NULL;
}

static void poom_ui_draw_key_(int16_t x, int16_t y, char key)
{
    const int16_t width = (key == '<') ? 11 : 7;
    poom_arduboy_fill_rect(x, (int16_t)(y - 1), width, 7, WHITE);
    poom_arduboy_draw_pixel(x, (int16_t)(y - 1), BLACK);
    poom_arduboy_draw_pixel((int16_t)(x + width - 1), (int16_t)(y - 1), BLACK);
    poom_arduboy_draw_pixel(x, (int16_t)(y + 5), BLACK);
    poom_arduboy_draw_pixel((int16_t)(x + width - 1), (int16_t)(y + 5), BLACK);

    if (key == '|' || key == '<')
    {
        static const uint8_t updown[5] = {0x08, 0x1C, 0x00, 0x1C, 0x08};
        static const uint16_t leftright[5] = {0x088, 0x18C, 0x38E, 0x18C, 0x088};
        for (int row = 0; row < 5; ++row)
        {
            const uint16_t bits = (key == '|') ? updown[row] : leftright[row];
            for (int col = 0; col < width; ++col)
            {
                if ((bits >> col) & 1U)
                {
                    poom_arduboy_draw_pixel((int16_t)(x + col), (int16_t)(y + row), BLACK);
                }
            }
        }
    }
    else
    {
        const poom_ui_glyph_t *glyph = poom_ui_glyph_get((key == '[') ? 'A' :
                                                         ((key == ']') ? 'B' : 'R'));
        for (int row = 0; (glyph != NULL) && (row < 5); ++row)
        {
            for (int col = 0; col < glyph->width; ++col)
            {
                if ((glyph->rows[row] >> col) & 1U)
                {
                    poom_arduboy_draw_pixel((int16_t)(x + 2 + col), (int16_t)(y + row), BLACK);
                }
            }
        }
    }
}

int16_t poom_ui_text_width(const char *text)
{
    int16_t width = 0;
    if (text == NULL)
    {
        return 0;
    }
    for (; *text != '\0'; ++text)
    {
        if (*text == '[' || *text == ']' || *text == '|' || *text == '<' || *text == '>')
        {
            width = (int16_t)(width + ((*text == '<') ? 12 : 8));
            continue;
        }
        const poom_ui_glyph_t *glyph = poom_ui_glyph_get(*text);
        width = (int16_t)(width + ((glyph != NULL) ? glyph->width : 2) + 1);
    }
    return (width > 0) ? (int16_t)(width - 1) : 0;
}

void poom_ui_text_draw(int16_t x, int16_t y, const char *text, uint8_t color)
{
    if (text == NULL)
    {
        return;
    }
    for (; *text != '\0'; ++text)
    {
        if (*text == '[' || *text == ']' || *text == '|' || *text == '<' || *text == '>')
        {
            poom_ui_draw_key_(x, y, *text);
            x = (int16_t)(x + ((*text == '<') ? 12 : 8));
            continue;
        }
        const poom_ui_glyph_t *glyph = poom_ui_glyph_get(*text);
        if (glyph == NULL)
        {
            x = (int16_t)(x + 3);
            continue;
        }
        for (int row = 0; row < 5; ++row)
        {
            for (int col = 0; col < glyph->width; ++col)
            {
                if ((glyph->rows[row] >> col) & 1U)
                {
                    poom_arduboy_draw_pixel((int16_t)(x + col), (int16_t)(y + row), color);
                }
            }
        }
        x = (int16_t)(x + glyph->width + 1);
    }
}

void poom_ui_frame_init(poom_ui_frame_t *frame)
{
    if (frame != NULL)
    {
        (void)memset(frame, 0, sizeof(*frame));
        frame->pages = 1;
    }
}

void poom_ui_frame_header(poom_ui_frame_t *frame, const char *title)
{
    if (frame == NULL)
    {
        return;
    }
    frame->title = title;
    frame->right = NULL;
    frame->page = 0;
    frame->pages = 1;
}

void poom_ui_frame_page(poom_ui_frame_t *frame, int page, int pages)
{
    if (frame == NULL)
    {
        return;
    }
    frame->pages = (pages > 0) ? pages : 1;
    frame->page = (page < 0) ? 0 : ((page >= frame->pages) ? frame->pages - 1 : page);
}

void poom_ui_frame_controls(poom_ui_frame_t *frame, const char *ud, const char *a, const char *b)
{
    if (frame != NULL)
    {
        frame->control_ud = ud;
        frame->control_a = a;
        frame->control_r = NULL;
        frame->control_b = b;
    }
}

void poom_ui_frame_controls_ex(poom_ui_frame_t *frame,
                               const char *ud,
                               const char *a,
                               const char *r,
                               const char *b)
{
    if (frame != NULL)
    {
        frame->control_ud = ud;
        frame->control_a = a;
        frame->control_r = r;
        frame->control_b = b;
    }
}

void poom_ui_frame_finish(poom_ui_frame_t *frame)
{
    if (frame == NULL)
    {
        return;
    }
    uint8_t *buffer = poom_arduboy_get_buffer();
    if (buffer == NULL)
    {
        return;
    }
    const uint64_t moved = ((1ULL << 55) - 1ULL) & ~((1ULL << POOM_UI_HEADER_HEIGHT) - 1ULL);
    for (int x = 0; x < ARDUBOY_WIDTH; ++x)
    {
        uint64_t column = 0;
        for (int page = 0; page < 8; ++page)
        {
            column |= (uint64_t)buffer[page * ARDUBOY_WIDTH + x] << (page * 8);
        }
        column = (column & ~(moved | (0xFFULL << 55))) | ((column >> POOM_UI_CONTENT_LIFT) & moved);
        for (int page = 0; page < 8; ++page)
        {
            buffer[page * ARDUBOY_WIDTH + x] = (uint8_t)(column >> (page * 8));
        }
    }

    const bool has_right = frame->control_r != NULL;
    const char *labels[4] = {frame->control_ud, frame->control_a,
                             has_right ? frame->control_r : frame->control_b,
                             has_right ? frame->control_b : NULL};
    int16_t widths[4] = {0, 0, 0, 0};
    int16_t total = 0;
    int count = 0;
    for (int i = 0; i < 4; ++i)
    {
        if (labels[i] != NULL)
        {
            const bool left_right = (i == 0) && (labels[i][0] == '<');
            widths[i] = (int16_t)((left_right ? 11 : 7) + 3 + poom_ui_text_width(left_right ? labels[i] + 1 : labels[i]));
            total = (int16_t)(total + widths[i]);
            count++;
        }
    }
    const int16_t gap = (int16_t)((count > 1) ? (122 - total) / (count - 1) : 0);
    int16_t x = (int16_t)((count > 1) ? 3 : (128 - total) / 2);
    for (int i = 0; i < 4; ++i)
    {
        if (labels[i] == NULL)
        {
            continue;
        }
        const bool left_right = (i == 0) && (labels[i][0] == '<');
        if (left_right)
        {
            poom_ui_text_draw(x, POOM_UI_FOOTER_Y + 1, "<", WHITE);
            poom_ui_text_draw((int16_t)(x + 14), POOM_UI_FOOTER_Y + 1, labels[i] + 1, WHITE);
        }
        else
        {
            const char key = (i == 0) ? '|'
                                      : (i == 1) ? '['
                                      : (has_right && i == 2) ? 'R'
                                                              : ']';
            poom_ui_draw_key_(x, POOM_UI_FOOTER_Y, key);
            poom_ui_text_draw((int16_t)(x + 10), POOM_UI_FOOTER_Y + 1, labels[i], WHITE);
        }
        x = (int16_t)(x + widths[i] + gap);
    }

    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, POOM_UI_HEADER_HEIGHT, WHITE);
    if (frame->title != NULL)
    {
        poom_ui_text_draw(3, 1, frame->title, BLACK);
    }
    if (frame->right != NULL)
    {
        poom_ui_text_draw((int16_t)(125 - poom_ui_text_width(frame->right)), 1, frame->right, BLACK);
    }
    else if (frame->pages > 1)
    {
        const int16_t x0 = (int16_t)(121 - frame->pages * 5);
        poom_arduboy_fill_triangle((int16_t)(x0 - 5), 3, (int16_t)(x0 - 3), 1, (int16_t)(x0 - 3), 5, BLACK);
        for (int i = 0; i < frame->pages; ++i)
        {
            const int16_t dot = (int16_t)(x0 + i * 5);
            if (i == frame->page)
            {
                poom_arduboy_fill_rect(dot, 2, 3, 3, BLACK);
            }
            else
            {
                poom_arduboy_draw_pixel((int16_t)(dot + 1), 3, BLACK);
            }
        }
        const int16_t xr = (int16_t)(x0 + frame->pages * 5);
        poom_arduboy_fill_triangle((int16_t)(xr + 2), 3, xr, 1, xr, 5, BLACK);
    }
    poom_arduboy_draw_rect(0, 0, ARDUBOY_WIDTH, ARDUBOY_HEIGHT, WHITE);
    frame->right = NULL;
    frame->control_ud = NULL;
    frame->control_a = NULL;
    frame->control_r = NULL;
    frame->control_b = NULL;
}

void poom_ui_tabs_draw(const char *const *items,
                       size_t count,
                       size_t selected,
                       int16_t y)
{
    if ((items == NULL) || (count == 0U))
    {
        return;
    }
    int16_t x = 3;
    for (size_t i = 0; i < count; ++i)
    {
        if (items[i] == NULL)
        {
            continue;
        }
        const int16_t width = (int16_t)(poom_ui_text_width(items[i]) + 6);
        if ((x + width) > (ARDUBOY_WIDTH - 3))
        {
            break;
        }
        if (i == selected)
        {
            poom_arduboy_fill_rect(x, (int16_t)(y - 1), width, 7, WHITE);
        }
        poom_ui_text_draw((int16_t)(x + 3), y, items[i],
                          (i == selected) ? BLACK : WHITE);
        x = (int16_t)(x + width + 2);
    }
}

void poom_ui_scrollbar_draw(size_t first, size_t visible, size_t total)
{
    if ((visible == 0U) || (total <= visible))
    {
        return;
    }
    const size_t max_top = total - visible;
    if (first > max_top)
    {
        first = max_top;
    }
    int16_t thumb = (int16_t)(POOM_UI_SCROLL_HEIGHT * visible / total);
    if (thumb < 3)
    {
        thumb = 3;
    }
    const int16_t travel = (int16_t)(POOM_UI_SCROLL_HEIGHT - thumb);
    const int16_t thumb_y = (int16_t)(POOM_UI_SCROLL_TOP +
                                     travel * (int16_t)first / (int16_t)max_top);
    poom_arduboy_fill_rect(123, POOM_UI_SCROLL_TOP, 5, POOM_UI_SCROLL_HEIGHT,
                           BLACK);
    for (int16_t y = POOM_UI_SCROLL_TOP;
         y < POOM_UI_SCROLL_TOP + POOM_UI_SCROLL_HEIGHT;
         y = (int16_t)(y + 2))
    {
        poom_arduboy_draw_pixel(124, y, WHITE);
    }
    poom_arduboy_fill_rect(123, thumb_y, 2, thumb, WHITE);
}

void poom_ui_list_draw(const poom_ui_list_t *list)
{
    if ((list == NULL) || (list->items == NULL) || (list->count == 0U))
    {
        return;
    }
    const size_t visible = (list->visible_rows == 0U) ? 5U : list->visible_rows;
    const size_t max_top = (list->count > visible) ? list->count - visible : 0U;
    const size_t selected = (list->selected < list->count) ? list->selected : list->count - 1U;
    size_t top = (selected > 2U) ? selected - 2U : 0U;
    if (top > max_top)
    {
        top = max_top;
    }
    for (size_t row = 0; row < visible; ++row)
    {
        const size_t index = top + row;
        if (index >= list->count)
        {
            break;
        }
        const int16_t y = (int16_t)(12 + row * 9U);
        /* Keep the original application menu typography: the list used the
         * standard Arduboy 5x7 font, while the shared chrome may use the
         * compact five-pixel font. */
        poom_arduboy_set_text_size(1);
        poom_arduboy_set_cursor(6, y);
        (void)poom_arduboy_print(list->items[index]);
        if (index == selected)
        {
            poom_arduboy_fill_rect(3, (int16_t)(y - 1), 117, 9, INVERT);
        }
    }
    poom_ui_scrollbar_draw(top, visible, list->count);
}

size_t poom_ui_list_step(size_t selected, size_t count, int delta, bool wrap)
{
    if (count == 0U || delta == 0)
    {
        return (count == 0U) ? 0U : ((selected < count) ? selected : count - 1U);
    }
    int value = (int)((selected < count) ? selected : count - 1U) + delta;
    if (wrap)
    {
        while (value < 0) value += (int)count;
        while (value >= (int)count) value -= (int)count;
    }
    else
    {
        value = (value < 0) ? 0 : ((value >= (int)count) ? (int)count - 1 : value);
    }
    return (size_t)value;
}

void poom_ui_slide_compose(const uint8_t *from, float progress, int direction)
{
    uint8_t *buffer = poom_arduboy_get_buffer();
    if ((from == NULL) || (buffer == NULL))
    {
        return;
    }
    progress = (progress < 0.0f) ? 0.0f : ((progress > 1.0f) ? 1.0f : progress);
    const float eased = 1.0f - (1.0f - progress) * (1.0f - progress) * (1.0f - progress);
    const int distance = (int)((1.0f - eased) * (float)ARDUBOY_WIDTH);
    for (int page = 0; page < ARDUBOY_HEIGHT / 8; ++page)
    {
        uint8_t next[ARDUBOY_WIDTH];
        const uint8_t *old = &from[page * ARDUBOY_WIDTH];
        uint8_t *out = &buffer[page * ARDUBOY_WIDTH];
        (void)memcpy(next, out, sizeof(next));
        for (int x = 0; x < ARDUBOY_WIDTH; ++x)
        {
            if (direction > 0)
            {
                out[x] = (x < distance) ? old[x + ARDUBOY_WIDTH - distance] : next[x - distance];
            }
            else
            {
                out[x] = (x < ARDUBOY_WIDTH - distance) ? next[x + distance] : old[x - (ARDUBOY_WIDTH - distance)];
            }
        }
    }
}
