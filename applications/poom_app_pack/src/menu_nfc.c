// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "menu_nfc.h"
#include "menu_nfc_card_art.h"

#include <errno.h>
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "Arduboy2.h"
#include "button_driver.h"
#include "esp_err.h"
#include "esp_crt_bundle.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "input_events.h"
#include "poom_sbus.h"

#include "poom_nfc_dump.h"
#include "poom_nfc_card_ident.h"
#include "poom_nfc_controller.h"
#include "poom_nfc_emulator.h"
#include "poom_nfc_emv.h"
#include "poom_nfc_iso14443_4.h"
#include "poom_nfc_iso7816.h"
#include "poom_nfc_mifare_classic.h"
#include "poom_nfc_store.h"
#include "poom_nfc_tlv.h"
#include "poom_game_store.h"
#include "poom_secrets_store.h"
#include "poom_ui_keyboard.h"
#include "poom_ui_menu.h"
#include "nvs.h"
#include "chameleon_link.h"
#include "poom_wifi_ctrl.h"
#include "sd_card.h"

#define POOM_MENU_RESUME_TOPIC "poom/menu/resume"

#define MENU_NFC_REFRESH_MS (180U)
#define MENU_NFC_UI_POLL_MS (250U)
#define MENU_NFC_STACK (4096U)
#define MENU_NFC_PRIO (4U)

#define MENU_NFC_SCAN_POLL_MS (1000U)
#define MENU_NFC_SCAN_TIMEOUT_MS (5000U)
#define MENU_NFC_CARD_OPERATION_TIMEOUT_MS (2500U)
#define MENU_NFC_T2T_READ_TIMEOUT_MS (5000U)
#define MENU_NFC_SCAN_MAX_FOUND (12U)
#define MENU_NFC_INFO_HOLD_MS (1800U)
#define MENU_NFC_EMV_RETRY_DELAY_MS (80U)
#define MENU_NFC_EMV_PPSE_TRIES (3U)
#define MENU_NFC_EMV_DIRECT_AID_TRIES (2U)
#define MENU_NFC_EMV_APP_MAX (6U)
#define MENU_NFC_AMIIBO_DIR "/nfc/MyAmiibo"
#define MENU_NFC_TAGS_DIR "/nfc"
#define MENU_NFC_AMIIBO_CATALOG_REL MENU_NFC_AMIIBO_DIR "/amiibo.json"
#define MENU_NFC_AMIIBO_CATALOG_URL \
    "https://raw.githubusercontent.com/N3evin/AmiiboAPI/master/database/amiibo.json"
#define MENU_NFC_NAME_SCROLL_STEP_MS (350U)
#define MENU_NFC_NAME_SCROLL_GAP (3U)

#define VISIBLE_ROWS (3)
#define MENU_NFC_SCAN_INFO_MAX_LINES (64U)
#define MENU_NFC_SCAN_LINE_MAX (30U)
#define MENU_NFC_SCAN_SUMMARY_LINES (3U)
#define MENU_NFC_SCAN_RESULT_VISIBLE_LINES (5U)
#define MENU_NFC_SCAN_INFO_VISIBLE_LINES (5U)
#define MENU_NFC_BUSY_BAR_X (18)
#define MENU_NFC_BUSY_BAR_Y (43)
#define MENU_NFC_BUSY_BAR_W (92)
#define MENU_NFC_BUSY_BAR_H (6)
#define MENU_NFC_MIFARE_KEY_SIZE (6U)
#define MENU_NFC_MIFARE_DISPLAY_KEYS (4U)

/* ISO/IEC 14443-4 / NFC-A: SAK bit 5 indicates ISO-DEP capability. */
#define MENU_NFC_NFCA_SAK_ISODEP_MASK (0x20U)

#define MENU_NFC_TRACE(fmt, ...)                                                 \
    do                                                                           \
    {                                                                            \
        if(poom_reader_is_verbose())                                             \
        {                                                                        \
            printf("  [zen-read] " fmt "\r\n", ##__VA_ARGS__);                   \
        }                                                                        \
    } while(0)

#ifndef BTN_A
#define BTN_A (0U)
#endif

#ifndef BTN_B
#define BTN_B (1U)
#endif

#ifndef BTN_LEFT
#define BTN_LEFT (2U)
#endif

#ifndef BTN_RIGHT
#define BTN_RIGHT (3U)
#endif

#ifndef BTN_UP
#define BTN_UP (4U)
#endif

#ifndef BTN_DOWN
#define BTN_DOWN (5U)
#endif

#ifndef BUTTON_SINGLE_CLICK
#define BUTTON_SINGLE_CLICK (4U)
#endif

typedef struct
{
    uint8_t button;
    uint8_t event;
    uint32_t ts_ms;
} menu_nfc_button_msg_t;

typedef enum
{
    MENU_NFC_OPT_SCAN = 0,
    MENU_NFC_OPT_PAYMENT,
    MENU_NFC_OPT_MIFARE,
    MENU_NFC_OPT_AMIIBO,
    MENU_NFC_OPT_EMULATE,
    MENU_NFC_OPT_STORAGE,
    MENU_NFC_OPT_COUNT,
} menu_nfc_opt_t;

typedef enum
{
    MENU_NFC_STATE_MAIN = 0,
    MENU_NFC_STATE_SCAN_READY,
    MENU_NFC_STATE_SCAN_SCANNING,
    MENU_NFC_STATE_SCAN_RESULT,
    MENU_NFC_STATE_SCAN_INFO,
    MENU_NFC_STATE_SCAN_ACTIONS,
    MENU_NFC_STATE_MIFARE_MENU,
    MENU_NFC_STATE_EMV_APP_SELECT,
    MENU_NFC_STATE_AMIIBO_MENU,
    MENU_NFC_STATE_AMIIBO_SCANNING,
    MENU_NFC_STATE_AMIIBO_RESULT,
    MENU_NFC_STATE_AMIIBO_ACTIONS,
    MENU_NFC_STATE_AMIIBO_KEYBOARD,
    MENU_NFC_STATE_AMIIBO_LIST,
    MENU_NFC_STATE_AMIIBO_SEARCH_KB,
    MENU_NFC_STATE_AMIIBO_SEARCHING,
    MENU_NFC_STATE_AMIIBO_SYNCING,
    MENU_NFC_STATE_AMIIBO_SLOT,
    MENU_NFC_STATE_AMIIBO_SENDING,
    MENU_NFC_STATE_CHAM_MENU,
    MENU_NFC_STATE_CHAM_SEND_FOLDER,
    MENU_NFC_STATE_CHAM_SLOT_LOAD,
    MENU_NFC_STATE_CHAM_SLOT,
    MENU_NFC_STATE_CHAM_READING,
    MENU_NFC_STATE_CHAM_SCANNING,
    MENU_NFC_STATE_CHAM_SLOT_INFO,
    MENU_NFC_STATE_CHAM_SCAN_RESULT,
    MENU_NFC_STATE_CHAM_MANAGE_LOAD,
    MENU_NFC_STATE_CHAM_MANAGE,
    MENU_NFC_STATE_CHAM_SLOT_ACTIONS,
    MENU_NFC_STATE_CHAM_MANAGE_ACT,
    MENU_NFC_STATE_CHAM_RENAME_KB,
    MENU_NFC_STATE_CHAM_RENAME_SAVE,
    MENU_NFC_STATE_CHAM_DEVICE_LOAD,
    MENU_NFC_STATE_CHAM_DEVICE,
    MENU_NFC_STATE_EMULATE_LIST,
    MENU_NFC_STATE_EMULATE_SOURCE,
    MENU_NFC_STATE_EMULATE_SD_LIST,
    MENU_NFC_STATE_EMULATE_RUNNING,
    MENU_NFC_STATE_RESTORE_SD_LIST,
    MENU_NFC_STATE_RESTORE_MODE,
    MENU_NFC_STATE_STORAGE_LIST,
    MENU_NFC_STATE_STORAGE_CONFIRM_DEL,
    MENU_NFC_STATE_STORAGE_CONFIRM_CLEAR,
    MENU_NFC_STATE_INFO,
} menu_nfc_state_t;

static const char* menu_nfc_main_option_label_(menu_nfc_opt_t option)
{
    switch(option)
    {
        case MENU_NFC_OPT_SCAN: return "SCAN";
        case MENU_NFC_OPT_PAYMENT: return "PAYMENT CARD";
        case MENU_NFC_OPT_MIFARE: return "MIFARE CLASSIC";
        case MENU_NFC_OPT_AMIIBO: return "AMIIBO";
        case MENU_NFC_OPT_EMULATE: return "EMULATE";
        case MENU_NFC_OPT_STORAGE: return "STORAGE";
        default: return "";
    }
}

static bool s_menu_nfc_active = false;
static bool s_menu_nfc_buttons_subscribed = false;
static bool s_menu_nfc_exit_requested = false;
static bool s_menu_nfc_scan_requested = false;
static bool s_menu_nfc_payment_mode = false;
static bool s_menu_nfc_mifare_mode = false;
static volatile bool s_menu_nfc_scan_cancel_requested = false;
static volatile bool s_menu_nfc_mifare_read_active = false;
static bool s_menu_nfc_mifare_read_requested = false;
static volatile bool s_menu_nfc_t2t_read_active = false;
static bool s_menu_nfc_t2t_read_requested = false;
static bool s_menu_nfc_restore_requested = false;
static volatile bool s_menu_nfc_amiibo_search_requested = false;
static TaskHandle_t s_menu_nfc_ui_task = NULL;
static char s_menu_nfc_sbus_user[] = "menu_nfc";
static bool s_menu_nfc_input_dirty = false;
static uint8_t s_menu_nfc_mifare_menu_sel = 0U;

/* Shared menu chrome used by the newer POOM applications.  NFC keeps its
 * protocol/read state local, but uses the same frame, key icons and scrolling
 * list/detail presentation as the rest of the firmware. */
static poom_ui_frame_t s_menu_nfc_ui;
static char s_menu_nfc_page_text[20];

static menu_nfc_state_t s_state = MENU_NFC_STATE_MAIN;
static menu_nfc_opt_t s_opt = MENU_NFC_OPT_SCAN;

static bool s_yes_selected = true;
static char s_info_line0[22] = "";
static char s_info_line1[22] = "";
static menu_nfc_state_t s_info_return_state = MENU_NFC_STATE_MAIN;
static TickType_t s_info_until_tick = 0;

static uint8_t s_saved_total = 0U;

static poom_nfc_store_t s_store_cache;
static int s_store_selected = 0;
static int s_store_scroll = 0;

static poom_nfc_dump_t s_scan_dump;
static bool s_scan_dump_valid = false;
static bool s_scan_has_ndef = false;
static bool s_scan_ndef_known = false;

typedef enum
{
    MENU_NFC_SCAN_KIND_GENERIC = 0,
    MENU_NFC_SCAN_KIND_T2T,
    MENU_NFC_SCAN_KIND_MIFARE_BASIC,
    MENU_NFC_SCAN_KIND_MIFARE_READ,
    MENU_NFC_SCAN_KIND_ISODEP,
    MENU_NFC_SCAN_KIND_EMV,
} menu_nfc_scan_kind_t;

#define MENU_NFC_SCAN_ACTION_MAX (6U)

typedef enum
{
    MENU_NFC_SCAN_ACT_CARD_INFO = 0,
    MENU_NFC_SCAN_ACT_DETAILS,
    MENU_NFC_SCAN_ACT_READ_CARD,
    MENU_NFC_SCAN_ACT_READ_AGAIN,
    MENU_NFC_SCAN_ACT_READ_FULL,
    MENU_NFC_SCAN_ACT_SAVE_DUMP,
    MENU_NFC_SCAN_ACT_SAVE_SUMMARY,
    MENU_NFC_SCAN_ACT_SAVE_ID,
    MENU_NFC_SCAN_ACT_EMULATE,
    MENU_NFC_SCAN_ACT_ADVANCED,
    MENU_NFC_SCAN_ACT_SCAN_AGAIN,
} menu_nfc_scan_action_t;

typedef struct
{
    uint8_t aid[POOM_NFC_EMV_AID_MAX_LEN];
    size_t aid_len;
    char label[22];
    bool has_priority;
    uint8_t priority;
} menu_nfc_emv_candidate_t;

typedef struct
{
    menu_nfc_scan_kind_t kind;
    char summary_lines[MENU_NFC_SCAN_SUMMARY_LINES][MENU_NFC_SCAN_LINE_MAX];
    char info_lines[MENU_NFC_SCAN_INFO_MAX_LINES][MENU_NFC_SCAN_LINE_MAX];
    poom_nfc_profile_t profile;
    uint8_t info_count;
    uint8_t info_scroll;
    uint8_t action_count;
    uint8_t action_sel;
    uint8_t action_scroll;
    bool profile_valid;
    bool emv_data_valid;
    poom_nfc_emv_card_t* emv_data;
    menu_nfc_emv_candidate_t* emv_apps;
    uint8_t emv_app_count;
    uint8_t emv_app_sel;
    uint8_t emv_app_scroll;
    menu_nfc_scan_action_t actions[MENU_NFC_SCAN_ACTION_MAX];
} menu_nfc_scan_meta_t;

static menu_nfc_scan_meta_t* s_scan_meta = NULL;

typedef enum
{
    MENU_NFC_AMIIBO_COPY = 0,
    MENU_NFC_AMIIBO_USE,
    MENU_NFC_AMIIBO_SYNC,
    MENU_NFC_AMIIBO_COUNT,
} menu_nfc_amiibo_option_t;

/* USE AMIIBO browses nfc/MyAmiibo and any folders inside it. */
#define MENU_NFC_AMIIBO_LIST_MAX (128U)
#define MENU_NFC_AMIIBO_PATH_MAX (128U)
/* The emulator keeps the full SD path in a 128-byte buffer. */
#define MENU_NFC_AMIIBO_EMU_PATH_MAX (128U)
#define MENU_NFC_AMIIBO_TITLE_CHARS (13U)
#define MENU_NFC_AMIIBO_ROW_CHARS (19U)
/* USE AMIIBO list rows: same layout as poom_ui_list_draw(). */
#define MENU_NFC_AMIIBO_VISIBLE_ROWS (5)
#define MENU_NFC_AMIIBO_LIST_Y0 (12)
#define MENU_NFC_AMIIBO_ROW_STEP (9)
/* Search looks this many folder levels below the folder it starts in. */
#define MENU_NFC_AMIIBO_SEARCH_DEPTH (4U)
#define MENU_NFC_AMIIBO_SEARCH_DIRS_MAX (48U)
#define MENU_NFC_AMIIBO_QUERY_MAX (33U)

typedef struct
{
    char name[64];                          /* name shown in the list */
    char file[MENU_NFC_AMIIBO_PATH_MAX];    /* SD name, relative to dir */
    bool folder;
    bool search;                            /* the "Search..." row */
} menu_nfc_amiibo_entry_t;

typedef struct
{
    poom_ui_keyboard_t keyboard;
    char name[65];
    char id_hex[17];
    uint8_t menu_sel;
    uint8_t result_sel;
    bool catalog_available;
    uint32_t scroll_started_ms;
    char dir[MENU_NFC_AMIIBO_PATH_MAX];     /* folder shown by USE AMIIBO */
    menu_nfc_amiibo_entry_t* list;          /* folders first, then Amiibo */
    uint16_t list_count;
    int16_t list_sel;
    int16_t list_scroll;
    char query[MENU_NFC_AMIIBO_QUERY_MAX];  /* last search text */
    bool results;                           /* list holds search results */
} menu_nfc_amiibo_ctx_t;

/* Amiibo UI memory exists only while this submenu is open. */
EXT_RAM_BSS_ATTR static menu_nfc_amiibo_ctx_t* s_amiibo = NULL;

static uint8_t s_cham_slot = CHAMELEON_LINK_SLOT_COUNT - 1U;
/* Top visible row of the READ SLOT / SLOTS lists; persists between draws so
 * scrolling up and down tracks the selection instead of pinning it at the
 * bottom row. Shared because only one of those lists is on screen at a time. */
/* True once the Chameleon link may be up, so the UI task can close it. */
static bool s_cham_link_used = false;
/* CHAMELEON app submenu: 0 = read a slot, 1 = remote scan. */
static uint8_t s_cham_menu_sel = 0U;
/* Top visible row of the CHAMELEON menu; persists between draws (see above). */
static chameleon_slot_info_t s_cham_slots[CHAMELEON_LINK_SLOT_COUNT];
/* True when CHAMELEON was opened as its own top-level app (B exits the app). */
static bool s_cham_top_level = false;
/* True while SEND A TAG was launched from the Chameleon menu (B returns there). */
static bool s_cham_send_active = false;
/* SEND A TAG folder picker: 0 = Amiibo folder, 1 = NFC tags folder. */
static uint8_t s_cham_send_folder = 0U;
/* True when the chosen folder is the Amiibo folder (send as an Amiibo dump). */
static bool s_cham_send_is_amiibo = false;
static char s_cham_send_path[96] = "";
static uint8_t s_cham_send_kind = 0U;           /* 0 Amiibo, 1 NTAG/UL tag, 2 MIFARE Classic */
static char s_cham_send_name[24] = "";
static menu_nfc_state_t s_cham_send_return_state = MENU_NFC_STATE_AMIIBO_LIST;
/* Path (from the SD root, e.g. "/nfc/Scan1.nfc") of the last remote-scanned tag. */
static char s_cham_scan_path[96] = "";
/* Summary of the last remote-scanned card, for the SCANNED screen. */
static chameleon_scan_info_t s_cham_scan_info = {0};
/* Device status screen: last battery read. */
static uint8_t  s_cham_batt_pct = 0U;
static uint16_t s_cham_batt_mv = 0U;
static bool     s_cham_batt_ok = false;
/* Slot manager: pending action (0 = set active, 1 = toggle HF, 2 = toggle LF)
 * and the per-slot actions submenu selection. */
static uint8_t  s_cham_manage_action = 0U;
static uint8_t  s_cham_act_sel = 0U;
/* Slot rename: on-screen keyboard and its edit buffer. */
static poom_ui_keyboard_t s_cham_kb;
static char     s_cham_nick[CHAMELEON_SLOT_NICK_MAX + 1] = "";

typedef enum
{
    MENU_NFC_EMU_SRC_EMBEDDED = 0,
    MENU_NFC_EMU_SRC_SD,
    MENU_NFC_EMU_SRC_T4T_DEFAULT,
    MENU_NFC_EMU_SRC_COUNT,
} menu_nfc_emu_source_t;

static menu_nfc_emu_source_t s_emu_source_sel = MENU_NFC_EMU_SRC_EMBEDDED;
static bool s_emu_source_sd = false;
static poom_nfc_card_id_t s_emu_active_id;
static bool s_emu_active_id_valid = false;
static menu_nfc_state_t s_emu_running_return_state = MENU_NFC_STATE_EMULATE_LIST;

#define MENU_NFC_SD_MAX_FILES (16)
#define MENU_NFC_SD_NAME_MAX (64)
typedef enum
{
    MENU_NFC_SD_ITEM_NFC_DUMP = 0,
    MENU_NFC_SD_ITEM_MFC_DUMP,
} menu_nfc_sd_item_kind_t;

typedef struct
{
    char name[MENU_NFC_SD_NAME_MAX];
    char rel_path[96];
    menu_nfc_sd_item_kind_t kind;
} menu_nfc_sd_item_t;

static menu_nfc_sd_item_t s_sd_dump_files[MENU_NFC_SD_MAX_FILES];
static int s_sd_dump_count = 0;
static int s_sd_dump_selected = 0;
static int s_sd_dump_scroll = 0;
static char s_restore_rel_path[96];
static bool s_restore_write_trailers = false;

static const char *menu_nfc_scan_card_short_(const poom_nfc_dump_t *dump);
static const char *menu_nfc_mfr_abbr_(const poom_nfc_dump_t *dump);
static void menu_nfc_format_uid_compact_(
    const poom_nfc_card_id_t *id, char *out, size_t out_len);
static bool menu_nfc_scan_meta_acquire_(void);
static void menu_nfc_scan_meta_release_(void);
static bool menu_nfc_emu_supported_(const poom_nfc_card_id_t *id);
static void menu_nfc_prepare_generic_scan_view_(void);
static bool menu_nfc_prepare_emv_scan_view_(void);
static bool menu_nfc_dump_has_ndef_(const poom_nfc_dump_t *dump);
static void menu_nfc_scan_save_to_sd_(void);
static void menu_nfc_scan_save_embedded_(void);
static menu_nfc_state_t menu_nfc_scan_primary_state_(void);
static bool menu_nfc_scan_use_combined_info_(void);
static uint8_t menu_nfc_scan_summary_count_(void);
static uint8_t menu_nfc_scan_total_info_lines_(void);
static const char* menu_nfc_scan_info_line_at_(uint8_t idx);
static void menu_nfc_emu_start_id_(
    const poom_nfc_card_id_t *id, bool from_sd, menu_nfc_state_t fail_return_state);
static void menu_nfc_run_restore_(void);
static void menu_nfc_set_info_return_(
    const char *l0, const char *l1, menu_nfc_state_t return_state);
static bool menu_nfc_path_has_ext_(const char* name, const char* ext);
static void menu_nfc_sd_add_item_(const char* name,
                                  const char* rel_path,
                                  menu_nfc_sd_item_kind_t kind);
static int menu_nfc_sd_dump_cmp_(const void* a, const void* b);
static void menu_nfc_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx);
static void menu_nfc_ui_task_(void *arg);

static void menu_nfc_ui_begin_(const char *title)
{
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    poom_ui_frame_init(&s_menu_nfc_ui);
    poom_ui_frame_header(&s_menu_nfc_ui, title ? title : "NFC");
}

static void menu_nfc_ui_finish_(const char *ud, const char *a, const char *b,
                                int page, int pages)
{
    if((s_menu_nfc_ui.right == NULL) && (pages > 16))
    {
        (void)snprintf(s_menu_nfc_page_text,
                       sizeof(s_menu_nfc_page_text),
                       "%d/%d",
                       page + 1,
                       pages);
        s_menu_nfc_ui.right = s_menu_nfc_page_text;
        page = 0;
        pages = 1;
    }
    poom_ui_frame_page(&s_menu_nfc_ui, page, pages);
    poom_ui_frame_controls(&s_menu_nfc_ui, ud, a, b);
    poom_ui_frame_finish(&s_menu_nfc_ui);
    poom_arduboy_display();
}

/**
 * @brief Internal helper for `menu_nfc_request_redraw`.
 *
 * @return void
 */
static void menu_nfc_request_redraw_(void)
{
    s_menu_nfc_input_dirty = true;
    if (s_menu_nfc_ui_task != NULL)
    {
        (void)xTaskNotifyGive(s_menu_nfc_ui_task);
    }
}

/**
 * @brief Reports whether the active MIFARE key discovery should stop.
 *
 * @param[in] user_ctx Unused callback context.
 * @return true when the user leaves the operation or presses B.
 */
static bool menu_nfc_mifare_cancel_requested_(void* user_ctx)
{
    (void)user_ctx;
    return s_menu_nfc_scan_cancel_requested || !s_menu_nfc_active ||
           s_menu_nfc_exit_requested;
}

typedef struct
{
    TickType_t started_tick;
    TickType_t timeout_ticks;
} menu_nfc_t2t_read_context_t;

static bool menu_nfc_t2t_cancel_requested_(void* user_ctx)
{
    const menu_nfc_t2t_read_context_t* context =
        (const menu_nfc_t2t_read_context_t*)user_ctx;

    if(s_menu_nfc_scan_cancel_requested || !s_menu_nfc_active ||
       s_menu_nfc_exit_requested)
    {
        return true;
    }

    return (context != NULL) &&
           ((xTaskGetTickCount() - context->started_tick) >= context->timeout_ticks);
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] title Parameter passed to the helper.
 * @return void
 */

/**
 * @brief Internal helper for `menu_nfc_type_char`.
 *
 * @param[in] type Parameter passed to the helper.
 * @return char
 */
static char menu_nfc_type_char_(uint8_t type)
{
    switch (type)
    {
        case 0U:
        case 10U:
            return 'A';
        case 1U:
        case 11U:
            return 'B';
        case 2U:
        case 12U:
            return 'F';
        case 3U:
        case 13U:
            return 'V';
        case 4U:
            return 'T';
        default:   return '?';
    }
}

/**
 * @brief Formats internal text for display.
 *
 * @param[in] id Parameter passed to the helper.
 * @param[in] out Parameter passed to the helper.
 * @param[in] out_len Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_format_uid_hex_(const poom_nfc_card_id_t *id, char *out, size_t out_len)
{
    if ((out == NULL) || (out_len == 0U))
    {
        return;
    }

    out[0] = '\0';
    if (id == NULL)
    {
        return;
    }

    size_t w = 0U;
    for (uint8_t i = 0U; (i < id->uid_len) && (w + 2U < out_len); i++)
    {
        w += (size_t)snprintf(&out[w], out_len - w, "%02X", id->uid[i]);
    }
}

/**
 * @brief Clears the scan-specific summary/info state.
 *
 * @return void
 */
static void menu_nfc_scan_meta_reset_(void)
{
    if(s_scan_meta == NULL)
    {
        return;
    }

    if(s_scan_meta->emv_data != NULL)
    {
        poom_nfc_emv_card_release(s_scan_meta->emv_data);
        free(s_scan_meta->emv_data);
    }
    free(s_scan_meta->emv_apps);
    (void)memset(s_scan_meta, 0, sizeof(*s_scan_meta));
    s_scan_meta->kind = MENU_NFC_SCAN_KIND_GENERIC;
}

/**
 * @brief Allocates the scan-specific UI state on demand.
 *
 * @return true when the state is ready for use.
 */
static bool menu_nfc_scan_meta_acquire_(void)
{
    if(s_scan_meta == NULL)
    {
        s_scan_meta = (menu_nfc_scan_meta_t*)calloc(1U, sizeof(*s_scan_meta));
        if(s_scan_meta == NULL)
        {
            return false;
        }
    }

    menu_nfc_scan_meta_reset_();
    return true;
}

/**
 * @brief Releases the scan-specific UI state.
 *
 * @return void
 */
static void menu_nfc_scan_meta_release_(void)
{
    if(s_scan_meta != NULL)
    {
        if(s_scan_meta->emv_data != NULL)
        {
            poom_nfc_emv_card_release(s_scan_meta->emv_data);
            free(s_scan_meta->emv_data);
        }
        free(s_scan_meta->emv_apps);
        free(s_scan_meta);
        s_scan_meta = NULL;
    }
}

/**
 * @brief Resets the dynamic action list for the current scan context.
 *
 * @return void
 */
static void menu_nfc_scan_actions_reset_(void)
{
    if(s_scan_meta == NULL)
    {
        return;
    }

    (void)memset(s_scan_meta->actions, 0, sizeof(s_scan_meta->actions));
    s_scan_meta->action_count = 0U;
    s_scan_meta->action_sel = 0U;
    s_scan_meta->action_scroll = 0U;
}

/**
 * @brief Appends one action to the current scan action list.
 *
 * @param[in] action Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_scan_action_add_(menu_nfc_scan_action_t action)
{
    if((s_scan_meta == NULL) || (s_scan_meta->action_count >= MENU_NFC_SCAN_ACTION_MAX))
    {
        return;
    }

    s_scan_meta->actions[s_scan_meta->action_count++] = action;
}

/**
 * @brief Returns the currently selected scan action.
 *
 * @return menu_nfc_scan_action_t
 */
static menu_nfc_scan_action_t menu_nfc_scan_action_selected_(void)
{
    if((s_scan_meta == NULL) || (s_scan_meta->action_count == 0U) ||
       (s_scan_meta->action_sel >= s_scan_meta->action_count))
    {
        return MENU_NFC_SCAN_ACT_CARD_INFO;
    }

    return s_scan_meta->actions[s_scan_meta->action_sel];
}

/**
 * @brief Adjusts the action selection/scroll window like the other list menus.
 *
 * @return void
 */
static void menu_nfc_scan_actions_adjust_scroll_(void)
{
    if(s_scan_meta == NULL)
    {
        return;
    }

    if(s_scan_meta->action_count == 0U)
    {
        s_scan_meta->action_sel = 0U;
        s_scan_meta->action_scroll = 0U;
        return;
    }

    if(s_scan_meta->action_sel >= s_scan_meta->action_count)
    {
        s_scan_meta->action_sel = (uint8_t)(s_scan_meta->action_count - 1U);
    }

    if(s_scan_meta->action_sel < s_scan_meta->action_scroll)
    {
        s_scan_meta->action_scroll = s_scan_meta->action_sel;
    }
    if(s_scan_meta->action_sel >= (uint8_t)(s_scan_meta->action_scroll + VISIBLE_ROWS))
    {
        s_scan_meta->action_scroll = (uint8_t)(s_scan_meta->action_sel - VISIBLE_ROWS + 1U);
    }

    {
        uint8_t max_scroll = 0U;
        if(s_scan_meta->action_count > VISIBLE_ROWS)
        {
            max_scroll = (uint8_t)(s_scan_meta->action_count - VISIBLE_ROWS);
        }
        if(s_scan_meta->action_scroll > max_scroll)
        {
            s_scan_meta->action_scroll = max_scroll;
        }
    }
}

/**
 * @brief Formats arbitrary bytes as compact hex for one UI line.
 *
 * @param[in] data Parameter passed to the helper.
 * @param[in] data_len Parameter passed to the helper.
 * @param[out] out Parameter passed to the helper.
 * @param[in] out_len Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_format_hex_compact_(const uint8_t* data, size_t data_len, char* out, size_t out_len)
{
    size_t w = 0U;

    if((out == NULL) || (out_len == 0U))
    {
        return;
    }

    out[0] = '\0';
    if((data == NULL) || (data_len == 0U))
    {
        return;
    }

    for(size_t i = 0U; i < data_len; i++)
    {
        const int n = snprintf(&out[w], out_len - w, "%02X", data[i]);
        if((n <= 0) || ((size_t)n >= (out_len - w)))
        {
            out[out_len - 1U] = '\0';
            return;
        }
        w += (size_t)n;
    }
}

/**
 * @brief Copies one string into a fixed 21-char UI line.
 *
 * @param[in] src Parameter passed to the helper.
 * @param[out] out Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_line_copy_(const char* src, char out[22])
{
    if(out == NULL)
    {
        return;
    }

    (void)snprintf(out, 22U, "%.21s", (src != NULL) ? src : "");
}

static void menu_nfc_line_copy_long_(const char* src, char* out, size_t out_len)
{
    if((out == NULL) || (out_len == 0U))
    {
        return;
    }

    (void)snprintf(out, out_len, "%.*s", (int)(out_len - 1U), (src != NULL) ? src : "");
}

/**
 * @brief Appends one scan info line when space remains.
 *
 * @param[in] text Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_scan_info_add_(const char* text)
{
    if((s_scan_meta == NULL) || (s_scan_meta->info_count >= MENU_NFC_SCAN_INFO_MAX_LINES))
    {
        return;
    }

    menu_nfc_line_copy_long_(text,
                             s_scan_meta->info_lines[s_scan_meta->info_count],
                             sizeof(s_scan_meta->info_lines[s_scan_meta->info_count]));
    s_scan_meta->info_count++;
}

static void menu_nfc_scan_info_add_uid_(void)
{
    char hex[POOM_NFC_CARD_UID_MAX * 2U + 1U];
    char line[MENU_NFC_SCAN_LINE_MAX];
    size_t offset = 0U;
    const size_t first_chunk = MENU_NFC_SCAN_LINE_MAX - 1U - 4U; /* UID: */
    const size_t next_chunk = MENU_NFC_SCAN_LINE_MAX - 1U - 5U;  /* UID+: */

    menu_nfc_format_uid_hex_(&s_scan_dump.id, hex, sizeof(hex));
    const size_t hex_len = strlen(hex);
    if(hex_len == 0U)
    {
        return;
    }

    const size_t first_len = (hex_len < first_chunk) ? hex_len : first_chunk;
    (void)snprintf(line, sizeof(line), "UID:%.*s", (int)first_len, hex);
    menu_nfc_scan_info_add_(line);
    offset = first_len;

    while(offset < hex_len)
    {
        const size_t remaining = hex_len - offset;
        const size_t chunk = (remaining < next_chunk) ? remaining : next_chunk;
        (void)snprintf(line, sizeof(line), "UID+:%.*s", (int)chunk, &hex[offset]);
        menu_nfc_scan_info_add_(line);
        offset += chunk;
    }
}

/**
 * @brief Internal helper for `menu_nfc_scan_type_from_dump`.
 *
 * @param[in] dump Parameter passed to the helper.
 * @return nfc_card_type_t
 */
static nfc_card_type_t menu_nfc_scan_type_from_dump_(const poom_nfc_dump_t* dump)
{
    if((dump == NULL) || !poom_nfc_card_id_is_valid(&dump->id))
    {
        return NFC_CARD_UNKNOWN;
    }

    if(((dump->id.flags & POOM_NFC_CARD_FLAG_ATQA_SET) == 0U) ||
       ((dump->id.flags & POOM_NFC_CARD_FLAG_SAK_SET) == 0U))
    {
        return NFC_CARD_UNKNOWN;
    }

    return nfc_ident_detect_nfca(
        (uint16_t)(((uint16_t)dump->id.atqa[1] << 8) | (uint16_t)dump->id.atqa[0]),
        dump->id.sak);
}

/**
 * @brief Reports whether the scanned NFC-A card advertises ISO-DEP support.
 *
 * @param[in] dump Parameter passed to the helper.
 * @return true when SAK marks ISO-DEP support.
 */
static bool menu_nfc_scan_is_isodep_candidate_(const poom_nfc_dump_t* dump)
{
    if((dump == NULL) || !poom_nfc_card_id_is_valid(&dump->id))
    {
        return false;
    }

    if(((dump->id.flags & POOM_NFC_CARD_FLAG_SAK_SET) == 0U) ||
       ((dump->id.flags & POOM_NFC_CARD_FLAG_ATQA_SET) == 0U))
    {
        return false;
    }

    return (dump->id.sak & MENU_NFC_NFCA_SAK_ISODEP_MASK) != 0U;
}

/**
 * @brief Decides whether a direct EMV AID probe is appropriate for a card type.
 *
 * This is intentionally conservative: if the NFC-A heuristics already point to
 * a specific family such as MIFARE, we prefer not to relabel it as EMV unless
 * PPSE discovery succeeds first.
 *
 * @param[in] card_type Parameter passed to the helper.
 * @return true when direct AID probing is allowed.
 */
static bool menu_nfc_allow_direct_emv_aid_fallback_(nfc_card_type_t card_type)
{
    switch(card_type)
    {
        case NFC_CARD_UNKNOWN:
        case NFC_CARD_OTHER:
        case NFC_CARD_JCOP:
            return true;

        default:
            return false;
    }
}

/**
 * @brief Builds a small ID-only dump from the last ISO-DEP activation profile.
 *
 * @param[in] profile Parameter passed to the helper.
 * @param[out] out_dump Parameter passed to the helper.
 * @return true when the profile contains enough NFC-A identity data.
 */
static bool menu_nfc_fill_dump_from_profile_(
    const poom_nfc_profile_t* profile, poom_nfc_dump_t* out_dump)
{
    if((profile == NULL) || (out_dump == NULL) || !poom_nfc_profile_has_uid(profile))
    {
        return false;
    }

    (void)memset(out_dump, 0, sizeof(*out_dump));
    out_dump->page_size = POOM_NFC_DUMP_PAGE_SIZE;
    out_dump->read_mode = POOM_NFC_DUMP_READ_ID_ONLY;
    out_dump->read_ok = true;
    out_dump->id.type = 0U;
    out_dump->id.uid_len = profile->uid_len;
    (void)memcpy(out_dump->id.uid, profile->uid, profile->uid_len);

    if(profile->atqa_set)
    {
        out_dump->id.flags |= POOM_NFC_CARD_FLAG_ATQA_SET;
        out_dump->id.atqa[0] = profile->atqa[0];
        out_dump->id.atqa[1] = profile->atqa[1];
    }
    if(profile->sak_set)
    {
        out_dump->id.flags |= POOM_NFC_CARD_FLAG_SAK_SET;
        out_dump->id.sak = profile->sak;
    }

    return poom_nfc_card_id_is_valid(&out_dump->id);
}

/**
 * @brief Formats EMV AID text with a compact middle ellipsis when needed.
 *
 * @param[in] aid Parameter passed to the helper.
 * @param[in] aid_len Parameter passed to the helper.
 * @param[out] out Parameter passed to the helper.
 * @param[in] out_len Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_emv_format_aid_(const uint8_t* aid, size_t aid_len, char* out, size_t out_len)
{
    char full[65];
    size_t w = 0U;

    if(out == NULL || out_len == 0U)
    {
        return;
    }

    out[0] = '\0';
    if(aid == NULL || aid_len == 0U)
    {
        return;
    }

    for(size_t i = 0U; (i < aid_len) && ((w + 2U) < sizeof(full)); i++)
    {
        w += (size_t)snprintf(&full[w], sizeof(full) - w, "%02X", aid[i]);
    }
    full[sizeof(full) - 1U] = '\0';

    if(strlen(full) < out_len)
    {
        (void)strlcpy(out, full, out_len);
        return;
    }

    if(out_len <= 9U)
    {
        (void)snprintf(out, out_len, "%.8s", full);
        return;
    }

    (void)snprintf(out, out_len, "%.4s...%.4s", full, &full[strlen(full) - 4U]);
}

static void menu_nfc_emv_format_masked_pan_(const poom_nfc_emv_card_t* card,
                                            char* out,
                                            size_t out_len)
{
    if(out == NULL || out_len == 0U)
    {
        return;
    }
    out[0] = '\0';
    if(card == NULL || card->pan_len < 4U)
    {
        return;
    }

    (void)snprintf(out, out_len, "PAN:********%s", &card->pan[card->pan_len - 4U]);
}

/**
 * @brief Copies printable EMV bytes into a compact UI string.
 *
 * @param[in] src Parameter passed to the helper.
 * @param[in] src_len Parameter passed to the helper.
 * @param[out] out Parameter passed to the helper.
 * @param[in] out_len Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_emv_copy_ascii_(const uint8_t* src, size_t src_len, char* out, size_t out_len)
{
    size_t n;

    if(out == NULL || out_len == 0U)
    {
        return;
    }

    out[0] = '\0';
    if(src == NULL || src_len == 0U)
    {
        return;
    }

    n = (src_len < (out_len - 1U)) ? src_len : (out_len - 1U);
    for(size_t i = 0U; i < n; i++)
    {
        char c = (char)src[i];
        out[i] = ((c >= 0x20) && (c <= 0x7E)) ? c : '?';
    }
    out[n] = '\0';
}

/**
 * @brief Formats EMV language preference bytes (`5F2D`) into "es pt en".
 *
 * @param[in] src Parameter passed to the helper.
 * @param[in] src_len Parameter passed to the helper.
 * @param[out] out Parameter passed to the helper.
 * @param[in] out_len Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_emv_format_langs_(const uint8_t* src, size_t src_len, char* out, size_t out_len)
{
    size_t w = 0U;

    if(out == NULL || out_len == 0U)
    {
        return;
    }

    out[0] = '\0';
    if(src == NULL || src_len < 2U)
    {
        return;
    }

    for(size_t i = 0U; (i + 1U) < src_len; i += 2U)
    {
        const char* sep = (w == 0U) ? "" : " ";
        int n = snprintf(&out[w], out_len - w, "%s%c%c", sep, (char)src[i], (char)src[i + 1U]);
        if(n <= 0 || (size_t)n >= (out_len - w))
        {
            out[out_len - 1U] = '\0';
            return;
        }
        w += (size_t)n;
    }
}

/**
 * @brief Returns a short EMV network name inferred from the AID RID.
 *
 * @param[in] aid Parameter passed to the helper.
 * @param[in] aid_len Parameter passed to the helper.
 * @return const char * Static brand label or NULL when unknown.
 */
static const char* menu_nfc_emv_brand_from_aid_(const uint8_t* aid, size_t aid_len)
{
    const poom_nfc_emv_scheme_t scheme = poom_nfc_emv_scheme_from_aid(aid, aid_len);
    return (scheme == POOM_NFC_EMV_SCHEME_UNKNOWN) ? NULL :
                                                      poom_nfc_emv_scheme_str(scheme);
}

typedef menu_nfc_emv_candidate_t menu_nfc_emv_first_app_t;

typedef struct
{
    menu_nfc_emv_candidate_t* apps;
    size_t capacity;
    size_t count;
} menu_nfc_emv_collect_ctx_t;

typedef struct
{
    uint8_t label[POOM_NFC_EMV_LABEL_MAX_LEN];
    size_t label_len;
    uint8_t name[POOM_NFC_EMV_NAME_MAX_LEN];
    size_t name_len;
    uint8_t langs[16];
    size_t langs_len;
    bool has_priority;
    uint8_t priority;
} menu_nfc_emv_select_meta_t;

typedef struct
{
    uint8_t aid[9];
    size_t aid_len;
} menu_nfc_emv_probe_aid_t;

enum
{
    MENU_NFC_EMV_TAG_LABEL = 0x50U,
    MENU_NFC_EMV_TAG_PRIORITY = 0x87U,
    MENU_NFC_EMV_TAG_PREFERRED_NAME = 0x9F12U,
    MENU_NFC_EMV_TAG_LANGUAGE_PREF = 0x5F2DU,
};

/* Common payment AIDs used only when PPSE discovery is unavailable. */
static const menu_nfc_emv_probe_aid_t k_menu_nfc_emv_probe_aids[] = {
    {{0xA0U,0x00U,0x00U,0x00U,0x03U,0x10U,0x10U}, 7U},
    {{0xA0U,0x00U,0x00U,0x00U,0x04U,0x10U,0x10U}, 7U},
    {{0xA0U,0x00U,0x00U,0x00U,0x04U,0x30U,0x60U}, 7U},
    {{0xA0U,0x00U,0x00U,0x00U,0x25U,0x01U,0x07U,0x01U}, 8U},
    {{0xA0U,0x00U,0x00U,0x00U,0x65U,0x10U,0x10U}, 7U},
    {{0xA0U,0x00U,0x00U,0x01U,0x52U,0x30U,0x10U}, 7U},
    {{0xA0U,0x00U,0x00U,0x03U,0x33U,0x01U,0x01U}, 7U},
    {{0xA0U,0x00U,0x00U,0x02U,0x77U,0x10U,0x10U}, 7U},
    {{0xA0U,0x00U,0x00U,0x00U,0x42U,0x90U,0x10U}, 7U},
    {{0xA0U,0x00U,0x00U,0x06U,0x20U,0x06U,0x20U}, 7U},
    {{0xA0U,0x00U,0x00U,0x05U,0x24U,0x10U,0x10U}, 7U},
};

/**
 * @brief Captures the first EMV app announced by PPSE.
 *
 * @param[in] app Parameter passed to the helper.
 * @param[in] user_ctx Parameter passed to the helper.
 * @return bool
 */
static bool menu_nfc_emv_collect_app_cb_(const poom_nfc_emv_app_t* app, void* user_ctx)
{
    menu_nfc_emv_collect_ctx_t* ctx = (menu_nfc_emv_collect_ctx_t*)user_ctx;

    if(app == NULL || ctx == NULL || ctx->apps == NULL || app->aid_len == 0U ||
       app->aid_len > POOM_NFC_EMV_AID_MAX_LEN)
    {
        return false;
    }

    for(size_t i = 0U; i < ctx->count; i++)
    {
        if(ctx->apps[i].aid_len == app->aid_len &&
           memcmp(ctx->apps[i].aid, app->aid, app->aid_len) == 0)
        {
            return true;
        }
    }
    if(ctx->count >= ctx->capacity)
    {
        return true;
    }

    menu_nfc_emv_candidate_t* candidate = &ctx->apps[ctx->count++];
    candidate->aid_len =
        (app->aid_len <= sizeof(candidate->aid)) ? app->aid_len : sizeof(candidate->aid);
    (void)memcpy(candidate->aid, app->aid, candidate->aid_len);
    menu_nfc_emv_copy_ascii_(app->label, app->label_len, candidate->label, sizeof(candidate->label));
    candidate->has_priority = app->has_priority;
    candidate->priority = app->priority;
    return true;
}

/**
 * @brief Recursively collects a few EMV FCI tags used by the Zen summary.
 *
 * @param[in] buf Parameter passed to the helper.
 * @param[in] buf_len Parameter passed to the helper.
 * @param[in,out] meta Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_emv_collect_meta_(const uint8_t* buf, size_t buf_len, menu_nfc_emv_select_meta_t* meta)
{
    size_t off = 0U;
    poom_tlv_view_t tlv;

    if(buf == NULL || meta == NULL)
    {
        return;
    }

    while(poom_tlv_next(buf, buf_len, &off, &tlv))
    {
        if((tlv.tag == MENU_NFC_EMV_TAG_LABEL) && (meta->label_len == 0U))
        {
            meta->label_len =
                (tlv.value_len < sizeof(meta->label)) ? tlv.value_len : sizeof(meta->label);
            (void)memcpy(meta->label, tlv.value, meta->label_len);
        }
        else if((tlv.tag == MENU_NFC_EMV_TAG_PREFERRED_NAME) && (meta->name_len == 0U))
        {
            meta->name_len =
                (tlv.value_len < sizeof(meta->name)) ? tlv.value_len : sizeof(meta->name);
            (void)memcpy(meta->name, tlv.value, meta->name_len);
        }
        else if((tlv.tag == MENU_NFC_EMV_TAG_LANGUAGE_PREF) && (meta->langs_len == 0U))
        {
            meta->langs_len =
                (tlv.value_len < sizeof(meta->langs)) ? tlv.value_len : sizeof(meta->langs);
            (void)memcpy(meta->langs, tlv.value, meta->langs_len);
        }
        else if((tlv.tag == MENU_NFC_EMV_TAG_PRIORITY) && !meta->has_priority && (tlv.value_len > 0U))
        {
            meta->has_priority = true;
            meta->priority = tlv.value[0];
        }

        if(tlv.constructed && tlv.value_len > 0U)
        {
            menu_nfc_emv_collect_meta_(tlv.value, tlv.value_len, meta);
        }
    }
}

/**
 * @brief Try a short list of common EMV AIDs when PPSE discovery is unavailable.
 *
 * @param[out] out_first Parameter passed to the helper.
 * @param[out] out_meta Parameter passed to the helper.
 * @param[out] out_aid_select_ok Parameter passed to the helper.
 * @return true when one direct AID select succeeds with `90 00`.
 */
static bool menu_nfc_emv_try_direct_aids_(
    menu_nfc_emv_first_app_t* out_first,
    menu_nfc_emv_select_meta_t* out_meta,
    bool* out_aid_select_ok)
{
    uint8_t rapdu[260];
    size_t rapdu_len = 0U;
    poom_iso7816_rapdu_view_t view;
    char aid_text[22];

    if((out_first == NULL) || (out_meta == NULL) || (out_aid_select_ok == NULL))
    {
        return false;
    }

    *out_aid_select_ok = false;
    (void)memset(out_first, 0, sizeof(*out_first));
    (void)memset(out_meta, 0, sizeof(*out_meta));

    for(uint8_t pass = 0U; pass < MENU_NFC_EMV_DIRECT_AID_TRIES; pass++)
    {
        for(size_t i = 0U; i < (sizeof(k_menu_nfc_emv_probe_aids) / sizeof(k_menu_nfc_emv_probe_aids[0])); i++)
        {
            const menu_nfc_emv_probe_aid_t* probe = &k_menu_nfc_emv_probe_aids[i];
            menu_nfc_emv_format_aid_(probe->aid, probe->aid_len, aid_text, sizeof(aid_text));
            MENU_NFC_TRACE(
                "emv aid try=%u/%u aid=%s",
                (unsigned)(pass + 1U),
                (unsigned)MENU_NFC_EMV_DIRECT_AID_TRIES,
                aid_text);

            if(!poom_nfc_emv_select_aid(probe->aid, probe->aid_len, rapdu, sizeof(rapdu), &rapdu_len))
            {
                MENU_NFC_TRACE("emv aid link fail aid=%s", aid_text);
                continue;
            }
            if(!poom_iso7816_parse_rapdu(rapdu, rapdu_len, &view) ||
               !poom_iso7816_status_is_ok(view.sw1, view.sw2))
            {
                if(poom_iso7816_parse_rapdu(rapdu, rapdu_len, &view))
                {
                    MENU_NFC_TRACE(
                        "emv aid reject aid=%s sw=%02X%02X",
                        aid_text,
                        (unsigned)view.sw1,
                        (unsigned)view.sw2);
                }
                else
                {
                    MENU_NFC_TRACE("emv aid parse fail aid=%s", aid_text);
                }
                continue;
            }

            out_first->aid_len =
                (probe->aid_len <= sizeof(out_first->aid)) ? probe->aid_len : sizeof(out_first->aid);
            (void)memcpy(out_first->aid, probe->aid, out_first->aid_len);
            menu_nfc_emv_collect_meta_(view.data, view.data_len, out_meta);
            *out_aid_select_ok = true;
            MENU_NFC_TRACE("emv aid accept aid=%s", aid_text);
            return true;
        }

        if((pass + 1U) < MENU_NFC_EMV_DIRECT_AID_TRIES)
        {
            vTaskDelay(pdMS_TO_TICKS(MENU_NFC_EMV_RETRY_DELAY_MS));
        }
    }

    return false;
}

/**
 * @brief Shows a short busy screen for longer read/save stages.
 *
 * @param[in] line0 Parameter passed to the helper.
 * @param[in] line1 Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_draw_busy_(const char* line0, const char* line1)
{
    menu_nfc_ui_begin_("NFC");
    poom_ui_text_draw(4, 20, line0 ? line0 : "", WHITE);
    poom_ui_text_draw(4, 30, line1 ? line1 : "", WHITE);
    menu_nfc_ui_finish_(NULL, NULL, "BACK", 0, 1);
}

/**
 * @brief Shows a short busy screen with a small staged progress bar.
 *
 * @param[in] line0 Parameter passed to the helper.
 * @param[in] line1 Parameter passed to the helper.
 * @param[in] step Parameter passed to the helper.
 * @param[in] total Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_draw_busy_progress_(
    const char* line0, const char* line1, uint16_t step, uint16_t total)
{
    uint8_t fill_w = 0U;

    menu_nfc_ui_begin_(s_menu_nfc_payment_mode ? "PAYMENT CARD" :
                       (s_menu_nfc_mifare_mode ? "MIFARE CLASSIC" : "NFC"));
    poom_ui_text_draw(4, 18, line0 ? line0 : "", WHITE);
    poom_ui_text_draw(4, 27, line1 ? line1 : "", WHITE);

    poom_arduboy_draw_rect(MENU_NFC_BUSY_BAR_X, MENU_NFC_BUSY_BAR_Y, MENU_NFC_BUSY_BAR_W, MENU_NFC_BUSY_BAR_H, WHITE);
    if((total > 0U) && (step > 0U))
    {
        if(step > total)
        {
            step = total;
        }
        fill_w = (uint8_t)(((uint16_t)(MENU_NFC_BUSY_BAR_W - 2) * (uint16_t)step) / (uint16_t)total);
        if(fill_w > 0U)
        {
            poom_arduboy_fill_rect(
                MENU_NFC_BUSY_BAR_X + 1,
                MENU_NFC_BUSY_BAR_Y + 1,
                fill_w,
                MENU_NFC_BUSY_BAR_H - 2,
                WHITE);
        }
    }

    menu_nfc_ui_finish_(NULL, NULL, "BACK", 0, 1);
}

/**
 * @brief Refreshes the internal state used by this menu module.
 *
 * @return void
 */
static void menu_nfc_refresh_saved_count_(void)
{
    poom_nfc_store_t store;
    if (poom_nfc_store_load(&store) == ESP_OK)
    {
        s_saved_total = store.count;
    }
}

static bool menu_nfc_amiibo_ctx_acquire_(void)
{
    if(s_amiibo != NULL)
    {
        return true;
    }
    s_amiibo = (menu_nfc_amiibo_ctx_t*)heap_caps_calloc(
        1U, sizeof(*s_amiibo), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(s_amiibo == NULL)
    {
        /* PSRAM can be momentarily exhausted - e.g. the BLE stack still holds
         * its buffers just after the Chameleon link was up (SPIRAM_USE_MALLOC
         * draws them from PSRAM). The context is small, so fall back to internal
         * RAM, the same pattern the Chameleon link uses for its buffers.
         * menu_nfc_amiibo_ctx_release_() frees either heap. */
        s_amiibo = (menu_nfc_amiibo_ctx_t*)calloc(1U, sizeof(*s_amiibo));
    }
    return s_amiibo != NULL;
}

static void menu_nfc_amiibo_ctx_release_(void)
{
    if(s_amiibo != NULL)
    {
        free(s_amiibo->list);
        s_amiibo->list = NULL;
    }
    free(s_amiibo);
    s_amiibo = NULL;
}

static uint32_t menu_nfc_now_ms_(void)
{
    return (uint32_t)((uint64_t)esp_timer_get_time() / 1000ULL);
}

static void menu_nfc_format_scrolling_name_(char* out,
                                            size_t out_len,
                                            const char* name,
                                            size_t visible_chars,
                                            bool scroll)
{
    if((out == NULL) || (out_len == 0U))
    {
        return;
    }
    out[0] = '\0';
    if(name == NULL)
    {
        return;
    }
    const size_t name_len = strlen(name);
    if(!scroll || (name_len <= visible_chars) || (s_amiibo == NULL))
    {
        (void)snprintf(out, out_len, "%.*s", (int)visible_chars, name);
        return;
    }

    const size_t cycle = name_len + MENU_NFC_NAME_SCROLL_GAP;
    const size_t phase = (size_t)(((menu_nfc_now_ms_() - s_amiibo->scroll_started_ms) /
                                   MENU_NFC_NAME_SCROLL_STEP_MS) % cycle);
    for(size_t index = 0U; (index < visible_chars) && (index + 1U < out_len); index++)
    {
        const size_t source = (phase + index) % cycle;
        out[index] = (source < name_len) ? name[source] : ' ';
        out[index + 1U] = '\0';
    }
}

static bool menu_nfc_amiibo_dump_valid_(const poom_nfc_dump_t* dump)
{
    static const uint8_t amiibo_cc[4] = {0xF1U, 0x10U, 0xFFU, 0xEEU};
    return (dump != NULL) && dump->read_ok &&
           (dump->read_mode == POOM_NFC_DUMP_READ_FULL) &&
           (dump->page_size == POOM_NFC_DUMP_PAGE_SIZE) &&
           (dump->pages_read >= 135U) &&
           (poom_nfc_dump_guess_t2t_product(dump) == POOM_NFC_T2T_PRODUCT_NTAG215) &&
           (memcmp(dump->pages[3], amiibo_cc, sizeof(amiibo_cc)) == 0);
}

static void menu_nfc_amiibo_extract_id_(const poom_nfc_dump_t* dump, char out[17])
{
    size_t pos = 0U;
    out[0] = '\0';
    if((dump == NULL) || (dump->pages_read <= 22U))
    {
        return;
    }
    for(uint16_t page = 21U; page <= 22U; page++)
    {
        for(uint8_t byte = 0U; byte < 4U; byte++)
        {
            pos += (size_t)snprintf(&out[pos], 17U - pos, "%02X", dump->pages[page][byte]);
        }
    }
}

static bool menu_nfc_amiibo_catalog_lookup_(const char* id_hex, char* out_name, size_t out_len)
{
    FILE* file = NULL;
    char* line = NULL;
    bool id_found = false;
    bool result = false;
    char needle[24];
    char needle_lower[24];

    if((id_hex == NULL) || (out_name == NULL) || (out_len == 0U))
    {
        return false;
    }
    out_name[0] = '\0';
    if(s_amiibo != NULL)
    {
        s_amiibo->catalog_available = false;
    }
    if(sd_card_is_not_mounted())
    {
        sd_card_begin();
        if(sd_card_mount() != ESP_OK)
        {
            printf("[W] [amiibo] catalog unavailable: SD mount failed\r\n");
            return false;
        }
    }
    file = fopen(SD_CARD_PATH MENU_NFC_AMIIBO_CATALOG_REL, "r");
    if(file == NULL)
    {
        printf("[W] [amiibo] catalog missing: %s\r\n",
               SD_CARD_PATH MENU_NFC_AMIIBO_CATALOG_REL);
        return false;
    }
    if(s_amiibo != NULL)
    {
        s_amiibo->catalog_available = true;
    }
    line = (char*)heap_caps_malloc(256U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(line == NULL)
    {
        (void)fclose(file);
        return false;
    }
    (void)snprintf(needle, sizeof(needle), "\"0x%s\"", id_hex);
    for(size_t i = 0U; i < sizeof(needle); i++)
    {
        needle_lower[i] = (char)tolower((unsigned char)needle[i]);
        if(needle[i] == '\0')
        {
            break;
        }
    }
    while(fgets(line, 256, file) != NULL)
    {
        if(!id_found)
        {
            id_found = (strstr(line, needle) != NULL) ||
                       (strstr(line, needle_lower) != NULL);
            if(!id_found)
            {
                continue;
            }
        }

        char* key = strstr(line, "\"name\"");
        if(key != NULL)
        {
            char* value = strchr(key + 6, ':');
            if(value != NULL)
            {
                value = strchr(value, '\"');
            }
            if(value != NULL)
            {
                size_t used = 0U;
                value++;
                while((*value != '\0') && (*value != '\"') && (used + 1U < out_len))
                {
                    if((*value == '\\') && (value[1] != '\0'))
                    {
                        value++;
                    }
                    out_name[used++] = *value++;
                }
                out_name[used] = '\0';
                result = used > 0U;
            }
            break;
        }
        if(strchr(line, '}') != NULL)
        {
            break;
        }
    }
    free(line);
    (void)fclose(file);
    printf("[I] [amiibo] id=%s catalog=%s%s%s\r\n",
           id_hex,
           result ? "match" : "not-found",
           result ? " name=" : "",
           result ? out_name : "");
    return result;
}

static esp_err_t menu_nfc_amiibo_save_(void)
{
    char rel_path[160];
    if((s_amiibo == NULL) || (s_amiibo->name[0] == '\0') ||
       !menu_nfc_amiibo_dump_valid_(&s_scan_dump))
    {
        return ESP_ERR_INVALID_STATE;
    }
    return poom_nfc_dump_save_mful_named_to_sd(
        &s_scan_dump, MENU_NFC_AMIIBO_DIR, s_amiibo->name, rel_path, sizeof(rel_path));
}

static bool menu_nfc_amiibo_in_subfolder_(void)
{
    return (s_amiibo != NULL) && (strcmp(s_amiibo->dir, MENU_NFC_AMIIBO_DIR) != 0);
}

/* Folders first, then Amiibo, each in name order ignoring case. */
static int menu_nfc_amiibo_entry_cmp_(const void* a, const void* b)
{
    const menu_nfc_amiibo_entry_t* ea = (const menu_nfc_amiibo_entry_t*)a;
    const menu_nfc_amiibo_entry_t* eb = (const menu_nfc_amiibo_entry_t*)b;
    if(ea->folder != eb->folder)
    {
        return ea->folder ? -1 : 1;
    }
    const int cmp = strcasecmp(ea->name, eb->name);
    return (cmp != 0) ? cmp : strcmp(ea->file, eb->file);
}

static bool menu_nfc_amiibo_is_dir_(const char* abs_dir, const struct dirent* ent)
{
    if(ent->d_type == DT_DIR)
    {
        return true;
    }
    if(ent->d_type != DT_UNKNOWN)
    {
        return false;
    }
    char abs_path[MENU_NFC_AMIIBO_PATH_MAX * 2U];
    struct stat st;
    const int n = snprintf(abs_path, sizeof(abs_path), "%s/%s", abs_dir, ent->d_name);
    if((n <= 0) || ((size_t)n >= sizeof(abs_path)))
    {
        return false;
    }
    return (stat(abs_path, &st) == 0) && S_ISDIR(st.st_mode);
}

/**
 * @brief Puts the "Search..." row at the top of the list.
 *
 * The cursor starts on the first entry under it, so UP reaches the row.
 */
static void menu_nfc_amiibo_add_search_row_(void)
{
    menu_nfc_amiibo_entry_t* first;

    if((s_amiibo == NULL) || (s_amiibo->list == NULL) ||
       (s_amiibo->list_count >= MENU_NFC_AMIIBO_LIST_MAX))
    {
        return;
    }
    (void)memmove(&s_amiibo->list[1], &s_amiibo->list[0],
                  (size_t)s_amiibo->list_count * sizeof(s_amiibo->list[0]));
    first = &s_amiibo->list[0];
    (void)memset(first, 0, sizeof(*first));
    (void)snprintf(first->name, sizeof(first->name), "Search...");
    first->search = true;
    s_amiibo->list_count++;
    s_amiibo->list_sel = (s_amiibo->list_count > 1U) ? 1 : 0;
}

/**
 * @brief Case-insensitive "contains" check. '_' counts as a space.
 */
static bool menu_nfc_amiibo_name_matches_(const char* name, const char* query)
{
    const size_t qlen = strlen(query);

    if(qlen == 0U)
    {
        return false;
    }
    for(const char* p = name; *p != '\0'; p++)
    {
        size_t i = 0U;
        while((i < qlen) && (p[i] != '\0'))
        {
            char a = (char)tolower((unsigned char)p[i]);
            char b = (char)tolower((unsigned char)query[i]);
            if(a == '_')
            {
                a = ' ';
            }
            if(b == '_')
            {
                b = ' ';
            }
            if(a != b)
            {
                break;
            }
            i++;
        }
        if(i == qlen)
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief Searches the current folder and the folders inside it.
 *
 * Walks folders one at a time (no recursion) and fills the list with every
 * folder and Amiibo whose name contains the query. Entry paths are relative
 * to the current folder, so opening a result works like opening a list row.
 * Only reads the SD card.
 */
static void menu_nfc_amiibo_search_(void)
{
    typedef struct
    {
        char path[MENU_NFC_AMIIBO_PATH_MAX];    /* relative to dir, "" = dir */
        uint8_t depth;
    } search_dir_t;
    search_dir_t* dirs;
    uint16_t dir_count = 1U;
    char abs_dir[sizeof(SD_CARD_PATH) + (MENU_NFC_AMIIBO_PATH_MAX * 2U)];

    if((s_amiibo == NULL) || (s_amiibo->list == NULL))
    {
        return;
    }
    s_amiibo->list_count = 0U;
    s_amiibo->list_sel = 0;
    s_amiibo->list_scroll = 0;
    s_amiibo->results = true;
    s_amiibo->scroll_started_ms = menu_nfc_now_ms_();

    dirs = (search_dir_t*)heap_caps_calloc(MENU_NFC_AMIIBO_SEARCH_DIRS_MAX, sizeof(search_dir_t),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(dirs != NULL)
    {
        for(uint16_t d = 0U; d < dir_count; d++)
        {
            DIR* dir;
            struct dirent* ent;
            const search_dir_t* cur = &dirs[d];
            int n = snprintf(abs_dir, sizeof(abs_dir), "%s%s%s%s", SD_CARD_PATH, s_amiibo->dir,
                             (cur->path[0] != '\0') ? "/" : "", cur->path);

            if((n <= 0) || ((size_t)n >= sizeof(abs_dir)))
            {
                continue;
            }
            dir = opendir(abs_dir);
            if(dir == NULL)
            {
                continue;
            }
            while(((ent = readdir(dir)) != NULL) &&
                  (s_amiibo->list_count < (MENU_NFC_AMIIBO_LIST_MAX - 1U)))
            {
                const size_t name_len = strlen(ent->d_name);
                menu_nfc_amiibo_entry_t* entry = &s_amiibo->list[s_amiibo->list_count];
                char child[MENU_NFC_AMIIBO_PATH_MAX];
                char shown[sizeof(entry->name)];
                bool folder;

                if(ent->d_name[0] == '.')
                {
                    continue;
                }
                n = snprintf(child, sizeof(child), "%s%s%s", cur->path,
                             (cur->path[0] != '\0') ? "/" : "", ent->d_name);
                if((n <= 0) || ((size_t)n >= sizeof(child)))
                {
                    continue;
                }
                folder = menu_nfc_amiibo_is_dir_(abs_dir, ent);
                if(!folder && ((name_len < 5U) || !menu_nfc_path_has_ext_(ent->d_name, ".nfc")))
                {
                    continue;
                }
                {
                    const size_t len = folder ? name_len : (name_len - 4U);
                    const size_t copy_len = (len < (sizeof(shown) - 1U)) ? len : (sizeof(shown) - 1U);
                    (void)memcpy(shown, ent->d_name, copy_len);
                    shown[copy_len] = '\0';
                }
                if(!folder)
                {
                    for(char* c = shown; *c != '\0'; c++)
                    {
                        if(*c == '_')
                        {
                            *c = ' ';
                        }
                    }
                }
                if(menu_nfc_amiibo_name_matches_(shown, s_amiibo->query))
                {
                    (void)memset(entry, 0, sizeof(*entry));
                    (void)memcpy(entry->name, shown, strlen(shown) + 1U);
                    (void)memcpy(entry->file, child, (size_t)n + 1U);
                    entry->folder = folder;
                    s_amiibo->list_count++;
                }
                if(folder && (cur->depth < MENU_NFC_AMIIBO_SEARCH_DEPTH) &&
                   (dir_count < MENU_NFC_AMIIBO_SEARCH_DIRS_MAX))
                {
                    (void)memcpy(dirs[dir_count].path, child, (size_t)n + 1U);
                    dirs[dir_count].depth = (uint8_t)(cur->depth + 1U);
                    dir_count++;
                }
            }
            (void)closedir(dir);
        }
        heap_caps_free(dirs);
    }
    if(s_amiibo->list_count > 1U)
    {
        qsort(s_amiibo->list, s_amiibo->list_count, sizeof(s_amiibo->list[0]),
              menu_nfc_amiibo_entry_cmp_);
    }
    menu_nfc_amiibo_add_search_row_();
}

/**
 * @brief Lists the folders and .nfc files in the current Amiibo folder.
 *
 * Only reads the SD card. @p select_file, when given, picks the entry with
 * that SD name (used to land back on a folder after going up).
 */
static void menu_nfc_amiibo_load_files_(const char* select_file)
{
    DIR* dir;
    struct dirent* ent;
    char abs_dir[sizeof(SD_CARD_PATH) + MENU_NFC_AMIIBO_PATH_MAX];

    if(s_amiibo == NULL)
    {
        return;
    }
    if(s_amiibo->dir[0] == '\0')
    {
        (void)snprintf(s_amiibo->dir, sizeof(s_amiibo->dir), "%s", MENU_NFC_AMIIBO_DIR);
    }
    s_amiibo->list_count = 0U;
    s_amiibo->list_sel = 0;
    s_amiibo->list_scroll = 0;
    s_amiibo->results = false;
    s_amiibo->scroll_started_ms = menu_nfc_now_ms_();
    if(s_amiibo->list == NULL)
    {
        s_amiibo->list = (menu_nfc_amiibo_entry_t*)heap_caps_calloc(
            MENU_NFC_AMIIBO_LIST_MAX, sizeof(menu_nfc_amiibo_entry_t),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if(s_amiibo->list == NULL)
        {
            return;
        }
    }
    if(sd_card_is_not_mounted())
    {
        sd_card_begin();
        if(sd_card_mount() != ESP_OK)
        {
            return;
        }
    }
    (void)snprintf(abs_dir, sizeof(abs_dir), "%s%s", SD_CARD_PATH, s_amiibo->dir);
    dir = opendir(abs_dir);
    if(dir == NULL)
    {
        return;
    }
    /* One slot stays free for the Search row. */
    while(((ent = readdir(dir)) != NULL) &&
          (s_amiibo->list_count < (MENU_NFC_AMIIBO_LIST_MAX - 1U)))
    {
        const size_t name_len = strlen(ent->d_name);
        menu_nfc_amiibo_entry_t* entry = &s_amiibo->list[s_amiibo->list_count];
        bool folder;

        if((ent->d_name[0] == '.') || (name_len >= sizeof(entry->file)))
        {
            continue;
        }
        folder = menu_nfc_amiibo_is_dir_(abs_dir, ent);
        if(!folder && ((name_len < 5U) || !menu_nfc_path_has_ext_(ent->d_name, ".nfc")))
        {
            continue;
        }
        (void)memset(entry, 0, sizeof(*entry));
        (void)memcpy(entry->file, ent->d_name, name_len + 1U);
        entry->folder = folder;
        {
            const size_t shown = folder ? name_len : (name_len - 4U);
            const size_t copy_len = (shown < (sizeof(entry->name) - 1U)) ?
                                    shown : (sizeof(entry->name) - 1U);
            (void)memcpy(entry->name, ent->d_name, copy_len);
            entry->name[copy_len] = '\0';
        }
        if(!folder)
        {
            for(char* c = entry->name; *c != '\0'; c++)
            {
                if(*c == '_')
                {
                    *c = ' ';
                }
            }
        }
        s_amiibo->list_count++;
    }
    (void)closedir(dir);
    if(s_amiibo->list_count > 1U)
    {
        qsort(s_amiibo->list, s_amiibo->list_count, sizeof(s_amiibo->list[0]),
              menu_nfc_amiibo_entry_cmp_);
    }
    if(s_amiibo->list_count > 0U)
    {
        menu_nfc_amiibo_add_search_row_();
    }
    if(select_file != NULL)
    {
        for(uint16_t i = 0U; i < s_amiibo->list_count; i++)
        {
            if(s_amiibo->list[i].folder && (strcmp(s_amiibo->list[i].file, select_file) == 0))
            {
                s_amiibo->list_sel = (int16_t)i;
                break;
            }
        }
    }
}

/** Goes up one folder, landing on the folder we came from. */
static void menu_nfc_amiibo_go_up_(void)
{
    char child[MENU_NFC_AMIIBO_PATH_MAX];
    char* slash;

    if(!menu_nfc_amiibo_in_subfolder_())
    {
        return;
    }
    slash = strrchr(s_amiibo->dir, '/');
    if(slash == NULL)
    {
        return;
    }
    (void)snprintf(child, sizeof(child), "%s", slash + 1);
    *slash = '\0';
    menu_nfc_amiibo_load_files_(child);
}

static void menu_nfc_emu_start_mful_image_(const char *rel_path, menu_nfc_state_t fail_return_state);

/** A opens the selected folder, or starts the selected Amiibo. */
/* Left/Right jump a whole screen of rows. The highlight keeps its row on
 * screen and stops at the first or last entry. */
static void menu_nfc_amiibo_page_(bool forward)
{
    const int count = (s_amiibo != NULL) ? (int)s_amiibo->list_count : 0;
    int sel;
    int scroll;
    int max_scroll;

    if(count <= 0)
    {
        return;
    }
    sel = s_amiibo->list_sel;
    scroll = s_amiibo->list_scroll;
    max_scroll = (count > MENU_NFC_AMIIBO_VISIBLE_ROWS) ? (count - MENU_NFC_AMIIBO_VISIBLE_ROWS) : 0;

    if(forward)
    {
        if(scroll >= max_scroll)
        {
            sel = count - 1;
        }
        else
        {
            scroll += MENU_NFC_AMIIBO_VISIBLE_ROWS;
            if(scroll > max_scroll) scroll = max_scroll;
            sel += MENU_NFC_AMIIBO_VISIBLE_ROWS;
            if(sel > (count - 1)) sel = count - 1;
        }
    }
    else
    {
        if(scroll <= 0)
        {
            sel = 0;
        }
        else
        {
            scroll -= MENU_NFC_AMIIBO_VISIBLE_ROWS;
            if(scroll < 0) scroll = 0;
            sel -= MENU_NFC_AMIIBO_VISIBLE_ROWS;
            if(sel < 0) sel = 0;
        }
    }
    if(sel < scroll) sel = scroll;
    if(sel >= (scroll + MENU_NFC_AMIIBO_VISIBLE_ROWS)) sel = scroll + MENU_NFC_AMIIBO_VISIBLE_ROWS - 1;
    if(sel > (count - 1)) sel = count - 1;

    s_amiibo->list_sel = (int16_t)sel;
    s_amiibo->list_scroll = (int16_t)scroll;
    s_amiibo->scroll_started_ms = menu_nfc_now_ms_();
}

static void menu_nfc_cham_send_begin_(uint8_t kind, const char *rel_path,
                                      const char *name, menu_nfc_state_t return_state);

static void menu_nfc_amiibo_open_selected_(void)
{
    char rel_path[MENU_NFC_AMIIBO_PATH_MAX * 2U];
    const menu_nfc_amiibo_entry_t* entry;
    int n;

    if((s_amiibo == NULL) || (s_amiibo->list == NULL) ||
       (s_amiibo->list_sel < 0) || (s_amiibo->list_sel >= (int16_t)s_amiibo->list_count))
    {
        return;
    }
    entry = &s_amiibo->list[s_amiibo->list_sel];
    if(entry->search)
    {
        poom_ui_keyboard_init(&s_amiibo->keyboard, s_amiibo->query,
                              sizeof(s_amiibo->query), "SEARCH AMIIBO");
        s_state = MENU_NFC_STATE_AMIIBO_SEARCH_KB;
        return;
    }
    n = snprintf(rel_path, sizeof(rel_path), "%s/%s", s_amiibo->dir, entry->file);
    if(entry->folder)
    {
        if((n <= 0) || ((size_t)n >= sizeof(s_amiibo->dir)))
        {
            menu_nfc_set_info_return_("Folder path", "too long", MENU_NFC_STATE_AMIIBO_LIST);
            return;
        }
        (void)memcpy(s_amiibo->dir, rel_path, (size_t)n + 1U);
        menu_nfc_amiibo_load_files_(NULL);
        return;
    }
    if((n <= 0) ||
       ((strlen(SD_CARD_PATH) + (size_t)n) >= MENU_NFC_AMIIBO_EMU_PATH_MAX))
    {
        menu_nfc_set_info_return_("Path too long", "Shorten names", MENU_NFC_STATE_AMIIBO_LIST);
        return;
    }
    (void)snprintf(s_amiibo->name, sizeof(s_amiibo->name), "%s", entry->name);
    s_amiibo->scroll_started_ms = menu_nfc_now_ms_();
    if(s_cham_send_active)
    {
        /* Chameleon Console SEND: transmit this amiibo over BLE instead of
         * emulating it here. */
        menu_nfc_cham_send_begin_(0U, rel_path, entry->name, MENU_NFC_STATE_AMIIBO_LIST);
        return;
    }
    menu_nfc_emu_start_mful_image_(rel_path, MENU_NFC_STATE_AMIIBO_LIST);
}

typedef struct
{
    FILE* file;
    size_t received;
    uint8_t marker_pos;
    bool marker_found;
    esp_err_t error;
} menu_nfc_amiibo_download_t;

static esp_err_t menu_nfc_amiibo_http_event_(esp_http_client_event_t* event)
{
    static const char marker[] = "\"amiibos\"";
    menu_nfc_amiibo_download_t* download =
        (event != NULL) ? (menu_nfc_amiibo_download_t*)event->user_data : NULL;
    if((download == NULL) || (event->event_id != HTTP_EVENT_ON_DATA) ||
       (event->data_len <= 0))
    {
        return ESP_OK;
    }
    if(s_menu_nfc_scan_cancel_requested || (download->received + (size_t)event->data_len > (4U * 1024U * 1024U)))
    {
        download->error = ESP_ERR_INVALID_STATE;
        return download->error;
    }
    const char* data = (const char*)event->data;
    for(int i = 0; i < event->data_len; i++)
    {
        if(data[i] == marker[download->marker_pos])
        {
            download->marker_pos++;
            if(download->marker_pos == (sizeof(marker) - 1U))
            {
                download->marker_found = true;
                download->marker_pos = 0U;
            }
        }
        else
        {
            download->marker_pos = (data[i] == marker[0]) ? 1U : 0U;
        }
    }
    if(fwrite(event->data, 1U, (size_t)event->data_len, download->file) != (size_t)event->data_len)
    {
        download->error = ESP_FAIL;
        return download->error;
    }
    download->received += (size_t)event->data_len;
    return ESP_OK;
}

static esp_err_t menu_nfc_amiibo_connect_wifi_(void)
{
    typedef struct
    {
        char ssid[33];
        char password[65];
    } wifi_credentials_t;
    wifi_credentials_t* credentials = NULL;
    esp_err_t err;

    if(poom_wifi_ctrl_sta_has_ip())
    {
        return ESP_OK;
    }
    credentials = (wifi_credentials_t*)heap_caps_calloc(
        1U, sizeof(*credentials), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(credentials == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    size_t ssid_len = sizeof(credentials->ssid);
    size_t password_len = sizeof(credentials->password);
    err = poom_secrets_init();
    if(err == ESP_OK)
    {
        err = poom_secrets_get_wifi_ssid(credentials->ssid, &ssid_len);
    }
    if((err != ESP_OK) || (credentials->ssid[0] == '\0'))
    {
        free(credentials);
        return ESP_ERR_NOT_FOUND;
    }
    if(poom_secrets_get_wifi_pass(credentials->password, &password_len) != ESP_OK)
    {
        credentials->password[0] = '\0';
    }
    (void)poom_wifi_ctrl_register_cb(NULL, NULL);
    err = poom_wifi_ctrl_sta_connect(
        credentials->ssid, credentials->password[0] != '\0' ? credentials->password : NULL);
    free(credentials);
    if(err != ESP_OK)
    {
        return err;
    }

    const TickType_t started = xTaskGetTickCount();
    while(!poom_wifi_ctrl_sta_has_ip())
    {
        if(s_menu_nfc_scan_cancel_requested ||
           ((xTaskGetTickCount() - started) >= pdMS_TO_TICKS(15000U)))
        {
            return s_menu_nfc_scan_cancel_requested ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(100U));
    }
    return ESP_OK;
}

static esp_err_t menu_nfc_amiibo_sync_catalog_(void)
{
    const char* final_path = SD_CARD_PATH MENU_NFC_AMIIBO_CATALOG_REL;
    const char* part_path = SD_CARD_PATH MENU_NFC_AMIIBO_DIR "/amiibo.json.part";
    const char* backup_path = SD_CARD_PATH MENU_NFC_AMIIBO_DIR "/amiibo.json.bak";
    menu_nfc_amiibo_download_t download = {0};
    esp_http_client_handle_t client = NULL;
    esp_err_t err;
    struct stat st;
    bool had_catalog = false;

    menu_nfc_draw_busy_progress_("AMIIBO", "Connecting WiFi", 1U, 3U);
    err = menu_nfc_amiibo_connect_wifi_();
    if(err != ESP_OK)
    {
        return err;
    }
    menu_nfc_draw_busy_progress_("AMIIBO", "Checking time", 2U, 3U);
    err = poom_game_store_sync_time();
    if(err != ESP_OK)
    {
        return err;
    }
    if(sd_card_is_not_mounted())
    {
        sd_card_begin();
        err = sd_card_mount();
        if(err != ESP_OK)
        {
            return err;
        }
    }
    err = sd_card_create_dir("/nfc");
    if(err == ESP_OK)
    {
        err = sd_card_create_dir(MENU_NFC_AMIIBO_DIR);
    }
    if(err != ESP_OK)
    {
        return err;
    }
    download.file = fopen(part_path, "w");
    if(download.file == NULL)
    {
        return ESP_ERR_FILE_OPEN_FAILED;
    }
    const esp_http_client_config_t config = {
        .url = MENU_NFC_AMIIBO_CATALOG_URL,
        .event_handler = menu_nfc_amiibo_http_event_,
        .user_data = &download,
        .timeout_ms = 30000,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    client = esp_http_client_init(&config);
    if(client == NULL)
    {
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    (void)esp_http_client_set_header(client, "Accept", "application/json");
    (void)esp_http_client_set_header(client, "Accept-Encoding", "identity");
    menu_nfc_draw_busy_progress_("AMIIBO", "Downloading", 3U, 3U);
    err = esp_http_client_perform(client);
    if(download.error != ESP_OK)
    {
        err = download.error;
    }
    if((err == ESP_OK) && (esp_http_client_get_status_code(client) != 200))
    {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if((err == ESP_OK) && (!download.marker_found || (download.received < 32U)))
    {
        err = ESP_ERR_INVALID_RESPONSE;
    }

cleanup:
    if(client != NULL)
    {
        (void)esp_http_client_cleanup(client);
    }
    if(download.file != NULL)
    {
        if(fclose(download.file) != 0 && err == ESP_OK)
        {
            err = ESP_FAIL;
        }
    }
    if(err != ESP_OK)
    {
        (void)unlink(part_path);
        return err;
    }

    had_catalog = stat(final_path, &st) == 0;
    (void)unlink(backup_path);
    if(had_catalog && (rename(final_path, backup_path) != 0))
    {
        (void)unlink(part_path);
        return ESP_FAIL;
    }
    if(rename(part_path, final_path) != 0)
    {
        if(had_catalog)
        {
            (void)rename(backup_path, final_path);
        }
        (void)unlink(part_path);
        return ESP_FAIL;
    }
    (void)unlink(backup_path);
    return ESP_OK;
}

static void menu_nfc_run_amiibo_scan_(void)
{
    menu_nfc_t2t_read_context_t context = {
        .started_tick = xTaskGetTickCount(),
        .timeout_ticks = pdMS_TO_TICKS(MENU_NFC_T2T_READ_TIMEOUT_MS + MENU_NFC_SCAN_TIMEOUT_MS),
    };
    menu_nfc_draw_busy_progress_("COPY AMIIBO", "Hold near POOM", 0U, 1U);
    (void)memset(&s_scan_dump, 0, sizeof(s_scan_dump));
    const bool ok = poom_nfc_controller_capture_dump_cancelable(
        MENU_NFC_SCAN_TIMEOUT_MS, &s_scan_dump, menu_nfc_t2t_cancel_requested_, &context);
    poom_nfc_controller_stop();

    if(s_menu_nfc_scan_cancel_requested)
    {
        s_menu_nfc_scan_cancel_requested = false;
        s_state = MENU_NFC_STATE_AMIIBO_MENU;
    }
    else if(!ok)
    {
        menu_nfc_set_info_return_("No Amiibo found", "Try again", MENU_NFC_STATE_AMIIBO_MENU);
    }
    else if(!menu_nfc_amiibo_dump_valid_(&s_scan_dump))
    {
        menu_nfc_set_info_return_("Not an Amiibo", "NTAG215 required", MENU_NFC_STATE_AMIIBO_MENU);
    }
    else
    {
        s_scan_dump_valid = true;
        menu_nfc_amiibo_extract_id_(&s_scan_dump, s_amiibo->id_hex);
        if(!menu_nfc_amiibo_catalog_lookup_(s_amiibo->id_hex, s_amiibo->name,
                                            sizeof(s_amiibo->name)))
        {
            s_amiibo->name[0] = '\0';
        }
        s_amiibo->result_sel = 0U;
        s_state = MENU_NFC_STATE_AMIIBO_RESULT;
    }
    menu_nfc_request_redraw_();
}

static void menu_nfc_draw_amiibo_menu_(void)
{
    const char *labels[MENU_NFC_AMIIBO_COUNT] = {
        "COPY AMIIBO",
        "USE AMIIBO",
        "SYNC CATALOG",
    };

    menu_nfc_ui_begin_("AMIIBO");
    const poom_ui_list_t list = {
        .items = labels,
        .count = MENU_NFC_AMIIBO_COUNT,
        .selected = (s_amiibo != NULL) ? s_amiibo->menu_sel : 0U,
        .visible_rows = MENU_NFC_AMIIBO_COUNT,
    };
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_(NULL, "SELECT", "BACK", 0, 1);
}

static void menu_nfc_draw_amiibo_result_(void)
{
    char name_line[22];
    (void)snprintf(name_line, sizeof(name_line), "%.20s",
                   (s_amiibo != NULL && s_amiibo->name[0] != '\0') ?
                   s_amiibo->name :
                   ((s_amiibo != NULL && !s_amiibo->catalog_available) ?
                    "Sync catalog first" : "Unknown Amiibo"));
    menu_nfc_ui_begin_("AMIIBO FOUND");
    poom_ui_text_draw(4, 12, name_line, WHITE);
    poom_ui_text_draw(4, 21, (s_amiibo != NULL) ? s_amiibo->id_hex : "", WHITE);
    poom_ui_text_draw(4, 30, "NTAG215 / AMIIBO", WHITE);
    menu_nfc_ui_finish_(NULL, "OPTIONS", "BACK", 0, 1);
}

static void menu_nfc_draw_amiibo_actions_(void)
{
    static const char *const labels[] = {"SAVE COPY", "SCAN AGAIN"};
    menu_nfc_ui_begin_("AMIIBO");
    const poom_ui_list_t list = {
        .items = labels,
        .count = 2U,
        .selected = (s_amiibo != NULL) ? s_amiibo->result_sel : 0U,
        .visible_rows = 2U,
    };
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_(NULL, "OK", "BACK", 0, 1);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
/* Scroll indicator on the right edge: a solid white rail with a dark node that
 * marks how far through a longer list the window sits. Call it last, after the
 * rows and their highlights: the white rail is drawn solid so it paints over the
 * selected row's full-width inversion, and the black node then always reads as a
 * dark marker on the light rail, whichever row is highlighted. */

static void menu_nfc_draw_main_(void)
{
    const char *labels[MENU_NFC_OPT_COUNT];
    for(size_t i = 0U; i < MENU_NFC_OPT_COUNT; i++)
    {
        labels[i] = menu_nfc_main_option_label_((menu_nfc_opt_t)i);
    }

    menu_nfc_ui_begin_("NFC");
    const poom_ui_list_t list = {
        .items = labels,
        .count = MENU_NFC_OPT_COUNT,
        .selected = s_opt,
        .visible_rows = 5U,
    };
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_("CHOOSE", "SELECT", "EXIT", 0, 1);
}

static void menu_nfc_draw_mifare_menu_(void)
{
    static const char *const labels[] = {"READ CARD", "RESTORE MFC"};
    const poom_ui_list_t list = {
        .items = labels,
        .count = sizeof(labels) / sizeof(labels[0]),
        .selected = s_menu_nfc_mifare_menu_sel,
        .visible_rows = 2U,
    };

    menu_nfc_ui_begin_("MIFARE CLASSIC");
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_(NULL, "SELECT", "BACK", 0, 1);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_nfc_draw_scanning_(void)
{
    menu_nfc_ui_begin_(s_menu_nfc_payment_mode ? "PAYMENT CARD" :
                       (s_menu_nfc_mifare_mode ? "MIFARE CLASSIC" : "NFC"));
    poom_ui_text_draw(38, 27, "SCANNING", WHITE);
    menu_nfc_ui_finish_(NULL, NULL, "BACK", 0, 1);
}

/* NFC reader stand-by screen.  The reference artwork is intentionally drawn
 * with primitives at the native 128x64 resolution: this keeps the screen in
 * flash/code instead of allocating a large scaled bitmap in RAM. */
static void menu_nfc_draw_scan_ready_(void)
{
    menu_nfc_ui_begin_(s_menu_nfc_payment_mode ? "PAYMENT CARD" :
                       (s_menu_nfc_mifare_mode ? "MIFARE CLASSIC" : "NFC READER"));

    /* Keep the shared header/footer. The art is centered in the content area. */
    const unsigned frame =
        (unsigned)(xTaskGetTickCount() / pdMS_TO_TICKS(MENU_NFC_UI_POLL_MS));
    menu_nfc_card_art_draw(36, 10, frame);
    menu_nfc_ui_finish_(NULL, "START", "BACK", 0, 1);
}

/**
 * @brief Draws the footer used by scan result/info views.
 *
 * @param[in] show_up Parameter passed to the helper.
 * @param[in] show_down Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_draw_scan_footer_(bool show_up, bool show_down,
                                       uint8_t page, uint8_t pages)
{
    const bool save_direct =
        (s_scan_meta != NULL) && (s_scan_meta->kind == MENU_NFC_SCAN_KIND_EMV);
    const bool has_scroll = show_up || show_down;
    menu_nfc_ui_finish_(has_scroll ? "SCROLL" : NULL,
                        save_direct ? "SAVE" : "OPTIONS",
                        "BACK", page, pages);
}

static void menu_nfc_draw_scan_scrollbar_(uint8_t scroll, uint8_t total, uint8_t visible)
{
    const int16_t track_x = 123;
    const int16_t track_y = 10;
    const int16_t track_h = 42;
    int16_t thumb_h;
    int16_t thumb_y;
    int16_t travel;

    if((visible == 0U) || (total <= visible))
    {
        return;
    }

    thumb_h = (int16_t)(((int32_t)track_h * visible) / total);
    if(thumb_h < 5)
    {
        thumb_h = 5;
    }
    if(thumb_h > track_h)
    {
        thumb_h = track_h;
    }
    travel = (int16_t)(track_h - thumb_h);
    thumb_y = track_y;
    if(total > visible)
    {
        thumb_y = (int16_t)(track_y +
                            ((int32_t)travel * scroll) / (total - visible));
    }

    poom_arduboy_draw_rect(track_x, track_y, 4, track_h, WHITE);
    poom_arduboy_fill_rect(track_x, thumb_y, 4, thumb_h, WHITE);
}

/**
 * @brief Returns the text representation for the current state.
 *
 * @param[in] dump Parameter passed to the helper.
 * @return const char *
 */
static const char *menu_nfc_scan_mode_str_(const poom_nfc_dump_t *dump)
{
    if((dump != NULL) && (dump->read_mode == POOM_NFC_DUMP_READ_FULL))
    {
        return "DUMP";
    }
    return "ID";
}

/**
 * @brief Returns the UI label used for one scan action.
 *
 * @param[in] action Parameter passed to the helper.
 * @return const char *
 */
static const char* menu_nfc_scan_action_label_(menu_nfc_scan_action_t action)
{
    switch(action)
    {
        case MENU_NFC_SCAN_ACT_CARD_INFO:     return "Card info";
        case MENU_NFC_SCAN_ACT_DETAILS:       return "Details";
        case MENU_NFC_SCAN_ACT_READ_CARD:     return "Unlock";
        case MENU_NFC_SCAN_ACT_READ_AGAIN:    return "Unlock again";
        case MENU_NFC_SCAN_ACT_READ_FULL:     return "Read full";
        case MENU_NFC_SCAN_ACT_SAVE_DUMP:     return "Save dump";
        case MENU_NFC_SCAN_ACT_SAVE_SUMMARY:  return "Save summary";
        case MENU_NFC_SCAN_ACT_SAVE_ID:       return "Save ID";
        case MENU_NFC_SCAN_ACT_EMULATE:       return "Emulate";
        case MENU_NFC_SCAN_ACT_ADVANCED:      return "Advanced";
        case MENU_NFC_SCAN_ACT_SCAN_AGAIN:    return "Scan again";
        default:                              return "";
    }
}

/**
 * @brief Adds common identity lines for the current scan to the info view.
 *
 * @param[in] type_line Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_scan_info_add_identity_(const char* type_line)
{
    char line[MENU_NFC_SCAN_LINE_MAX];

    if(type_line != NULL)
    {
        menu_nfc_scan_info_add_(type_line);
    }

    menu_nfc_scan_info_add_uid_();

    if((s_scan_dump.id.flags & POOM_NFC_CARD_FLAG_ATQA_SET) != 0U)
    {
        (void)snprintf(line,
                       sizeof(line),
                       "ATQA:%02X %02X",
                       (unsigned)s_scan_dump.id.atqa[0],
                       (unsigned)s_scan_dump.id.atqa[1]);
        menu_nfc_scan_info_add_(line);
    }

    if((s_scan_dump.id.flags & POOM_NFC_CARD_FLAG_SAK_SET) != 0U)
    {
        (void)snprintf(line, sizeof(line), "SAK :%02X", (unsigned)s_scan_dump.id.sak);
        menu_nfc_scan_info_add_(line);
    }

    if((s_scan_meta != NULL) && s_scan_meta->profile_valid && (s_scan_meta->profile.ats_len > 0U))
    {
        char ats_hex[17];
        menu_nfc_format_hex_compact_(
            s_scan_meta->profile.ats, s_scan_meta->profile.ats_len, ats_hex, sizeof(ats_hex));
        (void)snprintf(line, sizeof(line), "ATS:%s", ats_hex);
        menu_nfc_scan_info_add_(line);
    }
}

/**
 * @brief Rebuilds the action list for the current scan context.
 *
 * @return void
 */
static void menu_nfc_scan_actions_rebuild_(void)
{
    const bool can_emulate = s_scan_dump_valid && menu_nfc_emu_supported_(&s_scan_dump.id);
    const bool has_dump = s_scan_dump_valid && (s_scan_dump.read_mode == POOM_NFC_DUMP_READ_FULL) && s_scan_dump.read_ok;
    menu_nfc_scan_actions_reset_();
    if(s_scan_meta == NULL)
    {
        return;
    }

    switch(s_scan_meta->kind)
    {
        case MENU_NFC_SCAN_KIND_T2T:
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_CARD_INFO);
            if(has_dump)
            {
                menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SAVE_DUMP);
            }
            else
            {
                menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_READ_FULL);
            }
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SAVE_ID);
            if(can_emulate)
            {
                menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_EMULATE);
            }
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SCAN_AGAIN);
            break;

        case MENU_NFC_SCAN_KIND_MIFARE_BASIC:
            if(s_menu_nfc_mifare_mode)
            {
                menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_READ_CARD);
            }
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_CARD_INFO);
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SAVE_ID);
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SCAN_AGAIN);
            break;

        case MENU_NFC_SCAN_KIND_MIFARE_READ:
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SAVE_DUMP);
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_READ_AGAIN);
            break;

        case MENU_NFC_SCAN_KIND_ISODEP:
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_CARD_INFO);
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SAVE_ID);
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SCAN_AGAIN);
            break;

        case MENU_NFC_SCAN_KIND_EMV:
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SAVE_SUMMARY);
            break;

        case MENU_NFC_SCAN_KIND_GENERIC:
        default:
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_CARD_INFO);
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SAVE_ID);
            if(can_emulate)
            {
                menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_EMULATE);
            }
            menu_nfc_scan_action_add_(MENU_NFC_SCAN_ACT_SCAN_AGAIN);
            break;
    }
}

/**
 * @brief Prepares the Type 2 / NTAG summary and detail view.
 *
 * @return void
 */
static void menu_nfc_prepare_t2t_scan_view_(void)
{
    char uid_compact[22];
    char line[MENU_NFC_SCAN_LINE_MAX];
    char version_hex[24];
    uint16_t user_bytes = 0U;
    uint16_t total_bytes = 0U;
    const bool has_user_bytes = poom_nfc_dump_get_t2t_user_bytes(&s_scan_dump, &user_bytes);
    const bool has_total_bytes = poom_nfc_dump_get_t2t_total_bytes(&s_scan_dump, &total_bytes);

    if(s_scan_meta == NULL)
    {
        return;
    }

    s_scan_meta->kind = MENU_NFC_SCAN_KIND_T2T;
    menu_nfc_line_copy_(menu_nfc_scan_card_short_(&s_scan_dump), s_scan_meta->summary_lines[0]);
    menu_nfc_format_uid_compact_(&s_scan_dump.id, uid_compact, sizeof(uid_compact));
    (void)snprintf(s_scan_meta->summary_lines[1],
                   sizeof(s_scan_meta->summary_lines[1]),
                   "UID:%.17s",
                   uid_compact);

    if(has_user_bytes && has_total_bytes)
    {
        (void)snprintf(s_scan_meta->summary_lines[2],
                       sizeof(s_scan_meta->summary_lines[2]),
                       "N:%s %u/%u",
                       s_scan_ndef_known ? (s_scan_has_ndef ? "Y" : "N") : "U",
                       (unsigned)user_bytes,
                       (unsigned)total_bytes);
    }
    else
    {
        (void)snprintf(s_scan_meta->summary_lines[2],
                       sizeof(s_scan_meta->summary_lines[2]),
                       "Read:%s N:%s",
                       menu_nfc_scan_mode_str_(&s_scan_dump),
                       s_scan_ndef_known ? (s_scan_has_ndef ? "Y" : "N") : "U");
    }

    menu_nfc_scan_info_add_identity_(s_scan_meta->summary_lines[0]);
    (void)snprintf(line,
                   sizeof(line),
                   "Product:%s",
                   poom_nfc_t2t_product_to_str(poom_nfc_dump_guess_t2t_product(&s_scan_dump)));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line, sizeof(line), "Mfr:%s", menu_nfc_mfr_abbr_(&s_scan_dump));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line, sizeof(line), "Read:%s", menu_nfc_scan_mode_str_(&s_scan_dump));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line, sizeof(line), "NDEF:%s", s_scan_ndef_known ? (s_scan_has_ndef ? "YES" : "NO") : "UNK");
    menu_nfc_scan_info_add_(line);
    if(has_user_bytes && has_total_bytes)
    {
        (void)snprintf(line, sizeof(line), "Mem:%u/%u", (unsigned)user_bytes, (unsigned)total_bytes);
        menu_nfc_scan_info_add_(line);
    }
    if(s_scan_dump.has_version_bytes)
    {
        menu_nfc_format_hex_compact_(s_scan_dump.version_bytes,
                                     sizeof(s_scan_dump.version_bytes),
                                     version_hex,
                                     sizeof(version_hex));
        (void)snprintf(line, sizeof(line), "Version:%.20s", version_hex);
        menu_nfc_scan_info_add_(line);
    }
    if(s_scan_dump.pages_total > 0U)
    {
        (void)snprintf(line,
                       sizeof(line),
                       "Pages:%u/%u",
                       (unsigned)s_scan_dump.pages_read,
                       (unsigned)s_scan_dump.pages_total);
        menu_nfc_scan_info_add_(line);
    }
    if((s_scan_dump.read_mode == POOM_NFC_DUMP_READ_FULL) &&
       (s_scan_dump.user_mem_end_page >= s_scan_dump.user_mem_start_page))
    {
        (void)snprintf(line,
                       sizeof(line),
                       "User:%u-%u",
                       (unsigned)s_scan_dump.user_mem_start_page,
                       (unsigned)s_scan_dump.user_mem_end_page);
        menu_nfc_scan_info_add_(line);
    }
    if(s_scan_dump.lock_bytes_page > 0U)
    {
        (void)snprintf(line, sizeof(line), "Lock page:%u", (unsigned)s_scan_dump.lock_bytes_page);
        menu_nfc_scan_info_add_(line);
    }
    if(s_scan_dump.config_start_page > 0U)
    {
        (void)snprintf(line, sizeof(line), "Config page:%u", (unsigned)s_scan_dump.config_start_page);
        menu_nfc_scan_info_add_(line);
    }
    if(s_scan_dump.dynamic_lock_bytes_page > 0U)
    {
        (void)snprintf(line,
                       sizeof(line),
                       "Dyn lock:%u",
                       (unsigned)s_scan_dump.dynamic_lock_bytes_page);
        menu_nfc_scan_info_add_(line);
    }
    if(s_scan_dump.read_mode == POOM_NFC_DUMP_READ_FULL)
    {
        menu_nfc_scan_info_add_(s_scan_dump.has_signature ? "Signature:YES" : "Signature:NO");
    }

    menu_nfc_scan_actions_rebuild_();
}

static bool menu_nfc_read_t2t_full_(void)
{
    poom_nfc_dump_t* captured = (poom_nfc_dump_t*)calloc(1U, sizeof(*captured));
    const poom_nfc_card_id_t expected_id = s_scan_dump.id;
    const menu_nfc_t2t_read_context_t context = {
        .started_tick = xTaskGetTickCount(),
        .timeout_ticks = pdMS_TO_TICKS(MENU_NFC_T2T_READ_TIMEOUT_MS),
    };
    bool ok = false;

    if(captured == NULL)
    {
        return false;
    }

    menu_nfc_draw_busy_progress_("READING TAG", "Hold card near", 1U, 2U);
    ok = poom_nfc_controller_capture_dump_cancelable(
        MENU_NFC_CARD_OPERATION_TIMEOUT_MS,
        captured,
        menu_nfc_t2t_cancel_requested_,
        (void*)&context);
    poom_nfc_controller_stop();

    if(ok && captured->read_ok &&
       (captured->read_mode == POOM_NFC_DUMP_READ_FULL) &&
       poom_nfc_card_id_equal(&expected_id, &captured->id))
    {
        s_scan_dump = *captured;
        s_scan_dump_valid = true;
        s_scan_ndef_known = true;
        s_scan_has_ndef = menu_nfc_dump_has_ndef_(&s_scan_dump);
    }
    else
    {
        ok = false;
    }

    free(captured);
    return ok;
}

/**
 * @brief Prepares the initial MIFARE summary without reading sectors.
 *
 * @param[in] card_type Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_prepare_mifare_basic_scan_view_(nfc_card_type_t card_type)
{
    char uid_compact[22];
    char line[MENU_NFC_SCAN_LINE_MAX];

    if(s_scan_meta == NULL)
    {
        return;
    }

    s_scan_meta->kind = MENU_NFC_SCAN_KIND_MIFARE_BASIC;
    switch(card_type)
    {
        case NFC_CARD_MIFARE_MINI:
            menu_nfc_line_copy_("MIFARE MINI", s_scan_meta->summary_lines[0]);
            break;

        case NFC_CARD_MIFARE_CLASSIC_1K:
            menu_nfc_line_copy_("MIFARE CLASSIC 1K", s_scan_meta->summary_lines[0]);
            break;

        case NFC_CARD_MIFARE_CLASSIC_4K:
            menu_nfc_line_copy_("MIFARE CLASSIC 4K", s_scan_meta->summary_lines[0]);
            break;

        case NFC_CARD_MIFARE_PLUS:
            menu_nfc_line_copy_("MIFARE PLUS", s_scan_meta->summary_lines[0]);
            break;

        default:
            menu_nfc_line_copy_("MIFARE CARD", s_scan_meta->summary_lines[0]);
            break;
    }

    menu_nfc_format_uid_compact_(&s_scan_dump.id, uid_compact, sizeof(uid_compact));
    (void)snprintf(s_scan_meta->summary_lines[1],
                   sizeof(s_scan_meta->summary_lines[1]),
                   "UID:%.17s",
                   uid_compact);
    if(((s_scan_dump.id.flags & POOM_NFC_CARD_FLAG_ATQA_SET) != 0U) &&
       ((s_scan_dump.id.flags & POOM_NFC_CARD_FLAG_SAK_SET) != 0U))
    {
        (void)snprintf(s_scan_meta->summary_lines[2],
                       sizeof(s_scan_meta->summary_lines[2]),
                       "ATQA:%02X%02X S:%02X ID",
                       (unsigned)s_scan_dump.id.atqa[0],
                       (unsigned)s_scan_dump.id.atqa[1],
                       (unsigned)s_scan_dump.id.sak);
    }
    else
    {
        (void)snprintf(s_scan_meta->summary_lines[2],
                       sizeof(s_scan_meta->summary_lines[2]),
                       "Mode:%s",
                       menu_nfc_scan_mode_str_(&s_scan_dump));
    }

    menu_nfc_scan_info_add_identity_(s_scan_meta->summary_lines[0]);
    (void)snprintf(line, sizeof(line), "Type:%s", nfc_ident_card_type_to_str(card_type));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line, sizeof(line), "Mfr:%s", menu_nfc_mfr_abbr_(&s_scan_dump));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line, sizeof(line), "Mode:%s", menu_nfc_scan_mode_str_(&s_scan_dump));
    menu_nfc_scan_info_add_(line);
    menu_nfc_scan_actions_rebuild_();
}

/**
 * @brief Prepares the initial ISO-DEP summary without probing EMV.
 *
 * @return void
 */
static void menu_nfc_prepare_isodep_scan_view_(void)
{
    char uid_compact[22];
    char line[MENU_NFC_SCAN_LINE_MAX];
    const nfc_card_type_t card_type = menu_nfc_scan_type_from_dump_(&s_scan_dump);

    if(s_scan_meta == NULL)
    {
        return;
    }

    s_scan_meta->kind = MENU_NFC_SCAN_KIND_ISODEP;
    menu_nfc_line_copy_("ISO-DEP CARD", s_scan_meta->summary_lines[0]);
    menu_nfc_format_uid_compact_(&s_scan_dump.id, uid_compact, sizeof(uid_compact));
    (void)snprintf(s_scan_meta->summary_lines[1],
                   sizeof(s_scan_meta->summary_lines[1]),
                   "UID:%.17s",
                   uid_compact);
    if((s_scan_meta != NULL) && s_scan_meta->profile_valid && (s_scan_meta->profile.ats_len > 0U) &&
       ((s_scan_dump.id.flags & POOM_NFC_CARD_FLAG_SAK_SET) != 0U))
    {
        (void)snprintf(s_scan_meta->summary_lines[2],
                       sizeof(s_scan_meta->summary_lines[2]),
                       "ATS:Y SAK:%02X",
                       (unsigned)s_scan_dump.id.sak);
    }
    else if((s_scan_meta != NULL) && s_scan_meta->profile_valid && (s_scan_meta->profile.ats_len > 0U))
    {
        menu_nfc_line_copy_("ATS:YES", s_scan_meta->summary_lines[2]);
    }
    else if((s_scan_dump.id.flags & POOM_NFC_CARD_FLAG_SAK_SET) != 0U)
    {
        (void)snprintf(s_scan_meta->summary_lines[2],
                       sizeof(s_scan_meta->summary_lines[2]),
                       "SAK:%02X",
                       (unsigned)s_scan_dump.id.sak);
    }
    else
    {
        menu_nfc_line_copy_("Read:ID", s_scan_meta->summary_lines[2]);
    }

    menu_nfc_scan_info_add_identity_(s_scan_meta->summary_lines[0]);
    (void)snprintf(line, sizeof(line), "Type:%s", nfc_ident_card_type_to_str(card_type));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line, sizeof(line), "Mfr:%s", menu_nfc_mfr_abbr_(&s_scan_dump));
    menu_nfc_scan_info_add_(line);
    menu_nfc_scan_info_add_("Protocol:ISO-DEP");
    menu_nfc_scan_actions_rebuild_();
}

/**
 * @brief Prepares the initial scan view using only basic identification.
 *
 * @param[in] card_type Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_prepare_basic_scan_view_(nfc_card_type_t card_type)
{
    if(poom_mifare_classic_is_supported_card(card_type))
    {
        menu_nfc_prepare_mifare_basic_scan_view_(card_type);
    }
    else if(card_type == NFC_CARD_ULTRALIGHT_OR_NTAG)
    {
        menu_nfc_prepare_t2t_scan_view_();
    }
    else if(menu_nfc_scan_is_isodep_candidate_(&s_scan_dump))
    {
        menu_nfc_prepare_isodep_scan_view_();
    }
    else
    {
        menu_nfc_prepare_generic_scan_view_();
    }
}

/**
 * @brief Internal helper for `menu_nfc_prepare_generic_scan_view`.
 *
 * @return void
 */
static void menu_nfc_prepare_generic_scan_view_(void)
{
    char uid_compact[22];
    char line[MENU_NFC_SCAN_LINE_MAX];
    uint16_t user_bytes = 0U;
    uint16_t total_bytes = 0U;
    const bool has_user_bytes = poom_nfc_dump_get_t2t_user_bytes(&s_scan_dump, &user_bytes);
    const bool has_total_bytes = poom_nfc_dump_get_t2t_total_bytes(&s_scan_dump, &total_bytes);

    if(s_scan_meta == NULL)
    {
        return;
    }

    s_scan_meta->kind = MENU_NFC_SCAN_KIND_GENERIC;
    menu_nfc_format_uid_compact_(&s_scan_dump.id, uid_compact, sizeof(uid_compact));
    (void)snprintf(s_scan_meta->summary_lines[0],
                   sizeof(s_scan_meta->summary_lines[0]),
                   "Type:%s M:%s",
                   menu_nfc_scan_card_short_(&s_scan_dump),
                   menu_nfc_mfr_abbr_(&s_scan_dump));
    (void)snprintf(s_scan_meta->summary_lines[1],
                   sizeof(s_scan_meta->summary_lines[1]),
                   "UID:%.17s",
                   uid_compact);
    if(has_user_bytes && has_total_bytes)
    {
        char summary[24];
        (void)snprintf(summary,
                       sizeof(summary),
                       "R:%s N:%s %u/%u",
                       menu_nfc_scan_mode_str_(&s_scan_dump),
                       s_scan_ndef_known ? (s_scan_has_ndef ? "Y" : "N") : "U",
                       (unsigned)user_bytes,
                       (unsigned)total_bytes);
        (void)strlcpy(s_scan_meta->summary_lines[2], summary,
                      sizeof(s_scan_meta->summary_lines[2]));
    }
    else
    {
        (void)snprintf(s_scan_meta->summary_lines[2],
                       sizeof(s_scan_meta->summary_lines[2]),
                       "Read:%s NDEF:%s",
                       menu_nfc_scan_mode_str_(&s_scan_dump),
                       s_scan_ndef_known ? (s_scan_has_ndef ? "YES" : "NO") : "UNK");
    }

    menu_nfc_scan_info_add_identity_(s_scan_meta->summary_lines[0]);
    (void)snprintf(line,
                   sizeof(line),
                   "Type:%s",
                   nfc_ident_card_type_to_str(menu_nfc_scan_type_from_dump_(&s_scan_dump)));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line, sizeof(line), "Mfr:%s", menu_nfc_mfr_abbr_(&s_scan_dump));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line, sizeof(line), "Read:%s", menu_nfc_scan_mode_str_(&s_scan_dump));
    menu_nfc_scan_info_add_(line);
    menu_nfc_scan_info_add_(s_scan_meta->summary_lines[2]);
    menu_nfc_scan_actions_rebuild_();
}

/**
 * @brief Internal helper for `menu_nfc_prepare_mifare_scan_view`.
 *
 * @param[in] card_type Parameter passed to the helper.
 * @return bool
 */
static void menu_nfc_mifare_key_add_unique_(const uint8_t key[MENU_NFC_MIFARE_KEY_SIZE],
                                            uint8_t keys[MENU_NFC_MIFARE_DISPLAY_KEYS][MENU_NFC_MIFARE_KEY_SIZE],
                                            uint8_t* count)
{
    if((key == NULL) || (keys == NULL) || (count == NULL))
    {
        return;
    }

    for(uint8_t i = 0U; i < *count; i++)
    {
        if(memcmp(keys[i], key, MENU_NFC_MIFARE_KEY_SIZE) == 0)
        {
            return;
        }
    }

    if(*count < MENU_NFC_MIFARE_DISPLAY_KEYS)
    {
        (void)memcpy(keys[*count], key, MENU_NFC_MIFARE_KEY_SIZE);
        (*count)++;
    }
}

static bool menu_nfc_prepare_mifare_scan_view_(nfc_card_type_t card_type)
{
    uint8_t sectors;
    uint8_t found_a = 0U;
    uint8_t found_b = 0U;
    uint8_t unlocked_sectors = 0U;
    uint16_t unlocked_blocks = 0U;
    uint16_t total_blocks = 0U;
    uint8_t unique_a = 0U;
    uint8_t unique_b = 0U;
    uint8_t keys_a[MENU_NFC_MIFARE_DISPLAY_KEYS][MENU_NFC_MIFARE_KEY_SIZE] = {{0}};
    uint8_t keys_b[MENU_NFC_MIFARE_DISPLAY_KEYS][MENU_NFC_MIFARE_KEY_SIZE] = {{0}};
    char line[MENU_NFC_SCAN_LINE_MAX];

    if(s_menu_nfc_scan_cancel_requested || !s_menu_nfc_active ||
       s_menu_nfc_exit_requested)
    {
        return false;
    }

    menu_nfc_draw_busy_progress_("READING MIFARE", "Linking...", 1U, 3U);
    MENU_NFC_TRACE("mifare start type=%s", nfc_ident_card_type_to_str(card_type));

    if(!poom_nfc_controller_connect())
    {
        MENU_NFC_TRACE("mifare connect failed");
        poom_nfc_controller_stop();
        return false;
    }

    if(s_menu_nfc_scan_cancel_requested || !s_menu_nfc_active ||
       s_menu_nfc_exit_requested)
    {
        poom_nfc_controller_stop();
        return false;
    }

    if(!poom_mifare_classic_bind_card(s_scan_dump.id.uid, s_scan_dump.id.uid_len, card_type))
    {
        MENU_NFC_TRACE("mifare bind failed");
        poom_nfc_controller_stop();
        return false;
    }

    menu_nfc_draw_busy_progress_("READING MIFARE", "Unlocking keys...", 2U, 3U);
    (void)poom_mifare_classic_discover_default_keys_cancelable(
        true, menu_nfc_mifare_cancel_requested_, NULL);
    if(s_menu_nfc_scan_cancel_requested || !s_menu_nfc_active ||
       s_menu_nfc_exit_requested)
    {
        poom_nfc_controller_stop();
        return false;
    }
    sectors = poom_mifare_classic_get_sector_count();
    for(uint8_t s = 0U; s < sectors; s++)
    {
        uint8_t key[6];
        bool has_key = false;
        if(poom_mifare_classic_get_sector_key(s, POOM_MIFARE_KEY_A, key))
        {
            found_a++;
            has_key = true;
            menu_nfc_mifare_key_add_unique_(key, keys_a, &unique_a);
        }
        if(poom_mifare_classic_get_sector_key(s, POOM_MIFARE_KEY_B, key))
        {
            found_b++;
            has_key = true;
            menu_nfc_mifare_key_add_unique_(key, keys_b, &unique_b);
        }
        if(has_key)
        {
            unlocked_sectors++;
        }
    }
    total_blocks = (uint16_t)(poom_mifare_classic_get_max_block() + 1U);
    menu_nfc_draw_busy_progress_("READING MIFARE", "Counting blocks...", 3U, 3U);
    for(uint16_t block = 0U; block < total_blocks; block++)
    {
        const int sector = poom_mifare_classic_sector_for_block((uint8_t)block);
        uint8_t key[MENU_NFC_MIFARE_KEY_SIZE];
        if((sector >= 0) &&
           (poom_mifare_classic_get_sector_key((uint8_t)sector, POOM_MIFARE_KEY_A, key) ||
            poom_mifare_classic_get_sector_key((uint8_t)sector, POOM_MIFARE_KEY_B, key)))
        {
            unlocked_blocks++;
        }
    }
    MENU_NFC_TRACE(
        "mifare keys keyA=%u/%u keyB=%u/%u unlocked=%u/%u",
        (unsigned)found_a,
        (unsigned)sectors,
        (unsigned)found_b,
        (unsigned)sectors,
        (unsigned)unlocked_sectors,
        (unsigned)sectors);
    poom_nfc_controller_stop();

    if(s_scan_meta == NULL)
    {
        return false;
    }

    s_scan_meta->kind = MENU_NFC_SCAN_KIND_MIFARE_READ;
    menu_nfc_line_copy_(
        (unlocked_sectors == sectors) ? "MIFARE READY" : "MIFARE PARTIAL", s_scan_meta->summary_lines[0]);
    (void)snprintf(
        s_scan_meta->summary_lines[1],
        sizeof(s_scan_meta->summary_lines[1]),
        "Unlock:%u/%u sec",
        (unsigned)unlocked_sectors,
        (unsigned)sectors);
    (void)snprintf(
        s_scan_meta->summary_lines[2],
        sizeof(s_scan_meta->summary_lines[2]),
        "Blocks:%u/%u",
        (unsigned)unlocked_blocks,
        (unsigned)total_blocks);

    menu_nfc_scan_info_add_uid_();
    (void)snprintf(line, sizeof(line), "Card:%s", menu_nfc_scan_card_short_(&s_scan_dump));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line, sizeof(line), "Type:%s", nfc_ident_card_type_to_str(card_type));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line, sizeof(line), "Mfr:%s", menu_nfc_mfr_abbr_(&s_scan_dump));
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line,
                   sizeof(line),
                   "Blocks:%u/%u",
                   (unsigned)unlocked_blocks,
                   (unsigned)total_blocks);
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line,
                   sizeof(line),
                   "Sectors:%u",
                   (unsigned)poom_mifare_classic_get_sector_count());
    menu_nfc_scan_info_add_(line);
    (void)snprintf(line,
                   sizeof(line),
                   "Keys:%uA %uB",
                   (unsigned)found_a,
                   (unsigned)found_b);
    menu_nfc_scan_info_add_(line);
    for(uint8_t i = 0U; i < unique_a; i++)
    {
        (void)snprintf(line,
                       sizeof(line),
                       "KeyA%u:%02X%02X%02X%02X%02X%02X",
                       (unsigned)(i + 1U),
                       (unsigned)keys_a[i][0],
                       (unsigned)keys_a[i][1],
                       (unsigned)keys_a[i][2],
                       (unsigned)keys_a[i][3],
                       (unsigned)keys_a[i][4],
                       (unsigned)keys_a[i][5]);
        menu_nfc_scan_info_add_(line);
    }
    for(uint8_t i = 0U; i < unique_b; i++)
    {
        (void)snprintf(line,
                       sizeof(line),
                       "KeyB%u:%02X%02X%02X%02X%02X%02X",
                       (unsigned)(i + 1U),
                       (unsigned)keys_b[i][0],
                       (unsigned)keys_b[i][1],
                       (unsigned)keys_b[i][2],
                       (unsigned)keys_b[i][3],
                       (unsigned)keys_b[i][4],
                       (unsigned)keys_b[i][5]);
        menu_nfc_scan_info_add_(line);
    }
    if(((s_scan_dump.id.flags & POOM_NFC_CARD_FLAG_ATQA_SET) != 0U) &&
       ((s_scan_dump.id.flags & POOM_NFC_CARD_FLAG_SAK_SET) != 0U))
    {
        (void)snprintf(line,
                       sizeof(line),
                       "ATQA:%02X %02X",
                       (unsigned)s_scan_dump.id.atqa[0],
                       (unsigned)s_scan_dump.id.atqa[1]);
        menu_nfc_scan_info_add_(line);
        (void)snprintf(line, sizeof(line), "SAK :%02X", (unsigned)s_scan_dump.id.sak);
        menu_nfc_scan_info_add_(line);
    }
    menu_nfc_scan_actions_rebuild_();
    return true;
}

static void menu_nfc_emv_add_recent_transaction_lines_(const poom_nfc_emv_card_t* card)
{
    char line[MENU_NFC_SCAN_LINE_MAX];
    const size_t max_recent = 8U;
    size_t first = 0U;

    if((card == NULL) || (card->transaction_count == 0U))
    {
        return;
    }

    if(card->transaction_count > max_recent)
    {
        first = card->transaction_count - max_recent;
    }

    for(size_t i = card->transaction_count; i > first; i--)
    {
        const size_t index = i - 1U;
        const poom_nfc_emv_transaction_t* transaction = &card->transactions[index];

        if(transaction->has_atc)
        {
            (void)snprintf(line, sizeof(line), "TX%u ATC:%u", (unsigned)(index + 1U),
                           (unsigned)transaction->atc);
        }
        else
        {
            (void)snprintf(line, sizeof(line), "TX%u", (unsigned)(index + 1U));
        }
        menu_nfc_scan_info_add_(line);

        if(transaction->has_amount)
        {
            (void)snprintf(line,
                           sizeof(line),
                           "  AMT:%llu",
                           (unsigned long long)transaction->amount);
            menu_nfc_scan_info_add_(line);
        }
        if(transaction->has_date || transaction->has_time)
        {
            (void)snprintf(line,
                           sizeof(line),
                           "  D:%s%02X%02X%02X T:%s%02X%02X%02X",
                           transaction->has_date ? "" : "----",
                           transaction->has_date ? transaction->date[0] : 0U,
                           transaction->has_date ? transaction->date[1] : 0U,
                           transaction->has_date ? transaction->date[2] : 0U,
                           transaction->has_time ? "" : "------",
                           transaction->has_time ? transaction->time[0] : 0U,
                           transaction->has_time ? transaction->time[1] : 0U,
                           transaction->has_time ? transaction->time[2] : 0U);
            menu_nfc_scan_info_add_(line);
        }
        if(transaction->has_country_code || transaction->has_currency_code)
        {
            (void)snprintf(line,
                           sizeof(line),
                           "  CC:%s%04X CY:%s%04X",
                           transaction->has_country_code ? "" : "----",
                           transaction->has_country_code ? transaction->country_code : 0U,
                           transaction->has_currency_code ? "" : "----",
                           transaction->has_currency_code ? transaction->currency_code : 0U);
            menu_nfc_scan_info_add_(line);
        }
    }
}

/**
 * @brief Internal helper for `menu_nfc_prepare_emv_scan_view`.
 *
 * @return bool
 */
static bool menu_nfc_prepare_emv_scan_view_connected_(
    bool allow_direct_aid_fallback,
    const menu_nfc_emv_candidate_t* selected_app)
{
    size_t app_count = 0U;
    bool ppse_ok = false;
    bool aid_select_ok = false;
    menu_nfc_emv_first_app_t first = {0};
    menu_nfc_emv_candidate_t candidates[MENU_NFC_EMV_APP_MAX] = {0};
    menu_nfc_emv_collect_ctx_t collect_ctx = {
        .apps = candidates,
        .capacity = MENU_NFC_EMV_APP_MAX,
        .count = 0U,
    };
    menu_nfc_emv_select_meta_t meta = {0};
    const char* aid_brand = NULL;
    char aid_text[22];
    char name_text[22];
    char label_text[22];
    char title_text[22];
    char line[22];
    char aid_log[22];

    if(s_scan_meta == NULL)
    {
        return false;
    }

    MENU_NFC_TRACE("emv start direct_aid=%s", allow_direct_aid_fallback ? "yes" : "no");
    if(selected_app != NULL)
    {
        first = *selected_app;
        ppse_ok = true;
    }
    else
    {
        uint8_t rapdu[260];
        size_t rapdu_len = 0U;
        poom_iso7816_rapdu_view_t view;

        menu_nfc_draw_busy_progress_("READING EMV", "Selecting PPSE...", 2U, 4U);
        for(uint8_t pass = 0U; pass < MENU_NFC_EMV_PPSE_TRIES; pass++)
        {
            app_count = 0U;
            collect_ctx.count = 0U;
            (void)memset(candidates, 0, sizeof(candidates));
            rapdu_len = 0U;

            MENU_NFC_TRACE("emv ppse try=%u/%u", (unsigned)(pass + 1U), (unsigned)MENU_NFC_EMV_PPSE_TRIES);
            ppse_ok = poom_nfc_emv_select_ppse(rapdu, sizeof(rapdu), &rapdu_len) &&
                      poom_nfc_emv_parse_ppse_apps(
                          rapdu, rapdu_len, menu_nfc_emv_collect_app_cb_, &collect_ctx, &app_count) &&
                      (app_count > 0U) &&
                      (collect_ctx.count > 0U);
            if(ppse_ok)
            {
                menu_nfc_emv_format_aid_(
                    candidates[0].aid, candidates[0].aid_len, aid_log, sizeof(aid_log));
                MENU_NFC_TRACE(
                    "emv ppse ok apps=%u aid=%s label=%s",
                    (unsigned)app_count,
                    aid_log,
                    (candidates[0].label[0] != '\0') ? candidates[0].label : "-");
                break;
            }
            if(poom_iso7816_parse_rapdu(rapdu, rapdu_len, &view))
            {
                MENU_NFC_TRACE(
                    "emv ppse miss sw=%02X%02X apps=%u", (unsigned)view.sw1, (unsigned)view.sw2, (unsigned)app_count);
            }
            else
            {
                MENU_NFC_TRACE("emv ppse miss parse/link");
            }
            if((pass + 1U) < MENU_NFC_EMV_PPSE_TRIES)
            {
                vTaskDelay(pdMS_TO_TICKS(MENU_NFC_EMV_RETRY_DELAY_MS));
            }
        }

        if(ppse_ok && collect_ctx.count > 1U)
        {
            free(s_scan_meta->emv_apps);
            s_scan_meta->emv_apps = (menu_nfc_emv_candidate_t*)calloc(
                collect_ctx.count, sizeof(*s_scan_meta->emv_apps));
            if(s_scan_meta->emv_apps == NULL)
            {
                return false;
            }
            (void)memcpy(s_scan_meta->emv_apps,
                         candidates,
                         collect_ctx.count * sizeof(*s_scan_meta->emv_apps));
            s_scan_meta->emv_app_count = (uint8_t)collect_ctx.count;
            s_scan_meta->emv_app_sel = 0U;
            s_scan_meta->emv_app_scroll = 0U;
            s_state = MENU_NFC_STATE_EMV_APP_SELECT;
            menu_nfc_request_redraw_();
            return true;
        }
        if(ppse_ok)
        {
            first = candidates[0];
        }
    }

    if(ppse_ok)
    {
        uint8_t rapdu[260];
        size_t rapdu_len = 0U;
        poom_iso7816_rapdu_view_t view;

        menu_nfc_draw_busy_progress_("READING EMV", "Selecting app...", 3U, 4U);
        aid_select_ok = poom_nfc_emv_select_aid(first.aid, first.aid_len, rapdu, sizeof(rapdu), &rapdu_len);
        if(aid_select_ok &&
           poom_iso7816_parse_rapdu(rapdu, rapdu_len, &view) &&
           poom_iso7816_status_is_ok(view.sw1, view.sw2))
        {
            menu_nfc_emv_collect_meta_(view.data, view.data_len, &meta);
            menu_nfc_emv_format_aid_(first.aid, first.aid_len, aid_log, sizeof(aid_log));
            MENU_NFC_TRACE("emv select ok aid=%s", aid_log);
        }
        else
        {
            if(poom_iso7816_parse_rapdu(rapdu, rapdu_len, &view))
            {
                MENU_NFC_TRACE("emv select fail sw=%02X%02X", (unsigned)view.sw1, (unsigned)view.sw2);
            }
            else
            {
                MENU_NFC_TRACE("emv select fail parse/link");
            }
        }
    }
    else if(allow_direct_aid_fallback)
    {
        menu_nfc_draw_busy_progress_("READING EMV", "Trying app AIDs...", 3U, 4U);
        if(!menu_nfc_emv_try_direct_aids_(&first, &meta, &aid_select_ok))
        {
            MENU_NFC_TRACE("emv direct aid fallback miss");
            return false;
        }
        menu_nfc_emv_format_aid_(first.aid, first.aid_len, aid_log, sizeof(aid_log));
        MENU_NFC_TRACE("emv direct aid ok aid=%s", aid_log);
    }
    else
    {
        MENU_NFC_TRACE("emv no ppse and no direct aid fallback");
        return false;
    }

    s_scan_meta->emv_data_valid = false;
    if(aid_select_ok)
    {
        menu_nfc_draw_busy_progress_("READING EMV", "Reading records...", 4U, 4U);
        s_scan_meta->emv_data =
            (poom_nfc_emv_card_t*)calloc(1U, sizeof(*s_scan_meta->emv_data));
        if(s_scan_meta->emv_data != NULL)
        {
            s_scan_meta->emv_data_valid = poom_nfc_emv_read_application(
                first.aid, first.aid_len, s_scan_meta->emv_data);
            if(!s_scan_meta->emv_data_valid)
            {
                poom_nfc_emv_card_release(s_scan_meta->emv_data);
                free(s_scan_meta->emv_data);
                s_scan_meta->emv_data = NULL;
            }
        }
        MENU_NFC_TRACE(
            "emv records=%s pan=%u tx=%u",
            (s_scan_meta->emv_data_valid && s_scan_meta->emv_data->read_completed) ?
                "ok" : "partial",
            (unsigned)((s_scan_meta->emv_data != NULL) ? s_scan_meta->emv_data->pan_len : 0U),
            (unsigned)((s_scan_meta->emv_data != NULL) ?
                           s_scan_meta->emv_data->transaction_count :
                           0U));
    }

    name_text[0] = '\0';
    label_text[0] = '\0';
    title_text[0] = '\0';

    s_scan_meta->kind = MENU_NFC_SCAN_KIND_EMV;
    aid_brand = menu_nfc_emv_brand_from_aid_(first.aid, first.aid_len);
    if(s_scan_meta->emv_data_valid && s_scan_meta->emv_data->application_name[0] != '\0')
    {
        menu_nfc_line_copy_(s_scan_meta->emv_data->application_name, name_text);
    }
    else if(meta.name_len > 0U)
    {
        menu_nfc_emv_copy_ascii_(meta.name, meta.name_len, name_text, sizeof(name_text));
    }
    if(s_scan_meta->emv_data_valid && s_scan_meta->emv_data->application_label[0] != '\0')
    {
        menu_nfc_line_copy_(s_scan_meta->emv_data->application_label, label_text);
    }
    else if(meta.label_len > 0U)
    {
        menu_nfc_emv_copy_ascii_(meta.label, meta.label_len, label_text, sizeof(label_text));
    }
    else if(first.label[0] != '\0')
    {
        menu_nfc_line_copy_(first.label, label_text);
    }

    if(aid_brand != NULL)
    {
        (void)snprintf(title_text, sizeof(title_text), "EMV %s", aid_brand);
        menu_nfc_line_copy_(title_text, s_scan_meta->summary_lines[0]);
    }
    else
    {
        menu_nfc_line_copy_("EMV APP", s_scan_meta->summary_lines[0]);
    }

    if(name_text[0] != '\0')
    {
        menu_nfc_line_copy_(name_text, s_scan_meta->summary_lines[1]);
    }
    else if(label_text[0] != '\0')
    {
        menu_nfc_line_copy_(label_text, s_scan_meta->summary_lines[1]);
    }
    else if(aid_brand != NULL)
    {
        menu_nfc_line_copy_(aid_brand, s_scan_meta->summary_lines[1]);
    }
    else
    {
        menu_nfc_line_copy_("EMV Payment Card", s_scan_meta->summary_lines[1]);
    }
    MENU_NFC_TRACE(
        "emv result title=%s line1=%s brand=%s",
        s_scan_meta->summary_lines[0],
        s_scan_meta->summary_lines[1],
        (aid_brand != NULL) ? aid_brand : "-");
    menu_nfc_emv_format_aid_(first.aid, first.aid_len, aid_text, sizeof(aid_text));
    if((label_text[0] != '\0') && (strcmp(label_text, s_scan_meta->summary_lines[1]) != 0))
    {
        menu_nfc_line_copy_(label_text, s_scan_meta->summary_lines[2]);
    }
    else
    {
        menu_nfc_line_copy_(aid_text, s_scan_meta->summary_lines[2]);
    }

    if((name_text[0] != '\0') &&
       (strcmp(name_text, s_scan_meta->summary_lines[1]) != 0) &&
       (strcmp(name_text, s_scan_meta->summary_lines[2]) != 0))
    {
        (void)snprintf(line, sizeof(line), "Name:%.16s", name_text);
        menu_nfc_scan_info_add_(line);
    }
    if((label_text[0] != '\0') &&
       (strcmp(label_text, s_scan_meta->summary_lines[1]) != 0) &&
       (strcmp(label_text, s_scan_meta->summary_lines[2]) != 0))
    {
        (void)snprintf(line, sizeof(line), "Label:%.15s", label_text);
        menu_nfc_scan_info_add_(line);
    }
    if((aid_brand != NULL) &&
       (strcmp(aid_brand, s_scan_meta->summary_lines[1]) != 0) &&
       (strstr(s_scan_meta->summary_lines[0], aid_brand) == NULL))
    {
        (void)snprintf(line, sizeof(line), "Brand:%s", aid_brand);
        menu_nfc_scan_info_add_(line);
    }
    if(strcmp(aid_text, s_scan_meta->summary_lines[2]) != 0)
    {
        (void)snprintf(line, sizeof(line), "AID :%.16s", aid_text);
        menu_nfc_scan_info_add_(line);
    }
    if(meta.has_priority || first.has_priority)
    {
        const uint8_t priority = meta.has_priority ? meta.priority : first.priority;
        (void)snprintf(line, sizeof(line), "Prio:%u", (unsigned)priority);
        menu_nfc_scan_info_add_(line);
    }
    if(meta.langs_len > 0U)
    {
        char langs[16];
        menu_nfc_emv_format_langs_(meta.langs, meta.langs_len, langs, sizeof(langs));
        (void)snprintf(line, sizeof(line), "Lang:%s", langs);
        menu_nfc_scan_info_add_(line);
    }
    if(s_scan_meta->emv_data_valid)
    {
        const poom_nfc_emv_card_t* card = s_scan_meta->emv_data;
        (void)snprintf(line, sizeof(line), "Scheme:%s", poom_nfc_emv_scheme_str(card->scheme));
        menu_nfc_scan_info_add_(line);
        if(card->transaction_count > 0U)
        {
            (void)snprintf(line, sizeof(line), "Tx log:%u", (unsigned)card->transaction_count);
            menu_nfc_scan_info_add_(line);
            menu_nfc_emv_add_recent_transaction_lines_(card);
        }
        if(card->scheme == POOM_NFC_EMV_SCHEME_VISA)
        {
            menu_nfc_scan_info_add_("Kernel:K3 expected");
        }
        else if(card->scheme == POOM_NFC_EMV_SCHEME_MASTERCARD)
        {
            menu_nfc_scan_info_add_("Kernel:K2 expected");
        }
        else if(card->scheme == POOM_NFC_EMV_SCHEME_AMEX)
        {
            menu_nfc_scan_info_add_("Kernel:K4 expected");
        }
        else if(card->scheme == POOM_NFC_EMV_SCHEME_JCB)
        {
            menu_nfc_scan_info_add_("Kernel:K5 expected");
        }
        else if(card->scheme == POOM_NFC_EMV_SCHEME_DISCOVER)
        {
            menu_nfc_scan_info_add_("Kernel:K6 expected");
        }
        else if(card->scheme == POOM_NFC_EMV_SCHEME_UNIONPAY)
        {
            menu_nfc_scan_info_add_("Kernel:K7 expected");
        }
        else
        {
            menu_nfc_scan_info_add_("Kernel:not inferred");
        }
        if(card->has_aip)
        {
            (void)snprintf(line, sizeof(line), "AIP:%02X %02X", card->aip[0], card->aip[1]);
            menu_nfc_scan_info_add_(line);
            (void)snprintf(line, sizeof(line), " AIP:");
            poom_nfc_emv_format_aip(card, &line[5], sizeof(line) - 5U);
            if(line[5] != '\0')
            {
                menu_nfc_scan_info_add_(line);
            }
        }
        if(card->gpo_succeeded)
        {
            menu_nfc_scan_info_add_(card->afl_present ? "Data:AFL records" :
                                                        "Data:GPO inline");
        }
        if(card->pan_len >= 4U)
        {
            menu_nfc_emv_format_masked_pan_(card, line, sizeof(line));
            menu_nfc_scan_info_add_(line);
        }
        if(card->cardholder_name[0] != '\0')
        {
            (void)snprintf(line, sizeof(line), "Holder:%.14s", card->cardholder_name);
            menu_nfc_scan_info_add_(line);
        }
        if(card->has_expiration_date)
        {
            (void)snprintf(line,
                           sizeof(line),
                           "Exp:%02X/%02X",
                           card->expiration_date[0],
                           card->expiration_date[1]);
            menu_nfc_scan_info_add_(line);
        }
        if(card->has_pan_sequence_number)
        {
            (void)snprintf(line, sizeof(line), "PAN seq:%u", (unsigned)card->pan_sequence_number);
            menu_nfc_scan_info_add_(line);
        }
        if(card->has_service_code)
        {
            (void)snprintf(line, sizeof(line), "Service:%03u", (unsigned)card->service_code);
            menu_nfc_scan_info_add_(line);
        }
        if(card->has_cryptogram_information_data)
        {
            (void)snprintf(line,
                           sizeof(line),
                           "CID:%02X %s",
                           card->cryptogram_information_data,
                           poom_nfc_emv_cryptogram_type_str(card->cryptogram_information_data));
            menu_nfc_scan_info_add_(line);
        }
        if(card->has_offline_spending_amount)
        {
            (void)snprintf(line,
                           sizeof(line),
                           "Visa AOSA:%llu",
                           (unsigned long long)card->offline_spending_amount);
            menu_nfc_scan_info_add_(line);
        }
        if(card->issuer_application_data_len > 0U)
        {
            char hex[17];
            const size_t shown = (card->issuer_application_data_len < 8U) ?
                                     card->issuer_application_data_len : 8U;
            menu_nfc_format_hex_compact_(card->issuer_application_data, shown, hex, sizeof(hex));
            (void)snprintf(line, sizeof(line), "IAD:%s", hex);
            menu_nfc_scan_info_add_(line);
        }
        if(card->application_cryptogram_len > 0U)
        {
            char hex[17];
            menu_nfc_format_hex_compact_(card->application_cryptogram,
                                         card->application_cryptogram_len,
                                         hex,
                                         sizeof(hex));
            (void)snprintf(line, sizeof(line), "AC:%s", hex);
            menu_nfc_scan_info_add_(line);
        }
        if(card->card_transaction_qualifiers_len > 0U)
        {
            char hex[9];
            menu_nfc_format_hex_compact_(card->card_transaction_qualifiers,
                                         card->card_transaction_qualifiers_len,
                                         hex,
                                         sizeof(hex));
            (void)snprintf(line, sizeof(line), "CTQ:%s", hex);
            menu_nfc_scan_info_add_(line);
        }
        if(card->form_factor_indicator_len > 0U)
        {
            char hex[17];
            const size_t shown = (card->form_factor_indicator_len < 8U) ?
                                     card->form_factor_indicator_len : 8U;
            menu_nfc_format_hex_compact_(card->form_factor_indicator, shown, hex, sizeof(hex));
            (void)snprintf(line, sizeof(line), "FFI:%s", hex);
            menu_nfc_scan_info_add_(line);
        }
        if(card->details != NULL)
        {
            const poom_nfc_emv_details_t* details = card->details;
            if(meta.langs_len == 0U && details->language_preferences_len > 0U)
            {
                char langs[12];
                menu_nfc_emv_copy_ascii_(details->language_preferences,
                                         details->language_preferences_len,
                                         langs,
                                         sizeof(langs));
                (void)snprintf(line, sizeof(line), "Lang:%s", langs);
                menu_nfc_scan_info_add_(line);
            }
            if(details->has_application_version_number)
            {
                (void)snprintf(line,
                               sizeof(line),
                               "App version:%04X",
                               details->application_version_number);
                menu_nfc_scan_info_add_(line);
            }
            if(details->has_application_usage_control)
            {
                (void)snprintf(line, sizeof(line), "AUC:");
                poom_nfc_emv_format_auc(card, &line[4], sizeof(line) - 4U);
                if(line[4] != '\0')
                {
                    menu_nfc_scan_info_add_(line);
                }
            }
            if(details->cvm_list_len > 0U)
            {
                (void)snprintf(line, sizeof(line), "CVM:");
                poom_nfc_emv_format_cvm(card, &line[4], sizeof(line) - 4U);
                if(line[4] != '\0')
                {
                    menu_nfc_scan_info_add_(line);
                }
            }
            if(details->cdol1_len > 0U)
            {
                (void)snprintf(line, sizeof(line), "CDOL1:");
                poom_nfc_emv_format_dol(
                    details->cdol1, details->cdol1_len, &line[6], sizeof(line) - 6U);
                menu_nfc_scan_info_add_(line);
            }
            if(details->cdol2_len > 0U)
            {
                (void)snprintf(line, sizeof(line), "CDOL2:");
                poom_nfc_emv_format_dol(
                    details->cdol2, details->cdol2_len, &line[6], sizeof(line) - 6U);
                menu_nfc_scan_info_add_(line);
            }
            if(details->has_issuer_action_code_default ||
               details->has_issuer_action_code_denial ||
               details->has_issuer_action_code_online)
            {
                (void)snprintf(line,
                               sizeof(line),
                               "IAC:%s%s%s",
                               details->has_issuer_action_code_default ? "D" : "-",
                               details->has_issuer_action_code_denial ? "N" : "-",
                               details->has_issuer_action_code_online ? "O" : "-");
                menu_nfc_scan_info_add_(line);
            }
            if(details->has_ca_public_key_index)
            {
                (void)snprintf(line, sizeof(line), "CA key:%02X", details->ca_public_key_index);
                menu_nfc_scan_info_add_(line);
            }
            if(details->issuer_public_key_certificate_len > 0U ||
               details->icc_public_key_certificate_len > 0U)
            {
                (void)snprintf(line,
                               sizeof(line),
                               "Cert:I%u C%u",
                               (unsigned)details->issuer_public_key_certificate_len,
                               (unsigned)details->icc_public_key_certificate_len);
                menu_nfc_scan_info_add_(line);
            }
            if(details->signed_static_application_data_len > 0U ||
               details->signed_dynamic_application_data_len > 0U)
            {
                (void)snprintf(line,
                               sizeof(line),
                               "ODA:S%u D%u",
                               (unsigned)details->signed_static_application_data_len,
                               (unsigned)details->signed_dynamic_application_data_len);
                menu_nfc_scan_info_add_(line);
            }
            if(details->mastercard_application_capabilities_len > 0U)
            {
                (void)snprintf(line,
                               sizeof(line),
                               "MC ACI:%uB",
                               (unsigned)details->mastercard_application_capabilities_len);
                menu_nfc_scan_info_add_(line);
            }
            if(details->mastercard_9f6c_len > 0U)
            {
                (void)snprintf(line,
                               sizeof(line),
                               "MC 9F6C:%uB",
                               (unsigned)details->mastercard_9f6c_len);
                menu_nfc_scan_info_add_(line);
            }
            if(details->mastercard_third_party_data_len > 0U)
            {
                (void)snprintf(line,
                               sizeof(line),
                               "MC TPD:%uB",
                               (unsigned)details->mastercard_third_party_data_len);
                menu_nfc_scan_info_add_(line);
            }
        }
        if(card->has_application_transaction_counter)
        {
            (void)snprintf(
                line, sizeof(line), "ATC:%u", (unsigned)card->application_transaction_counter);
            menu_nfc_scan_info_add_(line);
        }
        if(card->has_last_online_atc)
        {
            (void)snprintf(line, sizeof(line), "Last ATC:%u", (unsigned)card->last_online_atc);
            menu_nfc_scan_info_add_(line);
        }
        if(card->has_pin_try_counter)
        {
            (void)snprintf(line, sizeof(line), "PIN tries:%u", (unsigned)card->pin_try_counter);
            menu_nfc_scan_info_add_(line);
        }
        if(card->fallback_record_sweep_used)
        {
            menu_nfc_scan_info_add_("Records:fallback");
        }
        if(card->details != NULL && card->details->optional_object_count > 0U)
        {
            (void)snprintf(
                line, sizeof(line), "GET DATA:%u", (unsigned)card->details->optional_object_count);
            menu_nfc_scan_info_add_(line);
        }
        if(card->capture != NULL)
        {
            (void)snprintf(line,
                           sizeof(line),
                           "APDU:%u%s",
                           (unsigned)card->capture->exchange_count,
                           card->capture->truncated ? "+" : "");
            menu_nfc_scan_info_add_(line);
        }
        if(card->optional_data_unsupported)
        {
            menu_nfc_scan_info_add_("Optional:unsupported");
        }
    }
    menu_nfc_scan_info_add_(ppse_ok ? "PPSE:OK" : "PPSE:not supported");
    if(s_scan_meta->emv_data_valid)
    {
        (void)snprintf(line,
                       sizeof(line),
                       "EMV:%s",
                       poom_nfc_emv_read_status_str(s_scan_meta->emv_data->read_status));
        menu_nfc_scan_info_add_(line);
    }
    else
    {
        menu_nfc_scan_info_add_(aid_select_ok ? "EMV:partial" : "APP :PPSE only");
    }
    menu_nfc_scan_info_add_("Type:ISO-DEP");
    menu_nfc_scan_actions_rebuild_();
    return true;
}

/**
 * @brief Internal helper for `menu_nfc_prepare_emv_scan_view`.
 *
 * @return bool
 */
static bool menu_nfc_prepare_emv_scan_view_(void)
{
    bool ok;
    nfc_card_type_t card_type;

    menu_nfc_draw_busy_progress_("READING CARD", "Linking...", 1U, 3U);
    if(!poom_nfc_controller_connect())
    {
        MENU_NFC_TRACE("emv wrapper connect failed");
        poom_nfc_controller_stop();
        return false;
    }

    card_type = menu_nfc_scan_type_from_dump_(&s_scan_dump);
    MENU_NFC_TRACE("emv wrapper card_type=%s", nfc_ident_card_type_to_str(card_type));
    ok = menu_nfc_prepare_emv_scan_view_connected_(
        menu_nfc_allow_direct_emv_aid_fallback_(card_type), NULL);
    poom_nfc_controller_stop();
    MENU_NFC_TRACE("emv wrapper result=%s", ok ? "ok" : "fail");
    return ok;
}

static bool menu_nfc_prepare_selected_emv_app_(void)
{
    menu_nfc_emv_candidate_t selected;
    bool ok;

    if(s_scan_meta == NULL || s_scan_meta->emv_apps == NULL ||
       s_scan_meta->emv_app_sel >= s_scan_meta->emv_app_count)
    {
        return false;
    }
    selected = s_scan_meta->emv_apps[s_scan_meta->emv_app_sel];

    menu_nfc_draw_busy_progress_("READING CARD", "Linking...", 1U, 4U);
    if(!poom_nfc_controller_connect())
    {
        poom_nfc_controller_stop();
        return false;
    }

    ok = menu_nfc_prepare_emv_scan_view_connected_(false, &selected);
    poom_nfc_controller_stop();
    if(ok)
    {
        free(s_scan_meta->emv_apps);
        s_scan_meta->emv_apps = NULL;
        s_scan_meta->emv_app_count = 0U;
        s_scan_meta->emv_app_sel = 0U;
        s_scan_meta->emv_app_scroll = 0U;
    }
    return ok;
}

/**
 * @brief Opens the current scan info view from the action menu.
 *
 * @return void
 */
static void menu_nfc_scan_open_info_(void)
{
    if(s_scan_meta == NULL)
    {
        return;
    }

    s_scan_meta->info_scroll = 0U;
    s_state = MENU_NFC_STATE_SCAN_INFO;
    menu_nfc_request_redraw_();
}

/**
 * @brief Returns the primary scan view for the current scan kind.
 *
 * @return menu_nfc_state_t
 */
static menu_nfc_state_t menu_nfc_scan_primary_state_(void)
{
    if(s_scan_meta != NULL)
    {
        if((s_scan_meta->kind == MENU_NFC_SCAN_KIND_MIFARE_READ) ||
           (s_scan_meta->kind == MENU_NFC_SCAN_KIND_ISODEP) ||
           (s_scan_meta->kind == MENU_NFC_SCAN_KIND_EMV))
        {
            return MENU_NFC_STATE_SCAN_INFO;
        }
    }

    return MENU_NFC_STATE_SCAN_RESULT;
}

/**
 * @brief Returns true when the detail view should include summary + info lines.
 *
 * @return bool
 */
static bool menu_nfc_scan_use_combined_info_(void)
{
    return (menu_nfc_scan_primary_state_() == MENU_NFC_STATE_SCAN_INFO) &&
           ((s_scan_meta == NULL) || (s_scan_meta->kind != MENU_NFC_SCAN_KIND_ISODEP));
}

/**
 * @brief Counts non-empty summary lines for the current scan.
 *
 * @return uint8_t
 */
static uint8_t menu_nfc_scan_summary_count_(void)
{
    uint8_t count = 0U;

    if(s_scan_meta == NULL)
    {
        return 0U;
    }

    for(uint8_t i = 0U; i < MENU_NFC_SCAN_SUMMARY_LINES; i++)
    {
        if(s_scan_meta->summary_lines[i][0] != '\0')
        {
            count++;
        }
    }

    return count;
}

/**
 * @brief Returns how many lines are visible in the current info view.
 *
 * @return uint8_t
 */
static uint8_t menu_nfc_scan_total_info_lines_(void)
{
    uint8_t total = 0U;

    if(s_scan_meta == NULL)
    {
        return 0U;
    }

    total = s_scan_meta->info_count;
    if(menu_nfc_scan_use_combined_info_())
    {
        total = (uint8_t)(total + menu_nfc_scan_summary_count_());
    }

    return total;
}

/**
 * @brief Returns one line from the combined scan info view.
 *
 * @param[in] idx Parameter passed to the helper.
 * @return const char*
 */
static const char* menu_nfc_scan_info_line_at_(uint8_t idx)
{
    uint8_t summary_count = 0U;

    if(s_scan_meta == NULL)
    {
        return "";
    }

    if(menu_nfc_scan_use_combined_info_())
    {
        for(uint8_t i = 0U; i < MENU_NFC_SCAN_SUMMARY_LINES; i++)
        {
            if(s_scan_meta->summary_lines[i][0] == '\0')
            {
                continue;
            }
            if(summary_count == idx)
            {
                return s_scan_meta->summary_lines[i];
            }
            summary_count++;
        }
        idx = (uint8_t)(idx - summary_count);
    }

    if(idx < s_scan_meta->info_count)
    {
        return s_scan_meta->info_lines[idx];
    }

    return "";
}

/**
 * @brief Executes one dynamic action for the current scan context.
 *
 * @param[in] action Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_scan_run_action_(menu_nfc_scan_action_t action)
{
    const nfc_card_type_t card_type = menu_nfc_scan_type_from_dump_(&s_scan_dump);

    switch(action)
    {
        case MENU_NFC_SCAN_ACT_CARD_INFO:
        case MENU_NFC_SCAN_ACT_DETAILS:
            menu_nfc_scan_open_info_();
            break;

        case MENU_NFC_SCAN_ACT_READ_CARD:
        case MENU_NFC_SCAN_ACT_READ_AGAIN:
        {
            const bool supported = poom_mifare_classic_is_supported_card(card_type);
            const bool read_ok = supported && menu_nfc_prepare_mifare_scan_view_(card_type);

            s_menu_nfc_mifare_read_active = false;
            if(s_menu_nfc_scan_cancel_requested)
            {
                s_menu_nfc_scan_cancel_requested = false;
                poom_nfc_controller_stop();
                s_state = MENU_NFC_STATE_SCAN_ACTIONS;
                menu_nfc_request_redraw_();
                return;
            }
            if(!read_ok)
            {
                menu_nfc_set_info_return_("Read failed", "Hold card near", MENU_NFC_STATE_SCAN_ACTIONS);
                return;
            }
            s_scan_meta->info_scroll = 0U;
            s_state = menu_nfc_scan_primary_state_();
            menu_nfc_request_redraw_();
            break;
        }

        case MENU_NFC_SCAN_ACT_READ_FULL:
        {
            const bool read_ok = menu_nfc_read_t2t_full_();

            s_menu_nfc_t2t_read_active = false;
            if(s_menu_nfc_scan_cancel_requested)
            {
                s_menu_nfc_scan_cancel_requested = false;
                poom_nfc_controller_stop();
                s_state = MENU_NFC_STATE_SCAN_ACTIONS;
                menu_nfc_request_redraw_();
                return;
            }
            if(!read_ok)
            {
                menu_nfc_set_info_return_("Read failed", "Hold card near", MENU_NFC_STATE_SCAN_ACTIONS);
                return;
            }

            menu_nfc_prepare_t2t_scan_view_();
            s_scan_meta->info_scroll = 0U;
            s_state = menu_nfc_scan_primary_state_();
            menu_nfc_request_redraw_();
            break;
        }

        case MENU_NFC_SCAN_ACT_SAVE_DUMP:
        case MENU_NFC_SCAN_ACT_SAVE_SUMMARY:
            menu_nfc_scan_save_to_sd_();
            break;

        case MENU_NFC_SCAN_ACT_SAVE_ID:
            menu_nfc_scan_save_embedded_();
            break;

        case MENU_NFC_SCAN_ACT_EMULATE:
            menu_nfc_emu_start_id_(&s_scan_dump.id, false, MENU_NFC_STATE_SCAN_ACTIONS);
            break;

        case MENU_NFC_SCAN_ACT_ADVANCED:
            menu_nfc_set_info_return_("Advanced", "Pending", MENU_NFC_STATE_SCAN_ACTIONS);
            break;

        case MENU_NFC_SCAN_ACT_SCAN_AGAIN:
            s_menu_nfc_scan_cancel_requested = false;
            s_state = MENU_NFC_STATE_SCAN_READY;
            menu_nfc_request_redraw_();
            break;

        default:
            break;
    }
}

/**
 * @brief Internal helper for menu_nfc_scan_card_short.
 *
 * @param[in] dump Parameter passed to the helper.
 * @return const char *
 */
static const char *menu_nfc_scan_card_short_(const poom_nfc_dump_t *dump)
{
    if((dump == NULL) || !poom_nfc_card_id_is_valid(&dump->id))
    {
        return "UNKNOWN";
    }

    if((dump->id.type == 0U) || (dump->id.type == 10U))
    {
        if(((dump->id.flags & POOM_NFC_CARD_FLAG_ATQA_SET) != 0U) &&
           ((dump->id.flags & POOM_NFC_CARD_FLAG_SAK_SET) != 0U))
        {
            const uint16_t atqa = ((uint16_t)dump->id.atqa[1] << 8) | (uint16_t)dump->id.atqa[0];
            const nfc_card_type_t detected = nfc_ident_detect_nfca(atqa, dump->id.sak);

            switch(detected)
            {
                case NFC_CARD_ULTRALIGHT_OR_NTAG:
                    return poom_nfc_t2t_product_to_str(poom_nfc_dump_guess_t2t_product(dump));
                case NFC_CARD_MIFARE_MINI:        return "MINI";
                case NFC_CARD_MIFARE_CLASSIC_1K:  return "C1K";
                case NFC_CARD_MIFARE_CLASSIC_4K:  return "C4K";
                case NFC_CARD_MIFARE_PLUS:        return "PLUS";
                case NFC_CARD_MIFARE_DESFIRE:     return "DESFIRE";
                case NFC_CARD_NTAG424DNA:         return "NTAG424";
                case NFC_CARD_JCOP:               return "JCOP";
                case NFC_CARD_JEWEL:              return "JEWEL";
                case NFC_CARD_OTHER:              return "OTHER";
                default:                          return "NFCA";
            }
        }
        return "NFCA";
    }

    return "NFC";
}

/**
 * @brief Internal helper for menu_nfc_mfr_abbr.
 *
 * @param[in] dump Parameter passed to the helper.
 * @return const char *
 */
static const char *menu_nfc_mfr_abbr_(const poom_nfc_dump_t *dump)
{
    if((dump == NULL) || !poom_nfc_card_id_is_valid(&dump->id) || (dump->id.uid_len == 0U))
    {
        return "UNK";
    }

    if(!((dump->id.type == 0U) || (dump->id.type == 10U)))
    {
        return "UNK";
    }

    const char *m = nfc_ident_nfca_manufacturer(dump->id.uid[0]);
    if(m == NULL)
    {
        return "UNK";
    }

    if(strstr(m, "NXP") != NULL) return "NXP";
    if(strstr(m, "STMicro") != NULL) return "ST";
    if(strstr(m, "Infineon") != NULL) return "INF";
    if(strstr(m, "Texas") != NULL) return "TI";
    if(strstr(m, "Sony") != NULL) return "SNY";
    if(strstr(m, "Samsung") != NULL) return "SAM";
    if(strstr(m, "Unknown") != NULL) return "UNK";

    return "UNK";
}

/**
 * @brief Formats internal text for display.
 *
 * @param[in] id Parameter passed to the helper.
 * @param[in] out Parameter passed to the helper.
 * @param[in] out_len Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_format_uid_compact_(const poom_nfc_card_id_t *id, char *out, size_t out_len)
{
    if((out == NULL) || (out_len == 0U))
    {
        return;
    }
    out[0] = '\0';

    if((id == NULL) || !poom_nfc_card_id_is_valid(id) || (id->uid_len == 0U))
    {
        return;
    }

    size_t w = 0U;
    const uint8_t show = (id->uid_len <= 4U) ? id->uid_len : 4U;
    for(uint8_t i = 0U; i < show; i++)
    {
        const char *sep = (i == 0U) ? "" : " ";
        w += (size_t)snprintf(&out[w], (w < out_len) ? (out_len - w) : 0U, "%s%02X", sep, (unsigned)id->uid[i]);
        if(w >= out_len)
        {
            out[out_len - 1U] = '\0';
            return;
        }
    }

    if(id->uid_len > show)
    {
        (void)snprintf(&out[w], (w < out_len) ? (out_len - w) : 0U, "...");
    }
}

/**
 * @brief Internal helper for `menu_nfc_dump_has_ndef`.
 *
 * @param[in] dump Parameter passed to the helper.
 * @return bool
 */
static bool menu_nfc_dump_has_ndef_(const poom_nfc_dump_t *dump)
{
    if((dump == NULL) || (dump->read_mode != POOM_NFC_DUMP_READ_FULL))
    {
        return false;
    }

    const uint16_t start_page = (dump->user_mem_start_page > 0U) ? dump->user_mem_start_page : 4U;
    if(dump->pages_read <= start_page)
    {
        return false;
    }

    for(uint16_t page = start_page; page < dump->pages_read; page++)
    {
        for(uint8_t i = 0U; i < POOM_NFC_DUMP_PAGE_SIZE; i++)
        {
            const uint8_t b = dump->pages[page][i];
            if(b == 0x00U)
            {
                continue;
            }
            return (b == 0x03U);
        }
    }

    return false;
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_nfc_draw_scan_result_(void)
{
    const uint8_t total = menu_nfc_scan_total_info_lines_();

    menu_nfc_ui_begin_(s_menu_nfc_mifare_mode ? "MIFARE CLASSIC" : "NFC");

    if((s_scan_meta == NULL) ||
       ((s_scan_meta->summary_lines[0][0] == '\0') &&
        (!s_scan_dump_valid || !poom_nfc_card_id_is_valid(&s_scan_dump.id))))
    {
        poom_ui_text_draw(28, 27, "NO TAG / INVALID", WHITE);
        menu_nfc_ui_finish_(NULL, NULL, "BACK", 0, 1);
        return;
    }
    for(uint8_t i = 0U; i < MENU_NFC_SCAN_RESULT_VISIBLE_LINES; i++)
    {
        if(i >= total)
        {
            break;
        }
        poom_ui_text_draw(4, (int16_t)(11 + (int16_t)i * 8),
                          menu_nfc_scan_info_line_at_(i), WHITE);
    }

    menu_nfc_draw_scan_scrollbar_(0U, total, MENU_NFC_SCAN_RESULT_VISIBLE_LINES);
    menu_nfc_draw_scan_footer_(false,
                               total > MENU_NFC_SCAN_RESULT_VISIBLE_LINES,
                               0U,
                               1U);
}

/**
 * @brief Draws the scrollable scan info detail view.
 *
 * @return void
 */
static void menu_nfc_draw_scan_info_(void)
{
    uint8_t scroll = 0U;
    uint8_t total = 0U;

    menu_nfc_ui_begin_(s_menu_nfc_mifare_mode ? "MIFARE CLASSIC" : "NFC DETAILS");

    if(s_scan_meta == NULL)
    {
        poom_ui_text_draw(31, 27, "NO SCAN DETAIL", WHITE);
        menu_nfc_ui_finish_(NULL, NULL, "BACK", 0, 1);
        return;
    }

    scroll = s_scan_meta->info_scroll;
    total = menu_nfc_scan_total_info_lines_();

    if(total <= MENU_NFC_SCAN_INFO_VISIBLE_LINES)
    {
        scroll = 0U;
    }
    else if((uint8_t)(scroll + MENU_NFC_SCAN_INFO_VISIBLE_LINES) > total)
    {
        scroll = (uint8_t)(total - MENU_NFC_SCAN_INFO_VISIBLE_LINES);
    }
    s_scan_meta->info_scroll = scroll;

    for(uint8_t row = 0U; row < MENU_NFC_SCAN_INFO_VISIBLE_LINES; row++)
    {
        const uint8_t idx = (uint8_t)(scroll + row);
        if(idx >= total)
        {
            break;
        }

        poom_ui_text_draw(4, (int16_t)(11 + (int16_t)row * 8),
                          menu_nfc_scan_info_line_at_(idx), WHITE);
    }

    menu_nfc_draw_scan_scrollbar_(scroll, total, MENU_NFC_SCAN_INFO_VISIBLE_LINES);
    const uint8_t pages = (total > MENU_NFC_SCAN_INFO_VISIBLE_LINES) ?
                          (uint8_t)(total - MENU_NFC_SCAN_INFO_VISIBLE_LINES + 1U) : 1U;
    menu_nfc_draw_scan_footer_(
        scroll > 0U,
        (uint8_t)(scroll + MENU_NFC_SCAN_INFO_VISIBLE_LINES) < total,
        scroll,
        pages);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_nfc_draw_scan_actions_(void)
{
    const char *labels[MENU_NFC_SCAN_ACTION_MAX];

    if((s_scan_meta == NULL) || (s_scan_meta->action_count == 0U))
    {
        menu_nfc_ui_begin_(s_menu_nfc_mifare_mode ? "MIFARE CLASSIC" : "NFC OPTIONS");
        poom_ui_text_draw(43, 27, "NO ACTIONS", WHITE);
        menu_nfc_ui_finish_(NULL, NULL, "BACK", 0, 1);
        return;
    }

    menu_nfc_scan_actions_adjust_scroll_();
    for(uint8_t i = 0U; i < s_scan_meta->action_count; i++)
    {
        labels[i] = menu_nfc_scan_action_label_(s_scan_meta->actions[i]);
    }

    menu_nfc_ui_begin_(s_menu_nfc_mifare_mode ? "MIFARE CLASSIC" : "NFC OPTIONS");
    const poom_ui_list_t list = {
        .items = labels,
        .count = s_scan_meta->action_count,
        .selected = s_scan_meta->action_sel,
        .visible_rows = 5U,
    };
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_(NULL, "SELECT", "BACK", 0, 1);
}

static void menu_nfc_draw_emv_app_select_(void)
{
    char lines[MENU_NFC_EMV_APP_MAX][22];
    const char *labels[MENU_NFC_EMV_APP_MAX];

    if(s_scan_meta == NULL || s_scan_meta->emv_apps == NULL || s_scan_meta->emv_app_count < 2U)
    {
        menu_nfc_ui_begin_("EMV APPS");
        poom_ui_text_draw(37, 27, "NO APP CHOICES", WHITE);
        menu_nfc_ui_finish_(NULL, NULL, "BACK", 0, 1);
        return;
    }

    for(uint8_t idx = 0U; idx < s_scan_meta->emv_app_count; idx++)
    {
        const char* name;
        const char* brand;
        menu_nfc_emv_candidate_t* candidate;

        candidate = &s_scan_meta->emv_apps[idx];
        brand = menu_nfc_emv_brand_from_aid_(candidate->aid, candidate->aid_len);
        name = (candidate->label[0] != '\0') ? candidate->label :
               ((brand != NULL) ? brand : "EMV APP");
        if(candidate->aid_len >= 2U)
        {
            (void)snprintf(lines[idx],
                           sizeof(lines[idx]),
                           "%.15s %02X%02X",
                           name,
                           candidate->aid[candidate->aid_len - 2U],
                           candidate->aid[candidate->aid_len - 1U]);
        }
        else
        {
            (void)snprintf(lines[idx], sizeof(lines[idx]), "%.21s", name);
        }
        labels[idx] = lines[idx];
    }

    menu_nfc_ui_begin_("EMV APPS");
    const poom_ui_list_t list = {
        .items = labels,
        .count = s_scan_meta->emv_app_count,
        .selected = s_scan_meta->emv_app_sel,
        .visible_rows = 5U,
    };
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_("CHOOSE", "SELECT", "BACK", 0, 1);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_nfc_draw_emulate_source_(void)
{
    static const char *const labels[MENU_NFC_EMU_SRC_COUNT] = {
        "Embedded",
        "SD card .nfc",
        "T4T default",
    };

    menu_nfc_ui_begin_("EMULATE SOURCE");
    const poom_ui_list_t list = {
        .items = labels,
        .count = MENU_NFC_EMU_SRC_COUNT,
        .selected = s_emu_source_sel,
        .visible_rows = MENU_NFC_EMU_SRC_COUNT,
    };
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_(NULL, "SELECT", "BACK", 0, 1);
}

/**
 * @brief Compares internal items for sorting.
 *
 * @param[in] a Parameter passed to the helper.
 * @param[in] b Parameter passed to the helper.
 * @return int
 */
static int menu_nfc_sd_dump_cmp_(const void *a, const void *b)
{
    const menu_nfc_sd_item_t *sa = (const menu_nfc_sd_item_t *)a;
    const menu_nfc_sd_item_t *sb = (const menu_nfc_sd_item_t *)b;
    return strcmp(sa->name, sb->name);
}

/**
 * @brief Internal helper for `menu_nfc_path_has_ext`.
 *
 * @param[in] name Parameter passed to the helper.
 * @param[in] ext Parameter passed to the helper.
 * @return bool
 */
static bool menu_nfc_path_has_ext_(const char *name, const char *ext)
{
    const size_t nlen = (name != NULL) ? strlen(name) : 0U;
    const size_t elen = (ext != NULL) ? strlen(ext) : 0U;
    if((nlen == 0U) || (elen == 0U) || (nlen < elen))
    {
        return false;
    }
    return strcmp(&name[nlen - elen], ext) == 0;
}

/**
 * @brief Internal helper for `menu_nfc_sd_file_has_page_dump`.
 *
 * @param[in] rel_path Parameter passed to the helper.
 * @return bool
 */
static bool menu_nfc_sd_file_has_page_dump_(const char *rel_path)
{
    char abs_path[128];
    char line[160];
    FILE *f = NULL;
    bool has_pages = false;

    if(rel_path == NULL)
    {
        return false;
    }

    (void)snprintf(abs_path, sizeof(abs_path), "%s%s", SD_CARD_PATH, rel_path);
    f = fopen(abs_path, "r");
    if(f == NULL)
    {
        return false;
    }

    while(fgets(line, sizeof(line), f) != NULL)
    {
        const char *p = line;
        while((*p == ' ') || (*p == '\t'))
        {
            p++;
        }

        if(strncmp(p, "Page 0:", 7) == 0)
        {
            has_pages = true;
            break;
        }
    }

    (void)fclose(f);
    return has_pages;
}

static bool menu_nfc_sd_file_is_mfc_dump_(const char* rel_path)
{
    char abs_path[128];
    char line[160];
    FILE* file;
    bool is_classic = false;

    if(rel_path == NULL) return false;
    (void)snprintf(abs_path, sizeof(abs_path), "%s%s", SD_CARD_PATH, rel_path);
    file = fopen(abs_path, "r");
    if(file == NULL) return false;
    while(fgets(line, sizeof(line), file) != NULL)
    {
        if(strstr(line, "Device type: Mifare Classic") != NULL)
        {
            is_classic = true;
            break;
        }
    }
    (void)fclose(file);
    return is_classic;
}

/**
 * @brief Internal helper for `menu_nfc_sd_add_item`.
 *
 * @param[in] name Parameter passed to the helper.
 * @param[in] rel_path Parameter passed to the helper.
 * @param[in] kind Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_sd_add_item_(const char *name, const char *rel_path, menu_nfc_sd_item_kind_t kind)
{
    if((name == NULL) || (rel_path == NULL) || (s_sd_dump_count >= MENU_NFC_SD_MAX_FILES))
    {
        return;
    }

    (void)memset(&s_sd_dump_files[s_sd_dump_count], 0, sizeof(s_sd_dump_files[s_sd_dump_count]));
    (void)strncpy(s_sd_dump_files[s_sd_dump_count].name, name, MENU_NFC_SD_NAME_MAX - 1U);
    (void)strncpy(s_sd_dump_files[s_sd_dump_count].rel_path, rel_path,
                  sizeof(s_sd_dump_files[s_sd_dump_count].rel_path) - 1U);
    s_sd_dump_files[s_sd_dump_count].kind = kind;
    s_sd_dump_count++;
}

/**
 * @brief Loads internal data used by this menu module.
 *
 * @param[in] kind_filter Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_sd_load_items_(menu_nfc_sd_item_kind_t kind_filter)
{
    s_sd_dump_count = 0;
    s_sd_dump_selected = 0;
    s_sd_dump_scroll = 0;

    if(sd_card_is_not_mounted())
    {
        sd_card_begin();
        if(sd_card_mount() != ESP_OK)
        {
            return;
        }
    }

    {
        static const char* const dump_dirs[] = {"/nfc", "/nfc_dumps"};
        char dir_path[96];
        for(size_t dir_idx = 0U; dir_idx < (sizeof(dump_dirs) / sizeof(dump_dirs[0])); dir_idx++)
        {
            const char* dump_dir = dump_dirs[dir_idx];
            const size_t prefix_len = strlen(dump_dir);
            DIR* dir;
            struct dirent* ent;

            (void)snprintf(dir_path, sizeof(dir_path), "%s%s", SD_CARD_PATH, dump_dir);
            dir = opendir(dir_path);
            if(dir == NULL)
            {
                continue;
            }
            while((ent = readdir(dir)) != NULL)
            {
                const char* name;
                size_t name_len;
                char rel_path[96];

                if(ent->d_name[0] == '.')
                    continue;
                name = ent->d_name;
                name_len = strlen(name);
                if(name_len < 4U || !menu_nfc_path_has_ext_(name, ".nfc"))
                    continue;

                if((prefix_len + 1U + name_len + 1U) > sizeof(rel_path))
                    continue;
                (void)memcpy(rel_path, dump_dir, prefix_len);
                rel_path[prefix_len] = '/';
                (void)memcpy(&rel_path[prefix_len + 1U], name, name_len);
                rel_path[prefix_len + 1U + name_len] = '\0';
                if(kind_filter == MENU_NFC_SD_ITEM_MFC_DUMP &&
                   !menu_nfc_sd_file_is_mfc_dump_(rel_path))
                {
                    continue;
                }
                menu_nfc_sd_add_item_(name, rel_path, kind_filter);
            }
            (void)closedir(dir);
        }
    }

    if(s_sd_dump_count > 1)
    {
        qsort(s_sd_dump_files, (size_t)s_sd_dump_count, sizeof(s_sd_dump_files[0]),
              menu_nfc_sd_dump_cmp_);
    }
}

/**
 * @brief Draws USE AMIIBO: folders as [name] first, then Amiibo.
 */
static void menu_nfc_draw_amiibo_list_(void)
{
    char title[MENU_NFC_AMIIBO_TITLE_CHARS + 1U];
    const bool sub = menu_nfc_amiibo_in_subfolder_();
    const int count = (s_amiibo->list != NULL) ? (int)s_amiibo->list_count : 0;
    const char *back = (sub && !s_amiibo->results) ? "UP" : "BACK";

    if(s_amiibo->results)
    {
        (void)snprintf(title, sizeof(title), "FIND:%.*s",
                       (int)(MENU_NFC_AMIIBO_TITLE_CHARS - 5U), s_amiibo->query);
    }
    else if(sub)
    {
        const char* slash = strrchr(s_amiibo->dir, '/');
        (void)snprintf(title, sizeof(title), "%.*s", (int)MENU_NFC_AMIIBO_TITLE_CHARS,
                       (slash != NULL) ? slash + 1 : s_amiibo->dir);
    }
    else
    {
        (void)snprintf(title, sizeof(title), "USE AMIIBO");
    }

    menu_nfc_ui_begin_(title);

    if(count <= 0)
    {
        const char *line0 = sub ? "EMPTY FOLDER" : "NO SAVED AMIIBO";
        const int16_t x = (int16_t)((ARDUBOY_WIDTH - poom_ui_text_width(line0)) / 2);
        poom_ui_text_draw((x > 0) ? x : 0, 27, line0, WHITE);
        menu_nfc_ui_finish_(NULL, NULL, sub ? "UP" : "BACK", 0, 1);
        return;
    }

    int sel = s_amiibo->list_sel;
    int scroll = s_amiibo->list_scroll;
    if(sel < 0) sel = 0;
    if(sel > (count - 1)) sel = count - 1;
    if(sel < scroll) scroll = sel;
    if(sel >= (scroll + MENU_NFC_AMIIBO_VISIBLE_ROWS)) scroll = sel - MENU_NFC_AMIIBO_VISIBLE_ROWS + 1;
    int max_scroll = count - MENU_NFC_AMIIBO_VISIBLE_ROWS;
    if(max_scroll < 0) max_scroll = 0;
    if(scroll < 0) scroll = 0;
    if(scroll > max_scroll) scroll = max_scroll;
    s_amiibo->list_sel = (int16_t)sel;
    s_amiibo->list_scroll = (int16_t)scroll;

    /* Same rows, font and highlight as poom_ui_list_draw(). */
    poom_arduboy_set_text_size(1);
    for(int row = 0; row < MENU_NFC_AMIIBO_VISIBLE_ROWS; row++)
    {
        const int idx = scroll + row;
        if(idx >= count)
        {
            break;
        }
        const menu_nfc_amiibo_entry_t* entry = &s_amiibo->list[idx];
        const int16_t y = (int16_t)(MENU_NFC_AMIIBO_LIST_Y0 + row * MENU_NFC_AMIIBO_ROW_STEP);
        char label[sizeof(entry->name) + 2U];
        char line[22];

        if(entry->folder)
        {
            (void)snprintf(label, sizeof(label), "[%s]", entry->name);
        }
        else if(entry->search && s_amiibo->results)
        {
            (void)snprintf(label, sizeof(label), "Search again...");
        }
        else
        {
            (void)snprintf(label, sizeof(label), "%s", entry->name);
        }
        menu_nfc_format_scrolling_name_(line, sizeof(line), label,
                                        MENU_NFC_AMIIBO_ROW_CHARS, idx == sel);
        poom_arduboy_set_cursor(6, y);
        (void)poom_arduboy_print(line);
        if(idx == sel)
        {
            poom_arduboy_fill_rect(3, (int16_t)(y - 1), 117, MENU_NFC_AMIIBO_ROW_STEP, INVERT);
        }
    }

    if(s_amiibo->results && (count == 1))
    {
        poom_arduboy_set_cursor(6, (int16_t)(MENU_NFC_AMIIBO_LIST_Y0 + MENU_NFC_AMIIBO_ROW_STEP));
        (void)poom_arduboy_print("No matches");
    }

    poom_ui_scrollbar_draw((size_t)scroll, (size_t)MENU_NFC_AMIIBO_VISIBLE_ROWS, (size_t)count);

    menu_nfc_ui_finish_("CHOOSE",
                        s_amiibo->list[sel].search ? "FIND" :
                        (s_amiibo->list[sel].folder ? "OPEN" : "SELECT"),
                        back, 0, 1);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_nfc_draw_emulate_sd_list_(void)
{
    const int count = s_sd_dump_count;
    const bool restore = s_state == MENU_NFC_STATE_RESTORE_SD_LIST;
    const char *labels[MENU_NFC_SD_MAX_FILES];
    char lines[MENU_NFC_SD_MAX_FILES][22];

    if(count <= 0)
    {
        menu_nfc_ui_begin_(s_cham_send_active ? "NFC TAGS" : (restore ? "RESTORE" : "NFC"));
        poom_ui_text_draw((restore || s_cham_send_active) ? 25 : 37, 27,
                          restore ? "NO CLASSIC DUMPS" :
                          (s_cham_send_active ? "NO SAVED TAGS" : "NO SD DUMPS"), WHITE);
        menu_nfc_ui_finish_(NULL, NULL, "BACK", 0, 1);
        return;
    }

    if(s_sd_dump_selected < 0) s_sd_dump_selected = 0;
    if(s_sd_dump_selected > (count - 1)) s_sd_dump_selected = count - 1;

    if(s_sd_dump_selected < s_sd_dump_scroll) s_sd_dump_scroll = s_sd_dump_selected;
    if(s_sd_dump_selected >= (s_sd_dump_scroll + VISIBLE_ROWS)) s_sd_dump_scroll = s_sd_dump_selected - VISIBLE_ROWS + 1;

    int max_scroll = count - VISIBLE_ROWS;
    if(max_scroll < 0) max_scroll = 0;
    if(s_sd_dump_scroll < 0) s_sd_dump_scroll = 0;
    if(s_sd_dump_scroll > max_scroll) s_sd_dump_scroll = max_scroll;

    for(int idx = 0; idx < count; idx++)
    {
        (void)snprintf(lines[idx], sizeof(lines[idx]), "%s%.17s",
                       restore ? "MFC:" : "NFC:", s_sd_dump_files[idx].name);
        labels[idx] = lines[idx];
    }

    menu_nfc_ui_begin_(s_cham_send_active ? "NFC TAGS" : (restore ? "RESTORE" : "NFC SD"));
    const poom_ui_list_t list = {
        .items = labels,
        .count = (size_t)count,
        .selected = (size_t)s_sd_dump_selected,
        .visible_rows = 5U,
    };
    poom_ui_list_draw(&list);
    poom_ui_frame_page(&s_menu_nfc_ui, 0, 1);
    poom_ui_frame_controls_ex(&s_menu_nfc_ui, "CHOOSE", "SELECT", "SEND", "BACK");
    poom_ui_frame_finish(&s_menu_nfc_ui);
    poom_arduboy_display();
}

static void menu_nfc_draw_restore_mode_(void)
{
    static const char *const labels[] = {"DATA ONLY", "FULL + KEYS"};
    menu_nfc_ui_begin_("RESTORE");
    const poom_ui_list_t list = {
        .items = labels,
        .count = 2U,
        .selected = s_restore_write_trailers ? 1U : 0U,
        .visible_rows = 2U,
    };
    poom_ui_list_draw(&list);
    poom_ui_text_draw(4, 36, s_restore_write_trailers ? "WRITES ACCESS BITS" :
                      "SKIPS SECTOR KEYS", WHITE);
    menu_nfc_ui_finish_(NULL, "START", "BACK", 0, 1);
}

/**
 * @brief Adjusts the internal selection or scroll state.
 *
 * @param[in] count Parameter passed to the helper.
 * @return void
 */
static void storage_adjust_scroll_(int count)
{
    if (count <= 0)
    {
        s_store_selected = 0;
        s_store_scroll = 0;
        return;
    }

    if (s_store_selected < 0)
    {
        s_store_selected = 0;
    }
    if (s_store_selected > (count - 1))
    {
        s_store_selected = count - 1;
    }

    if (s_store_selected < s_store_scroll)
    {
        s_store_scroll = s_store_selected;
    }
    if (s_store_selected >= (s_store_scroll + VISIBLE_ROWS))
    {
        s_store_scroll = s_store_selected - VISIBLE_ROWS + 1;
    }

    int max_scroll = count - VISIBLE_ROWS;
    if (max_scroll < 0)
    {
        max_scroll = 0;
    }

    if (s_store_scroll < 0)
    {
        s_store_scroll = 0;
    }
    if (s_store_scroll > max_scroll)
    {
        s_store_scroll = max_scroll;
    }
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_nfc_draw_storage_list_(void)
{
    const int count = (int)s_store_cache.count;
    const char *labels[POOM_NFC_STORE_MAX_CARDS];
    char lines[POOM_NFC_STORE_MAX_CARDS][22];
    storage_adjust_scroll_(count);

    char top[22];
    (void)snprintf(top, sizeof(top), "Cards:%u/%u", (unsigned)s_store_cache.count, (unsigned)POOM_NFC_STORE_MAX_CARDS);
    for (int idx = 0; idx < count; idx++)
    {
        const poom_nfc_card_id_t *id = &s_store_cache.cards[idx];
        char uid[POOM_NFC_CARD_UID_MAX * 2U + 1U];
        menu_nfc_format_uid_hex_(id, uid, sizeof(uid));

        (void)snprintf(lines[idx], sizeof(lines[idx]), "%c:%.18s", menu_nfc_type_char_(id->type), uid);
        labels[idx] = lines[idx];
    }

    menu_nfc_ui_begin_("SAVED CARDS");
    s_menu_nfc_ui.right = top;
    if(count > 0)
    {
        const poom_ui_list_t list = {
            .items = labels,
            .count = (size_t)count,
            .selected = (size_t)s_store_selected,
            .visible_rows = 5U,
        };
        poom_ui_list_draw(&list);
    }
    else
    {
        poom_ui_text_draw(40, 27, "NO SAVED CARDS", WHITE);
    }
    menu_nfc_ui_finish_("NAV", "DELETE", "BACK", 0, 1);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_nfc_draw_emulate_list_(void)
{
    const int count = (int)s_store_cache.count;
    const char *labels[POOM_NFC_STORE_MAX_CARDS];
    char lines[POOM_NFC_STORE_MAX_CARDS][22];
    storage_adjust_scroll_(count);

    for (int idx = 0; idx < count; idx++)
    {
        const poom_nfc_card_id_t *id = &s_store_cache.cards[idx];
        char uid[POOM_NFC_CARD_UID_MAX * 2U + 1U];
        menu_nfc_format_uid_hex_(id, uid, sizeof(uid));

        (void)snprintf(lines[idx], sizeof(lines[idx]), "%c:%.18s", menu_nfc_type_char_(id->type), uid);
        labels[idx] = lines[idx];
    }

    menu_nfc_ui_begin_("EMULATE");
    if(count > 0)
    {
        const poom_ui_list_t list = {
            .items = labels,
            .count = (size_t)count,
            .selected = (size_t)s_store_selected,
            .visible_rows = 5U,
        };
        poom_ui_list_draw(&list);
    }
    else
    {
        poom_ui_text_draw(40, 27, "NO SAVED CARDS", WHITE);
    }
    menu_nfc_ui_finish_("NAV", "START", "BACK", 0, 1);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_nfc_draw_emulate_running_(void)
{
    poom_nfc_emu_cfg_t emu_cfg;
    const char *mode_label = "NFC-A";
    bool is_amiibo = false;

    poom_nfc_emulator_get_config(&emu_cfg);
    if(emu_cfg.mode == POOM_NFC_EMU_MODE_T4T)
    {
        mode_label = "T4T";
    }
    else if(emu_cfg.mode == POOM_NFC_EMU_MODE_MFUL)
    {
        is_amiibo = poom_nfc_emulator_is_amiibo();
        mode_label = is_amiibo ? "AMIIBO" : "MFUL";
    }

    if(is_amiibo && (s_emu_running_return_state == MENU_NFC_STATE_AMIIBO_LIST) &&
       (s_amiibo != NULL))
    {
        char name_line[22];
        menu_nfc_ui_begin_("AMIIBO");
        poom_ui_text_draw(4, 12, "EMULATING", WHITE);
        menu_nfc_format_scrolling_name_(
            name_line, sizeof(name_line), s_amiibo->name, 20U, true);
        poom_ui_text_draw(4, 22, name_line, WHITE);
        poom_ui_text_draw(4, 34, "READY FOR READER", WHITE);
        menu_nfc_ui_finish_(NULL, NULL, "STOP", 0, 1);
        return;
    }

    menu_nfc_ui_begin_("NFC EMULATE");
    char uid[POOM_NFC_CARD_UID_MAX * 2U + 1U];
    uid[0] = '\0';

    if(s_emu_active_id_valid)
    {
        menu_nfc_format_uid_hex_(&s_emu_active_id, uid, sizeof(uid));
    }

    {
        char mode_line[22];
        (void)snprintf(mode_line, sizeof(mode_line), "Emulating %s...", mode_label);
        poom_ui_text_draw(4, 12, mode_line, WHITE);
    }

    if (s_emu_active_id_valid)
    {
        char uid_compact[22];
        menu_nfc_format_uid_compact_(&s_emu_active_id, uid_compact, sizeof(uid_compact));

        char line_uid[22];
        char tmp[64];
        (void)snprintf(tmp, sizeof(tmp), "UID%u:%s", (unsigned)s_emu_active_id.uid_len, uid_compact);
        (void)snprintf(line_uid, sizeof(line_uid), "%.21s", tmp);
        poom_ui_text_draw(2, 22, line_uid, WHITE);
    }
    else
    {
        poom_ui_text_draw(2, 22, "UID:NONE", WHITE);
    }

    if (s_emu_active_id_valid &&
        ((s_emu_active_id.flags & POOM_NFC_CARD_FLAG_ATQA_SET) != 0U) &&
        ((s_emu_active_id.flags & POOM_NFC_CARD_FLAG_SAK_SET) != 0U))
    {
        char line2[22];
        (void)snprintf(line2,
                       sizeof(line2),
                       "ATQA:%02X %02X SAK:%02X",
                       (unsigned)s_emu_active_id.atqa[0],
                       (unsigned)s_emu_active_id.atqa[1],
                       (unsigned)s_emu_active_id.sak);
        poom_ui_text_draw(2, 32, line2, WHITE);
    }
    else
    {
        poom_ui_text_draw(2, 32, "ATQA/SAK: N/A", WHITE);
    }

    menu_nfc_ui_finish_(NULL, NULL, "STOP", 0, 1);
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] title Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_draw_confirm_(const char *title)
{
    menu_nfc_ui_begin_("NFC");
    poom_ui_text_draw(4, 20, title ? title : "CONFIRM", WHITE);
    poom_ui_text_draw(4, 32, s_yes_selected ? "[YES] NO" : "YES [NO]", WHITE);
    menu_nfc_ui_finish_("L/R", "OK", "BACK", 0, 1);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_nfc_draw_info_(void)
{
    menu_nfc_ui_begin_("NFC");
    poom_ui_text_draw(4, 22, s_info_line0, WHITE);
    poom_ui_text_draw(4, 32, s_info_line1, WHITE);
    menu_nfc_ui_finish_(NULL, NULL, "BACK", 0, 1);
}

/**
 * @brief Internal helper for `menu_nfc_set_info_return`.
 *
 * @param[in] l0 Parameter passed to the helper.
 * @param[in] l1 Parameter passed to the helper.
 * @param[in] return_state Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_set_info_return_(const char *l0, const char *l1, menu_nfc_state_t return_state)
{
    (void)snprintf(s_info_line0, sizeof(s_info_line0), "%.21s", l0 ? l0 : "");
    (void)snprintf(s_info_line1, sizeof(s_info_line1), "%.21s", l1 ? l1 : "");
    s_info_return_state = return_state;
    s_info_until_tick = xTaskGetTickCount() + pdMS_TO_TICKS(MENU_NFC_INFO_HOLD_MS);
    s_state = MENU_NFC_STATE_INFO;
    menu_nfc_request_redraw_();
}

/**
 * @brief Internal helper for `menu_nfc_set_info`.
 *
 * @param[in] l0 Parameter passed to the helper.
 * @param[in] l1 Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_set_info_(const char *l0, const char *l1)
{
    menu_nfc_set_info_return_(l0, l1, MENU_NFC_STATE_MAIN);
}

/**
 * @brief Loads internal data used by this menu module.
 *
 * @return void
 */
static void menu_nfc_load_store_cache_(void)
{
    (void)memset(&s_store_cache, 0, sizeof(s_store_cache));
    (void)poom_nfc_store_load(&s_store_cache);
    s_store_selected = 0;
    s_store_scroll = 0;
}

/**
 * @brief Internal helper for `menu_nfc_emu_supported`.
 *
 * @param[in] id Parameter passed to the helper.
 * @return bool
 */
static bool menu_nfc_emu_supported_(const poom_nfc_card_id_t *id)
{
    if (!poom_nfc_card_id_is_valid(id))
    {
        return false;
    }

    if (!((id->type == 0U) || (id->type == 10U)))
    {
        return false;
    }
    if ((id->uid_len != 4U) && (id->uid_len != 7U))
    {
        return false;
    }
    if (((id->flags & POOM_NFC_CARD_FLAG_ATQA_SET) == 0U) || ((id->flags & POOM_NFC_CARD_FLAG_SAK_SET) == 0U))
    {
        return false;
    }

    return true;
}

/**
 * @brief Stops the internal runtime for this menu module.
 *
 * @return void
 */
static void menu_nfc_emu_stop_(void)
{
    poom_nfc_emulator_stop();
    poom_nfc_controller_stop();
    s_emu_active_id_valid = false;
}

/**
 * @brief Internal helper for `menu_nfc_emu_sync_active_id_from_cfg`.
 *
 * @return void
 */
static void menu_nfc_emu_sync_active_id_from_cfg_(void)
{
    poom_nfc_emu_cfg_t cfg;
    (void)memset(&cfg, 0, sizeof(cfg));
    poom_nfc_emulator_get_config(&cfg);

    (void)memset(&s_emu_active_id, 0, sizeof(s_emu_active_id));
    s_emu_active_id.type = 0U;
    s_emu_active_id.uid_len = cfg.uid_len;
    if (s_emu_active_id.uid_len > POOM_NFC_CARD_UID_MAX)
    {
        s_emu_active_id.uid_len = POOM_NFC_CARD_UID_MAX;
    }
    (void)memcpy(s_emu_active_id.uid, cfg.uid, s_emu_active_id.uid_len);

    s_emu_active_id.flags = 0U;
    if (cfg.atqa_set)
    {
        s_emu_active_id.flags |= POOM_NFC_CARD_FLAG_ATQA_SET;
        (void)memcpy(s_emu_active_id.atqa, cfg.atqa, sizeof(s_emu_active_id.atqa));
    }
    if (cfg.sak_set)
    {
        s_emu_active_id.flags |= POOM_NFC_CARD_FLAG_SAK_SET;
        s_emu_active_id.sak = cfg.sak;
    }

    s_emu_active_id_valid = poom_nfc_card_id_is_valid(&s_emu_active_id);
}

/**
 * @brief Starts the internal runtime for this menu module.
 *
 * @param[in] rel_path Parameter passed to the helper.
 * @param[in] fail_return_state Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_emu_start_mful_image_(const char *rel_path, menu_nfc_state_t fail_return_state)
{
    char abs_path[128];

    if(rel_path == NULL)
    {
        return;
    }

    if(poom_nfc_emulator_is_running())
    {
        menu_nfc_emu_stop_();
    }

    (void)snprintf(abs_path, sizeof(abs_path), "%s%s", SD_CARD_PATH, rel_path);

    poom_nfc_emulator_reset_config();
    (void)poom_nfc_emulator_set_mode(POOM_NFC_EMU_MODE_MFUL);

    if(!poom_nfc_emulator_set_mful_image_file(abs_path))
    {
        menu_nfc_set_info_return_("Emu image config", "failed", fail_return_state);
        return;
    }

    if(!poom_nfc_controller_start())
    {
        menu_nfc_set_info_return_("NFC start failed", "", fail_return_state);
        return;
    }

    if(!poom_nfc_emulator_start())
    {
        poom_nfc_controller_stop();
        menu_nfc_set_info_return_("Emu start failed", "", fail_return_state);
        return;
    }

    s_emu_source_sd = true;
    s_emu_running_return_state = fail_return_state;
    menu_nfc_emu_sync_active_id_from_cfg_();
    s_state = MENU_NFC_STATE_EMULATE_RUNNING;
    menu_nfc_request_redraw_();
}

/**
 * @brief Starts the internal runtime for this menu module.
 *
 * @param[in] id Parameter passed to the helper.
 * @param[in] from_sd Parameter passed to the helper.
 * @param[in] fail_return_state Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_emu_start_id_(const poom_nfc_card_id_t *id, bool from_sd, menu_nfc_state_t fail_return_state)
{
    if(id == NULL)
    {
        return;
    }

    if(!menu_nfc_emu_supported_(id))
    {
        if(poom_nfc_card_id_is_valid(id) && ((id->type == 0U) || (id->type == 10U)) &&
           ((id->uid_len == 4U) || (id->uid_len == 7U)) &&
           (((id->flags & POOM_NFC_CARD_FLAG_ATQA_SET) == 0U) || ((id->flags & POOM_NFC_CARD_FLAG_SAK_SET) == 0U)))
        {
            menu_nfc_set_info_return_("Missing ATQA/SAK", "Rescan + Save", fail_return_state);
        }
        else
        {
            menu_nfc_set_info_return_("Unsupported tag", "Use NFC-A 4/7", fail_return_state);
        }
        return;
    }

    if(poom_nfc_emulator_is_running())
    {
        menu_nfc_emu_stop_();
    }

    poom_nfc_emulator_reset_config();
    (void)poom_nfc_emulator_set_mode(POOM_NFC_EMU_MODE_3A);
    if(!poom_nfc_emulator_set_uid(id->uid, id->uid_len))
    {
        menu_nfc_set_info_return_("Emu config err", "UID", fail_return_state);
        return;
    }
    (void)poom_nfc_emulator_set_atqa(id->atqa);
    (void)poom_nfc_emulator_set_sak(id->sak);

    if(!poom_nfc_controller_start())
    {
        menu_nfc_set_info_return_("NFC start failed", "", fail_return_state);
        return;
    }

    if(!poom_nfc_emulator_start())
    {
        poom_nfc_controller_stop();
        menu_nfc_set_info_return_("Emu start failed", "", fail_return_state);
        return;
    }

    s_emu_source_sd = from_sd;
    s_emu_active_id = *id;
    s_emu_active_id_valid = true;
    s_emu_running_return_state = fail_return_state;
    s_state = MENU_NFC_STATE_EMULATE_RUNNING;
    menu_nfc_request_redraw_();
}

/**
 * @brief Starts the internal runtime for this menu module.
 *
 * @param[in] fail_return_state Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_emu_start_t4t_default_(menu_nfc_state_t fail_return_state)
{
    if (poom_nfc_emulator_is_running())
    {
        menu_nfc_emu_stop_();
    }

    poom_nfc_emulator_reset_config();

    if (!poom_nfc_controller_start())
    {
        menu_nfc_set_info_return_("NFC start failed", "", fail_return_state);
        return;
    }

    if (!poom_nfc_emulator_start())
    {
        poom_nfc_controller_stop();
        menu_nfc_set_info_return_("Emu start failed", "", fail_return_state);
        return;
    }

    s_emu_source_sd = false;
    s_emu_running_return_state = MENU_NFC_STATE_EMULATE_SOURCE;
    menu_nfc_emu_sync_active_id_from_cfg_();
    s_state = MENU_NFC_STATE_EMULATE_RUNNING;
    menu_nfc_request_redraw_();
}

/**
 * @brief Starts the internal runtime for this menu module.
 *
 * @return void
 */
static void menu_nfc_emu_start_selected_(void)
{
    if (s_store_cache.count == 0U)
    {
        menu_nfc_set_info_return_("No saved cards", "", MENU_NFC_STATE_EMULATE_LIST);
        return;
    }

    if ((s_store_selected < 0) || (s_store_selected >= (int)s_store_cache.count))
    {
        return;
    }

    const poom_nfc_card_id_t *id = &s_store_cache.cards[s_store_selected];
    menu_nfc_emu_start_id_(id, false, MENU_NFC_STATE_EMULATE_LIST);
}

static void menu_nfc_restore_progress_(uint16_t completed,
                                        uint16_t total,
                                        uint8_t block,
                                        void* user_ctx)
{
    char detail[22];
    (void)user_ctx;
    (void)snprintf(detail, sizeof(detail), "Block %u", (unsigned)block);
    menu_nfc_draw_busy_progress_("RESTORE MFC", detail, completed, total);
}

static void menu_nfc_run_restore_(void)
{
    poom_nfc_dump_t* target;
    poom_mifare_restore_result_t result = {0};
    poom_mifare_restore_status_t status;
    nfc_card_type_t card_type;
    uint16_t target_blocks = 0U;
    char line0[22];
    char line1[22];

    target = (poom_nfc_dump_t*)calloc(1U, sizeof(*target));
    if(target == NULL)
    {
        menu_nfc_set_info_return_("No RAM for restore", "", MENU_NFC_STATE_RESTORE_SD_LIST);
        return;
    }

    menu_nfc_draw_busy_progress_("RESTORE MFC", "Scan target card", 0U, 1U);
    if(!poom_nfc_controller_capture_dump(MENU_NFC_CARD_OPERATION_TIMEOUT_MS, target))
    {
        poom_nfc_controller_stop();
        free(target);
        menu_nfc_set_info_return_("Target not found", "Hold card near", MENU_NFC_STATE_RESTORE_SD_LIST);
        return;
    }
    card_type = menu_nfc_scan_type_from_dump_(target);
    if(!poom_mifare_classic_is_supported_card(card_type))
    {
        poom_nfc_controller_stop();
        free(target);
        menu_nfc_set_info_return_("Not MIFARE Classic", "Wrong target card", MENU_NFC_STATE_RESTORE_SD_LIST);
        return;
    }

    menu_nfc_draw_busy_progress_("RESTORE MFC", "Discovering keys", 0U, 1U);
    if(!poom_nfc_controller_connect() ||
       !poom_mifare_classic_bind_card(target->id.uid, target->id.uid_len, card_type))
    {
        poom_nfc_controller_stop();
        free(target);
        menu_nfc_set_info_return_("Connect failed", "Hold card steady", MENU_NFC_STATE_RESTORE_SD_LIST);
        return;
    }
    target_blocks = (uint16_t)(poom_mifare_classic_get_max_block() + 1U);
    status = poom_mifare_classic_restore_file(
        s_restore_rel_path,
        s_restore_write_trailers,
        &result,
        menu_nfc_restore_progress_,
        NULL);
    poom_nfc_controller_stop();
    free(target);

    printf("  mifare restore: status=%d source=%u compared=%u same=%u written=%u "
           "verified=%u skipped=%u failed=%u trailers=%u block0_diff=%s\r\n",
           (int)status,
           (unsigned)result.source_blocks,
           (unsigned)result.compared,
           (unsigned)result.unchanged,
           (unsigned)result.written,
           (unsigned)result.verified,
           (unsigned)result.skipped,
           (unsigned)result.failed,
           (unsigned)result.trailers_written,
           result.block0_different ? "yes" : "no");

    if(status == POOM_MIFARE_RESTORE_INVALID_FILE)
    {
        menu_nfc_set_info_return_("Invalid Classic dump", "", MENU_NFC_STATE_RESTORE_SD_LIST);
        return;
    }
    if(status == POOM_MIFARE_RESTORE_SIZE_MISMATCH)
    {
        (void)snprintf(line1, sizeof(line1), "File:%u Card:%u",
                       (unsigned)result.source_blocks, (unsigned)target_blocks);
        menu_nfc_set_info_return_("Size mismatch", line1, MENU_NFC_STATE_RESTORE_SD_LIST);
        return;
    }
    if(status == POOM_MIFARE_RESTORE_NO_MEMORY)
    {
        menu_nfc_set_info_return_("No PSRAM for dump", "", MENU_NFC_STATE_RESTORE_SD_LIST);
        return;
    }
    if(status == POOM_MIFARE_RESTORE_NO_CARD)
    {
        menu_nfc_set_info_return_("Card disconnected", "Try again", MENU_NFC_STATE_RESTORE_SD_LIST);
        return;
    }

    (void)snprintf(line0, sizeof(line0), "W%u S%u V%u",
                   (unsigned)result.written,
                   (unsigned)result.unchanged,
                   (unsigned)result.verified);
    (void)snprintf(line1, sizeof(line1), "F%u K%u%s",
                   (unsigned)result.failed,
                   (unsigned)result.skipped,
                   result.block0_different ? " B0" : "");
    menu_nfc_set_info_return_(line0, line1, MENU_NFC_STATE_RESTORE_SD_LIST);
}

/**
 * @brief Internal helper for `menu_nfc_run_scan`.
 *
 * @return void
 */
static void menu_nfc_run_scan_(void)
{
    nfc_card_type_t card_type;
    poom_nfc_profile_t profile;
    bool profile_ok = false;
    const TickType_t scan_started_tick = xTaskGetTickCount();
    const TickType_t scan_timeout_ticks = pdMS_TO_TICKS(MENU_NFC_SCAN_TIMEOUT_MS);

    menu_nfc_draw_scanning_();

    if(!menu_nfc_scan_meta_acquire_())
    {
        menu_nfc_set_info_return_("No RAM for read", "", MENU_NFC_STATE_MAIN);
        return;
    }

    (void)memset(&s_scan_dump, 0, sizeof(s_scan_dump));
    s_scan_dump_valid = false;
    s_scan_has_ndef = false;
    s_scan_ndef_known = false;
    menu_nfc_scan_meta_reset_();
    menu_nfc_scan_actions_reset_();

    /*
     * Keep a lightweight connect-first attempt only to preserve ATS for
     * ISO-DEP cards. Do not probe EMV from the automatic scan path.
     */
    menu_nfc_draw_busy_progress_("READING CARD", "Linking...", 1U, 2U);
    MENU_NFC_TRACE("scan start");
    if(poom_nfc_controller_connect() &&
       poom_reader_get_last_profile(&profile) &&
       (profile.ats_len > 0U) &&
       menu_nfc_fill_dump_from_profile_(&profile, &s_scan_dump))
    {
        s_scan_dump_valid = true;
        s_scan_ndef_known = false;
        s_scan_has_ndef = false;
        s_scan_meta->profile = profile;
        s_scan_meta->profile_valid = true;
        profile_ok = true;
        MENU_NFC_TRACE(
            "scan connect-first ats=%u sak=%02X",
            (unsigned)profile.ats_len,
            (unsigned)(profile.sak_set ? profile.sak : 0U));
        poom_nfc_controller_stop();
    }
    else
    {
        MENU_NFC_TRACE("scan connect-first miss");
        poom_nfc_controller_stop();
    }

    if(s_menu_nfc_scan_cancel_requested || !s_menu_nfc_active ||
       s_menu_nfc_exit_requested)
    {
        s_menu_nfc_scan_cancel_requested = false;
        poom_nfc_controller_stop();
        menu_nfc_scan_meta_release_();
        s_menu_nfc_payment_mode = false;
        s_menu_nfc_mifare_mode = false;
        s_state = MENU_NFC_STATE_MAIN;
        menu_nfc_request_redraw_();
        return;
    }

    if(!profile_ok)
    {
        bool ok = false;

        menu_nfc_draw_scanning_();
        while(s_menu_nfc_active && !s_menu_nfc_exit_requested &&
              !s_menu_nfc_scan_cancel_requested)
        {
            const TickType_t elapsed_ticks = xTaskGetTickCount() - scan_started_tick;
            uint32_t poll_ms;

            if(elapsed_ticks >= scan_timeout_ticks)
            {
                break;
            }

            poll_ms = (uint32_t)((scan_timeout_ticks - elapsed_ticks) * portTICK_PERIOD_MS);
            if(poll_ms > MENU_NFC_SCAN_POLL_MS)
            {
                poll_ms = MENU_NFC_SCAN_POLL_MS;
            }
            if(poll_ms == 0U)
            {
                poll_ms = 1U;
            }

            if(poom_nfc_controller_capture_probe(poll_ms, &s_scan_dump))
            {
                ok = true;
                break;
            }
        }
        poom_nfc_controller_stop();
        MENU_NFC_TRACE("scan dump capture=%s", ok ? "ok" : "fail");

        if(s_menu_nfc_scan_cancel_requested || !s_menu_nfc_active ||
           s_menu_nfc_exit_requested)
        {
            s_menu_nfc_scan_cancel_requested = false;
            menu_nfc_scan_meta_release_();
            s_menu_nfc_payment_mode = false;
            s_menu_nfc_mifare_mode = false;
            s_state = MENU_NFC_STATE_MAIN;
            menu_nfc_request_redraw_();
            return;
        }

        if(!ok)
        {
            s_menu_nfc_payment_mode = false;
            s_menu_nfc_mifare_mode = false;
            menu_nfc_set_info_return_("Scan failed", "Try again", MENU_NFC_STATE_MAIN);
            return;
        }

        s_scan_dump_valid = true;
        s_scan_ndef_known = (s_scan_dump.read_mode == POOM_NFC_DUMP_READ_FULL) && s_scan_dump.read_ok;
        s_scan_has_ndef = s_scan_ndef_known ? menu_nfc_dump_has_ndef_(&s_scan_dump) : false;
    }

    card_type = menu_nfc_scan_type_from_dump_(&s_scan_dump);
    MENU_NFC_TRACE(
        "scan dump type=%s isodep=%s read_mode=%u",
        nfc_ident_card_type_to_str(card_type),
        menu_nfc_scan_is_isodep_candidate_(&s_scan_dump) ? "yes" : "no",
        (unsigned)s_scan_dump.read_mode);

    if(s_menu_nfc_payment_mode)
    {
        if(!menu_nfc_scan_is_isodep_candidate_(&s_scan_dump) ||
           !menu_nfc_prepare_emv_scan_view_())
        {
            s_menu_nfc_payment_mode = false;
            menu_nfc_set_info_return_("Not payment card", "ISO-DEP required", MENU_NFC_STATE_MAIN);
            return;
        }
        s_scan_meta->info_scroll = 0U;
        if(s_state != MENU_NFC_STATE_EMV_APP_SELECT)
        {
            s_state = menu_nfc_scan_primary_state_();
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_menu_nfc_mifare_mode)
    {
        if(!poom_mifare_classic_is_supported_card(card_type))
        {
            s_menu_nfc_mifare_mode = false;
            menu_nfc_set_info_return_("Not MIFARE", "Classic required", MENU_NFC_STATE_MAIN);
            return;
        }
        menu_nfc_prepare_mifare_basic_scan_view_(card_type);
        s_scan_meta->info_scroll = 0U;
        s_state = menu_nfc_scan_primary_state_();
        menu_nfc_request_redraw_();
        return;
    }

    menu_nfc_prepare_basic_scan_view_(card_type);
    s_scan_meta->info_scroll = 0U;
    s_state = menu_nfc_scan_primary_state_();
    menu_nfc_request_redraw_();
}

/**
 * @brief Saves the current EMV summary as a small `.nfc` text file.
 *
 * @param[out] out_rel_path Parameter passed to the helper.
 * @param[in] out_rel_path_len Parameter passed to the helper.
 * @return esp_err_t
 */
static void menu_nfc_emv_file_write_hex_(FILE* f, const uint8_t* data, size_t data_len)
{
    static const char k_hex[] = "0123456789ABCDEF";
    char encoded[64];
    size_t encoded_len = 0U;

    if(f == NULL || (data == NULL && data_len > 0U))
    {
        return;
    }
    for(size_t i = 0U; i < data_len; i++)
    {
        encoded[encoded_len++] = k_hex[(data[i] >> 4U) & 0x0FU];
        encoded[encoded_len++] = k_hex[data[i] & 0x0FU];
        if(encoded_len == sizeof(encoded))
        {
            (void)fwrite(encoded, 1U, encoded_len, f);
            encoded_len = 0U;
        }
    }
    if(encoded_len > 0U)
    {
        (void)fwrite(encoded, 1U, encoded_len, f);
    }
}

static const char* menu_nfc_emv_cvm_method_name_(uint8_t code)
{
    switch(code & 0x3FU)
    {
        case 0x00U: return "Fail CVM";
        case 0x01U: return "Plaintext offline PIN";
        case 0x02U: return "Online encrypted PIN";
        case 0x03U: return "Plaintext PIN and signature";
        case 0x04U: return "Encrypted offline PIN";
        case 0x05U: return "Encrypted PIN and signature";
        case 0x1EU: return "Signature";
        case 0x1FU: return "No CVM";
        default: return "Unknown/proprietary";
    }
}

static const char* menu_nfc_emv_cvm_condition_name_(uint8_t condition)
{
    switch(condition)
    {
        case 0x00U: return "Always";
        case 0x01U: return "Unattended cash";
        case 0x02U: return "Not cash/manual/cashback";
        case 0x03U: return "Terminal supports method";
        case 0x04U: return "Manual cash";
        case 0x05U: return "Purchase with cashback";
        case 0x06U: return "App currency and under X";
        case 0x07U: return "App currency and over X";
        case 0x08U: return "App currency and under Y";
        case 0x09U: return "App currency and over Y";
        default: return "Unknown/proprietary";
    }
}

static void menu_nfc_emv_file_write_tlv_tree_(FILE* f,
                                               const uint8_t* data,
                                               size_t data_len,
                                               unsigned depth)
{
    size_t offset = 0U;
    poom_tlv_view_t item;

    if(f == NULL || data == NULL || depth > 8U)
    {
        return;
    }
    while(poom_tlv_next(data, data_len, &offset, &item))
    {
        char tag_text[12];
        const char* name = poom_nfc_emv_tag_name(item.tag);
        (void)poom_tlv_format_tag(item.tag, tag_text, sizeof(tag_text));
        (void)fprintf(f,
                      "TLV %*s%s: %s, len=%u",
                      (int)(depth * 2U),
                      "",
                      tag_text,
                      (name != NULL) ? name : "Unknown/proprietary",
                      (unsigned)item.value_len);
        if(!item.constructed)
        {
            (void)fprintf(f, ", value=");
            menu_nfc_emv_file_write_hex_(f, item.value, item.value_len);
        }
        (void)fprintf(f, "\n");
        if(item.constructed)
        {
            menu_nfc_emv_file_write_tlv_tree_(f, item.value, item.value_len, depth + 1U);
        }
    }
}

static esp_err_t menu_nfc_scan_save_emv_summary_(char* out_rel_path,
                                                 size_t out_rel_path_len,
                                                 int* out_io_errno)
{
    char aid_name[33];
    char uid_name[21];
    char rel_path[96];
    char abs_path[160];
    char file_buffer[256];
    FILE* f = NULL;

    if(out_io_errno != NULL)
    {
        *out_io_errno = 0;
    }

    if(out_rel_path != NULL && out_rel_path_len > 0U)
    {
        out_rel_path[0] = '\0';
    }

    if(sd_card_is_not_mounted())
    {
        sd_card_begin();
        const esp_err_t mount_err = sd_card_mount();
        if(mount_err != ESP_OK)
        {
            return mount_err;
        }
    }

    {
        const esp_err_t dir_err = sd_card_create_dir("/nfc");
        if(dir_err != ESP_OK)
        {
            return dir_err;
        }
    }
    aid_name[0] = '\0';
    if((s_scan_meta != NULL) && s_scan_meta->emv_data_valid &&
       s_scan_meta->emv_data->aid_len > 0U)
    {
        size_t w = 0U;
        for(size_t i = 0U;
            i < s_scan_meta->emv_data->aid_len && w + 2U < sizeof(aid_name);
            i++)
        {
            w += (size_t)snprintf(
                &aid_name[w], sizeof(aid_name) - w, "%02X", s_scan_meta->emv_data->aid[i]);
        }
    }
    else if((s_scan_meta != NULL) && (s_scan_meta->summary_lines[2][0] != '\0'))
    {
        size_t w = 0U;
        for(size_t i = 0U; i < strlen(s_scan_meta->summary_lines[2]) && w < sizeof(aid_name) - 1U; i++)
        {
            const char c = s_scan_meta->summary_lines[2][i];
            if((c >= '0') && (c <= '9'))
            {
                aid_name[w++] = c;
            }
            else if((c >= 'A') && (c <= 'F'))
            {
                aid_name[w++] = c;
            }
        }
        aid_name[w] = '\0';
    }
    if(aid_name[0] == '\0')
    {
        (void)snprintf(aid_name, sizeof(aid_name), "%llu", (unsigned long long)(esp_timer_get_time() / 1000ULL));
    }

    uid_name[0] = '\0';
    if(s_scan_dump_valid && s_scan_dump.id.uid_len > 0U)
    {
        menu_nfc_format_uid_hex_(&s_scan_dump.id, uid_name, sizeof(uid_name));
    }
    if(uid_name[0] != '\0')
    {
        const char* scheme_id = "UN";
        if((s_scan_meta != NULL) && s_scan_meta->emv_data_valid)
        {
            if(s_scan_meta->emv_data->scheme == POOM_NFC_EMV_SCHEME_VISA)
            {
                scheme_id = "VI";
            }
            else if(s_scan_meta->emv_data->scheme == POOM_NFC_EMV_SCHEME_MASTERCARD)
            {
                scheme_id = "MC";
            }
        }

        /*
         * CONFIG_FATFS_MAX_LFN is 31. A 10-byte UID is 20 hex characters, so
         * "EMV_<UID>_<scheme>.nfc" is exactly 31 characters at most. The full
         * AID remains stored inside the file.
         */
        (void)snprintf(rel_path, sizeof(rel_path), "/nfc/EMV_%s_%s.nfc", uid_name, scheme_id);
    }
    else
    {
        /* Keep the basename within the configured FATFS 31-character limit. */
        (void)snprintf(rel_path, sizeof(rel_path), "/nfc/EMV_%.22s.nfc", aid_name);
    }
    (void)snprintf(abs_path, sizeof(abs_path), "%s%s", SD_CARD_PATH, rel_path);

    errno = 0;
    f = fopen(abs_path, "w");
    if(f == NULL)
    {
        if(out_io_errno != NULL)
        {
            *out_io_errno = (errno != 0) ? errno : EIO;
        }
        return ESP_FAIL;
    }
    /* A small caller-owned buffer avoids heap use without turning every hex
     * byte into a separate FATFS write, which can stall long EMV saves. */
    (void)setvbuf(f, file_buffer, _IOFBF, sizeof(file_buffer));

    (void)fprintf(f, "Filetype: POOM NFC device\n");
    (void)fprintf(f, "Version: 2\n");
    (void)fprintf(f, "Device type: EMV\n");
    (void)fprintf(f, "Summary: %s\n", (s_scan_meta != NULL) ? s_scan_meta->summary_lines[1] : "");
    if(s_scan_dump_valid && s_scan_dump.id.uid_len > 0U)
    {
        (void)fprintf(f, "UID: ");
        menu_nfc_emv_file_write_hex_(f, s_scan_dump.id.uid, s_scan_dump.id.uid_len);
        (void)fprintf(f, "\n");
    }
    if(s_scan_dump_valid &&
       (s_scan_dump.id.flags & POOM_NFC_CARD_FLAG_ATQA_SET) != 0U)
    {
        (void)fprintf(f, "ATQA: ");
        menu_nfc_emv_file_write_hex_(f, s_scan_dump.id.atqa, sizeof(s_scan_dump.id.atqa));
        (void)fprintf(f, "\n");
    }
    if(s_scan_dump_valid &&
       (s_scan_dump.id.flags & POOM_NFC_CARD_FLAG_SAK_SET) != 0U)
    {
        (void)fprintf(f, "SAK: %02X\n", s_scan_dump.id.sak);
    }
    if(s_scan_meta != NULL && s_scan_meta->profile_valid && s_scan_meta->profile.ats_len > 0U)
    {
        (void)fprintf(f, "ATS: ");
        menu_nfc_emv_file_write_hex_(
            f, s_scan_meta->profile.ats, s_scan_meta->profile.ats_len);
        (void)fprintf(f, "\n");
    }
    if((s_scan_meta != NULL) && s_scan_meta->emv_data_valid)
    {
        (void)fprintf(f, "AID:");
        for(size_t i = 0U; i < s_scan_meta->emv_data->aid_len; i++)
        {
            (void)fprintf(f, "%02X", s_scan_meta->emv_data->aid[i]);
        }
        (void)fprintf(f, "\n");
    }
    else
    {
        (void)fprintf(f, "AID: %s\n", (s_scan_meta != NULL) ? s_scan_meta->summary_lines[2] : "");
    }
    if((s_scan_meta != NULL) && s_scan_meta->emv_data_valid)
    {
        const poom_nfc_emv_card_t* card = s_scan_meta->emv_data;
        char decoded[320];
        (void)fprintf(f, "Read status: %s\n", poom_nfc_emv_read_status_str(card->read_status));
        (void)fprintf(f, "Scheme: %s\n", poom_nfc_emv_scheme_str(card->scheme));
        (void)fprintf(f, "Kernel hint: %s\n", poom_nfc_emv_kernel_hint_str(card->scheme));
        (void)fprintf(f, "GPO: %s\n", card->gpo_succeeded ? "ok" : "failed");
        (void)fprintf(f, "AFL: %s\n", card->afl_present ? "present" : "not present");
        (void)fprintf(f, "Application label: %s\n", card->application_label);
        (void)fprintf(f, "Application name: %s\n", card->application_name);
        (void)fprintf(f, "Cardholder name: %s\n", card->cardholder_name);
        (void)fprintf(f, "PAN: %s\n", card->pan);
        if(card->has_aip)
        {
            (void)fprintf(f, "AIP: %02X %02X\n", card->aip[0], card->aip[1]);
            poom_nfc_emv_format_aip(card, decoded, sizeof(decoded));
            (void)fprintf(f, "AIP decoded: %s\n", decoded);
        }
        if(card->has_expiration_date)
        {
            (void)fprintf(f,
                          "Expiration date: %02X %02X %02X\n",
                          card->expiration_date[0],
                          card->expiration_date[1],
                          card->expiration_date[2]);
        }
        if(card->has_effective_date)
        {
            (void)fprintf(f,
                          "Effective date: %02X %02X %02X\n",
                          card->effective_date[0],
                          card->effective_date[1],
                          card->effective_date[2]);
        }
        if(card->has_country_code) (void)fprintf(f, "Country code: %04X\n", card->country_code);
        if(card->has_currency_code) (void)fprintf(f, "Currency code: %04X\n", card->currency_code);
        (void)fprintf(f,
                      "Optional data unsupported: %s\n",
                      card->optional_data_unsupported ? "yes" : "no");
        if(card->has_pan_sequence_number)
        {
            (void)fprintf(f, "PAN sequence number (5F34): %02X\n", card->pan_sequence_number);
        }
        if(card->has_service_code)
        {
            (void)fprintf(f, "Service code: %03u\n", (unsigned)card->service_code);
        }
        if(card->has_issuer_code_table_index)
        {
            (void)fprintf(f, "Issuer code table index (9F11): %02X\n", card->issuer_code_table_index);
        }
        if(card->pdol_definition_len > 0U)
        {
            (void)fprintf(f, "PDOL definition (9F38): ");
            menu_nfc_emv_file_write_hex_(f, card->pdol_definition, card->pdol_definition_len);
            (void)fprintf(f, "\n");
        }
        if(card->issuer_application_data_len > 0U)
        {
            (void)fprintf(f,
                          "Issuer application data (9F10, %s raw): ",
                          poom_nfc_emv_scheme_str(card->scheme));
            menu_nfc_emv_file_write_hex_(
                f, card->issuer_application_data, card->issuer_application_data_len);
            (void)fprintf(f, "\n");
        }
        if(card->application_cryptogram_len > 0U)
        {
            (void)fprintf(f, "Application cryptogram (9F26): ");
            menu_nfc_emv_file_write_hex_(
                f, card->application_cryptogram, card->application_cryptogram_len);
            (void)fprintf(f, "\n");
        }
        if(card->has_cryptogram_information_data)
        {
            (void)fprintf(f,
                          "Cryptogram information data (9F27): %02X (%s)\n",
                          card->cryptogram_information_data,
                          poom_nfc_emv_cryptogram_type_str(card->cryptogram_information_data));
        }
        if(card->application_program_identifier_len > 0U)
        {
            (void)fprintf(f, "Visa application program identifier (9F5A): ");
            menu_nfc_emv_file_write_hex_(f,
                                         card->application_program_identifier,
                                         card->application_program_identifier_len);
            (void)fprintf(f, "\n");
        }
        if(card->has_offline_spending_amount)
        {
            (void)fprintf(f,
                          "Visa available offline spending amount (9F5D): %llu\n",
                          (unsigned long long)card->offline_spending_amount);
        }
        if(card->card_transaction_qualifiers_len > 0U)
        {
            (void)fprintf(f, "Visa card transaction qualifiers (9F6C): ");
            menu_nfc_emv_file_write_hex_(f,
                                         card->card_transaction_qualifiers,
                                         card->card_transaction_qualifiers_len);
            (void)fprintf(f, "\n");
        }
        if(card->form_factor_indicator_len > 0U)
        {
            (void)fprintf(f, "Visa form factor indicator (9F6E): ");
            menu_nfc_emv_file_write_hex_(
                f, card->form_factor_indicator, card->form_factor_indicator_len);
            (void)fprintf(f, "\n");
        }
        if(card->details != NULL)
        {
            const poom_nfc_emv_details_t* details = card->details;
            if(details->language_preferences_len > 0U)
            {
                char languages[POOM_NFC_EMV_LANGUAGE_MAX_LEN + 1U];
                menu_nfc_emv_copy_ascii_(details->language_preferences,
                                         details->language_preferences_len,
                                         languages,
                                         sizeof(languages));
                (void)fprintf(f, "Language preference (5F2D): %s [", languages);
                menu_nfc_emv_file_write_hex_(
                    f, details->language_preferences, details->language_preferences_len);
                (void)fprintf(f, "]\n");
            }
            if(details->has_application_version_number)
            {
                (void)fprintf(f,
                              "Application version number (9F08): %04X\n",
                              details->application_version_number);
            }
            if(details->has_application_usage_control)
            {
                (void)fprintf(f,
                              "Application usage control (9F07): %02X%02X\n",
                              details->application_usage_control[0],
                              details->application_usage_control[1]);
                poom_nfc_emv_format_auc(card, decoded, sizeof(decoded));
                (void)fprintf(f, "Application usage decoded: %s\n", decoded);
            }
            if(details->cvm_list_len > 0U)
            {
                (void)fprintf(f, "CVM list (8E): ");
                menu_nfc_emv_file_write_hex_(f, details->cvm_list, details->cvm_list_len);
                (void)fprintf(f, "\n");
                poom_nfc_emv_format_cvm(card, decoded, sizeof(decoded));
                (void)fprintf(f, "CVM methods decoded: %s\n", decoded);
                if(details->cvm_list_len >= 8U)
                {
                    const uint32_t amount_x = ((uint32_t)details->cvm_list[0] << 24U) |
                                              ((uint32_t)details->cvm_list[1] << 16U) |
                                              ((uint32_t)details->cvm_list[2] << 8U) |
                                              details->cvm_list[3];
                    const uint32_t amount_y = ((uint32_t)details->cvm_list[4] << 24U) |
                                              ((uint32_t)details->cvm_list[5] << 16U) |
                                              ((uint32_t)details->cvm_list[6] << 8U) |
                                              details->cvm_list[7];
                    (void)fprintf(f, "CVM amount X: %lu\n", (unsigned long)amount_x);
                    (void)fprintf(f, "CVM amount Y: %lu\n", (unsigned long)amount_y);
                }
                    for(size_t rule = 8U, index = 1U;
                        rule + 1U < details->cvm_list_len;
                        rule += 2U, index++)
                    {
                        const uint8_t cvm = details->cvm_list[rule];
                        const uint8_t condition = details->cvm_list[rule + 1U];
                        (void)fprintf(
                            f,
                            "CVM rule %u: method=%s, condition=%s, continue-if-fail=%s, raw=%02X%02X\n",
                            (unsigned)index,
                            menu_nfc_emv_cvm_method_name_(cvm),
                            menu_nfc_emv_cvm_condition_name_(condition),
                            (cvm & 0x40U) ? "yes" : "no",
                            cvm,
                            condition);
                    }
            }
            if(details->cdol1_len > 0U)
            {
                (void)fprintf(f, "CDOL1 (8C): ");
                menu_nfc_emv_file_write_hex_(f, details->cdol1, details->cdol1_len);
                (void)fprintf(f, "\n");
                poom_nfc_emv_format_dol(details->cdol1,
                                         details->cdol1_len,
                                         decoded,
                                         sizeof(decoded));
                (void)fprintf(f, "CDOL1 decoded: %s\n", decoded);
            }
            if(details->cdol2_len > 0U)
            {
                (void)fprintf(f, "CDOL2 (8D): ");
                menu_nfc_emv_file_write_hex_(f, details->cdol2, details->cdol2_len);
                (void)fprintf(f, "\n");
                poom_nfc_emv_format_dol(details->cdol2,
                                         details->cdol2_len,
                                         decoded,
                                         sizeof(decoded));
                (void)fprintf(f, "CDOL2 decoded: %s\n", decoded);
            }
            if(details->has_issuer_action_code_default)
            {
                (void)fprintf(f, "Issuer action code default (9F0D): ");
                menu_nfc_emv_file_write_hex_(
                    f, details->issuer_action_code_default, POOM_NFC_EMV_IAC_LEN);
                (void)fprintf(f, "\n");
            }
            if(details->has_issuer_action_code_denial)
            {
                (void)fprintf(f, "Issuer action code denial (9F0E): ");
                menu_nfc_emv_file_write_hex_(
                    f, details->issuer_action_code_denial, POOM_NFC_EMV_IAC_LEN);
                (void)fprintf(f, "\n");
            }
            if(details->has_issuer_action_code_online)
            {
                (void)fprintf(f, "Issuer action code online (9F0F): ");
                menu_nfc_emv_file_write_hex_(
                    f, details->issuer_action_code_online, POOM_NFC_EMV_IAC_LEN);
                (void)fprintf(f, "\n");
            }
            if(details->sda_tag_list_len > 0U)
            {
                (void)fprintf(f, "SDA tag list (9F4A): ");
                menu_nfc_emv_file_write_hex_(f, details->sda_tag_list, details->sda_tag_list_len);
                (void)fprintf(f, "\n");
            }
            if(details->has_ca_public_key_index)
            {
                (void)fprintf(f,
                              "CA public key index (8F): %02X\n",
                              details->ca_public_key_index);
            }
            if(details->issuer_public_key_certificate_len > 0U)
            {
                (void)fprintf(f,
                              "Issuer public key certificate (90): present, %u bytes; full value in R-APDU capture\n",
                              (unsigned)details->issuer_public_key_certificate_len);
            }
            if(details->issuer_public_key_remainder_len > 0U)
            {
                (void)fprintf(f,
                              "Issuer public key remainder (92): present, %u bytes; full value in R-APDU capture\n",
                              (unsigned)details->issuer_public_key_remainder_len);
            }
            if(details->issuer_public_key_exponent_len > 0U)
            {
                (void)fprintf(f, "Issuer public key exponent (9F32): ");
                menu_nfc_emv_file_write_hex_(f,
                                             details->issuer_public_key_exponent,
                                             details->issuer_public_key_exponent_len);
                (void)fprintf(f, "\n");
            }
            if(details->icc_public_key_certificate_len > 0U)
            {
                (void)fprintf(f,
                              "ICC public key certificate (9F46): present, %u bytes; full value in R-APDU capture\n",
                              (unsigned)details->icc_public_key_certificate_len);
            }
            if(details->signed_static_application_data_len > 0U)
            {
                (void)fprintf(f,
                              "Signed static application data (93): present, %u bytes\n",
                              (unsigned)details->signed_static_application_data_len);
            }
            if(details->signed_dynamic_application_data_len > 0U)
            {
                (void)fprintf(f,
                              "Signed dynamic application data (9F4B): present, %u bytes\n",
                              (unsigned)details->signed_dynamic_application_data_len);
            }
            if(card->has_aip)
            {
                (void)fprintf(f, "ODA advertised:");
                if((card->aip[0] & 0x40U) != 0U) (void)fprintf(f, " SDA");
                if((card->aip[0] & 0x20U) != 0U) (void)fprintf(f, " DDA");
                if((card->aip[0] & 0x01U) != 0U) (void)fprintf(f, " CDA");
                (void)fprintf(f, "\n");
                const bool issuer_chain =
                    details->has_ca_public_key_index &&
                    details->issuer_public_key_certificate_len > 0U &&
                    details->issuer_public_key_exponent_len > 0U;
                const bool icc_chain =
                    issuer_chain &&
                    details->icc_public_key_certificate_len > 0U &&
                    details->icc_public_key_exponent_len > 0U;
                (void)fprintf(f,
                              "ODA issuer objects: %s\n",
                              issuer_chain ? "complete" : "incomplete");
                (void)fprintf(f,
                              "ODA ICC objects: %s\n",
                              icc_chain ? "complete" : "incomplete");
            }
            if(details->icc_public_key_remainder_len > 0U)
            {
                (void)fprintf(f,
                              "ICC public key remainder (9F48): present, %u bytes; full value in R-APDU capture\n",
                              (unsigned)details->icc_public_key_remainder_len);
            }
            if(details->icc_public_key_exponent_len > 0U)
            {
                (void)fprintf(f, "ICC public key exponent (9F47): ");
                menu_nfc_emv_file_write_hex_(f,
                                             details->icc_public_key_exponent,
                                             details->icc_public_key_exponent_len);
                (void)fprintf(f, "\n");
            }
            if(details->ddol_len > 0U)
            {
                (void)fprintf(f, "DDOL (9F49): ");
                menu_nfc_emv_file_write_hex_(f, details->ddol, details->ddol_len);
                (void)fprintf(f, "\n");
                poom_nfc_emv_format_dol(
                    details->ddol, details->ddol_len, decoded, sizeof(decoded));
                (void)fprintf(f, "DDOL decoded: %s\n", decoded);
            }
            if(details->customer_exclusive_data_len > 0U)
            {
                (void)fprintf(f, "Customer exclusive data (9F7C, raw prefix): ");
                menu_nfc_emv_file_write_hex_(f,
                                             details->customer_exclusive_data,
                                             details->customer_exclusive_data_len);
                (void)fprintf(f, "\n");
            }
            if(details->mastercard_application_capabilities_len > 0U)
            {
                (void)fprintf(f, "Mastercard application capabilities (9F5D): ");
                menu_nfc_emv_file_write_hex_(
                    f,
                    details->mastercard_application_capabilities,
                    details->mastercard_application_capabilities_len);
                (void)fprintf(f, "\n");
            }
            if(details->mastercard_9f6c_len > 0U)
            {
                (void)fprintf(f, "Mastercard profile-specific data (9F6C, raw): ");
                menu_nfc_emv_file_write_hex_(
                    f, details->mastercard_9f6c, details->mastercard_9f6c_len);
                (void)fprintf(f, "\n");
            }
            if(details->mastercard_third_party_data_len > 0U)
            {
                (void)fprintf(f, "Mastercard third party data (9F6E): ");
                menu_nfc_emv_file_write_hex_(f,
                                             details->mastercard_third_party_data,
                                             details->mastercard_third_party_data_len);
                (void)fprintf(f, "\n");
            }
        }
        (void)fprintf(f,
                      "Fallback record sweep: %s\n",
                      card->fallback_record_sweep_used ? "used" : "not used");
        if(card->details != NULL)
        {
            const poom_nfc_emv_details_t* details = card->details;
            for(size_t i = 0U; i < details->optional_object_count; i++)
            {
                const poom_nfc_emv_data_object_t* object = &details->optional_objects[i];
                const char* name = poom_nfc_emv_tag_name(object->tag);
                char tag_text[12];
                (void)poom_tlv_format_tag(object->tag, tag_text, sizeof(tag_text));
                (void)fprintf(f,
                              "GET DATA %s (%s): ",
                              tag_text,
                              (name != NULL) ? name : "Unknown/proprietary");
                menu_nfc_emv_file_write_hex_(f, object->value, object->value_len);
                (void)fprintf(f, "\n");
            }
        }
        if(card->has_pin_try_counter)
        {
            (void)fprintf(f, "PIN try counter: %u\n", (unsigned)card->pin_try_counter);
        }
        if(card->has_application_transaction_counter)
        {
            (void)fprintf(f,
                          "Application transaction counter: %u\n",
                          (unsigned)card->application_transaction_counter);
        }
        if(card->has_last_online_atc)
        {
            (void)fprintf(f, "Last online ATC: %u\n", (unsigned)card->last_online_atc);
        }
        (void)fprintf(f, "Transaction count: %u\n", (unsigned)card->transaction_count);
        for(size_t i = 0U; i < card->transaction_count; i++)
        {
            const poom_nfc_emv_transaction_t* transaction = &card->transactions[i];
            (void)fprintf(f, "Transaction %u:", (unsigned)(i + 1U));
            if(transaction->has_atc) (void)fprintf(f, " ATC=%u", (unsigned)transaction->atc);
            if(transaction->has_amount)
            {
                (void)fprintf(f, " amount=%llu", (unsigned long long)transaction->amount);
            }
            if(transaction->has_country_code)
            {
                (void)fprintf(f, " country=%04X", transaction->country_code);
            }
            if(transaction->has_currency_code)
            {
                (void)fprintf(f, " currency=%04X", transaction->currency_code);
            }
            if(transaction->has_date)
            {
                (void)fprintf(f,
                              " date=%02X%02X%02X",
                              transaction->date[0],
                              transaction->date[1],
                              transaction->date[2]);
            }
            if(transaction->has_time)
            {
                (void)fprintf(f,
                              " time=%02X%02X%02X",
                              transaction->time[0],
                              transaction->time[1],
                              transaction->time[2]);
            }
            (void)fprintf(f, "\n");
        }
        if(card->capture != NULL)
        {
            const poom_nfc_emv_capture_t* capture = card->capture;
            (void)fprintf(f, "APDU exchange count: %u\n", (unsigned)capture->exchange_count);
            (void)fprintf(f, "APDU capture truncated: %s\n", capture->truncated ? "yes" : "no");
            for(size_t i = 0U; i < capture->exchange_count; i++)
            {
                const poom_nfc_emv_exchange_t* exchange = &capture->exchanges[i];
                const bool command_valid =
                    (size_t)exchange->command_offset + exchange->command_len <= capture->data_len;
                const bool response_valid =
                    (size_t)exchange->response_offset + exchange->response_len <= capture->data_len;
                (void)fprintf(f,
                              "Exchange %u transport: %s\n",
                              (unsigned)(i + 1U),
                              exchange->transport_ok ? "ok" : "failed");
                (void)fprintf(f, "Exchange %u C-APDU: ", (unsigned)(i + 1U));
                if(command_valid)
                {
                    menu_nfc_emv_file_write_hex_(f,
                                                 &capture->data[exchange->command_offset],
                                                 exchange->command_len);
                }
                (void)fprintf(f, "\n");
                (void)fprintf(f, "Exchange %u R-APDU: ", (unsigned)(i + 1U));
                if(response_valid)
                {
                    menu_nfc_emv_file_write_hex_(f,
                                                 &capture->data[exchange->response_offset],
                                                 exchange->response_len);
                }
                (void)fprintf(f, "\n");
                if(response_valid)
                {
                    poom_iso7816_rapdu_view_t rapdu_view;
                    if(poom_iso7816_parse_rapdu(
                           &capture->data[exchange->response_offset],
                           exchange->response_len,
                           &rapdu_view) &&
                       rapdu_view.data_len > 0U)
                    {
                        menu_nfc_emv_file_write_tlv_tree_(
                            f, rapdu_view.data, rapdu_view.data_len, 0U);
                    }
                }
            }
        }
    }
    {
        int io_errno = 0;
        if(ferror(f) != 0)
        {
            io_errno = (errno != 0) ? errno : EIO;
        }
        errno = 0;
        if(fclose(f) != 0 && io_errno == 0)
        {
            io_errno = (errno != 0) ? errno : EIO;
        }
        if(io_errno != 0)
        {
            if(out_io_errno != NULL)
            {
                *out_io_errno = io_errno;
            }
            return ESP_FAIL;
        }
    }

    if(out_rel_path != NULL && out_rel_path_len > 0U)
    {
        (void)snprintf(out_rel_path, out_rel_path_len, "%s", rel_path);
    }

    return ESP_OK;
}

/**
 * @brief Saves internal data used by this menu module.
 *
 * @return void
 */
static void menu_nfc_scan_save_to_sd_(void)
{
    esp_err_t err = ESP_FAIL;
    int emv_save_errno = 0;
    char rel_path[160];

    if(!s_scan_dump_valid)
    {
        menu_nfc_set_info_return_("No scan data", "", menu_nfc_scan_primary_state_());
        return;
    }

    rel_path[0] = '\0';
    menu_nfc_draw_busy_("SAVE .NFC", "Saving...");

    if((s_scan_meta != NULL) && (s_scan_meta->kind == MENU_NFC_SCAN_KIND_MIFARE_READ))
    {
        (void)poom_nfc_controller_connect();
        if(poom_mifare_classic_dump_to_flipper_file("/nfc", true, rel_path, sizeof(rel_path)))
        {
            err = ESP_OK;
        }
    }
    else if((s_scan_meta != NULL) && (s_scan_meta->kind == MENU_NFC_SCAN_KIND_EMV))
    {
        /* The card data and APDU capture are already copied; release RF/driver
         * memory before FATFS opens and writes the larger EMV report. */
        poom_nfc_controller_stop();
        err = menu_nfc_scan_save_emv_summary_(
            rel_path, sizeof(rel_path), &emv_save_errno);
    }
    else if((s_scan_meta != NULL) && (s_scan_meta->kind == MENU_NFC_SCAN_KIND_T2T) &&
            (s_scan_dump.read_mode == POOM_NFC_DUMP_READ_FULL) && s_scan_dump.read_ok)
    {
        err = poom_nfc_dump_save_mful_bin_to_sd(
            &s_scan_dump, rel_path, sizeof(rel_path));
    }
    else
    {
        err = poom_nfc_dump_save_to_sd(&s_scan_dump, rel_path, sizeof(rel_path));
    }
    poom_nfc_controller_stop();

    if(err == ESP_OK)
    {
        char line0[22];
        char line1[22];
        (void)snprintf(line0, sizeof(line0), "Saved");
        (void)snprintf(line1, sizeof(line1), "%.21s", (rel_path[0] != '\0') ? rel_path : "/nfc");
        menu_nfc_set_info_return_(line0, line1, menu_nfc_scan_primary_state_());
        return;
    }

    {
        char line0[22];
        char line1[22];
        (void)snprintf(line0, sizeof(line0), "SD save failed");
        if(emv_save_errno != 0)
        {
            (void)snprintf(line1, sizeof(line1), "I/O errno=%d", emv_save_errno);
        }
        else
        {
            (void)snprintf(line1, sizeof(line1), "err=%d", (int)err);
        }
        menu_nfc_set_info_return_(line0, line1, menu_nfc_scan_primary_state_());
    }
}

/**
 * @brief Saves internal data used by this menu module.
 *
 * @return void
 */
static void menu_nfc_scan_save_embedded_(void)
{
    if(!s_scan_dump_valid || !poom_nfc_card_id_is_valid(&s_scan_dump.id))
    {
        menu_nfc_set_info_return_("No tag data", "", menu_nfc_scan_primary_state_());
        return;
    }

    size_t added = 0U;
    size_t already = 0U;
    size_t no_space = 0U;

    const esp_err_t st = poom_nfc_store_add_cards(&s_scan_dump.id, 1U, &added, &already, &no_space);
    if(st != ESP_OK)
    {
        char buf[22];
        (void)snprintf(buf, sizeof(buf), "err=%d", (int)st);
        menu_nfc_set_info_return_("Save failed", buf, menu_nfc_scan_primary_state_());
        return;
    }

    menu_nfc_refresh_saved_count_();

    char line0[22];
    char line1[22];
    (void)snprintf(line0, sizeof(line0), "Saved embedded");
    (void)snprintf(line1, sizeof(line1), "Saved:%u/%u", (unsigned)s_saved_total, (unsigned)POOM_NFC_STORE_MAX_CARDS);
    menu_nfc_set_info_return_(line0, line1, menu_nfc_scan_primary_state_());
    (void)already;
    (void)no_space;
}

/**
 * @brief Internal helper for `menu_nfc_do_delete_selected`.
 *
 * @return void
 */
static void menu_nfc_do_delete_selected_(void)
{
    if (s_store_cache.count == 0U)
    {
        menu_nfc_set_info_("No cards", "");
        return;
    }

    if ((s_store_selected < 0) || (s_store_selected >= (int)s_store_cache.count))
    {
        return;
    }

    bool removed = false;
    (void)poom_nfc_store_remove_index((uint8_t)s_store_selected, &removed);

    if (removed)
    {
        menu_nfc_refresh_saved_count_();
        menu_nfc_load_store_cache_();
        menu_nfc_set_info_("Deleted", "");
    }
    else
    {
        menu_nfc_set_info_("Not found", "");
    }
}

/**
 * @brief Clears the internal state used by this menu module.
 *
 * @return void
 */
static void menu_nfc_do_clear_all_(void)
{
    (void)poom_nfc_store_clear();
    menu_nfc_refresh_saved_count_();
    menu_nfc_load_store_cache_();
    menu_nfc_set_info_("Cleared", "All cards");
}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @return void
 */
static void menu_nfc_exit_(void)
{
    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();

    s_menu_nfc_active = false;
    s_menu_nfc_exit_requested = false;
    s_menu_nfc_scan_requested = false;
    s_menu_nfc_payment_mode = false;
    s_menu_nfc_mifare_mode = false;
    s_menu_nfc_scan_cancel_requested = true;
    s_menu_nfc_mifare_read_requested = false;
    s_menu_nfc_mifare_read_active = false;
    s_menu_nfc_t2t_read_requested = false;
    s_menu_nfc_t2t_read_active = false;
    s_menu_nfc_mifare_menu_sel = 0U;
    s_menu_nfc_restore_requested = false;
    s_menu_nfc_amiibo_search_requested = false;

    poom_nfc_emulator_stop();
    poom_nfc_controller_stop();

    if (s_menu_nfc_ui_task != NULL)
    {
        if (s_menu_nfc_ui_task != current_task)
        {
            TaskHandle_t task = s_menu_nfc_ui_task;
            s_menu_nfc_ui_task = NULL;
            vTaskDelete(task);
        }
        else
        {
            s_menu_nfc_ui_task = NULL;
        }
    }

    if (s_menu_nfc_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", menu_nfc_button_cb_, s_menu_nfc_sbus_user);
        s_menu_nfc_buttons_subscribed = false;
    }

    menu_nfc_scan_meta_release_();
    menu_nfc_amiibo_ctx_release_();

    const uint8_t token = 1U;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
}

/**
 * @brief Handles button events for this menu module.
 *
 * @param[in] msg Parameter passed to the helper.
 * @param[in] user_ctx Parameter passed to the helper.
 * @return void
 */



static bool menu_nfc_cham_cancel_(void* ctx)
{
    (void)ctx;
    return s_menu_nfc_scan_cancel_requested || !s_menu_nfc_active;
}

/** Runs in the UI task: loads the picked Amiibo onto the chosen Chameleon slot. */

static void menu_nfc_cham_progress_(const char* line, uint8_t step, uint8_t total, void* ctx)
{
    (void)ctx;
    menu_nfc_draw_busy_progress_("TO CHAMELEON", line, step, total);
}

/* Sets up a "Send to Chameleon" from any NFC sub-menu: remembers the file, its
 * kind (0 Amiibo / 1 NTAG tag / 2 MIFARE Classic) and where B and the result
 * return to, then opens the slot picker. Reused by every emulatable list. */
static void menu_nfc_cham_send_begin_(uint8_t kind, const char *rel_path,
                                      const char *name, menu_nfc_state_t return_state)
{
    s_cham_send_kind = kind;
    s_cham_send_is_amiibo = (kind == 0U);
    (void)snprintf(s_cham_send_path, sizeof(s_cham_send_path), "%s",
                   (rel_path != NULL) ? rel_path : "");
    (void)snprintf(s_cham_send_name, sizeof(s_cham_send_name), "%s",
                   (name != NULL) ? name : "");
    s_cham_send_return_state = return_state;
    s_cham_slot = 0U;
    s_state = MENU_NFC_STATE_AMIIBO_SLOT;
}

static void menu_nfc_amiibo_send_to_chameleon_(void)
{
    static char ok_line[24];
    char abs_path[sizeof(SD_CARD_PATH) + sizeof(s_cham_send_path)];
    const char* line1 = NULL;
    const char* line2 = NULL;
    chameleon_link_result_t result;

    /* Stop any tag the POOM itself is emulating before handing off. */
    poom_nfc_emulator_stop();

    (void)snprintf(abs_path, sizeof(abs_path), "%s%s", SD_CARD_PATH, s_cham_send_path);
    s_cham_link_used = true;
    /* Kind picks the writer: Amiibo (NTAG215 with UID/PWD), a plain NTAG/UL tag,
     * or a MIFARE Classic dump. Each reports ERR_UNSUPPORTED for a file it can't
     * handle. */
    if(s_cham_send_kind == 2U)
    {
        result = chameleon_link_send_mfc(abs_path, s_cham_slot, s_cham_send_name,
                                         menu_nfc_cham_progress_, menu_nfc_cham_cancel_, NULL);
    }
    else if(s_cham_send_kind == 0U)
    {
        result = chameleon_link_send_amiibo(abs_path, s_cham_slot, s_cham_send_name,
                                            menu_nfc_cham_progress_, menu_nfc_cham_cancel_, NULL);
    }
    else
    {
        result = chameleon_link_send_tag(abs_path, s_cham_slot, s_cham_send_name,
                                         menu_nfc_cham_progress_, menu_nfc_cham_cancel_, NULL);
    }
    s_menu_nfc_scan_cancel_requested = false;

    if(result == CHAMELEON_LINK_CANCELLED)
    {
        s_state = s_cham_send_return_state;
        menu_nfc_request_redraw_();
        return;
    }
    if(result == CHAMELEON_LINK_OK)
    {
        (void)snprintf(ok_line, sizeof(ok_line), "On slot %u", (unsigned)(s_cham_slot + 1U));
        menu_nfc_set_info_return_(ok_line, "Tap Chameleon", s_cham_send_return_state);
        return;
    }
    chameleon_link_result_text(result, &line1, &line2);
    menu_nfc_set_info_return_(line1, line2, s_cham_send_return_state);
}

static void menu_nfc_draw_amiibo_slot_(void)
{
    char name_line[22];
    char slot_line[12];

    menu_nfc_ui_begin_("CHAMELEON");
    (void)snprintf(name_line, sizeof(name_line), "%.20s", s_cham_send_name);
    poom_arduboy_set_cursor(4, 16);
    (void)poom_arduboy_print(name_line);
    poom_arduboy_set_cursor(4, 30);
    (void)poom_arduboy_print(F("Slot:"));
    (void)snprintf(slot_line, sizeof(slot_line), "< %u >", (unsigned)(s_cham_slot + 1U));
    poom_arduboy_set_cursor(40, 30);
    (void)poom_arduboy_print(slot_line);
    poom_arduboy_set_cursor(4, 42);
    (void)poom_arduboy_print(F("Overwrites slot"));
    menu_nfc_ui_finish_(NULL, "SEND", "BACK", 0, 1);
}

static void menu_nfc_cham_read_progress_(const char* line, uint8_t step, uint8_t total, void* ctx)
{
    (void)ctx;
    menu_nfc_draw_busy_progress_("READ SLOT", line, step, total);
}

static void menu_nfc_cham_scan_progress_(const char* line, uint8_t step, uint8_t total, void* ctx)
{
    (void)ctx;
    menu_nfc_draw_busy_progress_("REMOTE SCAN", line, step, total);
}

/** Runs in the UI task: reads one Chameleon slot and saves it to the tags folder. */
static void menu_nfc_cham_read_slot_run_(void)
{
    static char ok_line[24];
    const char* line1 = NULL;
    const char* line2 = NULL;
    chameleon_link_result_t result;

    /* Stop any tag the POOM itself is emulating before taking the radio. */
    poom_nfc_emulator_stop();
    s_cham_link_used = true;
    result = chameleon_link_read_slot(s_cham_slot, MENU_NFC_TAGS_DIR, NULL, 0U,
                                      menu_nfc_cham_read_progress_, menu_nfc_cham_cancel_, NULL);
    s_menu_nfc_scan_cancel_requested = false;

    if(result == CHAMELEON_LINK_CANCELLED)
    {
        s_state = MENU_NFC_STATE_CHAM_MENU;
        menu_nfc_request_redraw_();
        return;
    }
    if(result == CHAMELEON_LINK_OK)
    {
        (void)snprintf(ok_line, sizeof(ok_line), "Saved slot %u", (unsigned)(s_cham_slot + 1U));
        menu_nfc_set_info_return_(ok_line, "See NFC tags", MENU_NFC_STATE_CHAM_MENU);
        return;
    }
    chameleon_link_result_text(result, &line1, &line2);
    menu_nfc_set_info_return_(line1, line2, MENU_NFC_STATE_CHAM_MENU);
}

/** Runs in the UI task: uses the Chameleon as a reader and saves what it finds. */
static void menu_nfc_cham_remote_scan_run_(void)
{
    const char* line1 = NULL;
    const char* line2 = NULL;
    chameleon_link_result_t result;

    poom_nfc_emulator_stop();
    s_cham_link_used = true;
    s_cham_scan_path[0] = '\0';
    (void)memset(&s_cham_scan_info, 0, sizeof(s_cham_scan_info));
    result = chameleon_link_remote_scan(MENU_NFC_TAGS_DIR, s_cham_scan_path,
                                        sizeof(s_cham_scan_path), &s_cham_scan_info,
                                        menu_nfc_cham_scan_progress_, menu_nfc_cham_cancel_, NULL);
    s_menu_nfc_scan_cancel_requested = false;

    if(result == CHAMELEON_LINK_CANCELLED)
    {
        s_state = MENU_NFC_STATE_CHAM_MENU;
        menu_nfc_request_redraw_();
        return;
    }
    if(result == CHAMELEON_LINK_OK)
    {
        /* Don't dump it to the list silently: show what was read and let the
         * user keep it on the SD card or discard it (then they can push it to a
         * Chameleon slot from SEND A TAG). */
        s_state = MENU_NFC_STATE_CHAM_SCAN_RESULT;
        menu_nfc_request_redraw_();
        return;
    }
    chameleon_link_result_text(result, &line1, &line2);
    menu_nfc_set_info_return_(line1, line2, MENU_NFC_STATE_CHAM_MENU);
}

/** Runs in the UI task: connects and reads all 8 slots for the slot list. */
static void menu_nfc_cham_load_slots_run_(void)
{
    const char* line1 = NULL;
    const char* line2 = NULL;
    chameleon_link_result_t result;

    poom_nfc_emulator_stop();
    s_cham_link_used = true;
    result = chameleon_link_read_slots(s_cham_slots, menu_nfc_cham_read_progress_,
                                       menu_nfc_cham_cancel_, NULL);
    s_menu_nfc_scan_cancel_requested = false;

    if(result == CHAMELEON_LINK_CANCELLED)
    {
        s_state = MENU_NFC_STATE_CHAM_MENU;
        menu_nfc_request_redraw_();
        return;
    }
    if(result == CHAMELEON_LINK_OK)
    {
        s_cham_slot = 0U;
        for(uint8_t i = 0U; i < CHAMELEON_LINK_SLOT_COUNT; i++)
        {
            if(s_cham_slots[i].active)
            {
                s_cham_slot = i;
                break;
            }
        }
        s_state = MENU_NFC_STATE_CHAM_SLOT;
        menu_nfc_request_redraw_();
        return;
    }
    chameleon_link_result_text(result, &line1, &line2);
    menu_nfc_set_info_return_(line1, line2, MENU_NFC_STATE_CHAM_MENU);
}

/** Runs in the UI task: reads all 8 slots, then shows the slot manager. */
static void menu_nfc_cham_manage_load_run_(void)
{
    const char* line1 = NULL;
    const char* line2 = NULL;
    chameleon_link_result_t result;

    poom_nfc_emulator_stop();
    s_cham_link_used = true;
    result = chameleon_link_read_slots(s_cham_slots, menu_nfc_cham_read_progress_,
                                       menu_nfc_cham_cancel_, NULL);
    s_menu_nfc_scan_cancel_requested = false;

    if(result == CHAMELEON_LINK_CANCELLED)
    {
        s_state = MENU_NFC_STATE_CHAM_MENU;
        menu_nfc_request_redraw_();
        return;
    }
    if(result == CHAMELEON_LINK_OK)
    {
        s_cham_slot = 0U;
        for(uint8_t i = 0U; i < CHAMELEON_LINK_SLOT_COUNT; i++)
        {
            if(s_cham_slots[i].active)
            {
                s_cham_slot = i;
                break;
            }
        }
        s_state = MENU_NFC_STATE_CHAM_MANAGE;
        menu_nfc_request_redraw_();
        return;
    }
    chameleon_link_result_text(result, &line1, &line2);
    menu_nfc_set_info_return_(line1, line2, MENU_NFC_STATE_CHAM_MENU);
}

/** Runs in the UI task: performs the pending slot-manager action, then refreshes. */
static void menu_nfc_cham_manage_act_run_(void)
{
    const char* line1 = NULL;
    const char* line2 = NULL;
    chameleon_link_result_t result;

    s_cham_link_used = true;
    if(s_cham_manage_action == 1U)
    {
        /* Toggle the HF field. */
        result = chameleon_link_set_slot_enabled(s_cham_slot, true,
                                                 !s_cham_slots[s_cham_slot].hf_enabled);
    }
    else if(s_cham_manage_action == 2U)
    {
        /* Toggle the LF field. */
        result = chameleon_link_set_slot_enabled(s_cham_slot, false,
                                                 !s_cham_slots[s_cham_slot].lf_enabled);
    }
    else
    {
        result = chameleon_link_set_active_slot(s_cham_slot);
    }
    s_menu_nfc_scan_cancel_requested = false;

    if(result == CHAMELEON_LINK_OK)
    {
        /* Refresh the list so the active marker and HF/LF flags update. */
        (void)chameleon_link_read_slots(s_cham_slots, menu_nfc_cham_read_progress_,
                                        menu_nfc_cham_cancel_, NULL);
        s_state = MENU_NFC_STATE_CHAM_MANAGE;
        menu_nfc_request_redraw_();
        return;
    }
    chameleon_link_result_text(result, &line1, &line2);
    menu_nfc_set_info_return_(line1, line2, MENU_NFC_STATE_CHAM_MANAGE);
}

/** Runs in the UI task: writes the new slot nickname, then refreshes the list. */
static void menu_nfc_cham_rename_save_run_(void)
{
    const char* line1 = NULL;
    const char* line2 = NULL;
    chameleon_link_result_t result;
    /* Name the side that holds a tag (HF preferred); default HF for an empty slot. */
    const bool hf = (s_cham_slots[s_cham_slot].lf_type != 0U) &&
                    (s_cham_slots[s_cham_slot].hf_type == 0U) ? false : true;

    s_cham_link_used = true;
    result = chameleon_link_set_slot_nick(s_cham_slot, hf, s_cham_nick);
    s_menu_nfc_scan_cancel_requested = false;

    if(result == CHAMELEON_LINK_OK)
    {
        (void)chameleon_link_read_slots(s_cham_slots, menu_nfc_cham_read_progress_,
                                        menu_nfc_cham_cancel_, NULL);
        s_state = MENU_NFC_STATE_CHAM_MANAGE;
        menu_nfc_request_redraw_();
        return;
    }
    chameleon_link_result_text(result, &line1, &line2);
    menu_nfc_set_info_return_(line1, line2, MENU_NFC_STATE_CHAM_MANAGE);
}

/*
 * Interim "searching for the Chameleon" screen for DEVICE, matching what READ
 * SLOT / SLOTS / REMOTE SCAN already show. The Chameleon Ultra only advertises
 * while awake, so the second line tells the user to press its button; without
 * this screen DEVICE looked frozen for the whole connect timeout. B cancels
 * (the button task sets s_menu_nfc_scan_cancel_requested), which unwinds
 * cham_open_() and powers the BLE radio back down via chameleon_link_close().
 */
static void menu_nfc_draw_cham_searching_(const char* line, uint16_t step, uint16_t total)
{
    uint8_t fill_w = 0U;

    menu_nfc_ui_begin_("DEVICE");
    poom_ui_text_draw(4, 18, (line != NULL) ? line : "Searching", WHITE);
    poom_ui_text_draw(4, 27, "Press Chameleon btn", WHITE);

    poom_arduboy_draw_rect(MENU_NFC_BUSY_BAR_X, MENU_NFC_BUSY_BAR_Y, MENU_NFC_BUSY_BAR_W, MENU_NFC_BUSY_BAR_H, WHITE);
    if((total > 0U) && (step > 0U))
    {
        if(step > total)
        {
            step = total;
        }
        fill_w = (uint8_t)(((uint16_t)(MENU_NFC_BUSY_BAR_W - 2) * step) / total);
        if(fill_w > 0U)
        {
            poom_arduboy_fill_rect(MENU_NFC_BUSY_BAR_X + 1, MENU_NFC_BUSY_BAR_Y + 1,
                                   fill_w, MENU_NFC_BUSY_BAR_H - 2, WHITE);
        }
    }
    menu_nfc_ui_finish_(NULL, NULL, "CANCEL", 0, 1);
}

static void menu_nfc_cham_device_progress_(const char* line, uint8_t step, uint8_t total, void* ctx)
{
    (void)ctx;
    menu_nfc_draw_cham_searching_(line, step, total);
}

/** Runs in the UI task: reads the Chameleon's battery, then shows device status. */
static void menu_nfc_cham_device_run_(void)
{
    const char* line1 = NULL;
    const char* line2 = NULL;
    chameleon_link_result_t result;

    poom_nfc_emulator_stop();
    s_cham_link_used = true;
    s_cham_batt_ok = false;
    result = chameleon_link_battery(&s_cham_batt_pct, &s_cham_batt_mv,
                                    menu_nfc_cham_device_progress_, menu_nfc_cham_cancel_, NULL);
    s_menu_nfc_scan_cancel_requested = false;

    if(result == CHAMELEON_LINK_CANCELLED)
    {
        s_state = MENU_NFC_STATE_CHAM_MENU;
        menu_nfc_request_redraw_();
        return;
    }
    if(result == CHAMELEON_LINK_OK)
    {
        s_cham_batt_ok = true;
    }
    /* The link opened even when the battery command is unsupported, so still show
     * firmware and link state; only a real connection failure is a hard error. */
    if((result == CHAMELEON_LINK_OK) || (result == CHAMELEON_LINK_ERR_REFUSED) ||
       (result == CHAMELEON_LINK_ERR_UNSUPPORTED))
    {
        /* The link is up, so grab the firmware version for the DEVICE screen. */
        (void)chameleon_link_fetch_fw_version();
        s_state = MENU_NFC_STATE_CHAM_DEVICE;
        menu_nfc_request_redraw_();
        return;
    }
    chameleon_link_result_text(result, &line1, &line2);
    menu_nfc_set_info_return_(line1, line2, MENU_NFC_STATE_CHAM_MENU);
}

#define CHAM_MENU_COUNT (5U)

/*
 * CHAMELEON menu order. The user presses R in the menu to pick up the selected
 * entry, Up/Down to move it, A to save, B to cancel. The order is kept as a
 * permutation of the entry indices below. NVS is the primary copy (so the menu
 * never waits on the card); a small SD text file, matched by label, brings the
 * order back after an NVS erase or a full reflash, exactly like the main menu.
 */
static const char *const s_cham_menu_labels[CHAM_MENU_COUNT] = {
    "READ SLOT", "SEND A TAG", "REMOTE SCAN", "SLOTS", "DEVICE"};
static uint8_t s_cham_order[CHAM_MENU_COUNT];
static uint8_t s_cham_order_backup[CHAM_MENU_COUNT];
static bool    s_cham_reordering = false;
static bool    s_cham_order_loaded = false;

#define CHAM_ORDER_NVS_NS  "nfc_cham"
#define CHAM_ORDER_NVS_KEY "menu_order"
#define CHAM_ORDER_SD_DIR  "/poom"
#define CHAM_ORDER_SD_FILE SD_CARD_PATH "/poom/cham_order.txt"
#define CHAM_ORDER_SD_TMP  SD_CARD_PATH "/poom/cham_order.tmp"

static void cham_order_defaults_(void)
{
    for(uint8_t i = 0U; i < CHAM_MENU_COUNT; i++)
    {
        s_cham_order[i] = i;
    }
}

static bool cham_order_valid_(void)
{
    uint8_t seen = 0U;
    for(uint8_t i = 0U; i < CHAM_MENU_COUNT; i++)
    {
        const uint8_t v = s_cham_order[i];
        if((v >= CHAM_MENU_COUNT) || ((seen & (uint8_t)(1U << v)) != 0U))
        {
            return false;
        }
        seen |= (uint8_t)(1U << v);
    }
    return true;
}

/* Display position -> entry index in s_cham_menu_labels. */
static uint8_t cham_order_index_(uint8_t position)
{
    return (position < CHAM_MENU_COUNT) ? s_cham_order[position] : position;
}

static void cham_order_swap_(uint8_t a, uint8_t b)
{
    if((a < CHAM_MENU_COUNT) && (b < CHAM_MENU_COUNT))
    {
        const uint8_t tmp = s_cham_order[a];
        s_cham_order[a] = s_cham_order[b];
        s_cham_order[b] = tmp;
    }
}

static bool cham_order_sd_ready_(void)
{
    if(sd_card_is_not_mounted())
    {
        sd_card_begin();
        if(sd_card_mount() != ESP_OK)
        {
            return false;
        }
    }
    return true;
}

/* Writes the current order to the SD card, one label per line. */
static void cham_order_backup_to_sd_(void)
{
    FILE *f;
    bool ok;

    if(!cham_order_sd_ready_())
    {
        return;
    }
    (void)sd_card_create_dir(CHAM_ORDER_SD_DIR);
    f = fopen(CHAM_ORDER_SD_TMP, "w");
    if(f == NULL)
    {
        return;
    }
    ok = fputs("# POOM Chameleon menu order; restored when NVS is lost.\n", f) >= 0;
    for(uint8_t pos = 0U; ok && (pos < CHAM_MENU_COUNT); pos++)
    {
        ok = fprintf(f, "%s\n", s_cham_menu_labels[cham_order_index_(pos)]) >= 0;
    }
    if(fclose(f) != 0)
    {
        ok = false;
    }
    if(ok)
    {
        /* FAT cannot rename over an existing file. */
        (void)remove(CHAM_ORDER_SD_FILE);
        (void)rename(CHAM_ORDER_SD_TMP, CHAM_ORDER_SD_FILE);
    }
    else
    {
        (void)remove(CHAM_ORDER_SD_TMP);
    }
}

/*
 * Restores the order from the SD backup, matched by label so a firmware that
 * adds or removes entries keeps the order of the ones that remain. Entries the
 * file does not name are appended in default order. Returns true on success.
 */
static bool cham_order_restore_from_sd_(void)
{
    FILE *f;
    char line[40];
    uint8_t pos = 0U;
    uint8_t used = 0U;
    bool found_any = false;

    if(!cham_order_sd_ready_())
    {
        return false;
    }
    f = fopen(CHAM_ORDER_SD_FILE, "r");
    if(f == NULL)
    {
        f = fopen(CHAM_ORDER_SD_TMP, "r");
    }
    if(f == NULL)
    {
        return false;
    }
    while((pos < CHAM_MENU_COUNT) && (fgets(line, sizeof(line), f) != NULL))
    {
        size_t len = strlen(line);
        while((len > 0U) && ((line[len - 1U] == '\n') || (line[len - 1U] == '\r') ||
                             (line[len - 1U] == ' ')))
        {
            line[--len] = '\0';
        }
        if((len == 0U) || (line[0] == '#'))
        {
            continue;
        }
        for(uint8_t i = 0U; i < CHAM_MENU_COUNT; i++)
        {
            if(((used & (uint8_t)(1U << i)) == 0U) &&
               (strcmp(line, s_cham_menu_labels[i]) == 0))
            {
                s_cham_order[pos++] = i;
                used |= (uint8_t)(1U << i);
                found_any = true;
                break;
            }
        }
    }
    (void)fclose(f);
    if(!found_any)
    {
        return false;
    }
    for(uint8_t i = 0U; i < CHAM_MENU_COUNT; i++)
    {
        if((used & (uint8_t)(1U << i)) == 0U)
        {
            s_cham_order[pos++] = i;
        }
    }
    if(!cham_order_valid_())
    {
        cham_order_defaults_();
        return false;
    }
    return true;
}

static void cham_order_save_nvs_(void)
{
    nvs_handle_t h;
    if(!cham_order_valid_())
    {
        return;
    }
    if(nvs_open(CHAM_ORDER_NVS_NS, NVS_READWRITE, &h) == ESP_OK)
    {
        if(nvs_set_blob(h, CHAM_ORDER_NVS_KEY, s_cham_order, CHAM_MENU_COUNT) == ESP_OK)
        {
            (void)nvs_commit(h);
        }
        nvs_close(h);
    }
}

/* Loads the order once per boot: NVS first, then the SD backup, then defaults. */
static void cham_order_load_(void)
{
    nvs_handle_t h;
    bool have = false;

    s_cham_order_loaded = true;
    cham_order_defaults_();
    if(nvs_open(CHAM_ORDER_NVS_NS, NVS_READONLY, &h) == ESP_OK)
    {
        size_t n = CHAM_MENU_COUNT;
        if((nvs_get_blob(h, CHAM_ORDER_NVS_KEY, s_cham_order, &n) == ESP_OK) &&
           (n == CHAM_MENU_COUNT) && cham_order_valid_())
        {
            have = true;
        }
        else
        {
            cham_order_defaults_();
        }
        nvs_close(h);
    }
    if(!have)
    {
        /* NVS missing/erased (e.g. after a full flash): fall back to the SD
         * backup and, if it restored, write it to NVS so later boots skip SD. */
        if(cham_order_restore_from_sd_())
        {
            cham_order_save_nvs_();
        }
    }
}

static void cham_order_save_(void)
{
    cham_order_save_nvs_();
    cham_order_backup_to_sd_();
}

/*
 * Three-row scroll window shared by the CHAMELEON menu and the slot lists.
 * Moving the highlight inside the visible rows does not scroll; the window
 * slides by one only when the highlight would otherwise leave it. *top is kept
 * between draws, so scrolling up tracks the selection row for row instead of
 * holding it at the bottom while the list slides underneath. Returns the index
 * of the first visible row. Also covers the top/bottom wrap: a selection that
 * jumps to the far end sits more than a window away, so the window follows it.
 */

static void menu_nfc_draw_cham_send_folder_(void)
{
    static const char *const labels[2] = {"Amiibo", "NFC tags"};
    const uint8_t sel = (s_cham_send_folder < 2U) ? s_cham_send_folder : 0U;

    menu_nfc_ui_begin_("SEND A TAG");
    const poom_ui_list_t list = {
        .items = labels,
        .count = 2U,
        .selected = sel,
        .visible_rows = 5U,
    };
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_("CHOOSE", "OPEN", "BACK", 0, 1);
}

static void menu_nfc_draw_cham_menu_(void)
{
    const uint8_t sel = (s_cham_menu_sel < CHAM_MENU_COUNT) ? s_cham_menu_sel : 0U;
    const char *items[CHAM_MENU_COUNT];
    char pickbuf[24];
    uint8_t i;

    for(i = 0U; i < CHAM_MENU_COUNT; i++)
    {
        items[i] = s_cham_menu_labels[cham_order_index_(i)];
    }
    if(s_cham_reordering)
    {
        /* Mark the grabbed row so the move is visible on the inverted line. */
        (void)snprintf(pickbuf, sizeof(pickbuf), ">%.20s", items[sel]);
        items[sel] = pickbuf;
    }

    menu_nfc_ui_begin_("CHAMELEON CONSOLE");
    const poom_ui_list_t list = {
        .items = items,
        .count = CHAM_MENU_COUNT,
        .selected = sel,
        .visible_rows = 5U,
    };
    poom_ui_list_draw(&list);
    poom_ui_frame_page(&s_menu_nfc_ui, 0, 1);
    if(s_cham_reordering)
    {
        poom_ui_frame_controls_ex(&s_menu_nfc_ui, "MOVE", "SAVE", NULL, "CANCEL");
    }
    else
    {
        /* Four controls share the 122 px footer: the full "CHOOSE"/"SELECT"
         * left no gap, so "MOVE" ran into its neighbours. Keep the menu's
         * CHOOSE/SELECT wording but abbreviate A to "SEL" so the four fit with
         * a ~4 px gap each. */
        poom_ui_frame_controls_ex(&s_menu_nfc_ui, "CHOOSE", "SEL", "MOVE", "BACK");
    }
    poom_ui_frame_finish(&s_menu_nfc_ui);
    poom_arduboy_display();
}

/** Slot manager: all 8 slots with active marker and HF/LF enabled flags. */
static void menu_nfc_draw_cham_manage_(void)
{
    char rows[CHAMELEON_LINK_SLOT_COUNT][22];
    const char *items[CHAMELEON_LINK_SLOT_COUNT];
    char label[CHAMELEON_SLOT_NICK_MAX + 1];
    uint8_t i;

    for(i = 0U; i < CHAMELEON_LINK_SLOT_COUNT; i++)
    {
        chameleon_link_slot_label(&s_cham_slots[i], label, sizeof(label));
        (void)snprintf(rows[i], sizeof(rows[i]), "%u%c%c%c %.11s", (unsigned)(i + 1U),
                       s_cham_slots[i].active ? '*' : ' ',
                       s_cham_slots[i].hf_enabled ? 'H' : '-',
                       s_cham_slots[i].lf_enabled ? 'L' : '-',
                       label);
        items[i] = rows[i];
    }

    menu_nfc_ui_begin_("SLOTS");
    const poom_ui_list_t list = {
        .items = items,
        .count = CHAMELEON_LINK_SLOT_COUNT,
        .selected = s_cham_slot,
        .visible_rows = 5U,
    };
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_("CHOOSE", "ACTIONS", "BACK", 0, 1);
}

/** Per-slot actions submenu: set active, toggle HF/LF, rename. */
static void menu_nfc_draw_cham_slot_actions_(void)
{
    char title[12];
    const char *items[5];

    (void)snprintf(title, sizeof(title), "SLOT %u", (unsigned)(s_cham_slot + 1U));
    items[0] = "Set active";
    items[1] = s_cham_slots[s_cham_slot].hf_enabled ? "HF: turn off" : "HF: turn on";
    items[2] = s_cham_slots[s_cham_slot].lf_enabled ? "LF: turn off" : "LF: turn on";
    items[3] = "Rename";
    items[4] = "Back";

    menu_nfc_ui_begin_(title);
    const poom_ui_list_t list = {
        .items = items,
        .count = 5U,
        .selected = s_cham_act_sel,
        .visible_rows = 5U,
    };
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_("CHOOSE", "DO", "BACK", 0, 1);
}

/** Device status: link state, firmware and battery. */
static void menu_nfc_draw_cham_device_(void)
{
    char line[24];
    const char* fw = chameleon_link_fw_version();

    menu_nfc_ui_begin_("DEVICE");

    (void)snprintf(line, sizeof(line), "Link: %s",
                   chameleon_link_is_connected() ? "connected" : "down");
    poom_arduboy_set_cursor(4, 16);
    (void)poom_arduboy_print(line);

    (void)snprintf(line, sizeof(line), "Firmware: %.10s", (fw[0] != '\0') ? fw : "?");
    poom_arduboy_set_cursor(4, 28);
    (void)poom_arduboy_print(line);

    if(s_cham_batt_ok)
    {
        /* Worst case "Battery: 100% 65535mV" = 21 chars, fits line's 24. */
        (void)snprintf(line, sizeof(line), "Battery: %u%% %umV",
                       (unsigned)s_cham_batt_pct, (unsigned)s_cham_batt_mv);
    }
    else
    {
        (void)snprintf(line, sizeof(line), "Battery: n/a");
    }
    poom_arduboy_set_cursor(4, 40);
    (void)poom_arduboy_print(line);

    menu_nfc_ui_finish_(NULL, "REFRESH", "BACK", 0, 1);
}

static void menu_nfc_draw_cham_slot_(void)
{
    char rows[CHAMELEON_LINK_SLOT_COUNT][22];
    const char *items[CHAMELEON_LINK_SLOT_COUNT];
    char label[CHAMELEON_SLOT_NICK_MAX + 1];
    uint8_t i;

    for(i = 0U; i < CHAMELEON_LINK_SLOT_COUNT; i++)
    {
        chameleon_link_slot_label(&s_cham_slots[i], label, sizeof(label));
        (void)snprintf(rows[i], sizeof(rows[i]), "%u%c%.15s", (unsigned)(i + 1U),
                       s_cham_slots[i].active ? '*' : ' ', label);
        items[i] = rows[i];
    }

    menu_nfc_ui_begin_("READ SLOT");
    const poom_ui_list_t list = {
        .items = items,
        .count = CHAMELEON_LINK_SLOT_COUNT,
        .selected = s_cham_slot,
        .visible_rows = 5U,
    };
    poom_ui_list_draw(&list);
    menu_nfc_ui_finish_("CHOOSE", "INFO", "BACK", 0, 1);
}

/** One short word for a slot's tag class. */
static const char* menu_nfc_cham_kind_text_(chameleon_slot_kind_t kind)
{
    switch(kind)
    {
        case CHAMELEON_SLOT_NTAG:   return "NTAG/UL";
        case CHAMELEON_SLOT_MIFARE: return "MIFARE Classic";
        case CHAMELEON_SLOT_LF:     return "125kHz LF";
        case CHAMELEON_SLOT_OTHER:  return "Other tag";
        default:                    return "Empty";
    }
}

/** Shows the details of the selected slot (point: A on a slot = info, not save). */
static void menu_nfc_draw_cham_slot_info_(void)
{
    const chameleon_slot_info_t* slot = &s_cham_slots[s_cham_slot];
    char label[CHAMELEON_SLOT_NICK_MAX + 1];
    char line[32];
    const bool can_save = (slot->kind == CHAMELEON_SLOT_NTAG);

    menu_nfc_ui_begin_("SLOT INFO");
    chameleon_link_slot_label(slot, label, sizeof(label));

    (void)snprintf(line, sizeof(line), "Slot %u%s", (unsigned)(s_cham_slot + 1U),
                   slot->active ? " (active)" : "");
    poom_arduboy_set_cursor(4, 14);
    (void)poom_arduboy_print(line);

    (void)snprintf(line, sizeof(line), "%.20s", label);
    poom_arduboy_set_cursor(4, 24);
    (void)poom_arduboy_print(line);

    (void)snprintf(line, sizeof(line), "Type: %s", menu_nfc_cham_kind_text_(slot->kind));
    poom_arduboy_set_cursor(4, 34);
    (void)poom_arduboy_print(line);

    (void)snprintf(line, sizeof(line), "HF:%s  LF:%s",
                   slot->hf_enabled ? "on" : "off", slot->lf_enabled ? "on" : "off");
    poom_arduboy_set_cursor(4, 44);
    (void)poom_arduboy_print(line);

    menu_nfc_ui_finish_(NULL, can_save ? "SAVE SD" : NULL, "BACK", 0, 1);
}

/** Shows what a remote scan read and offers keep-on-SD or discard (point 6). */
static void menu_nfc_draw_cham_scan_result_(void)
{
    const char* name = s_cham_scan_path;
    const char* slash;
    char line[22];

    menu_nfc_ui_begin_("SCANNED");
    /* Show just the file name, not the whole /nfc/... path. */
    for(slash = s_cham_scan_path; *slash != '\0'; slash++)
    {
        if(*slash == '/')
        {
            name = slash + 1;
        }
    }

    /* Row 1: the confirmed chip type only. We never guess "Amiibo" here: a blank
     * NTAG215 carries the same capability container as a real one, so the CC is
     * not proof, and there is no on-device way to verify the signature. Showing
     * the plain chip type keeps the screen to what the scan actually knows. */
    (void)snprintf(line, sizeof(line), "%.20s",
                   (s_cham_scan_info.type[0] != '\0') ? s_cham_scan_info.type : "Type 2 tag");
    poom_arduboy_set_cursor(4, 13);
    (void)poom_arduboy_print(line);

    /* Row 2: UID. Show up to 7 bytes = 14 hex chars; the buffer is sized to
     * exactly that worst case so the compiler can bound "UID %s" below line's
     * 22 bytes ("UID " + 14 + NUL = 19). */
    if(s_cham_scan_info.uid_len > 0U)
    {
        char uid[15];
        size_t pos = 0U;
        uint8_t show = (s_cham_scan_info.uid_len > 7U) ? 7U : s_cham_scan_info.uid_len;
        for(uint8_t i = 0U; (i < show) && (pos + 2U < sizeof(uid)); i++)
        {
            pos += (size_t)snprintf(&uid[pos], sizeof(uid) - pos, "%02X",
                                    s_cham_scan_info.uid[i]);
        }
        uid[sizeof(uid) - 1U] = '\0';
        (void)snprintf(line, sizeof(line), "UID %s", uid);
    }
    else
    {
        (void)snprintf(line, sizeof(line), "UID n/a");
    }
    poom_arduboy_set_cursor(4, 23);
    (void)poom_arduboy_print(line);

    if(s_cham_scan_info.identified_only)
    {
        /* Named from ATQA/SAK but not page-dumped (e.g. MIFARE Classic): say so
         * instead of showing an empty size and a phantom saved file. */
        poom_arduboy_set_cursor(4, 33);
        (void)poom_arduboy_print(F("Read not supported"));
        poom_arduboy_set_cursor(4, 43);
        (void)poom_arduboy_print(F("for this card"));
        menu_nfc_ui_finish_(NULL, NULL, "BACK", 0, 1);
        return;
    }

    /* Row 3: size (pages + bytes). Own buffer so the two %u (bounded at 10
     * digits each by the compiler) can never trip format-truncation. */
    {
        char sz[32];
        (void)snprintf(sz, sizeof(sz), "%u pg  %u bytes",
                       (unsigned)s_cham_scan_info.pages,
                       (unsigned)s_cham_scan_info.bytes);
        poom_arduboy_set_cursor(4, 33);
        (void)poom_arduboy_print(sz);
    }

    /* Row 4: the file it was saved as on the SD card. */
    (void)snprintf(line, sizeof(line), "%.20s", (name[0] != '\0') ? name : "saved /nfc");
    poom_arduboy_set_cursor(4, 43);
    (void)poom_arduboy_print(line);

    menu_nfc_ui_finish_(NULL, "KEEP", "DISCARD", 0, 1);
}

static void menu_nfc_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx)
{
    (void)user_ctx;

    if ((msg == NULL) || (msg->len < sizeof(menu_nfc_button_msg_t)))
    {
        return;
    }

    menu_nfc_button_msg_t ev;
    (void)memcpy(&ev, msg->data, sizeof(ev));

    if(s_state == MENU_NFC_STATE_AMIIBO_KEYBOARD)
    {
        /* Keyboard shortcuts: tap B deletes, hold B goes back, hold A is OK. */
        const uint8_t key = poom_ui_keyboard_map_event(ev.button, ev.event);
        if(key == POOM_UI_KEYBOARD_KEY_NONE)
        {
            return;
        }
        ev.button = key;
    }
    else if (ev.event != BUTTON_SINGLE_CLICK)
    {
        return;
    }

    if(s_menu_nfc_mifare_read_active || s_menu_nfc_t2t_read_active ||
       s_state == MENU_NFC_STATE_AMIIBO_SCANNING ||
       s_state == MENU_NFC_STATE_AMIIBO_SYNCING ||
       s_state == MENU_NFC_STATE_AMIIBO_SENDING ||
       s_state == MENU_NFC_STATE_CHAM_SLOT_LOAD ||
       s_state == MENU_NFC_STATE_CHAM_READING ||
       s_state == MENU_NFC_STATE_CHAM_SCANNING ||
       s_state == MENU_NFC_STATE_CHAM_MANAGE_LOAD ||
       s_state == MENU_NFC_STATE_CHAM_MANAGE_ACT ||
       s_state == MENU_NFC_STATE_CHAM_RENAME_SAVE ||
       s_state == MENU_NFC_STATE_CHAM_DEVICE_LOAD)
    {
        if(ev.button == BTN_B)
        {
            s_menu_nfc_scan_cancel_requested = true;
            menu_nfc_request_redraw_();
        }
        return;
    }

    if (ev.button == BTN_B)
    {
        if (s_state == MENU_NFC_STATE_MAIN)
        {
            s_menu_nfc_exit_requested = true;
        }
        else if (s_state == MENU_NFC_STATE_EMULATE_RUNNING)
        {
            menu_nfc_emu_stop_();
            s_state = s_emu_running_return_state;
        }
        else if(s_state == MENU_NFC_STATE_AMIIBO_KEYBOARD)
        {
            s_state = MENU_NFC_STATE_AMIIBO_ACTIONS;
        }
        else if(s_state == MENU_NFC_STATE_AMIIBO_ACTIONS)
        {
            s_state = MENU_NFC_STATE_AMIIBO_RESULT;
        }
        else if(s_state == MENU_NFC_STATE_AMIIBO_SEARCH_KB)
        {
            s_state = MENU_NFC_STATE_AMIIBO_LIST;
        }
        else if(s_state == MENU_NFC_STATE_AMIIBO_SEARCHING)
        {
        }
        else if((s_state == MENU_NFC_STATE_AMIIBO_LIST) && s_amiibo->results)
        {
            /* Leave the results and land back on the Search row. */
            menu_nfc_amiibo_load_files_(NULL);
            s_amiibo->list_sel = 0;
        }
        else if((s_state == MENU_NFC_STATE_AMIIBO_LIST) && menu_nfc_amiibo_in_subfolder_())
        {
            menu_nfc_amiibo_go_up_();
        }
        else if(s_state == MENU_NFC_STATE_CHAM_MENU)
        {
            if(s_cham_reordering)
            {
                /* Cancel the move: put the order back the way it was. */
                memcpy(s_cham_order, s_cham_order_backup, sizeof(s_cham_order));
                s_cham_reordering = false;
            }
            else if(s_cham_top_level)
            {
                s_menu_nfc_exit_requested = true;
            }
            else
            {
                s_state = MENU_NFC_STATE_MAIN;
            }
        }
        else if(s_state == MENU_NFC_STATE_CHAM_SEND_FOLDER)
        {
            /* Leaving SEND mode: free the amiibo context taken on entry. */
            menu_nfc_amiibo_ctx_release_();
            s_cham_send_active = false;
            s_state = MENU_NFC_STATE_CHAM_MENU;
        }
        else if(s_state == MENU_NFC_STATE_CHAM_SLOT)
        {
            s_state = MENU_NFC_STATE_CHAM_MENU;
        }
        else if(s_state == MENU_NFC_STATE_CHAM_SLOT_INFO)
        {
            s_state = MENU_NFC_STATE_CHAM_SLOT;
        }
        else if(s_state == MENU_NFC_STATE_CHAM_SCAN_RESULT)
        {
            /* B = Discard: delete the just-saved tag from the SD card. */
            if(s_cham_scan_path[0] != '\0')
            {
                char abs_path[sizeof(SD_CARD_PATH) + sizeof(s_cham_scan_path)];
                (void)snprintf(abs_path, sizeof(abs_path), "%s%s", SD_CARD_PATH,
                               s_cham_scan_path);
                (void)unlink(abs_path);
                s_cham_scan_path[0] = '\0';
            }
            s_state = MENU_NFC_STATE_CHAM_MENU;
        }
        else if(s_state == MENU_NFC_STATE_CHAM_MANAGE)
        {
            s_state = MENU_NFC_STATE_CHAM_MENU;
        }
        else if(s_state == MENU_NFC_STATE_CHAM_SLOT_ACTIONS)
        {
            s_state = MENU_NFC_STATE_CHAM_MANAGE;
        }
        else if(s_state == MENU_NFC_STATE_CHAM_RENAME_KB)
        {
            s_state = MENU_NFC_STATE_CHAM_SLOT_ACTIONS;
        }
        else if(s_state == MENU_NFC_STATE_CHAM_DEVICE)
        {
            s_state = MENU_NFC_STATE_CHAM_MENU;
        }
        else if(s_state == MENU_NFC_STATE_AMIIBO_SLOT)
        {
            s_state = s_cham_send_return_state;
        }
        else if(s_state == MENU_NFC_STATE_AMIIBO_LIST ||
                s_state == MENU_NFC_STATE_AMIIBO_RESULT ||
                s_state == MENU_NFC_STATE_AMIIBO_SCANNING ||
                s_state == MENU_NFC_STATE_AMIIBO_SYNCING)
        {
            s_menu_nfc_scan_cancel_requested = true;
            if(s_cham_send_active && (s_state == MENU_NFC_STATE_AMIIBO_LIST))
            {
                /* SEND A TAG file list: B returns to the folder picker. */
                s_state = MENU_NFC_STATE_CHAM_SEND_FOLDER;
            }
            else
            {
                s_cham_send_active = false;
                s_state = MENU_NFC_STATE_AMIIBO_MENU;
            }
        }
        else if(s_state == MENU_NFC_STATE_AMIIBO_MENU)
        {
            menu_nfc_amiibo_ctx_release_();
            s_state = MENU_NFC_STATE_MAIN;
        }
        else if(s_state == MENU_NFC_STATE_MIFARE_MENU)
        {
            s_menu_nfc_payment_mode = false;
            s_menu_nfc_mifare_mode = false;
            s_state = MENU_NFC_STATE_MAIN;
        }
        else if(s_state == MENU_NFC_STATE_SCAN_READY)
        {
            menu_nfc_scan_meta_release_();
            s_menu_nfc_payment_mode = false;
            s_menu_nfc_mifare_mode = false;
            s_state = MENU_NFC_STATE_MAIN;
        }
        else if ((s_state == MENU_NFC_STATE_EMULATE_LIST) || (s_state == MENU_NFC_STATE_EMULATE_SD_LIST))
        {
            if(s_cham_send_active && (s_state == MENU_NFC_STATE_EMULATE_SD_LIST))
            {
                /* SEND NFC tag list: B returns to the folder picker. */
                s_state = MENU_NFC_STATE_CHAM_SEND_FOLDER;
            }
            else
            {
                s_state = MENU_NFC_STATE_EMULATE_SOURCE;
            }
        }
        else if(s_state == MENU_NFC_STATE_RESTORE_MODE)
        {
            s_state = MENU_NFC_STATE_RESTORE_SD_LIST;
        }
        else if(s_state == MENU_NFC_STATE_RESTORE_SD_LIST)
        {
            s_state = MENU_NFC_STATE_MIFARE_MENU;
        }
        else if (s_state == MENU_NFC_STATE_SCAN_INFO)
        {
            if(menu_nfc_scan_primary_state_() == MENU_NFC_STATE_SCAN_INFO)
            {
                menu_nfc_scan_meta_release_();
                s_menu_nfc_payment_mode = false;
                s_menu_nfc_mifare_mode = false;
                s_state = MENU_NFC_STATE_MAIN;
            }
            else
            {
                s_state = MENU_NFC_STATE_SCAN_RESULT;
            }
        }
        else if (s_state == MENU_NFC_STATE_INFO)
        {
            s_state = s_info_return_state;
        }
        else if(s_state == MENU_NFC_STATE_SCAN_SCANNING)
        {
            s_menu_nfc_scan_cancel_requested = true;
        }
        else if(s_state == MENU_NFC_STATE_SCAN_RESULT)
        {
            menu_nfc_scan_meta_release_();
            s_menu_nfc_payment_mode = false;
            s_menu_nfc_mifare_mode = false;
            s_state = MENU_NFC_STATE_MAIN;
        }
        else if (s_state == MENU_NFC_STATE_SCAN_ACTIONS)
        {
            s_state = menu_nfc_scan_primary_state_();
        }
        else if(s_state == MENU_NFC_STATE_EMV_APP_SELECT)
        {
            if(s_menu_nfc_payment_mode)
            {
                menu_nfc_scan_meta_release_();
                s_menu_nfc_payment_mode = false;
                s_menu_nfc_mifare_mode = false;
                s_state = MENU_NFC_STATE_MAIN;
            }
            else
            {
                if(s_scan_meta != NULL)
                {
                    free(s_scan_meta->emv_apps);
                    s_scan_meta->emv_apps = NULL;
                    s_scan_meta->emv_app_count = 0U;
                }
                s_state = MENU_NFC_STATE_SCAN_ACTIONS;
            }
        }
        else if (s_state == MENU_NFC_STATE_EMULATE_SOURCE)
        {
            s_state = MENU_NFC_STATE_MAIN;
        }
        else
        {
            s_state = MENU_NFC_STATE_MAIN;
        }
        menu_nfc_request_redraw_();
        return;
    }

    if (s_state == MENU_NFC_STATE_MAIN)
    {
        if (ev.button == BTN_UP)
        {
            if (s_opt > 0)
            {
                s_opt = (menu_nfc_opt_t)((int)s_opt - 1);
            }
        }
        else if (ev.button == BTN_DOWN)
        {
            if (((int)s_opt + 1) < (int)MENU_NFC_OPT_COUNT)
            {
                s_opt = (menu_nfc_opt_t)((int)s_opt + 1);
            }
        }
        else if (ev.button == BTN_A)
        {
            if (s_opt == MENU_NFC_OPT_SCAN)
            {
                s_menu_nfc_payment_mode = false;
                s_menu_nfc_mifare_mode = false;
                if(!menu_nfc_scan_meta_acquire_())
                {
                    menu_nfc_set_info_return_("No RAM for read", "", MENU_NFC_STATE_MAIN);
                    return;
                }
                s_menu_nfc_scan_cancel_requested = false;
                s_state = MENU_NFC_STATE_SCAN_READY;
            }
            else if(s_opt == MENU_NFC_OPT_PAYMENT)
            {
                s_menu_nfc_payment_mode = true;
                s_menu_nfc_mifare_mode = false;
                if(!menu_nfc_scan_meta_acquire_())
                {
                    menu_nfc_set_info_return_("No RAM for payment", "", MENU_NFC_STATE_MAIN);
                    return;
                }
                s_menu_nfc_scan_cancel_requested = false;
                s_state = MENU_NFC_STATE_SCAN_READY;
            }
            else if(s_opt == MENU_NFC_OPT_MIFARE)
            {
                s_menu_nfc_payment_mode = false;
                s_menu_nfc_mifare_mode = true;
                s_menu_nfc_mifare_menu_sel = 0U;
                s_state = MENU_NFC_STATE_MIFARE_MENU;
            }
            else if(s_opt == MENU_NFC_OPT_AMIIBO)
            {
                if(!menu_nfc_amiibo_ctx_acquire_())
                {
                    menu_nfc_set_info_return_("No RAM for Amiibo", "", MENU_NFC_STATE_MAIN);
                    return;
                }
                s_amiibo->menu_sel = 0U;
                s_state = MENU_NFC_STATE_AMIIBO_MENU;
            }
            else if (s_opt == MENU_NFC_OPT_EMULATE)
            {
                s_emu_source_sel = MENU_NFC_EMU_SRC_EMBEDDED;
                s_state = MENU_NFC_STATE_EMULATE_SOURCE;
            }
            else if (s_opt == MENU_NFC_OPT_STORAGE)
            {
                menu_nfc_load_store_cache_();
                s_state = MENU_NFC_STATE_STORAGE_LIST;
            }
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_MIFARE_MENU)
    {
        if((ev.button == BTN_UP) && (s_menu_nfc_mifare_menu_sel > 0U))
        {
            s_menu_nfc_mifare_menu_sel--;
        }
        else if((ev.button == BTN_DOWN) && (s_menu_nfc_mifare_menu_sel < 1U))
        {
            s_menu_nfc_mifare_menu_sel++;
        }
        else if(ev.button == BTN_A)
        {
            if(s_menu_nfc_mifare_menu_sel == 0U)
            {
                if(!menu_nfc_scan_meta_acquire_())
                {
                    menu_nfc_set_info_return_("No RAM for MIFARE", "", MENU_NFC_STATE_MIFARE_MENU);
                    return;
                }
                s_menu_nfc_scan_cancel_requested = false;
                s_state = MENU_NFC_STATE_SCAN_READY;
            }
            else
            {
                menu_nfc_sd_load_items_(MENU_NFC_SD_ITEM_MFC_DUMP);
                s_state = MENU_NFC_STATE_RESTORE_SD_LIST;
            }
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_SCAN_READY)
    {
        if(ev.button == BTN_A)
        {
            s_menu_nfc_scan_cancel_requested = false;
            s_menu_nfc_scan_requested = true;
            s_state = MENU_NFC_STATE_SCAN_SCANNING;
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_AMIIBO_MENU)
    {
        if((ev.button == BTN_UP) && (s_amiibo->menu_sel > 0U))
        {
            s_amiibo->menu_sel--;
        }
        else if((ev.button == BTN_DOWN) && ((s_amiibo->menu_sel + 1U) < MENU_NFC_AMIIBO_COUNT))
        {
            s_amiibo->menu_sel++;
        }
        else if(ev.button == BTN_A)
        {
            if(s_amiibo->menu_sel == MENU_NFC_AMIIBO_COPY)
            {
                s_menu_nfc_scan_cancel_requested = false;
                s_state = MENU_NFC_STATE_AMIIBO_SCANNING;
            }
            else if(s_amiibo->menu_sel == MENU_NFC_AMIIBO_USE)
            {
                (void)snprintf(s_amiibo->dir, sizeof(s_amiibo->dir), "%s",
                               MENU_NFC_AMIIBO_DIR);
                menu_nfc_amiibo_load_files_(NULL);
                s_state = MENU_NFC_STATE_AMIIBO_LIST;
            }
            else
            {
                s_menu_nfc_scan_cancel_requested = false;
                s_state = MENU_NFC_STATE_AMIIBO_SYNCING;
            }
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_AMIIBO_RESULT)
    {
        if(ev.button == BTN_A)
        {
            s_amiibo->result_sel = 0U;
            s_state = MENU_NFC_STATE_AMIIBO_ACTIONS;
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_AMIIBO_ACTIONS)
    {
        if(ev.button == BTN_UP)
        {
            s_amiibo->result_sel = 0U;
        }
        else if(ev.button == BTN_DOWN)
        {
            s_amiibo->result_sel = 1U;
        }
        else if(ev.button == BTN_A)
        {
            if(s_amiibo->result_sel == 1U)
            {
                s_menu_nfc_scan_cancel_requested = false;
                s_state = MENU_NFC_STATE_AMIIBO_SCANNING;
            }
            else if(s_amiibo->name[0] == '\0')
            {
                poom_ui_keyboard_init(&s_amiibo->keyboard, s_amiibo->name,
                                      sizeof(s_amiibo->name), "AMIIBO NAME");
                s_state = MENU_NFC_STATE_AMIIBO_KEYBOARD;
            }
            else
            {
                const esp_err_t err = menu_nfc_amiibo_save_();
                menu_nfc_set_info_return_(err == ESP_OK ? "Amiibo saved" : "Save failed",
                                          err == ESP_OK ? s_amiibo->name : "Check SD",
                                          MENU_NFC_STATE_AMIIBO_MENU);
            }
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_AMIIBO_KEYBOARD)
    {
        if(poom_ui_keyboard_handle_button(&s_amiibo->keyboard, ev.button) ==
           POOM_UI_KEYBOARD_ACTION_ACCEPT)
        {
            if(s_amiibo->name[0] == '\0')
            {
                (void)snprintf(s_amiibo->name, sizeof(s_amiibo->name),
                               "Amiibo_%s", s_amiibo->id_hex);
            }
            const esp_err_t err = menu_nfc_amiibo_save_();
            menu_nfc_set_info_return_(err == ESP_OK ? "Amiibo saved" : "Save failed",
                                      err == ESP_OK ? s_amiibo->name : "Check SD",
                                      MENU_NFC_STATE_AMIIBO_MENU);
        }
        else
        {
            poom_ui_keyboard_draw(&s_amiibo->keyboard);
        }
        return;
    }

    if(s_state == MENU_NFC_STATE_AMIIBO_SEARCHING)
    {
        return;
    }

    if(s_state == MENU_NFC_STATE_AMIIBO_SEARCH_KB)
    {
        if(poom_ui_keyboard_handle_button(&s_amiibo->keyboard, ev.button) ==
           POOM_UI_KEYBOARD_ACTION_ACCEPT)
        {
            if(s_amiibo->query[0] == '\0')
            {
                s_state = MENU_NFC_STATE_AMIIBO_LIST;
            }
            else
            {
                /* The UI task runs the search, so the SD walk stays off this callback. */
                s_state = MENU_NFC_STATE_AMIIBO_SEARCHING;
                s_menu_nfc_amiibo_search_requested = true;
            }
            menu_nfc_request_redraw_();
        }
        else
        {
            poom_ui_keyboard_draw(&s_amiibo->keyboard);
        }
        return;
    }

    if(s_state == MENU_NFC_STATE_AMIIBO_LIST)
    {
        if((ev.button == BTN_UP) && (s_amiibo->list_sel > 0))
        {
            s_amiibo->list_sel--;
            s_amiibo->scroll_started_ms = menu_nfc_now_ms_();
        }
        else if((ev.button == BTN_DOWN) &&
                ((s_amiibo->list_sel + 1) < (int16_t)s_amiibo->list_count))
        {
            s_amiibo->list_sel++;
            s_amiibo->scroll_started_ms = menu_nfc_now_ms_();
        }
        else if((ev.button == BTN_LEFT) || (ev.button == BTN_RIGHT))
        {
            menu_nfc_amiibo_page_(ev.button == BTN_RIGHT);
        }
        else if(ev.button == BTN_A)
        {
            menu_nfc_amiibo_open_selected_();
        }
        menu_nfc_request_redraw_();
        return;
    }

    if (s_state == MENU_NFC_STATE_SCAN_RESULT)
    {
        if (ev.button == BTN_A)
        {
            if((s_scan_meta != NULL) && (s_scan_meta->kind == MENU_NFC_SCAN_KIND_EMV))
            {
                menu_nfc_scan_save_to_sd_();
            }
            else
            {
                s_state = MENU_NFC_STATE_SCAN_ACTIONS;
                menu_nfc_request_redraw_();
            }
        }
        else if ((ev.button == BTN_DOWN) && (s_scan_meta != NULL) &&
                 (menu_nfc_scan_total_info_lines_() > MENU_NFC_SCAN_RESULT_VISIBLE_LINES))
        {
            s_scan_meta->info_scroll = 0U;
            s_state = MENU_NFC_STATE_SCAN_INFO;
            menu_nfc_request_redraw_();
        }
        return;
    }

    if (s_state == MENU_NFC_STATE_SCAN_INFO)
    {
        if (ev.button == BTN_A)
        {
            if((s_scan_meta != NULL) && (s_scan_meta->kind == MENU_NFC_SCAN_KIND_EMV))
            {
                menu_nfc_scan_save_to_sd_();
            }
            else
            {
                s_state = MENU_NFC_STATE_SCAN_ACTIONS;
                menu_nfc_request_redraw_();
            }
        }
        else if (ev.button == BTN_UP)
        {
            if ((s_scan_meta != NULL) && (s_scan_meta->info_scroll > 0U))
            {
                s_scan_meta->info_scroll--;
                menu_nfc_request_redraw_();
            }
        }
        else if (ev.button == BTN_DOWN)
        {
            const uint8_t total = menu_nfc_scan_total_info_lines_();
            if ((s_scan_meta != NULL) &&
                (total > MENU_NFC_SCAN_INFO_VISIBLE_LINES) &&
                ((uint8_t)(s_scan_meta->info_scroll + MENU_NFC_SCAN_INFO_VISIBLE_LINES) < total))
            {
                s_scan_meta->info_scroll++;
                menu_nfc_request_redraw_();
            }
        }
        return;
    }

    if (s_state == MENU_NFC_STATE_SCAN_ACTIONS)
    {
        if (ev.button == BTN_UP)
        {
            if ((s_scan_meta != NULL) && (s_scan_meta->action_sel > 0U))
            {
                s_scan_meta->action_sel--;
            }
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_DOWN)
        {
            if((s_scan_meta != NULL) && (s_scan_meta->action_count > 0U) &&
               ((uint8_t)(s_scan_meta->action_sel + 1U) < s_scan_meta->action_count))
            {
                s_scan_meta->action_sel++;
            }
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_A)
        {
            if((s_scan_meta != NULL) && (s_scan_meta->action_count > 0U))
            {
                const menu_nfc_scan_action_t action = menu_nfc_scan_action_selected_();
                if(action == MENU_NFC_SCAN_ACT_READ_CARD ||
                   action == MENU_NFC_SCAN_ACT_READ_AGAIN)
                {
                    s_menu_nfc_scan_cancel_requested = false;
                    s_menu_nfc_mifare_read_active = true;
                    s_menu_nfc_mifare_read_requested = true;
                    menu_nfc_request_redraw_();
                }
                else if(action == MENU_NFC_SCAN_ACT_READ_FULL)
                {
                    s_menu_nfc_scan_cancel_requested = false;
                    s_menu_nfc_t2t_read_active = true;
                    s_menu_nfc_t2t_read_requested = true;
                    menu_nfc_request_redraw_();
                }
                else
                {
                    menu_nfc_scan_run_action_(action);
                }
            }
        }
        return;
    }

    if(s_state == MENU_NFC_STATE_EMV_APP_SELECT)
    {
        if(ev.button == BTN_UP)
        {
            if(s_scan_meta != NULL && s_scan_meta->emv_app_sel > 0U)
            {
                s_scan_meta->emv_app_sel--;
            }
            menu_nfc_request_redraw_();
        }
        else if(ev.button == BTN_DOWN)
        {
            if(s_scan_meta != NULL &&
               (uint8_t)(s_scan_meta->emv_app_sel + 1U) < s_scan_meta->emv_app_count)
            {
                s_scan_meta->emv_app_sel++;
            }
            menu_nfc_request_redraw_();
        }
        else if(ev.button == BTN_A)
        {
            if(!menu_nfc_prepare_selected_emv_app_())
            {
                menu_nfc_set_info_return_(
                    "Read failed", "Hold card near", MENU_NFC_STATE_EMV_APP_SELECT);
                return;
            }
            s_scan_meta->info_scroll = 0U;
            s_state = menu_nfc_scan_primary_state_();
            menu_nfc_request_redraw_();
        }
        return;
    }

    if (s_state == MENU_NFC_STATE_EMULATE_SOURCE)
    {
        if (ev.button == BTN_UP)
        {
            if (s_emu_source_sel > 0)
            {
                s_emu_source_sel = (menu_nfc_emu_source_t)((int)s_emu_source_sel - 1);
            }
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_DOWN)
        {
            if (((int)s_emu_source_sel + 1) < (int)MENU_NFC_EMU_SRC_COUNT)
            {
                s_emu_source_sel = (menu_nfc_emu_source_t)((int)s_emu_source_sel + 1);
            }
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_A)
        {
            if (s_emu_source_sel == MENU_NFC_EMU_SRC_EMBEDDED)
            {
                menu_nfc_load_store_cache_();
                if (s_store_cache.count == 0U)
                {
                    menu_nfc_set_info_return_("No embedded cards", "Scan + Save first", MENU_NFC_STATE_EMULATE_SOURCE);
                }
                else
                {
                    s_state = MENU_NFC_STATE_EMULATE_LIST;
                    menu_nfc_request_redraw_();
                }
            }
            else if (s_emu_source_sel == MENU_NFC_EMU_SRC_SD)
            {
                menu_nfc_sd_load_items_(MENU_NFC_SD_ITEM_NFC_DUMP);
                s_state = MENU_NFC_STATE_EMULATE_SD_LIST;
                menu_nfc_request_redraw_();
            }
            else
            {
                menu_nfc_emu_start_t4t_default_(MENU_NFC_STATE_EMULATE_SOURCE);
            }
        }
        return;
    }

    if (s_state == MENU_NFC_STATE_STORAGE_LIST)
    {
        if (ev.button == BTN_UP)
        {
            s_store_selected--;
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_DOWN)
        {
            s_store_selected++;
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_RIGHT)
        {
            s_yes_selected = false;
            s_state = MENU_NFC_STATE_STORAGE_CONFIRM_CLEAR;
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_A)
        {
            s_yes_selected = true;
            s_state = MENU_NFC_STATE_STORAGE_CONFIRM_DEL;
            menu_nfc_request_redraw_();
        }
        return;
    }

    if (s_state == MENU_NFC_STATE_EMULATE_LIST)
    {
        if (ev.button == BTN_UP)
        {
            s_store_selected--;
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_DOWN)
        {
            s_store_selected++;
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_A)
        {
            menu_nfc_emu_start_selected_();
        }
        return;
    }

    if (s_state == MENU_NFC_STATE_EMULATE_SD_LIST)
    {
        if (ev.button == BTN_UP)
        {
            s_sd_dump_selected--;
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_DOWN)
        {
            s_sd_dump_selected++;
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_A && s_cham_send_active &&
                 (s_sd_dump_selected >= 0) && (s_sd_dump_selected < s_sd_dump_count))
        {
            /* Chameleon Console SEND: A sends the picked tag over BLE. */
            menu_nfc_cham_send_begin_(1U,
                                      s_sd_dump_files[s_sd_dump_selected].rel_path,
                                      s_sd_dump_files[s_sd_dump_selected].name,
                                      MENU_NFC_STATE_EMULATE_SD_LIST);
        }
        else if (ev.button == BTN_A)
        {
            if ((s_sd_dump_selected >= 0) && (s_sd_dump_selected < s_sd_dump_count))
            {
                const menu_nfc_sd_item_t *item = &s_sd_dump_files[s_sd_dump_selected];
                if(menu_nfc_sd_file_has_page_dump_(item->rel_path))
                {
                    menu_nfc_emu_start_mful_image_(item->rel_path, MENU_NFC_STATE_EMULATE_SD_LIST);
                }
                else
                {
                    poom_nfc_card_id_t id;
                    const esp_err_t err = poom_nfc_dump_load_card_id_from_sd(item->rel_path, &id);
                    if (err != ESP_OK)
                    {
                        char line1[22];
                        (void)snprintf(line1, sizeof(line1), "err=%d", (int)err);
                        menu_nfc_set_info_return_("Load failed", line1, MENU_NFC_STATE_EMULATE_SD_LIST);
                    }
                    else
                    {
                        menu_nfc_emu_start_id_(&id, true, MENU_NFC_STATE_EMULATE_SD_LIST);
                    }
                }
            }
        }
        else if (ev.button == BTN_RIGHT && (s_sd_dump_selected >= 0) &&
                 (s_sd_dump_selected < s_sd_dump_count))
        {
            menu_nfc_cham_send_begin_(1U,
                                      s_sd_dump_files[s_sd_dump_selected].rel_path,
                                      s_sd_dump_files[s_sd_dump_selected].name,
                                      MENU_NFC_STATE_EMULATE_SD_LIST);
        }
        return;
    }

    if(s_state == MENU_NFC_STATE_RESTORE_SD_LIST)
    {
        if(ev.button == BTN_UP)
        {
            s_sd_dump_selected--;
            menu_nfc_request_redraw_();
        }
        else if(ev.button == BTN_DOWN)
        {
            s_sd_dump_selected++;
            menu_nfc_request_redraw_();
        }
        else if(ev.button == BTN_A && s_sd_dump_selected >= 0 &&
                s_sd_dump_selected < s_sd_dump_count)
        {
            (void)snprintf(s_restore_rel_path, sizeof(s_restore_rel_path), "%s",
                           s_sd_dump_files[s_sd_dump_selected].rel_path);
            s_restore_write_trailers = false;
            s_state = MENU_NFC_STATE_RESTORE_MODE;
            menu_nfc_request_redraw_();
        }
        else if(ev.button == BTN_RIGHT && s_sd_dump_selected >= 0 &&
                s_sd_dump_selected < s_sd_dump_count)
        {
            menu_nfc_cham_send_begin_(2U,
                                      s_sd_dump_files[s_sd_dump_selected].rel_path,
                                      s_sd_dump_files[s_sd_dump_selected].name,
                                      MENU_NFC_STATE_RESTORE_SD_LIST);
        }
        return;
    }

    if(s_state == MENU_NFC_STATE_RESTORE_MODE)
    {
        if(ev.button == BTN_UP || ev.button == BTN_DOWN ||
           ev.button == BTN_LEFT || ev.button == BTN_RIGHT)
        {
            s_restore_write_trailers = !s_restore_write_trailers;
            menu_nfc_request_redraw_();
        }
        else if(ev.button == BTN_A)
        {
            s_menu_nfc_restore_requested = true;
            menu_nfc_request_redraw_();
        }
        return;
    }

    if ((s_state == MENU_NFC_STATE_STORAGE_CONFIRM_DEL) || (s_state == MENU_NFC_STATE_STORAGE_CONFIRM_CLEAR))
    {
        if ((ev.button == BTN_LEFT) || (ev.button == BTN_RIGHT))
        {
            s_yes_selected = !s_yes_selected;
            menu_nfc_request_redraw_();
        }
        else if (ev.button == BTN_A)
        {
            if (s_yes_selected)
            {
                if (s_state == MENU_NFC_STATE_STORAGE_CONFIRM_DEL)
                {
                    menu_nfc_do_delete_selected_();
                }
                else
                {
                    menu_nfc_do_clear_all_();
                }
            }
            else
            {
                s_state = MENU_NFC_STATE_STORAGE_LIST;
                menu_nfc_request_redraw_();
            }
        }
        return;
    }

    if(s_state == MENU_NFC_STATE_CHAM_RENAME_KB)
    {
        if(poom_ui_keyboard_handle_button(&s_cham_kb, ev.button) ==
           POOM_UI_KEYBOARD_ACTION_ACCEPT)
        {
            /* Pump the UI task so the save runs in it. */
            s_menu_nfc_scan_cancel_requested = false;
            s_state = MENU_NFC_STATE_CHAM_RENAME_SAVE;
            menu_nfc_request_redraw_();
        }
        else
        {
            poom_ui_keyboard_draw(&s_cham_kb);
        }
        return;
    }

    if(s_state == MENU_NFC_STATE_CHAM_SEND_FOLDER)
    {
        if((ev.button == BTN_UP) && (s_cham_send_folder > 0U))
        {
            s_cham_send_folder--;
        }
        else if((ev.button == BTN_DOWN) && ((s_cham_send_folder + 1U) < 2U))
        {
            s_cham_send_folder++;
        }
        else if(ev.button == BTN_A)
        {
            s_cham_send_is_amiibo = (s_cham_send_folder == 0U);
            if(s_cham_send_is_amiibo)
            {
                /* Amiibo folder uses the paged amiibo browser; A sends the
                 * picked file (see menu_nfc_amiibo_open_selected_). */
                menu_nfc_amiibo_load_files_(NULL);
                s_state = MENU_NFC_STATE_AMIIBO_LIST;
            }
            else
            {
                /* Saved NFC tags live in the SD dump list; A/RIGHT send the
                 * picked file (see the EMULATE_SD_LIST handler). */
                menu_nfc_sd_load_items_(MENU_NFC_SD_ITEM_NFC_DUMP);
                s_state = MENU_NFC_STATE_EMULATE_SD_LIST;
            }
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_CHAM_MENU)
    {
        if(ev.button == BTN_UP)
        {
            if(s_cham_reordering)
            {
                /* Carry the picked entry up; no wrap past the top row. */
                if(s_cham_menu_sel > 0U)
                {
                    cham_order_swap_(s_cham_menu_sel, (uint8_t)(s_cham_menu_sel - 1U));
                    s_cham_menu_sel--;
                }
            }
            else
            {
                /* Wrap top -> bottom, like the main menu. */
                s_cham_menu_sel = (s_cham_menu_sel == 0U)
                                      ? (uint8_t)(CHAM_MENU_COUNT - 1U)
                                      : (uint8_t)(s_cham_menu_sel - 1U);
            }
        }
        else if(ev.button == BTN_DOWN)
        {
            if(s_cham_reordering)
            {
                /* Carry the picked entry down; no wrap past the last row. */
                if(s_cham_menu_sel + 1U < CHAM_MENU_COUNT)
                {
                    cham_order_swap_(s_cham_menu_sel, (uint8_t)(s_cham_menu_sel + 1U));
                    s_cham_menu_sel++;
                }
            }
            else
            {
                /* Wrap bottom -> top. */
                s_cham_menu_sel = (uint8_t)((s_cham_menu_sel + 1U) % CHAM_MENU_COUNT);
            }
        }
        else if((ev.button == BTN_RIGHT) && !s_cham_reordering)
        {
            /* Pick up the selected entry to move it (R, like the main menu). */
            memcpy(s_cham_order_backup, s_cham_order, sizeof(s_cham_order));
            s_cham_reordering = true;
        }
        else if(ev.button == BTN_A)
        {
            if(s_cham_reordering)
            {
                /* Keep the new order (NVS + SD backup) and leave reorder mode. */
                cham_order_save_();
                s_cham_reordering = false;
            }
            else
            {
                const uint8_t pick = cham_order_index_(s_cham_menu_sel);
                s_menu_nfc_scan_cancel_requested = false;
                if(pick == 0U)
                {
                    s_state = MENU_NFC_STATE_CHAM_SLOT_LOAD;
                }
                else if(pick == 1U)
                {
                    /* SEND A TAG: open the folder picker first (Amiibo folder or
                     * NFC tags folder), then browse and send the chosen file to a
                     * Chameleon slot. s_cham_send_active routes the pick to the
                     * Chameleon send rather than POOM emulation. Close the BLE link
                     * first to free memory before the picker allocates; the send
                     * reopens it. ctx_acquire falls back to internal RAM if PSRAM
                     * is momentarily short. */
                    chameleon_link_close();
                    s_cham_link_used = false;
                    if(menu_nfc_amiibo_ctx_acquire_())
                    {
                        s_cham_send_active = true;
                        s_cham_send_folder = 0U;
                        s_state = MENU_NFC_STATE_CHAM_SEND_FOLDER;
                    }
                    else
                    {
                        menu_nfc_set_info_return_("Out of memory", "", MENU_NFC_STATE_CHAM_MENU);
                    }
                }
                else if(pick == 2U)
                {
                    s_state = MENU_NFC_STATE_CHAM_SCANNING;
                }
                else if(pick == 3U)
                {
                    s_state = MENU_NFC_STATE_CHAM_MANAGE_LOAD;
                }
                else
                {
                    s_state = MENU_NFC_STATE_CHAM_DEVICE_LOAD;
                }
            }
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_AMIIBO_SLOT)
    {
        if((ev.button == BTN_UP) || (ev.button == BTN_RIGHT))
        {
            s_cham_slot = (uint8_t)((s_cham_slot + 1U) % CHAMELEON_LINK_SLOT_COUNT);
        }
        else if((ev.button == BTN_DOWN) || (ev.button == BTN_LEFT))
        {
            s_cham_slot = (uint8_t)((s_cham_slot + CHAMELEON_LINK_SLOT_COUNT - 1U) %
                                    CHAMELEON_LINK_SLOT_COUNT);
        }
        else if(ev.button == BTN_A)
        {
            s_menu_nfc_scan_cancel_requested = false;
            s_state = MENU_NFC_STATE_AMIIBO_SENDING;
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_CHAM_MANAGE)
    {
        if((ev.button == BTN_UP) && (s_cham_slot > 0U))
        {
            s_cham_slot--;
        }
        else if((ev.button == BTN_DOWN) && (s_cham_slot + 1U < CHAMELEON_LINK_SLOT_COUNT))
        {
            s_cham_slot++;
        }
        else if(ev.button == BTN_A)
        {
            /* Open the per-slot actions submenu. */
            s_cham_act_sel = 0U;
            s_state = MENU_NFC_STATE_CHAM_SLOT_ACTIONS;
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_CHAM_SLOT_ACTIONS)
    {
        /* Items: 0 Set active, 1 HF on/off, 2 LF on/off, 3 Rename, 4 Back. */
        if(ev.button == BTN_UP)
        {
            /* Wrap top -> bottom, like the main menu. */
            s_cham_act_sel = (s_cham_act_sel == 0U) ? 4U : (uint8_t)(s_cham_act_sel - 1U);
        }
        else if(ev.button == BTN_DOWN)
        {
            /* Wrap bottom -> top. */
            s_cham_act_sel = (uint8_t)((s_cham_act_sel + 1U) % 5U);
        }
        else if(ev.button == BTN_A)
        {
            if(s_cham_act_sel == 3U)
            {
                /* Rename: seed the keyboard with the current nickname. */
                (void)snprintf(s_cham_nick, sizeof(s_cham_nick), "%.32s",
                               s_cham_slots[s_cham_slot].nick);
                poom_ui_keyboard_init(&s_cham_kb, s_cham_nick, sizeof(s_cham_nick),
                                      "Slot name");
                s_state = MENU_NFC_STATE_CHAM_RENAME_KB;
            }
            else if(s_cham_act_sel == 4U)
            {
                s_state = MENU_NFC_STATE_CHAM_MANAGE;
            }
            else
            {
                /* 0 set active, 1 toggle HF, 2 toggle LF. */
                s_cham_manage_action = s_cham_act_sel;
                s_menu_nfc_scan_cancel_requested = false;
                s_state = MENU_NFC_STATE_CHAM_MANAGE_ACT;
            }
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_CHAM_DEVICE)
    {
        if(ev.button == BTN_A)
        {
            /* A re-reads the status. */
            s_menu_nfc_scan_cancel_requested = false;
            s_state = MENU_NFC_STATE_CHAM_DEVICE_LOAD;
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_CHAM_SLOT)
    {
        if((ev.button == BTN_UP) && (s_cham_slot > 0U))
        {
            s_cham_slot--;
        }
        else if((ev.button == BTN_DOWN) && (s_cham_slot + 1U < CHAMELEON_LINK_SLOT_COUNT))
        {
            s_cham_slot++;
        }
        else if(ev.button == BTN_A)
        {
            /* Show the slot's details first; saving to SD is a choice on that
             * screen, not something A does on its own. */
            s_state = MENU_NFC_STATE_CHAM_SLOT_INFO;
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_CHAM_SLOT_INFO)
    {
        if(ev.button == BTN_A)
        {
            /* A saves the slot to the SD card, but only NTAG/Ultralight can be
             * read back; other kinds just stay on the info screen. */
            if(s_cham_slots[s_cham_slot].kind == CHAMELEON_SLOT_NTAG)
            {
                s_menu_nfc_scan_cancel_requested = false;
                s_state = MENU_NFC_STATE_CHAM_READING;
            }
        }
        menu_nfc_request_redraw_();
        return;
    }

    if(s_state == MENU_NFC_STATE_CHAM_SCAN_RESULT)
    {
        if(s_cham_scan_info.identified_only)
        {
            /* Nothing was saved, so A/B both just return. */
            s_state = MENU_NFC_STATE_CHAM_MENU;
        }
        else if(ev.button == BTN_A)
        {
            /* A = Keep: leave the just-saved tag on the SD card. */
            s_cham_scan_path[0] = '\0';
            menu_nfc_set_info_return_("Kept", "On SD /nfc", MENU_NFC_STATE_CHAM_MENU);
        }
        menu_nfc_request_redraw_();
        return;
    }

}

/**
 * @brief Runs the internal task for this menu module.
 *
 * @param[in] arg Parameter passed to the helper.
 * @return void
 */
static void menu_nfc_ui_task_(void *arg)
{
    (void)arg;

    menu_nfc_refresh_saved_count_();
    s_menu_nfc_input_dirty = true;

    while (s_menu_nfc_active)
    {
        if (s_menu_nfc_exit_requested)
        {
            menu_nfc_exit_();
            break;
        }

        if ((s_state == MENU_NFC_STATE_INFO) && (xTaskGetTickCount() >= s_info_until_tick))
        {
            s_state = s_info_return_state;
            if(s_state == MENU_NFC_STATE_MAIN)
            {
                menu_nfc_scan_meta_release_();
                s_menu_nfc_payment_mode = false;
                s_menu_nfc_mifare_mode = false;
            }
            menu_nfc_refresh_saved_count_();
            s_menu_nfc_input_dirty = true;
        }

        if (s_menu_nfc_scan_requested)
        {
            s_menu_nfc_scan_requested = false;
            s_state = MENU_NFC_STATE_SCAN_SCANNING;
            s_menu_nfc_input_dirty = true;
            menu_nfc_run_scan_();
        }

        if(s_state == MENU_NFC_STATE_AMIIBO_SCANNING)
        {
            if(s_amiibo != NULL)
            {
                menu_nfc_run_amiibo_scan_();
            }
        }

        if(s_state == MENU_NFC_STATE_AMIIBO_SYNCING)
        {
            const esp_err_t err = menu_nfc_amiibo_sync_catalog_();
            if(s_menu_nfc_scan_cancel_requested)
            {
                s_menu_nfc_scan_cancel_requested = false;
                s_state = MENU_NFC_STATE_AMIIBO_MENU;
                menu_nfc_request_redraw_();
            }
            else
            {
                menu_nfc_set_info_return_(err == ESP_OK ? "Catalog updated" : "Sync failed",
                                          err == ESP_OK ? "Saved on SD" :
                                          (err == ESP_ERR_NOT_FOUND ? "Set WiFi first" : "Check connection"),
                                          MENU_NFC_STATE_AMIIBO_MENU);
            }
        }

        if((s_state == MENU_NFC_STATE_AMIIBO_SENDING) && (s_amiibo != NULL))
        {
            menu_nfc_amiibo_send_to_chameleon_();
        }
        if(s_state == MENU_NFC_STATE_CHAM_SLOT_LOAD)
        {
            menu_nfc_cham_load_slots_run_();
        }

        if(s_state == MENU_NFC_STATE_CHAM_READING)
        {
            menu_nfc_cham_read_slot_run_();
        }

        if(s_state == MENU_NFC_STATE_CHAM_SCANNING)
        {
            menu_nfc_cham_remote_scan_run_();
        }

        if(s_state == MENU_NFC_STATE_CHAM_MANAGE_LOAD)
        {
            menu_nfc_cham_manage_load_run_();
        }

        if(s_state == MENU_NFC_STATE_CHAM_MANAGE_ACT)
        {
            menu_nfc_cham_manage_act_run_();
        }

        if(s_state == MENU_NFC_STATE_CHAM_RENAME_SAVE)
        {
            menu_nfc_cham_rename_save_run_();
        }

        if(s_state == MENU_NFC_STATE_CHAM_DEVICE_LOAD)
        {
            menu_nfc_cham_device_run_();
        }

        if(s_menu_nfc_mifare_read_requested)
        {
            s_menu_nfc_mifare_read_requested = false;
            if(s_menu_nfc_scan_cancel_requested)
            {
                s_menu_nfc_scan_cancel_requested = false;
                s_menu_nfc_mifare_read_active = false;
                s_state = MENU_NFC_STATE_SCAN_ACTIONS;
                menu_nfc_request_redraw_();
            }
            else
            {
                menu_nfc_scan_run_action_(MENU_NFC_SCAN_ACT_READ_CARD);
            }
        }

        if(s_menu_nfc_t2t_read_requested)
        {
            s_menu_nfc_t2t_read_requested = false;
            if(s_menu_nfc_scan_cancel_requested)
            {
                s_menu_nfc_scan_cancel_requested = false;
                s_menu_nfc_t2t_read_active = false;
                s_state = MENU_NFC_STATE_SCAN_ACTIONS;
                menu_nfc_request_redraw_();
            }
            else
            {
                menu_nfc_scan_run_action_(MENU_NFC_SCAN_ACT_READ_FULL);
            }
        }

        if(s_menu_nfc_restore_requested)
        {
            s_menu_nfc_restore_requested = false;
            menu_nfc_run_restore_();
        }

        if(s_menu_nfc_amiibo_search_requested)
        {
            s_menu_nfc_amiibo_search_requested = false;
            if((s_amiibo != NULL) && (s_state == MENU_NFC_STATE_AMIIBO_SEARCHING))
            {
                menu_nfc_draw_busy_progress_("SEARCH AMIIBO", "Searching...", 0U, 1U);
                menu_nfc_amiibo_search_();
                s_state = MENU_NFC_STATE_AMIIBO_LIST;
                menu_nfc_request_redraw_();
            }
        }

        if (s_menu_nfc_input_dirty)
        {
            switch (s_state)
            {
                case MENU_NFC_STATE_MAIN:                 menu_nfc_draw_main_(); break;
                case MENU_NFC_STATE_SCAN_READY:           menu_nfc_draw_scan_ready_(); break;
                case MENU_NFC_STATE_SCAN_SCANNING:        menu_nfc_draw_scanning_(); break;
                case MENU_NFC_STATE_SCAN_RESULT:          menu_nfc_draw_scan_result_(); break;
                case MENU_NFC_STATE_SCAN_INFO:            menu_nfc_draw_scan_info_(); break;
                case MENU_NFC_STATE_SCAN_ACTIONS:         menu_nfc_draw_scan_actions_(); break;
                case MENU_NFC_STATE_MIFARE_MENU:          menu_nfc_draw_mifare_menu_(); break;
                case MENU_NFC_STATE_EMV_APP_SELECT:       menu_nfc_draw_emv_app_select_(); break;
                case MENU_NFC_STATE_AMIIBO_MENU:          menu_nfc_draw_amiibo_menu_(); break;
                case MENU_NFC_STATE_AMIIBO_SCANNING:      menu_nfc_draw_busy_progress_("COPY AMIIBO", "Hold near POOM", 0U, 1U); break;
                case MENU_NFC_STATE_AMIIBO_RESULT:        menu_nfc_draw_amiibo_result_(); break;
                case MENU_NFC_STATE_AMIIBO_ACTIONS:       menu_nfc_draw_amiibo_actions_(); break;
                case MENU_NFC_STATE_AMIIBO_KEYBOARD:      poom_ui_keyboard_draw(&s_amiibo->keyboard); break;
                case MENU_NFC_STATE_AMIIBO_LIST:          menu_nfc_draw_amiibo_list_(); break;
                case MENU_NFC_STATE_AMIIBO_SEARCH_KB:     poom_ui_keyboard_draw(&s_amiibo->keyboard); break;
                case MENU_NFC_STATE_AMIIBO_SEARCHING:     menu_nfc_draw_busy_progress_("SEARCH AMIIBO", "Searching...", 0U, 1U); break;
                case MENU_NFC_STATE_AMIIBO_SYNCING:       menu_nfc_draw_busy_progress_("AMIIBO", "Starting sync", 0U, 3U); break;
                case MENU_NFC_STATE_EMULATE_LIST:         menu_nfc_draw_emulate_list_(); break;
                case MENU_NFC_STATE_EMULATE_SOURCE:       menu_nfc_draw_emulate_source_(); break;
                case MENU_NFC_STATE_EMULATE_SD_LIST:      menu_nfc_draw_emulate_sd_list_(); break;
                case MENU_NFC_STATE_EMULATE_RUNNING:      menu_nfc_draw_emulate_running_(); break;
                case MENU_NFC_STATE_RESTORE_SD_LIST:      menu_nfc_draw_emulate_sd_list_(); break;
                case MENU_NFC_STATE_RESTORE_MODE:         menu_nfc_draw_restore_mode_(); break;
                case MENU_NFC_STATE_STORAGE_LIST:         menu_nfc_draw_storage_list_(); break;
                case MENU_NFC_STATE_STORAGE_CONFIRM_DEL:  menu_nfc_draw_confirm_("Delete selected?"); break;
                case MENU_NFC_STATE_STORAGE_CONFIRM_CLEAR: menu_nfc_draw_confirm_("Clear ALL cards?"); break;
                case MENU_NFC_STATE_INFO:                 menu_nfc_draw_info_(); break;

                case MENU_NFC_STATE_AMIIBO_SLOT:          menu_nfc_draw_amiibo_slot_(); break;
                case MENU_NFC_STATE_AMIIBO_SENDING:       menu_nfc_draw_busy_progress_("TO CHAMELEON", "Starting", 0U, 4U); break;
                case MENU_NFC_STATE_CHAM_MENU:            menu_nfc_draw_cham_menu_(); break;
                case MENU_NFC_STATE_CHAM_SEND_FOLDER:     menu_nfc_draw_cham_send_folder_(); break;
                case MENU_NFC_STATE_CHAM_SLOT_LOAD:       menu_nfc_draw_busy_progress_("READ SLOT", "Reading slots", 0U, 2U); break;
                case MENU_NFC_STATE_CHAM_SLOT:            menu_nfc_draw_cham_slot_(); break;
                case MENU_NFC_STATE_CHAM_READING:         menu_nfc_draw_busy_progress_("READ SLOT", "Starting", 0U, 3U); break;
                case MENU_NFC_STATE_CHAM_SCANNING:        menu_nfc_draw_busy_progress_("REMOTE SCAN", "Starting", 0U, 3U); break;
                case MENU_NFC_STATE_CHAM_SLOT_INFO:       menu_nfc_draw_cham_slot_info_(); break;
                case MENU_NFC_STATE_CHAM_SCAN_RESULT:     menu_nfc_draw_cham_scan_result_(); break;
                case MENU_NFC_STATE_CHAM_MANAGE_LOAD:     menu_nfc_draw_busy_progress_("SLOTS", "Reading slots", 0U, 2U); break;
                case MENU_NFC_STATE_CHAM_MANAGE:          menu_nfc_draw_cham_manage_(); break;
                case MENU_NFC_STATE_CHAM_SLOT_ACTIONS:    menu_nfc_draw_cham_slot_actions_(); break;
                case MENU_NFC_STATE_CHAM_MANAGE_ACT:      menu_nfc_draw_busy_progress_("SLOTS", "Saving", 0U, 2U); break;
                case MENU_NFC_STATE_CHAM_RENAME_KB:       poom_ui_keyboard_draw(&s_cham_kb); break;
                case MENU_NFC_STATE_CHAM_RENAME_SAVE:     menu_nfc_draw_busy_progress_("RENAME", "Saving name", 0U, 2U); break;
                case MENU_NFC_STATE_CHAM_DEVICE_LOAD:     menu_nfc_draw_cham_searching_("Starting", 0U, 4U); break;
                case MENU_NFC_STATE_CHAM_DEVICE:          menu_nfc_draw_cham_device_(); break;
                default:
                    s_state = MENU_NFC_STATE_MAIN;
                    menu_nfc_draw_main_();
                    break;
            }
            s_menu_nfc_input_dirty = false;
        }

        if((s_amiibo != NULL) &&
           (((s_state == MENU_NFC_STATE_AMIIBO_LIST) && (s_amiibo->list != NULL) &&
             (s_amiibo->list_sel >= 0) && (s_amiibo->list_sel < (int16_t)s_amiibo->list_count) &&
             ((strlen(s_amiibo->list[s_amiibo->list_sel].name) +
               (s_amiibo->list[s_amiibo->list_sel].folder ? 2U : 0U)) > MENU_NFC_AMIIBO_ROW_CHARS)) ||
            ((s_state == MENU_NFC_STATE_EMULATE_RUNNING) &&
             (s_emu_running_return_state == MENU_NFC_STATE_AMIIBO_LIST) &&
             (strlen(s_amiibo->name) > 20U))))
        {
            s_menu_nfc_input_dirty = true;
        }

        /* Animate the card prompt while waiting for A:START. */
        if(s_state == MENU_NFC_STATE_SCAN_READY)
        {
            s_menu_nfc_input_dirty = true;
        }

        TickType_t wait_ticks = pdMS_TO_TICKS(MENU_NFC_UI_POLL_MS);
        const TickType_t now = xTaskGetTickCount();
        if ((s_state == MENU_NFC_STATE_INFO) && (s_info_until_tick > now))
        {
            const TickType_t until = s_info_until_tick - now;
            if (until < wait_ticks)
            {
                wait_ticks = until;
            }
        }
        (void)ulTaskNotifyTake(pdTRUE, wait_ticks);
    }

    s_menu_nfc_ui_task = NULL;
    vTaskDelete(NULL);
}

void menu_nfc_show(void)
{
    if (s_menu_nfc_ui_task != NULL)
    {
        return;
    }

    s_menu_nfc_active = true;
    s_menu_nfc_exit_requested = false;
    s_menu_nfc_scan_requested = false;
    s_menu_nfc_payment_mode = false;
    s_menu_nfc_mifare_mode = false;
    s_menu_nfc_scan_cancel_requested = false;
    s_menu_nfc_mifare_read_requested = false;
    s_menu_nfc_mifare_read_active = false;
    s_menu_nfc_t2t_read_requested = false;
    s_menu_nfc_t2t_read_active = false;
    s_menu_nfc_input_dirty = true;
    s_scan_dump_valid = false;
    s_scan_ndef_known = false;
    menu_nfc_scan_meta_release_();
    menu_nfc_amiibo_ctx_release_();
    menu_nfc_scan_actions_reset_();
    s_emu_active_id_valid = false;
    s_emu_source_sd = false;
    s_emu_running_return_state = MENU_NFC_STATE_EMULATE_LIST;
    s_info_until_tick = 0;

    s_state = MENU_NFC_STATE_MAIN;
    s_opt = MENU_NFC_OPT_SCAN;

    if (!s_menu_nfc_buttons_subscribed)
    {
        if (poom_sbus_subscribe_cb("input/button", menu_nfc_button_cb_, s_menu_nfc_sbus_user))
        {
            s_menu_nfc_buttons_subscribed = true;
        }
        else
        {
            s_menu_nfc_active = false;
            const uint8_t token = 1U;
            (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
            return;
        }
    }

    (void)xTaskCreate(menu_nfc_ui_task_, "menu_nfc", MENU_NFC_STACK, NULL, MENU_NFC_PRIO, &s_menu_nfc_ui_task);
}

static void menu_nfc_launch_(menu_nfc_state_t start_state, bool top_level_cham)
{
    if (s_menu_nfc_ui_task != NULL)
    {
        return;
    }

    s_menu_nfc_active = true;
    s_menu_nfc_exit_requested = false;
    s_menu_nfc_scan_requested = false;
    s_menu_nfc_scan_cancel_requested = false;
    s_menu_nfc_mifare_read_requested = false;
    s_menu_nfc_mifare_read_active = false;
    s_menu_nfc_t2t_read_requested = false;
    s_menu_nfc_t2t_read_active = false;
    s_menu_nfc_input_dirty = true;
    s_scan_dump_valid = false;
    s_scan_ndef_known = false;
    menu_nfc_scan_meta_release_();
    menu_nfc_amiibo_ctx_release_();
    chameleon_link_close();
    s_cham_link_used = false;
    menu_nfc_scan_actions_reset_();
    s_emu_active_id_valid = false;
    s_emu_source_sd = false;
    s_emu_running_return_state = MENU_NFC_STATE_EMULATE_LIST;
    s_info_until_tick = 0;

    s_cham_top_level = top_level_cham;
    s_cham_send_active = false;
    s_cham_scan_path[0] = '\0';
    s_cham_menu_sel = 0U;
    s_cham_reordering = false;
    if(!s_cham_order_loaded)
    {
        cham_order_load_();
    }
    s_state = start_state;
    s_opt = MENU_NFC_OPT_SCAN;

    if (!s_menu_nfc_buttons_subscribed)
    {
        if (poom_sbus_subscribe_cb("input/button", menu_nfc_button_cb_, s_menu_nfc_sbus_user))
        {
            s_menu_nfc_buttons_subscribed = true;
        }
        else
        {
            s_menu_nfc_active = false;
            const uint8_t token = 1U;
            (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
            return;
        }
    }

    (void)xTaskCreate(menu_nfc_ui_task_, "menu_nfc", MENU_NFC_STACK, NULL, MENU_NFC_PRIO, &s_menu_nfc_ui_task);
}

void menu_nfc_show_chameleon(void)
{
    menu_nfc_launch_(MENU_NFC_STATE_CHAM_MENU, true);
}
