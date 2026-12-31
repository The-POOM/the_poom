// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "poom_wifi_save_where.h"

#include <stddef.h>

#include "Arduboy2.h"
#include "button_driver.h"
#include "poom_wifi_profile_store.h"

enum
{
    SAVE_WHERE_STEP_CHOOSE = 0,
    SAVE_WHERE_STEP_SD_WARN,
    SAVE_WHERE_STEP_NO_CARD,
};

static void save_where_header_(const char *title)
{
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    poom_arduboy_set_cursor(2, 2);
    (void)poom_arduboy_print(title);
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, 11, INVERT);
}

static void save_where_line_(int16_t y, const char *text)
{
    poom_arduboy_set_cursor(0, y);
    (void)poom_arduboy_print(text);
}

static void save_where_footer_(const char *left, const char *right)
{
    if (left != NULL)
    {
        save_where_line_(56, left);
    }
    if (right != NULL)
    {
        poom_arduboy_set_cursor(84, 56);
        (void)poom_arduboy_print(right);
    }
}

void poom_wifi_save_where_begin(poom_wifi_save_where_t *dlg, uint8_t default_loc,
                                const char *cancel_label)
{
    if (dlg == NULL)
    {
        return;
    }
    dlg->step = SAVE_WHERE_STEP_CHOOSE;
    dlg->sel = (default_loc == (uint8_t)POOM_WIFI_PROFILE_LOC_SD)
                   ? (uint8_t)POOM_WIFI_PROFILE_LOC_SD
                   : (uint8_t)POOM_WIFI_PROFILE_LOC_INTERNAL;
    dlg->cancel = (cancel_label != NULL) ? cancel_label : "B:BACK";
}

void poom_wifi_save_where_draw(const poom_wifi_save_where_t *dlg)
{
    if (dlg == NULL)
    {
        return;
    }

    switch (dlg->step)
    {
    case SAVE_WHERE_STEP_SD_WARN:
        save_where_header_("SD CARD WARNING");
        save_where_line_(14, "Password is saved as");
        save_where_line_(23, "plain text on the SD");
        save_where_line_(32, "card. Anyone with the");
        save_where_line_(41, "card can read it.");
        save_where_footer_("A:SAVE", "B:BACK");
        break;

    case SAVE_WHERE_STEP_NO_CARD:
        save_where_header_("NO SD CARD");
        save_where_line_(16, "No SD card found.");
        save_where_line_(28, "Insert a card, or");
        save_where_line_(37, "pick internal memory.");
        save_where_footer_("A:OK", NULL);
        break;

    case SAVE_WHERE_STEP_CHOOSE:
    default:
    {
        const bool sd = (dlg->sel == (uint8_t)POOM_WIFI_PROFILE_LOC_SD);
        save_where_header_("SAVE PROFILE TO");
        poom_arduboy_set_cursor(2, 14);
        (void)poom_arduboy_print(" INTERNAL MEMORY");
        poom_arduboy_set_cursor(2, 24);
        (void)poom_arduboy_print(" SD CARD");
        poom_arduboy_fill_rect(0, sd ? 23 : 13, ARDUBOY_WIDTH, 9, INVERT);
        if (sd)
        {
            save_where_line_(36, "Kept across flashes");
            save_where_line_(45, "Not secure: see next");
        }
        else
        {
            save_where_line_(36, "Stays on this POOM,");
            save_where_line_(45, "wiped by full flash.");
        }
        save_where_footer_("A:SAVE", dlg->cancel);
        break;
    }
    }
    poom_arduboy_display();
}

poom_wifi_save_where_result_t poom_wifi_save_where_button(poom_wifi_save_where_t *dlg,
                                                          uint8_t button)
{
    if (dlg == NULL)
    {
        return POOM_WIFI_SAVE_WHERE_CANCEL;
    }

    switch (dlg->step)
    {
    case SAVE_WHERE_STEP_SD_WARN:
        if (button == (uint8_t)BUTTON_A)
        {
            dlg->step = SAVE_WHERE_STEP_CHOOSE;
            return POOM_WIFI_SAVE_WHERE_SD;
        }
        if (button == (uint8_t)BUTTON_B)
        {
            dlg->step = SAVE_WHERE_STEP_CHOOSE;
        }
        return POOM_WIFI_SAVE_WHERE_PENDING;

    case SAVE_WHERE_STEP_NO_CARD:
        if ((button == (uint8_t)BUTTON_A) || (button == (uint8_t)BUTTON_B))
        {
            dlg->step = SAVE_WHERE_STEP_CHOOSE;
        }
        return POOM_WIFI_SAVE_WHERE_PENDING;

    case SAVE_WHERE_STEP_CHOOSE:
    default:
        if (button == (uint8_t)BUTTON_B)
        {
            return POOM_WIFI_SAVE_WHERE_CANCEL;
        }
        if ((button == (uint8_t)BUTTON_UP) || (button == (uint8_t)BUTTON_DOWN))
        {
            dlg->sel = (dlg->sel == (uint8_t)POOM_WIFI_PROFILE_LOC_SD)
                           ? (uint8_t)POOM_WIFI_PROFILE_LOC_INTERNAL
                           : (uint8_t)POOM_WIFI_PROFILE_LOC_SD;
            return POOM_WIFI_SAVE_WHERE_PENDING;
        }
        if ((button == (uint8_t)BUTTON_A) || (button == (uint8_t)BUTTON_RIGHT))
        {
            if (dlg->sel != (uint8_t)POOM_WIFI_PROFILE_LOC_SD)
            {
                return POOM_WIFI_SAVE_WHERE_INTERNAL;
            }
            dlg->step = poom_wifi_profile_store_sd_ready() ? SAVE_WHERE_STEP_SD_WARN
                                                           : SAVE_WHERE_STEP_NO_CARD;
        }
        return POOM_WIFI_SAVE_WHERE_PENDING;
    }
}
