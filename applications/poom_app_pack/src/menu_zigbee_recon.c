// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 THE POOM
#include "menu_zigbee_recon.h"
#include "Arduboy2.h"
#include "button_driver.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "poom_sbus.h"
#include "poom_ui_keyboard.h"
#include "poom_zigbee.h"
#include "poom_zigbee_descriptor_cache.h"
#include "poom_zigbee_find_lock.h"
#include "poom_zigbee_keys.h"
#include "poom_zigbee_joiner.h"
#include "poom_zigbee_nodes.h"
#include "poom_zigbee_ping.h"
#include "poom_zigbee_ping_sweep.h"
#include "poom_zigbee_protocol.h"
#include "poom_zigbee_rejoin.h"
#include "poom_zigbee_sniffer.h"
#include "poom_zigbee_parent.h"
#include "poom_zigbee_passive_join.h"
#include "poom_zigbee_storage.h"
#include "sd_card.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MENU_ZIGBEE_RESUME_TOPIC    "poom/menu/resume"
#define MENU_ZIGBEE_KEY_PATH        SD_CARD_PATH "/zigbee/keys.txt"
#define MENU_ZIGBEE_NODE_PATH       SD_CARD_PATH "/zigbee/nodes.txt"
#define MENU_ZIGBEE_LABEL_PATH      SD_CARD_PATH "/labels.csv"
#define MENU_ZIGBEE_REPLAY_MAGIC    0x3152425AU
#define MENU_ZIGBEE_VISIBLE_ROWS    (3U)
#define MENU_ZIGBEE_MAX_NODES       (48U)
#define MENU_ZIGBEE_MAX_KEYS        (32U)
#define MENU_ZIGBEE_QUEUE_LENGTH    (6U)
#define MENU_ZIGBEE_TASK_STACK      (6144U)
#define MENU_ZIGBEE_TASK_PRIORITY   (4U)
#define MENU_ZIGBEE_REFRESH_MS      (180U)
#define MENU_ZIGBEE_HOP_INTERVAL_MS (220U)
#define MENU_ZIGBEE_BEACON_DWELL_MS (200U)
#define MENU_ZIGBEE_HEADER_HEIGHT   (11)
#define MENU_ZIGBEE_TEXT_X          (2)
#define MENU_ZIGBEE_FIRST_ROW_Y     (14)
#define MENU_ZIGBEE_ROW_HEIGHT      (10)
#define MENU_ZIGBEE_HIGHLIGHT_HEIGHT (9)
#define MENU_ZIGBEE_TEXT_COLUMN_WIDTH (6U)
#define MENU_ZIGBEE_LIST_TEXT_CHARS  (19U)
#define MENU_ZIGBEE_SCROLL_STEP_MS   (350U)
#define MENU_ZIGBEE_SCROLL_GAP_CHARS (3U)
#define MENU_ZIGBEE_FOOTER_Y        (56)
#define MENU_ZIGBEE_STATUS_DELAY_MS (900U)
#define MENU_ZIGBEE_KEY_HEX_LENGTH  (POOM_ZIGBEE_KEY_SIZE * 2U)
#define MENU_ZIGBEE_CHANNEL_HOP     (0U)
#define MENU_ZIGBEE_CHANNEL_LAST    POOM_ZIGBEE_CHANNEL_MAX
#define MENU_ZIGBEE_SWEEP_ROWS      MENU_ZIGBEE_VISIBLE_ROWS
#define MENU_ZIGBEE_PARENT_MAX_AGE_MS (30000U)
#define MENU_ZIGBEE_OBSERVATION_CAPACITY (32U)
#define MENU_ZIGBEE_MONITOR_CAPACITY MENU_ZIGBEE_VISIBLE_ROWS
#define MENU_ZIGBEE_NWK_BROADCAST_FIRST (0xfff8U)
#ifndef BUTTON_SINGLE_CLICK
#define BUTTON_SINGLE_CLICK (4U)
#endif

typedef struct
{
    uint8_t button;
    uint8_t event;
} menu_zigbee_button_event_t;

typedef enum
{
    MENU_ZIGBEE_SCREEN_NODES,
    MENU_ZIGBEE_SCREEN_DETAIL,
    MENU_ZIGBEE_SCREEN_OPTIONS,
    MENU_ZIGBEE_SCREEN_KEYS,
    MENU_ZIGBEE_SCREEN_KEY_DETAIL,
    MENU_ZIGBEE_SCREEN_KEY_INPUT,
    MENU_ZIGBEE_SCREEN_LABEL_INPUT,
    MENU_ZIGBEE_SCREEN_PING,
    MENU_ZIGBEE_SCREEN_PING_ALL,
    MENU_ZIGBEE_SCREEN_FIND_LOCK,
    MENU_ZIGBEE_SCREEN_ENDPOINT_DETAIL,
    MENU_ZIGBEE_SCREEN_REJOIN_CONFIRM,
    MENU_ZIGBEE_SCREEN_UNLOCK_CONFIRM,
    MENU_ZIGBEE_SCREEN_UNLOCK_RESULT,
    MENU_ZIGBEE_SCREEN_STATS,
    MENU_ZIGBEE_SCREEN_JOINS,
    MENU_ZIGBEE_SCREEN_JOIN_DETAIL,
    MENU_ZIGBEE_SCREEN_FRAME_MONITOR,
    MENU_ZIGBEE_SCREEN_LINKS,
    MENU_ZIGBEE_SCREEN_LOCK_CANDIDATES,
    MENU_ZIGBEE_SCREEN_ACK_REPORT,
    MENU_ZIGBEE_SCREEN_ACK_TEST_CONFIRM,
    MENU_ZIGBEE_SCREEN_ACK_TEST,
    MENU_ZIGBEE_SCREEN_ACK_HW_CONFIRM,
    MENU_ZIGBEE_SCREEN_ACK_HW,
    MENU_ZIGBEE_SCREEN_LAB_SUITE,
    MENU_ZIGBEE_SCREEN_LAB_CONFIRM,
    MENU_ZIGBEE_SCREEN_REPLAY,
    MENU_ZIGBEE_SCREEN_REPLAY_CONFIRM
} menu_zigbee_screen_t;

typedef enum
{
    MENU_ZIGBEE_OPTION_CHANNEL,
    MENU_ZIGBEE_OPTION_STATS,
    MENU_ZIGBEE_OPTION_JOINS,
    MENU_ZIGBEE_OPTION_FRAME_MONITOR,
    MENU_ZIGBEE_OPTION_LINKS,
    MENU_ZIGBEE_OPTION_LOCK_CANDIDATES,
    MENU_ZIGBEE_OPTION_KEYS,
    MENU_ZIGBEE_OPTION_ADD_TCLK,
    MENU_ZIGBEE_OPTION_ADD_NWK_KEY,
    MENU_ZIGBEE_OPTION_SAVE_KEYS,
    MENU_ZIGBEE_OPTION_LOAD_KEYS,
    MENU_ZIGBEE_OPTION_SAVE_NODES,
    MENU_ZIGBEE_OPTION_LOAD_NODES,
    MENU_ZIGBEE_OPTION_IMPORT_LABELS,
    MENU_ZIGBEE_OPTION_PCAP,
    MENU_ZIGBEE_OPTION_BEACON_REQUEST,
    MENU_ZIGBEE_OPTION_SCAN_BEACONS,
    MENU_ZIGBEE_OPTION_JOIN_AUTO,
    MENU_ZIGBEE_OPTION_PING_SELECTED,
    MENU_ZIGBEE_OPTION_PING_ALL,
    MENU_ZIGBEE_OPTION_FIND_LOCK,
    MENU_ZIGBEE_OPTION_FIND_LOCK_SELECTED,
    MENU_ZIGBEE_OPTION_LOCK_RESULTS,
    MENU_ZIGBEE_OPTION_REJOIN_TEST,
    MENU_ZIGBEE_OPTION_RESTORE_IDENTITY,
    MENU_ZIGBEE_OPTION_ACK_REPORT,
    MENU_ZIGBEE_OPTION_ACK_TEST,
    MENU_ZIGBEE_OPTION_ACK_HW,
    MENU_ZIGBEE_OPTION_LAB_SUITE,
    MENU_ZIGBEE_OPTION_BULB_SUITE,
    MENU_ZIGBEE_OPTION_REPLAY,
    MENU_ZIGBEE_OPTION_COUNT
} menu_zigbee_option_t;

/* Compatibility aliases kept local while the handlers below use the shared
 * screen logic. New code should use the MENU_ZIGBEE_* names above. */
typedef menu_zigbee_button_event_t zb_btn_t;
#define VIEW_NODES    MENU_ZIGBEE_SCREEN_NODES
#define VIEW_DETAIL    MENU_ZIGBEE_SCREEN_DETAIL
#define VIEW_MENU      MENU_ZIGBEE_SCREEN_OPTIONS
#define VIEW_KEYS      MENU_ZIGBEE_SCREEN_KEYS
#define VIEW_KEY       MENU_ZIGBEE_SCREEN_KEY_DETAIL
#define VIEW_INPUT     MENU_ZIGBEE_SCREEN_KEY_INPUT
#define VIEW_LABEL     MENU_ZIGBEE_SCREEN_LABEL_INPUT
#define VIEW_PING      MENU_ZIGBEE_SCREEN_PING
#define VIEW_PING_ALL  MENU_ZIGBEE_SCREEN_PING_ALL
#define VIEW_FIND_LOCK MENU_ZIGBEE_SCREEN_FIND_LOCK
#define VIEW_ENDPOINT MENU_ZIGBEE_SCREEN_ENDPOINT_DETAIL
#define VIEW_REJOIN_CONFIRM MENU_ZIGBEE_SCREEN_REJOIN_CONFIRM
#define VIEW_UNLOCK_CONFIRM MENU_ZIGBEE_SCREEN_UNLOCK_CONFIRM
#define VIEW_UNLOCK_RESULT MENU_ZIGBEE_SCREEN_UNLOCK_RESULT
#define VIEW_STATS     MENU_ZIGBEE_SCREEN_STATS
#define VIEW_LINKS     MENU_ZIGBEE_SCREEN_LINKS
#define VIEW_LOCK_CANDIDATES MENU_ZIGBEE_SCREEN_LOCK_CANDIDATES
#define VIEW_ACK_REPORT MENU_ZIGBEE_SCREEN_ACK_REPORT
#define VIEW_ACK_TEST_CONFIRM MENU_ZIGBEE_SCREEN_ACK_TEST_CONFIRM
#define VIEW_ACK_TEST MENU_ZIGBEE_SCREEN_ACK_TEST
#define VIEW_ACK_HW_CONFIRM MENU_ZIGBEE_SCREEN_ACK_HW_CONFIRM
#define VIEW_ACK_HW MENU_ZIGBEE_SCREEN_ACK_HW
#define VIEW_LAB_SUITE MENU_ZIGBEE_SCREEN_LAB_SUITE
#define VIEW_LAB_CONFIRM MENU_ZIGBEE_SCREEN_LAB_CONFIRM
#define VIEW_REPLAY MENU_ZIGBEE_SCREEN_REPLAY
#define VIEW_REPLAY_CONFIRM MENU_ZIGBEE_SCREEN_REPLAY_CONFIRM
#define s_view         s_screen
#define RESUME_TOPIC   MENU_ZIGBEE_RESUME_TOPIC
#define KEY_PATH       MENU_ZIGBEE_KEY_PATH
#define NODE_PATH      MENU_ZIGBEE_NODE_PATH

static QueueHandle_t s_btnq;
static portMUX_TYPE s_button_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_accept_buttons;
static bool s_live, s_capture;
static bool s_identity_overridden;
static uint8_t s_sel, s_menu, s_key, s_channel;
static menu_zigbee_screen_t s_screen;
static poom_zigbee_host_record_t* s_hosts;
static poom_zigbee_ping_sweep_t* s_sweep;
static uint8_t s_sweep_selection;
static bool s_sweep_waiting;
static poom_zigbee_find_lock_t* s_find_lock;
static bool s_find_waiting;
static bool s_find_stopped;
static size_t s_endpoint_index;
static uint8_t s_cluster_page;
static uint16_t s_unlock_pan, s_unlock_target, s_unlock_profile;
static uint8_t s_unlock_endpoint;
static poom_zigbee_descriptor_entry_t* s_descriptor_cache;
static poom_zigbee_descriptor_change_t s_descriptor_change;
static bool s_descriptor_recorded;
static void* s_observations;
static size_t s_observation_selection;
static size_t s_node_window, s_option_window, s_key_window, s_sweep_window;
static uint32_t s_selection_time_ms;
static const char s_user[] = "menu_zigbee_recon";
static const char* const s_options[MENU_ZIGBEE_OPTION_COUNT] = {
    "CHANNEL",         "STATS",          "JOIN ACTIVITY", "FRAME MONITOR", "OBSERVED LINKS", "LOCK CANDIDATES", "KEYS", "ADD TCLK", "ADD NWK KEY",
    "SAVE KEYS",       "LOAD KEYS",      "SAVE NODES",   "LOAD NODES", "IMPORT LABELS",
    "PCAP START/STOP", "BEACON REQUEST", "SCAN BEACONS", "JOIN AUTO", "PING SELECTED",
    "PING ALL",        "FIND LOCK ALL", "FIND LOCK SELECTED", "LOCK RESULTS", "REJOIN TEST", "RESTORE EUI", "ACK REPORT", "ACK TX TEST", "ACK HARDWARE", "LAB SUITE", "BULB SUITE", "REPLAY LAB"};

/** @brief Compact frame summary; no packet payload or key material is retained. */
typedef struct
{
    poom_zb_frame_type_t type;
    uint16_t source;
    uint16_t destination;
    uint8_t channel;
    bool has_source;
    bool has_destination;
} menu_zigbee_frame_summary_t;

/** @brief Bounded live monitor allocated only while its view is open. */
typedef struct
{
    menu_zigbee_frame_summary_t frames[MENU_ZIGBEE_MONITOR_CAPACITY];
    size_t next;
    size_t count;
    bool include_broadcast;
} menu_zigbee_monitor_t;

static portMUX_TYPE s_monitor_lock = portMUX_INITIALIZER_UNLOCKED;
static menu_zigbee_monitor_t* s_monitor;
static poom_zigbee_passive_join_t* s_joins;
static size_t s_join_selection, s_join_window;

/** @brief Save a bounded summary from the Zigbee worker without blocking. */
static void monitor_frame_(const poom_zigbee_frame_info_t* frame, uint8_t channel,
                           int8_t rssi, void* context)
{
    (void)rssi;
    (void)context;
    bool broadcast = (frame->has_dst_short && frame->dst_short == ZB_SHORT_ADDRESS_BROADCAST) ||
                     (frame->is_zigbee && frame->nwk_dst >= MENU_ZIGBEE_NWK_BROADCAST_FIRST);
    portENTER_CRITICAL(&s_monitor_lock);
    if(s_monitor && (s_monitor->include_broadcast || !broadcast))
    {
        menu_zigbee_frame_summary_t* item = &s_monitor->frames[s_monitor->next];
        *item = (menu_zigbee_frame_summary_t){
            .type = frame->type, .source = frame->src_short,
            .destination = frame->dst_short, .channel = channel,
            .has_source = frame->has_src_short, .has_destination = frame->has_dst_short};
        s_monitor->next = (s_monitor->next + 1U) % MENU_ZIGBEE_MONITOR_CAPACITY;
        if(s_monitor->count < MENU_ZIGBEE_MONITOR_CAPACITY)
            ++s_monitor->count;
    }
    portEXIT_CRITICAL(&s_monitor_lock);
}

/** @brief Disable the worker's access before freeing its PSRAM buffer. */
static void monitor_close_(void)
{
    portENTER_CRITICAL(&s_monitor_lock);
    menu_zigbee_monitor_t* monitor = s_monitor;
    s_monitor = NULL;
    portEXIT_CRITICAL(&s_monitor_lock);
    if(monitor)
        (void)poom_zigbee_sniffer_set_frame_observer(NULL, NULL, false);
    free(monitor);
}

typedef struct
{
    uint32_t magic;
    uint32_t crc;
    poom_zigbee_replay_frame_t frame;
} replay_file_t;

typedef struct
{
    poom_zigbee_host_record_t node;
    poom_zigbee_replay_frame_t frame;
    const char* message;
    uint32_t last_tx_ms;
    bool ready;
    bool armed;
} replay_view_t;


typedef enum
{
    LAB_REJOIN,
    LAB_ACK,
    LAB_FIND_LOCK,
    LAB_LOCK_AUTH,
    LAB_REPLAY,
    LAB_MIC,
    LAB_TEST_COUNT
} lab_test_t;

typedef enum
{
    LAB_IDLE,
    LAB_REJOIN_WAIT,
    LAB_ACK_WAIT,
    LAB_ACK_DRAIN,
    LAB_JOIN_WAIT,
    LAB_FIND_WAIT,
    LAB_LOCK_CONFIRM,
    LAB_LOCK_WAIT,
    LAB_BULB_ACTIVE,
    LAB_BULB_SIMPLE,
    LAB_BULB_CONFIRM,
    LAB_BULB_READ_BEFORE,
    LAB_BULB_SETTLE,
    LAB_BULB_READ_AFTER,
    LAB_BULB_RESTORE_SETTLE,
    LAB_BULB_READ_RESTORED,
    LAB_DONE
} lab_phase_t;

typedef struct
{
    poom_zigbee_host_record_t host;
    const char* result[LAB_TEST_COUNT];
    lab_phase_t phase;
    uint32_t started_ms;
    size_t window;
    uint8_t selected;
    uint8_t endpoint;
    uint8_t endpoint_count;
    uint8_t endpoint_index;
    uint8_t endpoints[POOM_ZIGBEE_DISCOVERY_MAX_ENDPOINTS];
    uint16_t profile_id;
    bool bulb;
    bool initial_on;
    bool initial_known;
    bool set_sent;
    bool after_known;
    bool changed;
    bool incomplete;
} lab_suite_t;

typedef struct
{
    poom_zigbee_host_record_t hosts[MENU_ZIGBEE_MAX_NODES];
    replay_view_t replay;
    lab_suite_t lab;
    poom_ui_keyboard_t keyboard;
    char hex[33U];
    char label[POOM_ZIGBEE_NODE_LABEL_SIZE];
    poom_zigbee_host_record_t label_host;
    poom_zigbee_host_record_t rejoin_host;
    poom_zigbee_host_record_t ack_test_host;
    poom_zigbee_passive_join_t join_detail;
} menu_zigbee_session_t;

static menu_zigbee_session_t* s_session;
static replay_view_t* s_replay;
static lab_suite_t* s_lab;
static const char* const s_lab_names[LAB_TEST_COUNT] = {
    "REJOIN", "ACK ATTACK", "FIND LOCK", "LOCK AUTH", "REPLAY", "MIC"};
static const char* const s_bulb_names[LAB_TEST_COUNT] = {
    "REJOIN", "ACK ATTACK", "FIND ONOFF", "ON/OFF", "REPLAY", "MIC"};
/** @brief Release the PSRAM-backed UI inventory and laboratory state. */
static void free_session_(void)
{
    free(s_session);
    s_session = NULL;
    s_hosts = NULL;
    s_replay = NULL;
    s_lab = NULL;
}
static void button_(const poom_sbus_msg_t* m, void* u)
{
    (void)u;
    zb_btn_t e;
    if(!m || m->len < sizeof(e))
        return;
    memcpy(&e, m->data, sizeof(e));
    portENTER_CRITICAL(&s_button_lock);
    if(s_accept_buttons && s_btnq)
    {
        // Keyboard shortcuts: tap B deletes, hold B goes back, hold A is OK.
        if(s_view == VIEW_LABEL || s_view == VIEW_INPUT)
        {
            e.button = poom_ui_keyboard_map_event(e.button, e.event);
            e.event = BUTTON_SINGLE_CLICK;
        }
        if(e.event == BUTTON_SINGLE_CLICK && e.button != POOM_UI_KEYBOARD_KEY_NONE)
            (void)xQueueSend(s_btnq, &e, 0);
    }
    portEXIT_CRITICAL(&s_button_lock);
}
static void frame_(const char* title)
{
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    size_t width = strlen(title) * MENU_ZIGBEE_TEXT_COLUMN_WIDTH;
    int x = width < ARDUBOY_WIDTH ? (int)((ARDUBOY_WIDTH - width) / 2U) : 0;
    poom_arduboy_set_cursor(x, 2);
    poom_arduboy_print(title);
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, MENU_ZIGBEE_HEADER_HEIGHT,
                           INVERT);
}
static void line_(int y, const char* text, bool selected)
{
    poom_arduboy_set_cursor(MENU_ZIGBEE_TEXT_X, y);
    poom_arduboy_print(text);
    if(selected)
        poom_arduboy_fill_rect(0, y - 1, ARDUBOY_WIDTH,
                               MENU_ZIGBEE_HIGHLIGHT_HEIGHT, INVERT);
}
/**
 * Keep the selected item visible and clamp the window when the list shrinks.
 * @param window Persistent first visible index, updated in place.
 * @param selected Selected index; clamped locally if outside the list.
 * @param count Current number of list items.
 * @return First visible index, or zero for an empty list.
 */
static size_t list_window_(size_t* window, size_t selected, size_t count)
{
    if(count == 0U)
        return *window = 0U;
    if(selected >= count)
        selected = count - 1U;
    if(selected < *window)
        *window = selected;
    if(selected >= *window + MENU_ZIGBEE_VISIBLE_ROWS)
        *window = selected - MENU_ZIGBEE_VISIBLE_ROWS + 1U;
    size_t maximum = count > MENU_ZIGBEE_VISIBLE_ROWS
                         ? count - MENU_ZIGBEE_VISIBLE_ROWS : 0U;
    if(*window > maximum)
        *window = maximum;
    return *window;
}
/**
 * Draw a list row with selected long text scrolling as in the Wi-Fi scanner.
 * @param row Visible row index.
 * @param text NUL-terminated row label.
 * @param selected Whether to highlight and scroll this row.
 */
static void list_line_(size_t row, const char* text, bool selected)
{
    char clipped[MENU_ZIGBEE_LIST_TEXT_CHARS + 1U];
    size_t length = strlen(text);
    if(selected && length > MENU_ZIGBEE_LIST_TEXT_CHARS)
    {
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000U);
        size_t cycle = length + MENU_ZIGBEE_SCROLL_GAP_CHARS;
        size_t phase = ((uint32_t)(now_ms - s_selection_time_ms) /
                        MENU_ZIGBEE_SCROLL_STEP_MS) % cycle;
        for(size_t i = 0; i < MENU_ZIGBEE_LIST_TEXT_CHARS; ++i)
        {
            size_t index = (phase + i) % cycle;
            clipped[i] = index < length ? text[index] : ' ';
        }
        clipped[MENU_ZIGBEE_LIST_TEXT_CHARS] = '\0';
    }
    else
        snprintf(clipped, sizeof(clipped), "%.*s",
                 (int)MENU_ZIGBEE_LIST_TEXT_CHARS, text);
    line_(MENU_ZIGBEE_FIRST_ROW_Y + (int)row * MENU_ZIGBEE_ROW_HEIGHT,
          clipped, selected);
}
/**
 * Draw the same up/down availability indicators used by the Wi-Fi list.
 * @param first First visible item index.
 * @param count Total number of items.
 */
static void list_arrows_(size_t first, size_t count)
{
    if(first > 0U)
        poom_arduboy_fill_triangle(124, 12, 120, 16, 127, 16, WHITE);
    if(first + MENU_ZIGBEE_VISIBLE_ROWS < count)
        poom_arduboy_fill_triangle(120, 48, 127, 48, 124, 52, WHITE);
}
static void status_(const char* msg, esp_err_t err)
{
    char buf[22];
    frame_(msg);
    snprintf(buf, sizeof(buf), "%s %x", err == ESP_OK ? "OK" : "ERROR",
             (unsigned)err);
    line_(27, buf, false);
    poom_arduboy_display();
    vTaskDelay(pdMS_TO_TICKS(MENU_ZIGBEE_STATUS_DELAY_MS));
}
static esp_err_t mount_(void)
{
    sd_card_begin();
    esp_err_t e = sd_card_is_mounted() ? ESP_OK : sd_card_mount();
    return e == ESP_OK ? sd_card_create_dir("/zigbee") : e;
}

static poom_zigbee_descriptor_change_t cache_descriptor_(
    const poom_zigbee_ping_status_t* ping)
{
    if(!s_descriptor_cache)
        s_descriptor_cache = heap_caps_calloc(MENU_ZIGBEE_MAX_NODES,
            sizeof(*s_descriptor_cache), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return poom_zigbee_descriptor_cache_update(
        s_descriptor_cache, MENU_ZIGBEE_MAX_NODES, ping->pan_id, ping->target,
        &ping->node_descriptor);
}

static void render_(void)
{
    char b[32];
    if(s_view == MENU_ZIGBEE_SCREEN_JOINS)
    {
        size_t count = poom_zigbee_recon_copy_passive_joins(
            s_joins, POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY);
        if(s_join_selection >= count)
            s_join_selection = count ? count - 1U : 0U;
        frame_("JOIN ACTIVITY");
        if(!count)
            line_(26, "NO RECENT JOINS", false);
        else
        {
            size_t first = list_window_(&s_join_window, s_join_selection, count);
            for(size_t i = first; i < count && i < first + MENU_ZIGBEE_VISIBLE_ROWS; ++i)
            {
                snprintf(b, sizeof(b), "%04X  NODE %04X", s_joins[i].pan_id,
                         s_joins[i].short_address);
                list_line_(i - first, b, i == s_join_selection);
            }
            list_arrows_(first, count);
        }
        line_(46, "PASSIVE OBSERVATION", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "A:INFO B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == MENU_ZIGBEE_SCREEN_JOIN_DETAIL)
    {
        const poom_zigbee_passive_join_t* item = &s_session->join_detail;
        frame_("JOIN OBSERVED");
        snprintf(b, sizeof(b), "PAN %04X DEV %04X", item->pan_id, item->short_address);
        line_(14, b, false);
        snprintf(b, sizeof(b), "PARENT %04X", item->parent_address);
        line_(23, b, false);
        snprintf(b, sizeof(b), "%016llX", (unsigned long long)item->eui64);
        line_(32, b, false);
        line_(41, item->transport_key_observed ? "KEY FRAME OBSERVED" : "NO KEY OBSERVED", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == MENU_ZIGBEE_SCREEN_FRAME_MONITOR)
    {
        menu_zigbee_frame_summary_t recent[MENU_ZIGBEE_VISIBLE_ROWS];
        size_t count = 0;
        bool broadcasts = false;
        portENTER_CRITICAL(&s_monitor_lock);
        if(s_monitor)
        {
            broadcasts = s_monitor->include_broadcast;
            count = s_monitor->count < MENU_ZIGBEE_VISIBLE_ROWS
                        ? s_monitor->count : MENU_ZIGBEE_VISIBLE_ROWS;
            for(size_t i = 0; i < count; ++i)
            {
                size_t index = (s_monitor->next + MENU_ZIGBEE_MONITOR_CAPACITY - 1U - i) %
                               MENU_ZIGBEE_MONITOR_CAPACITY;
                recent[i] = s_monitor->frames[index];
            }
        }
        portEXIT_CRITICAL(&s_monitor_lock);
        frame_("FRAME MONITOR");
        if(!count)
            line_(26, "WAITING FOR FRAMES", false);
        for(size_t i = 0; i < count; ++i)
        {
            const menu_zigbee_frame_summary_t* item = &recent[i];
            const char* kind = item->type == POOM_ZB_FRAME_DATA ? "DATA" :
                               item->type == POOM_ZB_FRAME_BEACON ? "BCN" :
                               item->type == POOM_ZB_FRAME_ACK ? "ACK" : "CMD";
            char src[5] = "----", dst[5] = "----";
            if(item->has_source)
                snprintf(src, sizeof(src), "%04X", item->source);
            if(item->has_destination)
                snprintf(dst, sizeof(dst), "%04X", item->destination);
            snprintf(b, sizeof(b), "%02u %s %s>%s", item->channel, kind, src, dst);
            list_line_(i, b, false);
        }
        line_(46, broadcasts ? "BCAST: ON" : "BCAST: OFF", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "A:FILTER B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_LAB_CONFIRM)
    {
        frame_("ACTIVE LAB TEST?");
        line_(16, "ACTIVE RADIO TX", false);
        line_(26, "MAY DISRUPT NETWORK", false);
        line_(36, "AUTHORIZED USE ONLY", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "A:RUN B:CANCEL", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_REPLAY || s_view == VIEW_REPLAY_CONFIRM)
    {
        frame_(s_view == VIEW_REPLAY_CONFIRM ? "REPLAY FRAME?" :
               "ZB REPLAY LAB");
        snprintf(b, sizeof(b), "PAN %04X CH %u", s_replay->node.pan_id,
                 s_replay->ready ? s_replay->frame.channel :
                                  s_replay->node.channel);
        line_(14, b, false);
        snprintf(b, sizeof(b), "SRC %04X DST %04X", s_replay->node.short_addr,
                 s_replay->ready && s_replay->frame.has_destination ?
                     s_replay->frame.destination : ZB_SHORT_ADDRESS_BROADCAST);
        line_(23, b, false);
        if(s_replay->ready)
            snprintf(b, sizeof(b), "LEN %u SEQ %u RSSI %d",
                     s_replay->frame.length, s_replay->frame.sequence,
                     s_replay->frame.rssi);
        else
            snprintf(b, sizeof(b), "%s", s_replay->armed ?
                     "WAIT DATA FRAME" : "NO FRAME SAVED");
        line_(32, b, false);
        line_(41, s_view == VIEW_REPLAY_CONFIRM ? "ONE TX / NO PROOF" :
              s_replay->message, false);
        if(s_view == VIEW_REPLAY_CONFIRM)
            line_(MENU_ZIGBEE_FOOTER_Y, "A:TX B:CANCEL", false);
        else
        {
            line_(47, "A:ARM L:LOAD R:SAVE", false);
            line_(MENU_ZIGBEE_FOOTER_Y, "U:TX B:BACK", false);
        }
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_LAB_SUITE)
    {
        frame_(s_lab->phase == LAB_LOCK_CONFIRM ? "MAY UNLOCK" :
               s_lab->phase == LAB_BULB_CONFIRM ? "MAY CHANGE BULB" :
               s_lab->bulb ? "ZB BULB SUITE" : "ZB LAB SUITE");
        size_t start = list_window_(&s_lab->window, s_lab->selected, LAB_TEST_COUNT);
        for(size_t i = start; i < LAB_TEST_COUNT &&
             i < start + MENU_ZIGBEE_VISIBLE_ROWS; i++)
        {
            snprintf(b, sizeof(b), "%s %s",
                     s_lab->bulb ? s_bulb_names[i] : s_lab_names[i],
                     s_lab->result[i]);
            list_line_(i - start, b, i == s_lab->selected);
        }
        snprintf(b, sizeof(b), "PAN %04X NODE %04X", s_lab->host.pan_id,
                 s_lab->host.short_addr);
        line_(46, b, false);
        line_(MENU_ZIGBEE_FOOTER_Y,
              s_lab->phase == LAB_LOCK_CONFIRM ? "A:NO PIN B:SKIP" :
              s_lab->phase == LAB_BULB_CONFIRM ? "A:TEST B:SKIP" :
              s_lab->phase == LAB_IDLE ? "A:RUN B:BACK" :
              s_lab->phase == LAB_DONE ? "A:RERUN B:BACK" : "B:STOP", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_ACK_HW_CONFIRM)
    {
        frame_("HW AUTO ACK?");
        snprintf(b, sizeof(b), "PAN %04X CH %u", s_session->ack_test_host.pan_id,
                 s_session->ack_test_host.channel);
        line_(14, b, false);
        snprintf(b, sizeof(b), "DEST %04X", s_session->ack_test_host.short_addr);
        line_(23, b, false);
        line_(32, "ALL ACK REQ TYPES", false);
        line_(41, "MAY DISRUPT NETWORK", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "A:START B:CANCEL", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_ACK_HW)
    {
        frame_("HW AUTO ACK");
        snprintf(b, sizeof(b), "PAN %04X CH %u", s_session->ack_test_host.pan_id,
                 s_session->ack_test_host.channel);
        line_(14, b, false);
        snprintf(b, sizeof(b), "DEST %04X", s_session->ack_test_host.short_addr);
        line_(23, b, false);
        line_(32, "RX FILTERED", false);
        line_(41, "TX NOT VERIFIED", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "B:STOP", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_ACK_TEST_CONFIRM)
    {
        frame_("ACK TX TEST?");
        snprintf(b, sizeof(b), "PAN %04X CH %u", s_session->ack_test_host.pan_id,
                 s_session->ack_test_host.channel);
        line_(14, b, false);
        snprintf(b, sizeof(b), "DEST %04X", s_session->ack_test_host.short_addr);
        line_(23, b, false);
        line_(32, "MAY DISRUPT TRAFFIC", false);
        line_(41, "NOT REAL-TIME", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "A:START B:CANCEL", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_ACK_TEST)
    {
        poom_zigbee_ack_test_status_t ack;
        poom_zigbee_ack_test_get_status(&ack);
        frame_("ACK TX: NO RACE");
        snprintf(b, sizeof(b), "MATCH %lu", (unsigned long)ack.matched);
        line_(14, b, false);
        snprintf(b, sizeof(b), "TX %lu FAIL %lu", (unsigned long)ack.sent,
                 (unsigned long)ack.failed);
        line_(23, b, false);
        snprintf(b, sizeof(b), "SKIPPED %lu", (unsigned long)ack.limited);
        line_(32, b, false);
        line_(41, "TX != ACCEPTED", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "B:STOP", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_UNLOCK_CONFIRM)
    {
        frame_("UNLOCK DOOR?");
        snprintf(b, sizeof(b), "NODE %04X EP %u", s_unlock_target, s_unlock_endpoint);
        line_(14, b, false);
        snprintf(b, sizeof(b), "PAN %04X PROF %04X", s_unlock_pan, s_unlock_profile);
        line_(23, b, false);
        line_(32, "PHYSICALLY OPENS", false);
        line_(41, "NO PIN", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "A:SEND B:CANCEL", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_UNLOCK_RESULT)
    {
        poom_zigbee_ping_status_t status;
        poom_zigbee_ping_get_status(&status);
        frame_("UNLOCK RESULT");
        snprintf(b, sizeof(b), "NODE %04X EP %u", s_unlock_target, s_unlock_endpoint);
        line_(14, b, false);
        if(status.phase == POOM_ZIGBEE_PING_DONE)
        {
            snprintf(b, sizeof(b), "ZCL STATUS %02X", status.status);
            line_(27, b, false);
            line_(40, status.status == 0U ? "COMMAND ACCEPTED" : "COMMAND REJECTED", false);
        }
        else if(status.phase == POOM_ZIGBEE_PING_WAIT)
            line_(27, "WAITING RESPONSE", false);
        else
        {
            line_(27, "NO VERIFIED REPLY", false);
            line_(40, "MAY HAVE OPENED", false);
        }
        line_(MENU_ZIGBEE_FOOTER_Y, "B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_REJOIN_CONFIRM)
    {
        frame_("REJOIN: TX TEST");
        snprintf(b, sizeof(b), "PAN %04X CH %u", s_session->rejoin_host.pan_id,
                 s_session->rejoin_host.channel);
        line_(14, b, false);
        snprintf(b, sizeof(b), "SOURCE %04X", s_session->rejoin_host.short_addr);
        line_(23, b, false);
        line_(32, "COORD 0000", false);
        line_(41, "RX EUI CHANGES", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "A:SEND B:CANCEL", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_ENDPOINT && s_find_lock &&
       s_endpoint_index < s_find_lock->descriptor_count)
    {
        const poom_zigbee_discovered_descriptor_t* entry =
            &s_find_lock->descriptors[s_endpoint_index];
        const poom_zigbee_simple_descriptor_t* descriptor = &entry->descriptor;
        frame_("ENDPOINT DETAIL");
        snprintf(b, sizeof(b), "NODE %04X EP %u", entry->target, descriptor->endpoint);
        line_(14, b, false);
        snprintf(b, sizeof(b), "PROF %04X DEV %04X", descriptor->profile_id,
                 descriptor->device_id);
        line_(23, b, false);
        size_t cluster = (size_t)s_cluster_page * 2U;
        size_t input_count = descriptor->input_cluster_total < POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT
                                 ? descriptor->input_cluster_total : POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT;
        size_t output_count = descriptor->output_cluster_total < POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT
                                  ? descriptor->output_cluster_total : POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT;
        if(cluster + 1U < input_count)
            snprintf(b, sizeof(b), "IN %04X %04X%s", descriptor->input_clusters[cluster],
                     descriptor->input_clusters[cluster + 1U],
                     descriptor->input_cluster_total > POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT ? "+" : "");
        else if(cluster < input_count)
            snprintf(b, sizeof(b), "IN %04X%s", descriptor->input_clusters[cluster],
                     descriptor->input_cluster_total > POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT ? "+" : "");
        else
            snprintf(b, sizeof(b), "IN -");
        line_(32, b, false);
        if(cluster + 1U < output_count)
            snprintf(b, sizeof(b), "OUT %04X %04X%s", descriptor->output_clusters[cluster],
                     descriptor->output_clusters[cluster + 1U],
                     descriptor->output_cluster_total > POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT ? "+" : "");
        else if(cluster < output_count)
            snprintf(b, sizeof(b), "OUT %04X%s", descriptor->output_clusters[cluster],
                     descriptor->output_cluster_total > POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT ? "+" : "");
        else
            snprintf(b, sizeof(b), "OUT -");
        line_(41, b, false);
        line_(MENU_ZIGBEE_FOOTER_Y, "UD:EP LR:CL B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_ACK_REPORT)
    {
        poom_zigbee_ack_report_t report;
        poom_zigbee_recon_get_ack_report(&report);
        frame_("ACK LAB REPORT");
        snprintf(b, sizeof(b), "MATCH %lu", (unsigned long)report.matched);
        line_(15, b, false);
        snprintf(b, sizeof(b), "NOT SEEN %lu", (unsigned long)report.missing);
        line_(25, b, false);
        snprintf(b, sizeof(b), "UNCERTAIN %lu", (unsigned long)report.inconclusive);
        line_(35, b, false);
        line_(45, "NOT SEEN != LOST", false);
        line_(MENU_ZIGBEE_FOOTER_Y, "B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_LINKS || s_view == VIEW_LOCK_CANDIDATES)
    {
        size_t count =
            s_view == VIEW_LINKS
                ? poom_zigbee_recon_copy_links(s_observations,
                                               MENU_ZIGBEE_OBSERVATION_CAPACITY)
                : poom_zigbee_recon_copy_lock_candidates(
                      s_observations, MENU_ZIGBEE_OBSERVATION_CAPACITY);
        if(s_observation_selection >= count)
            s_observation_selection = count ? count - 1U : 0U;
        snprintf(b, sizeof(b), "%s %u/%u",
                 s_view == VIEW_LINKS ? "LINK" : "LOCK?",
                 (unsigned)(count ? s_observation_selection + 1U : 0U),
                 (unsigned)count);
        frame_(b);
        if(!count)
            line_(26, "NO OBSERVATIONS", false);
        else if(s_view == VIEW_LINKS)
        {
            const poom_zigbee_link_t* link =
                &((poom_zigbee_link_t*)s_observations)[s_observation_selection];
            snprintf(b, sizeof(b), "%04X > %04X", link->source,
                     link->destination);
            line_(15, b, false);
            snprintf(b, sizeof(b), "PAN %04X CH %u", link->pan_id,
                     link->channel);
            line_(24, b, false);
            if(link->has_source_route && link->route_relay_count >= 2U)
                snprintf(b, sizeof(b), "R %04X %04X%s", link->route_relays[0],
                         link->route_relays[1], link->route_relay_total > 2U ? "+" : "");
            else if(link->has_source_route && link->route_relay_count == 1U)
                snprintf(b, sizeof(b), "RELAY %04X", link->route_relays[0]);
            else if(link->has_lowpan_mesh)
                snprintf(b, sizeof(b), "6LOW? HOPS %u", link->lowpan_mesh.hops_left);
            else
                snprintf(b, sizeof(b), "FRAMES %lu", (unsigned long)link->frames);
            line_(33, b, false);
            if(link->has_source_route)
                snprintf(b, sizeof(b), "NWK %04X>%04X R%u",
                         link->route_nwk_source, link->route_nwk_destination,
                         link->route_relay_total);
            else if(link->has_lowpan_mesh)
                snprintf(b, sizeof(b), "M %02X%02X%s>%02X%02X%s",
                         link->lowpan_mesh.origin[0], link->lowpan_mesh.origin[1],
                         link->lowpan_mesh.origin_length > 2U ? ".." : "",
                         link->lowpan_mesh.destination[0], link->lowpan_mesh.destination[1],
                         link->lowpan_mesh.destination_length > 2U ? ".." : "");
            else
                snprintf(b, sizeof(b), "RSSI %d LQI %u", link->rssi, link->lqi);
            line_(42, b, false);
        }
        else
        {
            const poom_zigbee_lock_candidate_t* item =
                &((poom_zigbee_lock_candidate_t*)
                      s_observations)[s_observation_selection];
            snprintf(b, sizeof(b), "PAN %04X DEV %04X", item->pan_id,
                     item->short_addr);
            line_(15, b, false);
            snprintf(b, sizeof(b), "POLL %lu AVG %lums",
                     (unsigned long)item->data_requests,
                     (unsigned long)item->mean_interval_ms);
            line_(24, b, false);
            snprintf(b, sizeof(b), "VAR %lu ms2",
                     (unsigned long)item->variance_ms2);
            line_(33, b, false);
            line_(42,
                  item->candidate ? "POSSIBLE LOCK ONLY" : "NO TIMING MATCH",
                  false);
        }
        line_(MENU_ZIGBEE_FOOTER_Y, "UP/DN B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_STATS)
    {
        poom_zigbee_channel_stats_t stats = {0};
        (void)poom_zigbee_recon_channel_stats(s_channel, &stats);
        frame_("ZIGBEE STATS");
        snprintf(b, sizeof(b), "FRAMES %lu",
                 (unsigned long)poom_zigbee_sniffer_get_frame_count());
        line_(13, b, false);
        snprintf(b, sizeof(b), "DROPPED %lu",
                 (unsigned long)poom_zigbee_sniffer_get_dropped_count());
        line_(21, b, false);
        snprintf(b, sizeof(b), "ZB %lu  6LOW? %lu",
                 (unsigned long)stats.zigbee, (unsigned long)stats.lowpan_candidate);
        line_(29, b, false);
        snprintf(b, sizeof(b), "NO NWK SEC %lu", (unsigned long)stats.nwk_unsecured);
        line_(37, b, false);
        if(s_channel && stats.frames)
            snprintf(b, sizeof(b), "CH %u RSSI %d", s_channel, stats.last_rssi);
        else if(s_channel)
            snprintf(b, sizeof(b), "CH %u NO FRAMES", s_channel);
        else
            snprintf(b, sizeof(b), "ALL CHANNELS");
        line_(45, b, false);
        line_(MENU_ZIGBEE_FOOTER_Y, "B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_FIND_LOCK && s_find_lock)
    {
        const poom_zigbee_ping_sweep_t* targets = &s_find_lock->targets;
        snprintf(b, sizeof(b), "LOCK %u/%u FOUND:%u",
                 (unsigned)targets->completed, (unsigned)targets->count,
                 (unsigned)targets->succeeded);
        frame_(b);
        size_t first = list_window_(&s_sweep_window, s_sweep_selection,
                                    targets->count);
        for(size_t i = first;
            i < targets->count && i < first + MENU_ZIGBEE_SWEEP_ROWS; i++)
        {
            const poom_zigbee_lock_node_t* node = &s_find_lock->nodes[i];
            const char* result =
                node->result == POOM_ZIGBEE_LOCK_FOUND         ? "LOCK"
                : node->result == POOM_ZIGBEE_LOCK_CLIENT_ONLY ? "CLIENT"
                : node->result == POOM_ZIGBEE_LOCK_NOT_FOUND   ? "NO LOCK"
                : node->result == POOM_ZIGBEE_LOCK_INCOMPLETE  ? "INCOMPLETE"
                : i == targets->completed && s_find_stopped    ? "STOPPED"
                : i == targets->completed                      ? "SCANNING"
                                                               : "PENDING";
            if(node->result == POOM_ZIGBEE_LOCK_FOUND)
            {
                uint8_t endpoint = 0U;
                for(size_t j = 0; j < node->match_count; j++)
                    if(node->matches[j].server)
                    {
                        endpoint = node->matches[j].endpoint;
                        break;
                    }
                if(endpoint)
                    snprintf(b, sizeof(b), "%04X LOCK EP%u%s",
                             targets->entries[i].address, endpoint,
                             node->incomplete || node->matches_truncated ? "*"
                                                                         : "");
                else
                    snprintf(b, sizeof(b), "%04X LOCK *",
                             targets->entries[i].address);
            }
            else
                snprintf(b, sizeof(b), "%04X %s", targets->entries[i].address,
                         result);
            list_line_(i - first, b, i == s_sweep_selection);
        }
        list_arrows_(first, targets->count);
        line_(MENU_ZIGBEE_FOOTER_Y, "A:EP R:OPEN B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_PING_ALL && s_sweep)
    {
        snprintf(b, sizeof(b), "PING %u/%u OK:%u", (unsigned)s_sweep->completed,
                 (unsigned)s_sweep->count, (unsigned)s_sweep->succeeded);
        frame_(b);
        size_t first = list_window_(&s_sweep_window, s_sweep_selection,
                                    s_sweep->count);
        for(size_t i = first;
            i < s_sweep->count && i < first + MENU_ZIGBEE_SWEEP_ROWS; i++)
        {
            const poom_zigbee_sweep_entry_t* entry = &s_sweep->entries[i];
            if(entry->result == POOM_ZIGBEE_SWEEP_OK)
                snprintf(b, sizeof(b), "%04X OK %lums", entry->address,
                         (unsigned long)entry->rtt_ms);
            else if(entry->result == POOM_ZIGBEE_SWEEP_ZDO_ERROR)
                snprintf(b, sizeof(b), "%04X ZDO %02X", entry->address,
                         entry->status);
            else
            {
                const char* result =
                    entry->result == POOM_ZIGBEE_SWEEP_WAIT      ? "WAIT"
                    : entry->result == POOM_ZIGBEE_SWEEP_TIMEOUT ? "NO RESPONSE"
                    : entry->result == POOM_ZIGBEE_SWEEP_SEND_ERROR
                        ? "SEND ERROR"
                        : "PENDING";
                snprintf(b, sizeof(b), "%04X %s", entry->address, result);
            }
            list_line_(i - first, b, i == s_sweep_selection);
        }
        list_arrows_(first, s_sweep->count);
        line_(MENU_ZIGBEE_FOOTER_Y, "UP/DN B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_INPUT || s_view == VIEW_LABEL)
    {
        poom_ui_keyboard_draw(&s_session->keyboard);
        return;
    }
    if(s_view == VIEW_PING)
    {
        poom_zigbee_ping_status_t ping;
        poom_zigbee_ping_get_status(&ping);
        frame_("ZDO PING");
        snprintf(b, sizeof(b), "TARGET %04X", ping.target);
        line_(15, b, false);
        if(ping.phase == POOM_ZIGBEE_PING_WAIT)
            line_(25, "WAITING...", false);
        else if(ping.phase == POOM_ZIGBEE_PING_TIMEOUT)
            line_(25, "NO RESPONSE", false);
        else if(ping.phase == POOM_ZIGBEE_PING_FAILED)
            line_(25, "SEND FAILED", false);
        else if(ping.phase == POOM_ZIGBEE_PING_DONE)
        {
            snprintf(b, sizeof(b), "STATUS %02X %lums", ping.status,
                     (unsigned long)ping.rtt_ms);
            line_(25, b, false);
            if(ping.status == 0U)
            {
                if(!s_descriptor_recorded)
                {
                    s_descriptor_change = cache_descriptor_(&ping);
                    s_descriptor_recorded = true;
                }
                snprintf(b, sizeof(b), "TYPE %u MFR %04X", ping.logical_type,
                         ping.manufacturer);
                line_(35, b, false);
                const char* change = s_descriptor_change == POOM_ZIGBEE_DESCRIPTOR_NEW ? "DESC NEW" :
                    s_descriptor_change == POOM_ZIGBEE_DESCRIPTOR_CHANGED ? "DESC CHANGED" :
                    s_descriptor_change == POOM_ZIGBEE_DESCRIPTOR_UNCHANGED ? "DESC UNCHANGED" : "DESC NOT CACHED";
                line_(45, change, false);
            }
        }
        line_(MENU_ZIGBEE_FOOTER_Y, "B:BACK", false);
        poom_arduboy_display();
        return;
    }
    if(s_view == VIEW_NODES || s_view == VIEW_DETAIL)
    {
        poom_zigbee_host_record_t* nodes = s_hosts;
        size_t n = poom_zigbee_sniffer_copy_hosts(nodes, MENU_ZIGBEE_MAX_NODES);
        if(s_sel >= n)
            s_sel = n ? (uint8_t)(n - 1) : 0;
        frame_(s_view == VIEW_DETAIL ? "ZIGBEE NODE" : "ZIGBEE RECON");
        if(s_view == VIEW_DETAIL && n)
        {
            poom_zigbee_host_record_t* x = &nodes[s_sel];
            snprintf(b, sizeof(b), "PAN %04X CH %u", x->pan_id, x->channel);
            line_(15, b, false);
            snprintf(b, sizeof(b), "ADDR %04X RSSI %d", x->short_addr, x->rssi);
            line_(24, b, false);
            snprintf(b, sizeof(b), "%.20s",
                     x->label[0] ? x->label : "NO LABEL");
            line_(33, b, false);
            poom_zigbee_joiner_status_t join;
            poom_zigbee_joiner_get_status(&join);
            if(join.phase == POOM_ZIGBEE_JOIN_WAIT)
                snprintf(b, sizeof(b), "MAC JOIN WAIT");
            else if(join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED)
                snprintf(b, sizeof(b), "MAC JOIN %04X", join.short_address);
            else if(join.phase == POOM_ZIGBEE_JOIN_FAILED)
                snprintf(b, sizeof(b), "MAC JOIN FAIL %02X", join.status);
            else if((x->observed_protocols &
                     (POOM_ZIGBEE_PROTOCOL_LOWPAN_CANDIDATE |
                      POOM_ZIGBEE_PROTOCOL_ZIGBEE)) ==
                    (POOM_ZIGBEE_PROTOCOL_LOWPAN_CANDIDATE |
                     POOM_ZIGBEE_PROTOCOL_ZIGBEE))
                snprintf(b, sizeof(b), "ZB/6LOW? SEC %s",
                         x->security_enabled ? "Y" : "-");
            else if(x->observed_protocols &
                    POOM_ZIGBEE_PROTOCOL_LOWPAN_CANDIDATE)
                snprintf(b, sizeof(b), "6LOWPAN/THREAD?");
            else if(x->observed_protocols & POOM_ZIGBEE_PROTOCOL_ZIGBEE)
                snprintf(b, sizeof(b), "ZIGBEE SEC %s",
                         x->security_enabled ? "Y" : "-");
            else
                snprintf(b, sizeof(b), "802.15.4 SEC %s",
                         x->security_enabled ? "Y" : "-");
            line_(42, b, false);
        }
        else if(n)
        {
            size_t start = list_window_(&s_node_window, s_sel, n);
            for(size_t i = start; i < n && i < start + MENU_ZIGBEE_VISIBLE_ROWS;
                i++)
            {
                if(nodes[i].label[0])
                    snprintf(b, sizeof(b), "%.23s %d", nodes[i].label,
                             nodes[i].rssi);
                else
                    snprintf(b, sizeof(b), "%04X CH%u %ddBm",
                             nodes[i].short_addr, nodes[i].channel,
                             nodes[i].rssi);
                list_line_(i - start, b, i == s_sel);
            }
            list_arrows_(start, n);
        }
        else
            line_(26, "SCANNING...", false);
        if(s_view == VIEW_DETAIL)
            line_(MENU_ZIGBEE_FOOTER_Y, "L:TAG R:JOIN B:BACK", false);
        else
        {
            snprintf(b, sizeof(b), "%u NODES%s", (unsigned)n,
                     s_capture ? "  REC" : "");
            line_(46, b, false);
            line_(MENU_ZIGBEE_FOOTER_Y, "A:INFO R:MENU B:EXIT", false);
        }
    }
    else if(s_view == VIEW_MENU)
    {
        frame_(s_identity_overridden ? "EUI OVERRIDE ACTIVE" : "ZIGBEE OPTIONS");
        size_t count = sizeof(s_options) / sizeof(s_options[0]);
        size_t start = list_window_(&s_option_window, s_menu, count);
        for(size_t i = start; i < count && i < start + MENU_ZIGBEE_VISIBLE_ROWS;
            i++)
        {
            if(i == MENU_ZIGBEE_OPTION_CHANNEL)
            {
                if(s_channel)
                    snprintf(b, sizeof(b), "CHANNEL %u", s_channel);
                else
                    snprintf(b, sizeof(b), "CHANNEL HOP");
            }
            else if(i == MENU_ZIGBEE_OPTION_PCAP)
                snprintf(b, sizeof(b), "PCAP %s", s_capture ? "STOP" : "START");
            else
                snprintf(b, sizeof(b), "%s", s_options[i]);
            list_line_(i - start, b, i == s_menu);
        }
        list_arrows_(start, count);
        poom_arduboy_set_cursor(1, 56);
        poom_arduboy_print("A:SELECT B:BACK");
    }
    else
    {
        poom_zigbee_key_t keys[MENU_ZIGBEE_MAX_KEYS];
        size_t n = poom_zigbee_keys_copy(keys, MENU_ZIGBEE_MAX_KEYS);
        if(s_key >= n)
            s_key = n ? (uint8_t)(n - 1) : 0;
        frame_(s_view == VIEW_KEY ? "KEY: R DELETE" : "ZIGBEE KEYS");
        if(s_view == VIEW_KEY && n)
        {
            snprintf(b, sizeof(b), "%s SEQ %u",
                     keys[s_key].type == POOM_ZIGBEE_KEY_TCLK      ? "TCLK"
                     : keys[s_key].type == POOM_ZIGBEE_KEY_NETWORK ? "NWK"
                                                                   : "APP",
                     keys[s_key].sequence);
            line_(14, b, false);
            for(unsigned row = 0; row < 2; row++)
            {
                for(unsigned i = 0; i < 8; i++)
                    snprintf(b + i * 2, sizeof(b) - i * 2, "%02X",
                             keys[s_key].key[row * 8 + i]);
                line_(25 + row * 9, b, false);
            }
            line_(MENU_ZIGBEE_FOOTER_Y, "R:DELETE B:BACK", false);
        }
        else if(n)
        {
            size_t start = list_window_(&s_key_window, s_key, n);
            for(size_t i = start; i < n && i < start + MENU_ZIGBEE_VISIBLE_ROWS;
                i++)
            {
                snprintf(b, sizeof(b), "%s %02X%02X.. #%u",
                         keys[i].type == POOM_ZIGBEE_KEY_TCLK      ? "TCLK"
                         : keys[i].type == POOM_ZIGBEE_KEY_NETWORK ? "NWK"
                                                                   : "APP",
                         keys[i].key[0], keys[i].key[1], keys[i].sequence);
                list_line_(i - start, b, i == s_key);
            }
            list_arrows_(start, n);
        }
        else
            line_(25, "NO KEYS", false);
        if(s_view != VIEW_KEY)
            line_(MENU_ZIGBEE_FOOTER_Y, "A:VIEW B:BACK", false);
    }
    poom_arduboy_display();
}
static int hex_(char c)
{
    if(c >= '0' && c <= '9')
        return c - '0';
    if(c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if(c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}
static esp_err_t add_key_(void)
{
    if(strlen(s_session->hex) != MENU_ZIGBEE_KEY_HEX_LENGTH)
        return ESP_ERR_INVALID_ARG;
    poom_zigbee_key_t k = {.type  = s_menu == MENU_ZIGBEE_OPTION_ADD_TCLK
                                        ? POOM_ZIGBEE_KEY_TCLK
                                        : POOM_ZIGBEE_KEY_NETWORK,
                           .label = "Manual"};
    for(unsigned i = 0; i < POOM_ZIGBEE_KEY_SIZE; i++)
    {
        int a = hex_(s_session->hex[2 * i]), b = hex_(s_session->hex[2 * i + 1]);
        if(a < 0 || b < 0)
            return ESP_ERR_INVALID_ARG;
        k.key[i] = (uint8_t)((a << 4) | b);
    }
    return poom_zigbee_keys_add(&k);
}

static void sweep_close_(void)
{
    if(s_sweep && s_sweep_waiting && s_sweep->completed < s_sweep->count)
        (void)poom_zigbee_ping_cancel(
            s_sweep->pan_id, s_sweep->entries[s_sweep->completed].address);
    free(s_sweep);
    s_sweep         = NULL;
    s_sweep_waiting = false;
}

static void sweep_start_(bool selected_only)
{
    poom_zigbee_joiner_status_t join;
    poom_zigbee_ping_status_t ping;
    poom_zigbee_key_t key;
    poom_zigbee_joiner_get_status(&join);
    poom_zigbee_ping_get_status(&ping);
    if(join.phase != POOM_ZIGBEE_JOIN_ASSOCIATED)
    {
        status_("MAC JOIN FIRST", ESP_ERR_INVALID_STATE);
        return;
    }
    if(ping.phase == POOM_ZIGBEE_PING_WAIT)
    {
        status_("PING BUSY", ESP_ERR_INVALID_STATE);
        return;
    }
    if(!poom_zigbee_keys_get_latest_network(&key))
    {
        status_("NO NWK KEY", ESP_ERR_NOT_FOUND);
        return;
    }
    size_t count = poom_zigbee_sniffer_copy_hosts(s_hosts, MENU_ZIGBEE_MAX_NODES);
    if(selected_only && s_sel >= count)
    {
        status_("NO SELECTED NODE", ESP_ERR_NOT_FOUND);
        return;
    }
    bool parent_on_channel = false;
    for(size_t i = 0; i < count; i++)
        if(s_hosts[i].pan_id == join.pan_id &&
           s_hosts[i].short_addr == join.parent &&
           s_hosts[i].channel == s_channel &&
           s_channel >= POOM_ZIGBEE_CHANNEL_MIN &&
           s_channel <= POOM_ZIGBEE_CHANNEL_MAX)
            parent_on_channel = true;
    if(!parent_on_channel)
    {
        status_("CHECK JOIN CH", ESP_ERR_INVALID_STATE);
        return;
    }
    s_sweep = heap_caps_calloc(1, sizeof(*s_sweep),
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!s_sweep)
    {
        status_("PING ALL MEMORY", ESP_ERR_NO_MEM);
        return;
    }
    poom_zigbee_ping_sweep_prepare(s_sweep,
                                   selected_only ? &s_hosts[s_sel] : s_hosts,
                                   selected_only ? 1U : count, join.pan_id,
                                   join.short_address, s_channel);
    if(!s_sweep->count)
    {
        sweep_close_();
        status_(selected_only ? "NODE NOT ELIGIBLE" : "NO TARGETS",
                ESP_ERR_NOT_FOUND);
        return;
    }
    s_sweep_selection = 0;
    s_sweep_waiting   = false;
    s_view            = VIEW_PING_ALL;
}

static void sweep_update_(void)
{
    if(!s_sweep || s_sweep->completed >= s_sweep->count)
        return;
    poom_zigbee_sweep_entry_t* entry = &s_sweep->entries[s_sweep->completed];
    if(s_sweep_waiting)
    {
        poom_zigbee_ping_status_t ping;
        poom_zigbee_ping_get_status(&ping);
        if(ping.pan_id != s_sweep->pan_id || ping.target != entry->address ||
           ping.request != POOM_ZIGBEE_REQUEST_NODE_DESCRIPTOR)
            poom_zigbee_ping_sweep_record(s_sweep, POOM_ZIGBEE_SWEEP_SEND_ERROR,
                                          0, 0);
        else if(ping.phase == POOM_ZIGBEE_PING_WAIT)
            return;
        else if(ping.phase == POOM_ZIGBEE_PING_DONE)
        {
            if(ping.status == 0U)
                (void)cache_descriptor_(&ping);
            poom_zigbee_ping_sweep_record(s_sweep,
                                          ping.status == 0U
                                              ? POOM_ZIGBEE_SWEEP_OK
                                              : POOM_ZIGBEE_SWEEP_ZDO_ERROR,
                                          ping.status, ping.rtt_ms);
        }
        else
            poom_zigbee_ping_sweep_record(s_sweep,
                                          ping.phase == POOM_ZIGBEE_PING_TIMEOUT
                                              ? POOM_ZIGBEE_SWEEP_TIMEOUT
                                              : POOM_ZIGBEE_SWEEP_SEND_ERROR,
                                          0, 0);
        s_sweep_waiting = false;
        return;
    }
    esp_err_t result = poom_zigbee_ping_start(s_sweep->pan_id, entry->address);
    if(result == ESP_OK)
    {
        entry->result   = POOM_ZIGBEE_SWEEP_WAIT;
        s_sweep_waiting = true;
    }
    else
        poom_zigbee_ping_sweep_record(s_sweep, POOM_ZIGBEE_SWEEP_SEND_ERROR, 0,
                                      0);
}

static void find_lock_close_(void)
{
    uint16_t target;
    uint8_t endpoint;
    poom_zigbee_request_t request;
    if(s_find_waiting &&
       poom_zigbee_find_lock_next(s_find_lock, &target, &request, &endpoint))
        (void)poom_zigbee_ping_cancel(s_find_lock->targets.pan_id, target);
    free(s_find_lock);
    s_find_lock    = NULL;
    s_find_waiting = false;
    s_find_stopped = false;
}

static void find_lock_stop_(void)
{
    uint16_t target;
    uint8_t endpoint;
    poom_zigbee_request_t request;
    if(s_find_waiting &&
       poom_zigbee_find_lock_next(s_find_lock, &target, &request, &endpoint))
        (void)poom_zigbee_ping_cancel(s_find_lock->targets.pan_id, target);
    s_find_waiting = false;
    s_find_stopped = true;
}

static void find_lock_start_(bool selected_only)
{
    /* Reuse ping-all's association, channel and key checks and target snapshot.
     */
    sweep_start_(selected_only);
    if(s_view != VIEW_PING_ALL || !s_sweep)
        return;
    poom_zigbee_find_lock_t* next =
        heap_caps_calloc(1, sizeof(*next), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!next)
    {
        sweep_close_();
        s_view = VIEW_MENU;
        status_("LOCK MEMORY", ESP_ERR_NO_MEM);
        return;
    }
    next->targets = *s_sweep;
    sweep_close_();
    find_lock_close_();
    s_find_lock    = next;
    s_find_waiting = false;
    s_find_stopped = false;
    s_view         = VIEW_FIND_LOCK;
}

static void find_lock_update_(void)
{
    uint16_t target;
    uint8_t endpoint;
    poom_zigbee_request_t request;
    if(!poom_zigbee_find_lock_next(s_find_lock, &target, &request, &endpoint))
        return;
    poom_zigbee_ping_status_t status = {.phase    = POOM_ZIGBEE_PING_FAILED,
                                        .pan_id   = s_find_lock->targets.pan_id,
                                        .target   = target,
                                        .request  = request,
                                        .endpoint = endpoint};
    if(s_find_waiting)
    {
        poom_zigbee_ping_status_t observed;
        poom_zigbee_ping_get_status(&observed);
        if(observed.pan_id == status.pan_id && observed.target == target &&
           observed.request == request && observed.endpoint == endpoint)
        {
            if(observed.phase == POOM_ZIGBEE_PING_WAIT)
                return;
            status = observed;
        }
        (void)poom_zigbee_find_lock_consume(s_find_lock, &status);
        s_find_waiting = false;
        return;
    }
    if(poom_zigbee_discovery_start(status.pan_id, target, request, endpoint) ==
       ESP_OK)
        s_find_waiting = true;
    else
        (void)poom_zigbee_find_lock_consume(s_find_lock, &status);
}

/** @brief Finish the suite without claiming replay or MIC transmission. */
static void lab_finish_(void)
{
    s_lab->phase = LAB_DONE;
    s_lab->result[LAB_REPLAY] = "NO REPLAY TX";
    s_lab->result[LAB_MIC] = "NO MIC TX";
}

/** @brief Begin endpoint discovery after validating the session and key. */
static void lab_find_start_(void)
{
    poom_zigbee_joiner_status_t join;
    poom_zigbee_joiner_get_status(&join);
    if(join.phase != POOM_ZIGBEE_JOIN_ASSOCIATED ||
       join.pan_id != s_lab->host.pan_id ||
       s_channel != s_lab->host.channel)
    {
        s_lab->result[LAB_FIND_LOCK] = "NO JOIN";
        lab_finish_();
        return;
    }
    poom_zigbee_key_t key;
    bool has_key = poom_zigbee_keys_get_latest_network(&key);
    memset(&key, 0, sizeof(key));
    if(!has_key)
    {
        s_lab->result[LAB_FIND_LOCK] = "NO NWK KEY";
        lab_finish_();
        return;
    }
    if(s_lab->bulb)
    {
        esp_err_t result = poom_zigbee_discovery_start(
            s_lab->host.pan_id, s_lab->host.short_addr,
            POOM_ZIGBEE_REQUEST_ACTIVE_ENDPOINTS, 0U);
        if(result != ESP_OK)
        {
            s_lab->result[LAB_FIND_LOCK] = "SEND ERROR";
            lab_finish_();
            return;
        }
        s_lab->result[LAB_FIND_LOCK] = "SCANNING";
        s_lab->phase = LAB_BULB_ACTIVE;
        return;
    }
    find_lock_close_();
    s_find_lock = heap_caps_calloc(1U, sizeof(*s_find_lock),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!s_find_lock)
    {
        s_lab->result[LAB_FIND_LOCK] = "NO MEMORY";
        lab_finish_();
        return;
    }
    poom_zigbee_find_lock_prepare(s_find_lock, &s_lab->host, 1U, join.pan_id,
                                   join.short_address, s_channel);
    if(!s_find_lock->targets.count)
    {
        s_lab->result[LAB_FIND_LOCK] = "NOT ELIGIBLE";
        find_lock_close_();
        lab_finish_();
        return;
    }
    s_find_waiting = false;
    s_find_stopped = false;
    s_lab->result[LAB_FIND_LOCK] = "SCANNING";
    s_lab->phase = LAB_FIND_WAIT;
}

/** @brief Request the next candidate bulb endpoint descriptor. */
static void lab_bulb_next_endpoint_(void)
{
    while(s_lab->endpoint_index < s_lab->endpoint_count)
    {
        uint8_t endpoint = s_lab->endpoints[s_lab->endpoint_index];
        if(poom_zigbee_discovery_start(s_lab->host.pan_id,
                                       s_lab->host.short_addr,
                                       POOM_ZIGBEE_REQUEST_SIMPLE_DESCRIPTOR,
                                       endpoint) == ESP_OK)
        {
            s_lab->phase = LAB_BULB_SIMPLE;
            return;
        }
        s_lab->endpoint_index++;
    }
    s_lab->result[LAB_FIND_LOCK] = s_lab->incomplete ? "INCONCL" :
                                  "NO SERVER";
    s_lab->result[LAB_LOCK_AUTH] = "NO SERVER";
    lab_finish_();
}

/** @brief Request restoration of the previously observed On/Off state. */
static void lab_bulb_restore_(void)
{
    esp_err_t result = poom_zigbee_on_off_set_start(
        s_lab->host.pan_id, s_lab->host.short_addr, s_lab->endpoint,
        s_lab->profile_id, s_lab->initial_on);
    if(result != ESP_OK)
    {
        s_lab->result[LAB_LOCK_AUTH] = "RESTORE ERR";
        lab_finish_();
        return;
    }
    s_lab->result[LAB_LOCK_AUTH] = "RESTORING";
    s_lab->started_ms = (uint32_t)(esp_timer_get_time() / 1000U);
    s_lab->phase = LAB_BULB_RESTORE_SETTLE;
}

/** @brief Join an eligible parent or continue an existing association. */
static void lab_join_start_(void)
{
    poom_zigbee_joiner_status_t join;
    poom_zigbee_joiner_get_status(&join);
    if(join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED)
    {
        lab_find_start_();
        return;
    }
    size_t count = poom_zigbee_sniffer_copy_hosts(s_hosts,
                                                   MENU_ZIGBEE_MAX_NODES);
    size_t parent = count;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000U);
    for(size_t i = 0; i < count; i++)
    {
        size_t selected;
        if(s_hosts[i].pan_id == s_lab->host.pan_id &&
           s_hosts[i].channel == s_lab->host.channel &&
           poom_zigbee_parent_select(&s_hosts[i], 1U, now,
                                      MENU_ZIGBEE_PARENT_MAX_AGE_MS,
                                      &selected))
        {
            parent = i;
            break;
        }
    }
    if(parent == count)
    {
        s_lab->result[LAB_FIND_LOCK] = "NO OPEN PAN";
        lab_finish_();
        return;
    }
    esp_err_t result = poom_zigbee_sniffer_set_channel(
        s_hosts[parent].last_beacon_channel);
    if(result == ESP_OK)
    {
        s_channel = s_hosts[parent].last_beacon_channel;
        result = poom_zigbee_joiner_start(s_hosts[parent].short_addr,
                                           s_hosts[parent].pan_id);
    }
    if(result != ESP_OK)
    {
        s_lab->result[LAB_FIND_LOCK] = "JOIN ERROR";
        lab_finish_();
        return;
    }
    s_lab->result[LAB_FIND_LOCK] = "JOINING";
    s_lab->started_ms = now;
    s_lab->phase = LAB_JOIN_WAIT;
}

/** @brief Start the bounded ACK experiment for the selected host. */
static void lab_ack_start_(void)
{
    poom_zigbee_joiner_status_t join;
    poom_zigbee_joiner_get_status(&join);
    if(join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED)
        s_lab->result[LAB_ACK] = "JOINED";
    else if(s_lab->host.pan_id == ZB_PAN_ID_BROADCAST ||
            s_lab->host.short_addr >= ZB_SHORT_ADDRESS_RESERVED_FIRST)
        s_lab->result[LAB_ACK] = "NO TARGET";
    else
    {
        esp_err_t result = poom_zigbee_ack_test_start(
            s_lab->host.pan_id, s_lab->host.short_addr, s_lab->host.channel);
        if(result == ESP_OK)
        {
            s_channel = s_lab->host.channel;
            s_lab->result[LAB_ACK] = "ARMED";
            s_lab->started_ms = (uint32_t)(esp_timer_get_time() / 1000U);
            s_lab->phase = LAB_ACK_WAIT;
            return;
        }
        s_lab->result[LAB_ACK] = "START ERROR";
    }
    lab_join_start_();
}

/** @brief Start the selected authorized laboratory suite. */
static void lab_start_(void)
{
    for(size_t i = 0; i < LAB_TEST_COUNT; i++)
        s_lab->result[i] = "PENDING";
    s_lab->result[LAB_LOCK_AUTH] = "NOT RUN";
    s_lab->result[LAB_REPLAY] = "NO REPLAY TX";
    s_lab->result[LAB_MIC] = "NO MIC TX";
    poom_zigbee_joiner_status_t join;
    poom_zigbee_joiner_get_status(&join);
    if(join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED)
    {
        s_lab->result[LAB_REJOIN] = "JOINED";
        lab_ack_start_();
        return;
    }
    if(!s_lab->host.has_eui64)
    {
        s_lab->result[LAB_REJOIN] = "NO EUI64";
        lab_ack_start_();
        return;
    }
    uint8_t eui[ZB_EUI64_LENGTH];
    for(size_t i = 0; i < sizeof(eui); i++)
        eui[i] = (uint8_t)(s_lab->host.eui64 >> (8U * i));
    esp_err_t result = poom_zigbee_sniffer_set_channel(s_lab->host.channel);
    if(result == ESP_OK)
    {
        s_channel = s_lab->host.channel;
        result = poom_zigbee_recon_set_identity(eui);
    }
    if(result == ESP_OK)
    {
        s_identity_overridden = true;
        uint32_t sequence = (uint32_t)esp_timer_get_time();
        result = poom_zigbee_rejoin_send_unsecured(
            s_lab->host.pan_id, ZB_COORDINATOR_SHORT_ADDRESS, eui,
            (uint8_t)sequence, (uint8_t)(sequence >> 8U));
    }
    memset(eui, 0, sizeof(eui));
    if(result == ESP_OK)
    {
        s_lab->result[LAB_REJOIN] = "TX ONLY";
        s_lab->started_ms = (uint32_t)(esp_timer_get_time() / 1000U);
        s_lab->phase = LAB_REJOIN_WAIT;
        return;
    }
    s_lab->result[LAB_REJOIN] = "TX ERROR";
    if(s_identity_overridden && poom_zigbee_recon_set_identity(NULL) == ESP_OK)
        s_identity_overridden = false;
    if(s_identity_overridden)
        lab_finish_();
    else
        lab_ack_start_();
}

/** @brief Cancel pending operations and attempt to restore changed state. */
static void lab_stop_(void)
{
    if(s_lab->phase == LAB_ACK_WAIT || s_lab->phase == LAB_ACK_DRAIN)
        poom_zigbee_ack_test_stop();
    if(s_lab->phase == LAB_JOIN_WAIT)
        poom_zigbee_joiner_abort();
    if(s_lab->phase == LAB_FIND_WAIT)
    {
        find_lock_stop_();
        find_lock_close_();
    }
    if(s_lab->phase == LAB_LOCK_WAIT)
        (void)poom_zigbee_ping_cancel(s_lab->host.pan_id,
                                      s_lab->host.short_addr);
    if(s_lab->bulb && s_lab->phase >= LAB_BULB_ACTIVE &&
       s_lab->phase <= LAB_BULB_READ_RESTORED)
    {
        (void)poom_zigbee_ping_cancel(s_lab->host.pan_id,
                                      s_lab->host.short_addr);
        if(s_lab->set_sent && s_lab->initial_known &&
           poom_zigbee_on_off_set_start(s_lab->host.pan_id,
                                        s_lab->host.short_addr, s_lab->endpoint,
                                        s_lab->profile_id,
                                        s_lab->initial_on) != ESP_OK)
            s_lab->result[LAB_LOCK_AUTH] = "RESTORE ERR";
    }
    if(s_identity_overridden && poom_zigbee_recon_set_identity(NULL) == ESP_OK)
        s_identity_overridden = false;
    lab_finish_();
}

/** @brief Advance bulb discovery, read, change and restoration.
 * @param now Monotonic milliseconds.
 */
static void lab_bulb_update_(uint32_t now)
{
    poom_zigbee_ping_status_t status;
    if(s_lab->phase == LAB_BULB_SETTLE ||
       s_lab->phase == LAB_BULB_RESTORE_SETTLE)
    {
        if(now - s_lab->started_ms < 500U)
            return;
        esp_err_t result = poom_zigbee_on_off_read_start(
            s_lab->host.pan_id, s_lab->host.short_addr, s_lab->endpoint,
            s_lab->profile_id);
        if(result != ESP_OK)
        {
            if(s_lab->phase == LAB_BULB_SETTLE)
            {
                s_lab->result[LAB_LOCK_AUTH] = "NO VERIFY";
                lab_bulb_restore_();
            }
            else
            {
                s_lab->result[LAB_LOCK_AUTH] = "RESTORE ?";
                lab_finish_();
            }
            return;
        }
        s_lab->phase = s_lab->phase == LAB_BULB_SETTLE ?
            LAB_BULB_READ_AFTER : LAB_BULB_READ_RESTORED;
        return;
    }
    poom_zigbee_ping_get_status(&status);
    if(status.phase == POOM_ZIGBEE_PING_WAIT)
        return;
    if(status.pan_id != s_lab->host.pan_id ||
       status.target != s_lab->host.short_addr)
    {
        s_lab->result[LAB_LOCK_AUTH] = "NO RESULT";
        if(s_lab->set_sent && s_lab->initial_known)
            lab_bulb_restore_();
        else
            lab_finish_();
        return;
    }
    if(s_lab->phase == LAB_BULB_ACTIVE)
    {
        if(status.request != POOM_ZIGBEE_REQUEST_ACTIVE_ENDPOINTS ||
           status.phase != POOM_ZIGBEE_PING_DONE || status.status != 0U ||
           status.endpoint_count == 0U)
        {
            s_lab->result[LAB_FIND_LOCK] = "NO ENDPOINTS";
            lab_finish_();
            return;
        }
        s_lab->endpoint_count = status.endpoint_count;
        s_lab->incomplete = status.endpoint_total > status.endpoint_count;
        memcpy(s_lab->endpoints, status.endpoints, status.endpoint_count);
        lab_bulb_next_endpoint_();
    }
    else if(s_lab->phase == LAB_BULB_SIMPLE)
    {
        if(status.request == POOM_ZIGBEE_REQUEST_SIMPLE_DESCRIPTOR &&
           status.endpoint == s_lab->endpoints[s_lab->endpoint_index] &&
           status.phase == POOM_ZIGBEE_PING_DONE && status.status == 0U &&
           status.descriptor.on_off_server)
        {
            s_lab->endpoint = status.endpoint;
            s_lab->profile_id = status.descriptor.profile_id;
            s_lab->result[LAB_FIND_LOCK] = "SERVER";
            s_lab->result[LAB_LOCK_AUTH] = "CONFIRM";
            s_lab->selected = LAB_LOCK_AUTH;
            s_lab->phase = LAB_BULB_CONFIRM;
        }
        else
        {
            if(status.phase != POOM_ZIGBEE_PING_DONE || status.status != 0U)
                s_lab->incomplete = true;
            s_lab->endpoint_index++;
            lab_bulb_next_endpoint_();
        }
    }
    else if(s_lab->phase == LAB_BULB_READ_BEFORE)
    {
        if(status.request != POOM_ZIGBEE_REQUEST_READ_ON_OFF ||
           status.phase != POOM_ZIGBEE_PING_DONE || status.status != 0U)
        {
            s_lab->result[LAB_LOCK_AUTH] = "NO READ";
            lab_finish_();
            return;
        }
        s_lab->initial_on = status.on_off;
        s_lab->initial_known = true;
        esp_err_t result = poom_zigbee_on_off_set_start(
            s_lab->host.pan_id, s_lab->host.short_addr, s_lab->endpoint,
            s_lab->profile_id, !s_lab->initial_on);
        if(result != ESP_OK)
        {
            s_lab->result[LAB_LOCK_AUTH] = "SEND ERROR";
            lab_finish_();
            return;
        }
        s_lab->set_sent = true;
        s_lab->result[LAB_LOCK_AUTH] = "TESTING";
        s_lab->started_ms = now;
        s_lab->phase = LAB_BULB_SETTLE;
    }
    else if(s_lab->phase == LAB_BULB_READ_AFTER)
    {
        s_lab->after_known = status.request == POOM_ZIGBEE_REQUEST_READ_ON_OFF &&
                            status.phase == POOM_ZIGBEE_PING_DONE &&
                            status.status == 0U;
        s_lab->changed = s_lab->after_known &&
                        status.on_off != s_lab->initial_on;
        lab_bulb_restore_();
    }
    else if(s_lab->phase == LAB_BULB_READ_RESTORED)
    {
        if(status.request == POOM_ZIGBEE_REQUEST_READ_ON_OFF &&
           status.phase == POOM_ZIGBEE_PING_DONE && status.status == 0U &&
           status.on_off == s_lab->initial_on)
            s_lab->result[LAB_LOCK_AUTH] = !s_lab->after_known ? "UNVERIFIED" :
                                          s_lab->changed ? "VERIFIED" :
                                          "NO CHANGE";
        else
            s_lab->result[LAB_LOCK_AUTH] = "RESTORE ?";
        lab_finish_();
    }
}

/** @brief Advance the selected laboratory suite without blocking the UI. */
static void lab_update_(void)
{
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000U);
    if(s_lab->bulb && s_lab->phase >= LAB_BULB_ACTIVE &&
       s_lab->phase <= LAB_BULB_READ_RESTORED &&
       s_lab->phase != LAB_BULB_CONFIRM)
    {
        lab_bulb_update_(now);
        return;
    }
    if(s_lab->phase == LAB_REJOIN_WAIT && now - s_lab->started_ms >= 1200U)
    {
        esp_err_t result = poom_zigbee_recon_set_identity(NULL);
        if(result != ESP_OK)
        {
            s_lab->result[LAB_REJOIN] = "RESTORE ERR";
            lab_finish_();
            return;
        }
        s_identity_overridden = false;
        lab_ack_start_();
    }
    else if(s_lab->phase == LAB_ACK_WAIT && now - s_lab->started_ms >= 5000U)
    {
        poom_zigbee_ack_test_stop();
        s_lab->started_ms = now;
        s_lab->phase = LAB_ACK_DRAIN;
    }
    else if(s_lab->phase == LAB_ACK_DRAIN)
    {
        poom_zigbee_ack_test_status_t status;
        poom_zigbee_ack_test_get_status(&status);
        if(!status.in_flight || now - s_lab->started_ms >= 2000U)
        {
            s_lab->result[LAB_ACK] = status.in_flight ? "TX UNKNOWN" :
                                    status.sent ? "TX ONLY" :
                                    status.failed ? "TX FAILED" :
                                    status.matched ? "NO TX" : "NO FRAMES";
            if(status.in_flight)
            {
                s_lab->result[LAB_FIND_LOCK] = "RADIO BUSY";
                lab_finish_();
            }
            else
                lab_join_start_();
        }
    }
    else if(s_lab->phase == LAB_JOIN_WAIT)
    {
        poom_zigbee_joiner_status_t join;
        poom_zigbee_joiner_get_status(&join);
        if(join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED)
            lab_find_start_();
        else if(join.phase == POOM_ZIGBEE_JOIN_FAILED ||
                now - s_lab->started_ms >= 15000U)
        {
            poom_zigbee_joiner_abort();
            s_lab->result[LAB_FIND_LOCK] = "NO JOIN";
            lab_finish_();
        }
    }
    else if(s_lab->phase == LAB_FIND_WAIT)
    {
        find_lock_update_();
        if(s_find_lock && s_find_lock->targets.completed ==
           s_find_lock->targets.count)
        {
            const poom_zigbee_lock_node_t* node = &s_find_lock->nodes[0];
            s_lab->result[LAB_FIND_LOCK] =
                node->result == POOM_ZIGBEE_LOCK_FOUND ? "SERVER" :
                node->result == POOM_ZIGBEE_LOCK_INCOMPLETE ? "INCONCL" :
                node->result == POOM_ZIGBEE_LOCK_CLIENT_ONLY ? "CLIENT ONLY" :
                "NO SERVER";
            bool server = false;
            for(size_t i = 0; i < node->match_count; i++)
                if(node->matches[i].server)
                {
                    s_lab->endpoint = node->matches[i].endpoint;
                    s_lab->profile_id = node->matches[i].profile_id;
                    server = true;
                    break;
                }
            find_lock_close_();
            if(server)
            {
                s_lab->result[LAB_LOCK_AUTH] = "CONFIRM";
                s_lab->selected = LAB_LOCK_AUTH;
                s_lab->phase = LAB_LOCK_CONFIRM;
            }
            else
            {
                s_lab->result[LAB_LOCK_AUTH] = "NO SERVER";
                lab_finish_();
            }
        }
    }
    else if(s_lab->phase == LAB_LOCK_WAIT)
    {
        poom_zigbee_ping_status_t status;
        poom_zigbee_ping_get_status(&status);
        if(status.pan_id != s_lab->host.pan_id ||
           status.target != s_lab->host.short_addr ||
           status.request != POOM_ZIGBEE_REQUEST_UNLOCK_DOOR ||
           status.endpoint != s_lab->endpoint)
        {
            s_lab->result[LAB_LOCK_AUTH] = "NO RESULT";
            lab_finish_();
        }
        else if(status.phase != POOM_ZIGBEE_PING_WAIT)
        {
            s_lab->result[LAB_LOCK_AUTH] =
                status.phase == POOM_ZIGBEE_PING_DONE ?
                    (status.status == 0U ? "UNLOCKED" : "REJECTED") :
                status.phase == POOM_ZIGBEE_PING_TIMEOUT ? "NO RESPONSE" :
                "SEND ERROR";
            lab_finish_();
        }
    }
}

/** @brief Build the selected host's replay snapshot path.
 * @param[out] path Destination buffer.
 * @param capacity Buffer size in bytes.
 * @return True when the complete path fits.
 */
static bool replay_path_(char* path, size_t capacity)
{
    int length = snprintf(path, capacity, SD_CARD_PATH
                          "/zigbee/replay_%04X_%04X.bin",
                          s_replay->node.pan_id, s_replay->node.short_addr);
    return length > 0 && (size_t)length < capacity;
}

/** @brief Check frame bounds and identity against the selected host.
 * @param frame Candidate captured frame.
 * @return True when the frame and metadata match.
 */
static bool replay_frame_valid_(const poom_zigbee_replay_frame_t* frame)
{
    if(!frame || frame->length < ZB_MAC_MIN_HEADER_LENGTH ||
       frame->length > POOM_ZIGBEE_REPLAY_FRAME_MAX ||
       frame->channel < POOM_ZIGBEE_CHANNEL_MIN ||
       frame->channel > POOM_ZIGBEE_CHANNEL_MAX ||
       frame->pan_id != s_replay->node.pan_id ||
       frame->source != s_replay->node.short_addr)
        return false;
    poom_zb_frame_info_t parsed = {0};
    return poom_zigbee_parse_frame(frame->data, frame->length, &parsed) &&
           parsed.type == POOM_ZB_FRAME_DATA && parsed.is_zigbee &&
           parsed.has_src_short && parsed.src_short == frame->source &&
           parsed.pan_id == frame->pan_id &&
           parsed.mac_sequence == frame->sequence;
}

/** @brief Save a validated snapshot to the SD card.
 * @return ESP_OK on success; otherwise an I/O or validation error.
 */
static esp_err_t replay_save_(void)
{
    if(!s_replay->ready || !replay_frame_valid_(&s_replay->frame))
        return ESP_ERR_INVALID_STATE;
    esp_err_t result = mount_();
    if(result != ESP_OK)
        return result;
    char path[96], temporary[104];
    if(!replay_path_(path, sizeof(path)) ||
       snprintf(temporary, sizeof(temporary), "%s.tmp", path) >=
           (int)sizeof(temporary))
        return ESP_ERR_INVALID_SIZE;
    replay_file_t record = {.magic = MENU_ZIGBEE_REPLAY_MAGIC};
    record.frame = s_replay->frame;
    record.crc = esp_rom_crc32_le(0U, (const uint8_t*)&record.frame,
                                  sizeof(record.frame));
    FILE* file = fopen(temporary, "wb");
    if(!file)
        return ESP_FAIL;
    bool written = fwrite(&record, sizeof(record), 1U, file) == 1U;
    if(written)
        written = fflush(file) == 0;
    if(fclose(file) != 0)
        written = false;
    if(!written || rename(temporary, path) != 0)
    {
        (void)remove(temporary);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/** @brief Load and verify the selected host's snapshot from the SD card.
 * @return ESP_OK on success; otherwise an I/O or validation error.
 */
static esp_err_t replay_load_(void)
{
    esp_err_t result = mount_();
    if(result != ESP_OK)
        return result;
    char path[96];
    if(!replay_path_(path, sizeof(path)))
        return ESP_ERR_INVALID_SIZE;
    FILE* file = fopen(path, "rb");
    if(!file)
        return ESP_ERR_NOT_FOUND;
    replay_file_t record = {0};
    bool complete = fread(&record, sizeof(record), 1U, file) == 1U &&
                    fgetc(file) == EOF && !ferror(file);
    if(fclose(file) != 0)
        complete = false;
    if(!complete || record.magic != MENU_ZIGBEE_REPLAY_MAGIC ||
       record.crc != esp_rom_crc32_le(0U, (const uint8_t*)&record.frame,
                                      sizeof(record.frame)) ||
       !replay_frame_valid_(&record.frame))
        return ESP_ERR_INVALID_RESPONSE;
    poom_zigbee_recon_replay_disarm();
    s_replay->frame = record.frame;
    s_replay->ready = true;
    s_replay->armed = false;
    return ESP_OK;
}

/** @brief Transmit one validated snapshot and restore the previous channel.
 * @param[out] sent Optional flag indicating that transmission succeeded.
 * @return Transmission or channel-restoration status, not evidence of acceptance.
 */
static esp_err_t replay_send_(bool* sent)
{
    if(sent)
        *sent = false;
    if(!s_replay->ready || !replay_frame_valid_(&s_replay->frame))
        return ESP_ERR_INVALID_STATE;
    poom_zigbee_joiner_status_t join;
    poom_zigbee_ack_test_status_t ack;
    poom_zigbee_joiner_get_status(&join);
    poom_zigbee_ack_test_get_status(&ack);
    if(join.phase == POOM_ZIGBEE_JOIN_WAIT || ack.active || ack.in_flight ||
       poom_zigbee_ping_is_busy() || s_find_waiting || s_sweep_waiting ||
       s_identity_overridden)
        return ESP_ERR_INVALID_STATE;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000U);
    if(s_replay->last_tx_ms && now - s_replay->last_tx_ms < 1000U)
        return ESP_ERR_INVALID_STATE;
    uint8_t previous = s_channel;
    esp_err_t result = poom_zigbee_sniffer_set_channel(s_replay->frame.channel);
    if(result != ESP_OK)
        return result;
    s_channel = s_replay->frame.channel;
    result = poom_zigbee_recon_send_frame(s_replay->frame.data,
                                          s_replay->frame.length);
    if(result == ESP_OK)
    {
        s_replay->last_tx_ms = now;
        if(sent)
            *sent = true;
    }
    esp_err_t restored = poom_zigbee_sniffer_set_channel(previous);
    if(restored == ESP_OK)
        s_channel = previous;
    return result != ESP_OK ? result : restored;
}

static void action_(void)
{
    esp_err_t e;
    if(s_menu == MENU_ZIGBEE_OPTION_REPLAY)
    {
        size_t count = poom_zigbee_sniffer_copy_hosts(s_hosts,
                                                       MENU_ZIGBEE_MAX_NODES);
        if(s_sel >= count || s_hosts[s_sel].pan_id == ZB_PAN_ID_BROADCAST ||
           s_hosts[s_sel].short_addr >= ZB_SHORT_ADDRESS_RESERVED_FIRST)
        {
            status_("SELECT NODE FIRST", ESP_ERR_NOT_FOUND);
            return;
        }
        memset(s_replay, 0, sizeof(*s_replay));
        s_replay->node = s_hosts[s_sel];
        s_replay->message = "SELECT DATA FRAME";
        s_view = VIEW_REPLAY;
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_LAB_SUITE ||
       s_menu == MENU_ZIGBEE_OPTION_BULB_SUITE)
    {
        if(poom_zigbee_ping_is_busy() || s_find_waiting || s_sweep_waiting ||
           s_identity_overridden)
        {
            status_("RADIO IN USE", ESP_ERR_INVALID_STATE);
            return;
        }
        poom_zigbee_joiner_status_t join;
        poom_zigbee_joiner_get_status(&join);
        if(join.phase == POOM_ZIGBEE_JOIN_WAIT)
        {
            status_("JOIN IN PROGRESS", ESP_ERR_INVALID_STATE);
            return;
        }
        size_t count = poom_zigbee_sniffer_copy_hosts(s_hosts,
                                                       MENU_ZIGBEE_MAX_NODES);
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000U);
        if(s_sel >= count || s_hosts[s_sel].pan_id == ZB_PAN_ID_BROADCAST ||
           s_hosts[s_sel].short_addr >= ZB_SHORT_ADDRESS_RESERVED_FIRST ||
           s_hosts[s_sel].channel < POOM_ZIGBEE_CHANNEL_MIN ||
           s_hosts[s_sel].channel > POOM_ZIGBEE_CHANNEL_MAX ||
           now - s_hosts[s_sel].last_seen_ms > MENU_ZIGBEE_PARENT_MAX_AGE_MS)
        {
            status_("FRESH NODE NEEDED", ESP_ERR_NOT_FOUND);
            return;
        }
        memset(s_lab, 0, sizeof(*s_lab));
        s_lab->host = s_hosts[s_sel];
        s_lab->bulb = s_menu == MENU_ZIGBEE_OPTION_BULB_SUITE;
        for(size_t i = 0; i < LAB_TEST_COUNT; i++)
            s_lab->result[i] = "NOT RUN";
        s_view = VIEW_LAB_SUITE;
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_RESTORE_IDENTITY)
    {
        e = poom_zigbee_recon_set_identity(NULL);
        if(e == ESP_OK)
            s_identity_overridden = false;
        status_("RESTORE EUI", e);
        return;
    }
    if(s_identity_overridden && s_menu != MENU_ZIGBEE_OPTION_STATS &&
       s_menu != MENU_ZIGBEE_OPTION_JOINS &&
       s_menu != MENU_ZIGBEE_OPTION_FRAME_MONITOR &&
       s_menu != MENU_ZIGBEE_OPTION_LINKS &&
       s_menu != MENU_ZIGBEE_OPTION_LOCK_CANDIDATES &&
       s_menu != MENU_ZIGBEE_OPTION_ACK_REPORT)
    {
        status_("RESTORE EUI FIRST", ESP_ERR_INVALID_STATE);
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_JOINS)
    {
        s_joins = heap_caps_calloc(POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY,
                                   sizeof(*s_joins), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if(!s_joins)
            status_("JOIN MEMORY", ESP_ERR_NO_MEM);
        else
        {
            s_join_selection = s_join_window = 0U;
            s_view = MENU_ZIGBEE_SCREEN_JOINS;
        }
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_FRAME_MONITOR)
    {
        menu_zigbee_monitor_t* monitor = heap_caps_calloc(
            1U, sizeof(*monitor), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if(!monitor)
            status_("MONITOR MEMORY", ESP_ERR_NO_MEM);
        else
        {
            portENTER_CRITICAL(&s_monitor_lock);
            s_monitor = monitor;
            portEXIT_CRITICAL(&s_monitor_lock);
            esp_err_t result = poom_zigbee_sniffer_set_frame_observer(monitor_frame_, NULL, true);
            if(result == ESP_OK)
                s_view = MENU_ZIGBEE_SCREEN_FRAME_MONITOR;
            else
            {
                monitor_close_();
                status_("MONITOR", result);
            }
        }
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_LINKS ||
       s_menu == MENU_ZIGBEE_OPTION_LOCK_CANDIDATES)
    {
        size_t entry_size =
            sizeof(poom_zigbee_link_t) > sizeof(poom_zigbee_lock_candidate_t)
                ? sizeof(poom_zigbee_link_t)
                : sizeof(poom_zigbee_lock_candidate_t);
        s_observations =
            heap_caps_calloc(MENU_ZIGBEE_OBSERVATION_CAPACITY, entry_size,
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if(!s_observations)
            status_("OBSERVATION MEMORY", ESP_ERR_NO_MEM);
        else
        {
            s_observation_selection = 0;
            s_view = s_menu == MENU_ZIGBEE_OPTION_LINKS ? VIEW_LINKS
                                                        : VIEW_LOCK_CANDIDATES;
        }
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_STATS)
    {
        s_view = VIEW_STATS;
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_CHANNEL)
    {
        uint8_t next =
            s_channel == MENU_ZIGBEE_CHANNEL_HOP    ? POOM_ZIGBEE_CHANNEL_MIN
            : s_channel == MENU_ZIGBEE_CHANNEL_LAST ? MENU_ZIGBEE_CHANNEL_HOP
                                                    : (uint8_t)(s_channel + 1U);
        e = poom_zigbee_sniffer_set_channel(next);
        if(e == ESP_OK)
            s_channel = next;
        else
            status_("CHANNEL", e);
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_KEYS)
    {
        s_key  = 0;
        s_view = VIEW_KEYS;
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_ADD_TCLK ||
       s_menu == MENU_ZIGBEE_OPTION_ADD_NWK_KEY)
    {
        s_session->hex[0] = 0;
        poom_ui_keyboard_init(&s_session->keyboard, s_session->hex, sizeof(s_session->hex), "32 HEX KEY");
        s_view = VIEW_INPUT;
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_BEACON_REQUEST)
    {
        status_("BEACON REQUEST", poom_zigbee_sniffer_send_beacon_request());
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_SCAN_BEACONS)
    {
        uint8_t previous_channel = s_channel;
        esp_err_t result         = ESP_OK;
        for(uint8_t channel = POOM_ZIGBEE_CHANNEL_MIN;
            channel <= POOM_ZIGBEE_CHANNEL_MAX; channel++)
        {
            char message[22];
            frame_("SCAN BEACONS");
            snprintf(message, sizeof(message), "CHANNEL %u", channel);
            line_(25, message, false);
            poom_arduboy_display();
            result = poom_zigbee_sniffer_set_channel(channel);
            if(result == ESP_OK)
                result = poom_zigbee_sniffer_send_beacon_request();
            if(result != ESP_OK)
                break;
            vTaskDelay(pdMS_TO_TICKS(MENU_ZIGBEE_BEACON_DWELL_MS));
        }
        esp_err_t restore = poom_zigbee_sniffer_set_channel(previous_channel);
        if(result == ESP_OK)
            result = restore;
        status_("SCAN BEACONS", result);
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_JOIN_AUTO)
    {
        poom_zigbee_joiner_status_t join;
        poom_zigbee_joiner_get_status(&join);
        if(join.phase == POOM_ZIGBEE_JOIN_WAIT ||
           join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED)
        {
            status_("JOIN BUSY", ESP_ERR_INVALID_STATE);
            return;
        }
        size_t count = poom_zigbee_sniffer_copy_hosts(s_hosts, MENU_ZIGBEE_MAX_NODES);
        size_t parent;
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000U);
        if(!poom_zigbee_parent_select(s_hosts, count, now,
                                       MENU_ZIGBEE_PARENT_MAX_AGE_MS, &parent))
        {
            status_("NO OPEN BEACON", ESP_ERR_NOT_FOUND);
            return;
        }
        uint8_t previous = s_channel;
        e = poom_zigbee_sniffer_set_channel(s_hosts[parent].last_beacon_channel);
        if(e == ESP_OK)
        {
            s_channel = s_hosts[parent].last_beacon_channel;
            e = poom_zigbee_joiner_start(s_hosts[parent].short_addr,
                                          s_hosts[parent].pan_id);
            if(e != ESP_OK && poom_zigbee_sniffer_set_channel(previous) == ESP_OK)
                s_channel = previous;
        }
        char title[22];
        snprintf(title, sizeof(title), "MAC JOIN %04X", s_hosts[parent].short_addr);
        status_(title, e);
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_PING_SELECTED)
    {
        size_t count =
            poom_zigbee_sniffer_copy_hosts(s_hosts, MENU_ZIGBEE_MAX_NODES);
        e = s_sel < count ? poom_zigbee_ping_start(s_hosts[s_sel].pan_id,
                                                   s_hosts[s_sel].short_addr)
                          : ESP_ERR_NOT_FOUND;
        if(e == ESP_OK)
        {
            s_descriptor_recorded = false;
            s_view = VIEW_PING;
        }
        else
            status_("ZDO PING", e);
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_PING_ALL)
    {
        sweep_start_(false);
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_FIND_LOCK)
    {
        find_lock_start_(false);
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_FIND_LOCK_SELECTED)
    {
        find_lock_start_(true);
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_LOCK_RESULTS)
    {
        if(!s_find_lock)
            status_("NO LOCK RESULTS", ESP_ERR_NOT_FOUND);
        else
            s_view = VIEW_FIND_LOCK;
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_REJOIN_TEST)
    {
        poom_zigbee_joiner_status_t join;
        poom_zigbee_ping_status_t ping;
        poom_zigbee_joiner_get_status(&join);
        poom_zigbee_ping_get_status(&ping);
        size_t count = poom_zigbee_sniffer_copy_hosts(s_hosts, MENU_ZIGBEE_MAX_NODES);
        if(join.phase == POOM_ZIGBEE_JOIN_WAIT ||
           join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED ||
           ping.phase == POOM_ZIGBEE_PING_WAIT || s_find_waiting || s_sweep_waiting)
            status_("RADIO IN USE", ESP_ERR_INVALID_STATE);
        else if(s_sel >= count || !s_hosts[s_sel].has_eui64 ||
                s_hosts[s_sel].channel < POOM_ZIGBEE_CHANNEL_MIN ||
                s_hosts[s_sel].channel > POOM_ZIGBEE_CHANNEL_MAX)
            status_("EUI64/CHAN NEEDED", ESP_ERR_NOT_FOUND);
        else
        {
            s_session->rejoin_host = s_hosts[s_sel];
            s_view = VIEW_REJOIN_CONFIRM;
        }
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_ACK_REPORT)
    {
        s_view = VIEW_ACK_REPORT;
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_ACK_TEST || s_menu == MENU_ZIGBEE_OPTION_ACK_HW)
    {
        poom_zigbee_joiner_status_t join;
        poom_zigbee_joiner_get_status(&join);
        size_t count = poom_zigbee_sniffer_copy_hosts(s_hosts, MENU_ZIGBEE_MAX_NODES);
        if(join.phase == POOM_ZIGBEE_JOIN_WAIT ||
           join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED ||
           poom_zigbee_ping_is_busy() || s_find_waiting || s_sweep_waiting)
            status_("RADIO IN USE", ESP_ERR_INVALID_STATE);
        else if(s_sel >= count || s_hosts[s_sel].pan_id == ZB_PAN_ID_BROADCAST ||
                s_hosts[s_sel].short_addr >= ZB_SHORT_ADDRESS_RESERVED_FIRST ||
                s_hosts[s_sel].channel < POOM_ZIGBEE_CHANNEL_MIN ||
                s_hosts[s_sel].channel > POOM_ZIGBEE_CHANNEL_MAX)
            status_("NODE/CHAN NEEDED", ESP_ERR_NOT_FOUND);
        else
        {
            s_session->ack_test_host = s_hosts[s_sel];
            s_view = s_menu == MENU_ZIGBEE_OPTION_ACK_HW ? VIEW_ACK_HW_CONFIRM
                                                        : VIEW_ACK_TEST_CONFIRM;
        }
        return;
    }
    if(s_menu == MENU_ZIGBEE_OPTION_PCAP && s_capture)
    {
        e = poom_zigbee_sniffer_stop_pcap();
        if(e == ESP_OK)
            s_capture = false;
        status_("PCAP STOP", e);
        return;
    }
    e = mount_();
    if(e != ESP_OK)
    {
        status_("SD CARD", e);
        return;
    }
    switch(s_menu)
    {
        case MENU_ZIGBEE_OPTION_IMPORT_LABELS:
        {
            poom_zigbee_label_import_result_t imported;
            e = poom_zigbee_storage_import_labels(MENU_ZIGBEE_LABEL_PATH,
                                                  &imported);
            if(e == ESP_OK)
            {
                char message[22];
                frame_("LABELS: SAVE NODES");
                snprintf(message, sizeof(message), "OK %u SKIP %u",
                         (unsigned)imported.applied,
                         (unsigned)(imported.missing + imported.ambiguous));
                line_(27, message, false);
                poom_arduboy_display();
                vTaskDelay(pdMS_TO_TICKS(MENU_ZIGBEE_STATUS_DELAY_MS));
                return;
            }
            break;
        }
        case MENU_ZIGBEE_OPTION_SAVE_KEYS:
            e = poom_zigbee_storage_save_keys(KEY_PATH);
            break;
        case MENU_ZIGBEE_OPTION_LOAD_KEYS:
            e = poom_zigbee_storage_load_keys(KEY_PATH);
            break;
        case MENU_ZIGBEE_OPTION_SAVE_NODES:
            e = poom_zigbee_storage_save_inventory(NODE_PATH);
            break;
        case MENU_ZIGBEE_OPTION_LOAD_NODES:
            e = poom_zigbee_storage_load_inventory(NODE_PATH);
            break;
        case MENU_ZIGBEE_OPTION_PCAP:
            e = s_capture ? poom_zigbee_sniffer_stop_pcap()
                          : poom_zigbee_sniffer_start_pcap();
            if(e == ESP_OK)
                s_capture = !s_capture;
            break;
        default:
            return;
    }
    status_(s_options[s_menu], e);
}
static void task_(void* arg)
{
    (void)arg;
    esp_err_t started = poom_zigbee_sniffer_start(MENU_ZIGBEE_HOP_INTERVAL_MS);
    if(started != ESP_OK)
    {
        status_("RADIO BUSY", started);
        s_live = false;
    }
    while(s_live)
    {
        zb_btn_t e;
        if(xQueueReceive(s_btnq, &e, pdMS_TO_TICKS(MENU_ZIGBEE_REFRESH_MS)) ==
           pdTRUE)
        {
            size_t n;
            if(e.button == BUTTON_UP || e.button == BUTTON_DOWN)
                s_selection_time_ms = (uint32_t)(esp_timer_get_time() / 1000U);
            if(s_view == MENU_ZIGBEE_SCREEN_JOINS)
            {
                n = poom_zigbee_recon_copy_passive_joins(
                    s_joins, POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY);
                if(s_join_selection >= n)
                    s_join_selection = n ? n - 1U : 0U;
                if(e.button == BUTTON_B)
                {
                    free(s_joins);
                    s_joins = NULL;
                    s_view = VIEW_MENU;
                }
                else if(e.button == BUTTON_UP && s_join_selection > 0U)
                    --s_join_selection;
                else if(e.button == BUTTON_DOWN && s_join_selection + 1U < n)
                    ++s_join_selection;
                else if((e.button == BUTTON_A || e.button == BUTTON_RIGHT) && n)
                {
                    s_session->join_detail = s_joins[s_join_selection];
                    s_view = MENU_ZIGBEE_SCREEN_JOIN_DETAIL;
                }
            }
            else if(s_view == MENU_ZIGBEE_SCREEN_JOIN_DETAIL)
            {
                if(e.button == BUTTON_B)
                    s_view = MENU_ZIGBEE_SCREEN_JOINS;
            }
            else if(s_view == MENU_ZIGBEE_SCREEN_FRAME_MONITOR)
            {
                if(e.button == BUTTON_B)
                {
                    monitor_close_();
                    s_view = VIEW_MENU;
                }
                else if(e.button == BUTTON_A)
                {
                    portENTER_CRITICAL(&s_monitor_lock);
                    if(s_monitor)
                    {
                        s_monitor->include_broadcast = !s_monitor->include_broadcast;
                        s_monitor->next = s_monitor->count = 0U;
                    }
                    portEXIT_CRITICAL(&s_monitor_lock);
                }
            }
            else if(s_view == VIEW_REPLAY)
            {
                if(e.button == BUTTON_B)
                {
                    poom_zigbee_recon_replay_disarm();
                    s_replay->armed = false;
                    s_view = VIEW_MENU;
                }
                else if(e.button == BUTTON_A)
                {
                    esp_err_t result = poom_zigbee_recon_replay_arm(
                        s_replay->node.pan_id, s_replay->node.short_addr);
                    s_replay->armed = result == ESP_OK;
                    s_replay->ready = false;
                    s_replay->message = result == ESP_OK ? "WAIT DATA FRAME" :
                                       "CAPTURE ERROR";
                }
                else if(e.button == BUTTON_LEFT)
                {
                    esp_err_t result = replay_load_();
                    s_replay->message = result == ESP_OK ? "LOADED FROM SD" :
                                       result == ESP_ERR_NOT_FOUND ?
                                       "NO SAVED FRAME" : "LOAD ERROR";
                }
                else if(e.button == BUTTON_RIGHT)
                {
                    esp_err_t result = replay_save_();
                    s_replay->message = result == ESP_OK ? "SAVED TO SD" :
                                       "SAVE ERROR";
                }
                else if(e.button == BUTTON_UP)
                {
                    if(s_replay->ready)
                        s_view = VIEW_REPLAY_CONFIRM;
                    else
                        s_replay->message = "CAPTURE OR LOAD";
                }
            }
            else if(s_view == VIEW_REPLAY_CONFIRM)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_REPLAY;
                else if(e.button == BUTTON_A)
                {
                    bool sent = false;
                    esp_err_t result = replay_send_(&sent);
                    s_replay->message = result == ESP_OK ? "TX ONLY" :
                                       sent ? "TX CH ERROR" : "TX ERROR";
                    s_view = VIEW_REPLAY;
                }
            }
            else if(s_view == VIEW_LAB_CONFIRM)
            {
                if(e.button == BUTTON_A)
                {
                    s_view = VIEW_LAB_SUITE;
                    lab_start_();
                }
                else if(e.button == BUTTON_B)
                    s_view = VIEW_LAB_SUITE;
            }
            else if(s_view == VIEW_LAB_SUITE)
            {
                if(s_lab->phase == LAB_BULB_CONFIRM && e.button == BUTTON_A)
                {
                    esp_err_t result = poom_zigbee_on_off_read_start(
                        s_lab->host.pan_id, s_lab->host.short_addr,
                        s_lab->endpoint, s_lab->profile_id);
                    if(result == ESP_OK)
                    {
                        s_lab->result[LAB_LOCK_AUTH] = "READING";
                        s_lab->phase = LAB_BULB_READ_BEFORE;
                    }
                    else
                    {
                        s_lab->result[LAB_LOCK_AUTH] = "SEND ERROR";
                        lab_finish_();
                    }
                }
                else if(s_lab->phase == LAB_BULB_CONFIRM &&
                        e.button == BUTTON_B)
                {
                    s_lab->result[LAB_LOCK_AUTH] = "SKIPPED";
                    lab_finish_();
                }
                else if(s_lab->phase == LAB_LOCK_CONFIRM && e.button == BUTTON_A)
                {
                    esp_err_t result = poom_zigbee_unlock_start(
                        s_lab->host.pan_id, s_lab->host.short_addr,
                        s_lab->endpoint, s_lab->profile_id, NULL, 0U);
                    if(result == ESP_OK)
                    {
                        s_lab->result[LAB_LOCK_AUTH] = "AWAIT RESP";
                        s_lab->phase = LAB_LOCK_WAIT;
                    }
                    else
                    {
                        s_lab->result[LAB_LOCK_AUTH] = "SEND ERROR";
                        lab_finish_();
                    }
                }
                else if(s_lab->phase == LAB_LOCK_CONFIRM &&
                        e.button == BUTTON_B)
                {
                    s_lab->result[LAB_LOCK_AUTH] = "SKIPPED";
                    lab_finish_();
                }
                else if(e.button == BUTTON_B)
                {
                    if(s_lab->phase != LAB_IDLE && s_lab->phase != LAB_DONE)
                        lab_stop_();
                    else
                        s_view = VIEW_MENU;
                }
                else if(e.button == BUTTON_UP && s_lab->selected > 0U)
                    s_lab->selected--;
                else if(e.button == BUTTON_DOWN &&
                        s_lab->selected + 1U < LAB_TEST_COUNT)
                    s_lab->selected++;
                else if(e.button == BUTTON_A &&
                        (s_lab->phase == LAB_IDLE || s_lab->phase == LAB_DONE))
                    s_view = VIEW_LAB_CONFIRM;
            }
            else if(s_view == VIEW_ACK_HW_CONFIRM)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_MENU;
                else if(e.button == BUTTON_A)
                {
                    esp_err_t result = poom_zigbee_sniffer_set_channel(s_session->ack_test_host.channel);
                    if(result == ESP_OK)
                    {
                        s_channel = s_session->ack_test_host.channel;
                        result = poom_zigbee_ack_hardware_start(
                            s_session->ack_test_host.pan_id, s_session->ack_test_host.short_addr,
                            s_session->ack_test_host.channel);
                    }
                    if(result == ESP_OK)
                        s_view = VIEW_ACK_HW;
                    else
                    {
                        esp_err_t restore = poom_zigbee_ack_hardware_stop();
                        status_(restore == ESP_OK ? "ACK HW FAILED" : "RESTORE FAILED", result);
                        s_view = restore == ESP_OK ? VIEW_MENU : VIEW_ACK_HW;
                    }
                }
            }
            else if(s_view == VIEW_ACK_HW)
            {
                if(e.button == BUTTON_B)
                {
                    esp_err_t result = poom_zigbee_ack_hardware_stop();
                    if(result == ESP_OK)
                        s_view = VIEW_MENU;
                    else
                        status_("RESTORE FAILED", result);
                }
            }
            else if(s_view == VIEW_ACK_TEST_CONFIRM)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_MENU;
                else if(e.button == BUTTON_A)
                {
                    esp_err_t result = poom_zigbee_ack_test_start(
                        s_session->ack_test_host.pan_id, s_session->ack_test_host.short_addr,
                        s_session->ack_test_host.channel);
                    if(result == ESP_OK)
                    {
                        s_channel = s_session->ack_test_host.channel;
                        s_view = VIEW_ACK_TEST;
                    }
                    else
                    {
                        status_("ACK TEST FAILED", result);
                        s_view = VIEW_MENU;
                    }
                }
            }
            else if(s_view == VIEW_ACK_TEST)
            {
                if(e.button == BUTTON_B)
                {
                    poom_zigbee_ack_test_stop();
                    s_view = VIEW_MENU;
                }
            }
            else if(s_view == VIEW_UNLOCK_CONFIRM)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_FIND_LOCK;
                else if(e.button == BUTTON_A)
                {
                    esp_err_t result = poom_zigbee_unlock_start(
                        s_unlock_pan, s_unlock_target, s_unlock_endpoint,
                        s_unlock_profile, NULL, 0U);
                    if(result == ESP_OK)
                        s_view = VIEW_UNLOCK_RESULT;
                    else
                    {
                        status_("SEND: CHECK LOCK", result);
                        s_view = VIEW_UNLOCK_RESULT;
                    }
                }
            }
            else if(s_view == VIEW_UNLOCK_RESULT)
            {
                if(e.button == BUTTON_B)
                {
                    (void)poom_zigbee_ping_cancel(s_unlock_pan, s_unlock_target);
                    s_view = VIEW_FIND_LOCK;
                }
            }
            else if(s_view == VIEW_REJOIN_CONFIRM)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_MENU;
                else if(e.button == BUTTON_A)
                {
                    uint8_t source_eui[ZB_EUI64_LENGTH];
                    for(size_t i = 0; i < sizeof(source_eui); ++i)
                        source_eui[i] = (uint8_t)(s_session->rejoin_host.eui64 >> (8U * i));
                    esp_err_t result = poom_zigbee_sniffer_set_channel(s_session->rejoin_host.channel);
                    if(result == ESP_OK)
                    {
                        s_channel = s_session->rejoin_host.channel;
                        result = poom_zigbee_recon_set_identity(source_eui);
                        if(result == ESP_OK)
                        {
                            s_identity_overridden = true;
                            uint32_t sequence = (uint32_t)esp_timer_get_time();
                            result = poom_zigbee_rejoin_send_unsecured(
                                s_session->rejoin_host.pan_id, ZB_COORDINATOR_SHORT_ADDRESS, source_eui,
                                (uint8_t)sequence, (uint8_t)(sequence >> 8U));
                        }
                    }
                    status_(result == ESP_OK ? "SENT: RESTORE EUI" : "CHECK RESTORE EUI", result);
                    s_view = VIEW_MENU;
                }
            }
            else if(s_view == VIEW_LABEL)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_DETAIL;
                else if(poom_ui_keyboard_handle_button(&s_session->keyboard, e.button) ==
                        POOM_UI_KEYBOARD_ACTION_ACCEPT)
                {
                    esp_err_t result = poom_zigbee_sniffer_label_host(
                        &s_session->label_host, s_session->label);
                    status_(result == ESP_OK ? "TAG: SAVE NODES" : "TAG",
                            result);
                    if(result == ESP_OK)
                        s_view = VIEW_DETAIL;
                }
            }
            else if(s_view == VIEW_INPUT)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_MENU;
                else if(poom_ui_keyboard_handle_button(&s_session->keyboard, e.button) ==
                        POOM_UI_KEYBOARD_ACTION_ACCEPT)
                {
                    esp_err_t r = add_key_();
                    status_("ADD KEY", r);
                    if(r == ESP_OK)
                        s_view = VIEW_MENU;
                }
            }
            else if(s_view == VIEW_PING)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_MENU;
            }
            else if(s_view == VIEW_STATS || s_view == VIEW_ACK_REPORT)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_MENU;
            }
            else if(s_view == VIEW_LINKS || s_view == VIEW_LOCK_CANDIDATES)
            {
                if(e.button == BUTTON_B)
                {
                    free(s_observations);
                    s_observations = NULL;
                    s_view         = VIEW_MENU;
                }
                else if(e.button == BUTTON_UP && s_observation_selection > 0U)
                    s_observation_selection--;
                else if(e.button == BUTTON_DOWN &&
                        s_observation_selection + 1U <
                            MENU_ZIGBEE_OBSERVATION_CAPACITY)
                    s_observation_selection++;
            }
            else if(s_view == VIEW_PING_ALL)
            {
                if(e.button == BUTTON_B)
                {
                    sweep_close_();
                    s_view = VIEW_MENU;
                }
                else if(e.button == BUTTON_UP && s_sweep_selection)
                    s_sweep_selection--;
                else if(e.button == BUTTON_DOWN && s_sweep &&
                        s_sweep_selection + 1U < s_sweep->count)
                    s_sweep_selection++;
            }
            else if(s_view == VIEW_FIND_LOCK)
            {
                if(e.button == BUTTON_B)
                {
                    find_lock_stop_();
                    s_view = VIEW_MENU;
                }
                else if(e.button == BUTTON_UP && s_sweep_selection)
                    s_sweep_selection--;
                else if(e.button == BUTTON_DOWN && s_find_lock &&
                        s_sweep_selection + 1U < s_find_lock->targets.count)
                    s_sweep_selection++;
                else if(e.button == BUTTON_RIGHT && s_find_lock &&
                        s_sweep_selection < s_find_lock->targets.count)
                {
                    const poom_zigbee_lock_node_t* node = &s_find_lock->nodes[s_sweep_selection];
                    size_t match = 0U;
                    while(match < node->match_count && !node->matches[match].server)
                        ++match;
                    if(s_identity_overridden || s_find_waiting ||
                       (!s_find_stopped && s_find_lock->targets.completed < s_find_lock->targets.count))
                        status_("SCAN OR EUI ACTIVE", ESP_ERR_INVALID_STATE);
                    else if(match >= node->match_count)
                        status_("NO LOCK SERVER", ESP_ERR_NOT_FOUND);
                    else
                    {
                        s_unlock_pan = s_find_lock->targets.pan_id;
                        s_unlock_target = s_find_lock->targets.entries[s_sweep_selection].address;
                        s_unlock_endpoint = node->matches[match].endpoint;
                        s_unlock_profile = node->matches[match].profile_id;
                        s_view = VIEW_UNLOCK_CONFIRM;
                    }
                }
                else if(e.button == BUTTON_A && s_find_lock &&
                        s_sweep_selection < s_find_lock->targets.count)
                {
                    uint16_t target = s_find_lock->targets.entries[s_sweep_selection].address;
                    size_t index = 0U;
                    while(index < s_find_lock->descriptor_count &&
                          s_find_lock->descriptors[index].target != target)
                        ++index;
                    if(index < s_find_lock->descriptor_count)
                    {
                        s_endpoint_index = index;
                        s_cluster_page = 0U;
                        s_view = VIEW_ENDPOINT;
                    }
                    else
                        status_(s_find_lock->descriptors_truncated ? "EP CACHE FULL" : "NO ENDPOINTS",
                                ESP_ERR_NOT_FOUND);
                }
            }
            else if(s_view == VIEW_ENDPOINT && s_find_lock)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_FIND_LOCK;
                else if(e.button == BUTTON_LEFT && s_cluster_page > 0U)
                    --s_cluster_page;
                else if(e.button == BUTTON_RIGHT &&
                        ((size_t)s_cluster_page + 1U) * 2U < POOM_ZIGBEE_DESCRIPTOR_CLUSTER_LIMIT)
                    ++s_cluster_page;
                else if(e.button == BUTTON_UP || e.button == BUTTON_DOWN)
                {
                    uint16_t target = s_find_lock->descriptors[s_endpoint_index].target;
                    size_t index = s_endpoint_index;
                    if(e.button == BUTTON_UP)
                    {
                        while(index > 0U)
                        {
                            --index;
                            if(s_find_lock->descriptors[index].target == target)
                            {
                                s_endpoint_index = index;
                                s_cluster_page = 0U;
                                break;
                            }
                        }
                    }
                    else
                    {
                        while(++index < s_find_lock->descriptor_count)
                        {
                            if(s_find_lock->descriptors[index].target == target)
                            {
                                s_endpoint_index = index;
                                s_cluster_page = 0U;
                                break;
                            }
                        }
                    }
                }
            }
            else if(s_view == VIEW_NODES)
            {
                n = poom_zigbee_recon_node_count();
                if(e.button == BUTTON_B)
                    break;
                if(e.button == BUTTON_RIGHT)
                    s_view = VIEW_MENU;
                if(e.button == BUTTON_UP && s_sel)
                    s_sel--;
                if(e.button == BUTTON_DOWN && s_sel + 1 < n)
                    s_sel++;
                if(e.button == BUTTON_A && n)
                    s_view = VIEW_DETAIL;
            }
            else if(s_view == VIEW_DETAIL)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_NODES;
                if(e.button == BUTTON_LEFT)
                {
                    size_t count = poom_zigbee_sniffer_copy_hosts(
                        s_hosts, MENU_ZIGBEE_MAX_NODES);
                    if(s_sel < count)
                    {
                        s_session->label_host = s_hosts[s_sel];
                        memcpy(s_session->label, s_session->label_host.label, sizeof(s_session->label));
                        s_session->label[sizeof(s_session->label) - 1U] = '\0';
                        poom_ui_keyboard_init(&s_session->keyboard, s_session->label,
                                              sizeof(s_session->label), "DEVICE LABEL");
                        s_view = VIEW_LABEL;
                    }
                }
                if(e.button == BUTTON_RIGHT)
                {
                    if(s_identity_overridden)
                    {
                        status_("RESTORE EUI FIRST", ESP_ERR_INVALID_STATE);
                        continue;
                    }
                    poom_zigbee_joiner_status_t join;
                    poom_zigbee_joiner_get_status(&join);
                    if(join.phase == POOM_ZIGBEE_JOIN_WAIT)
                    {
                        poom_zigbee_joiner_abort();
                        status_("JOIN CANCEL", ESP_OK);
                    }
                    else if(join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED)
                        status_("ALREADY JOINED", ESP_ERR_INVALID_STATE);
                    else
                    {
                        size_t count = poom_zigbee_sniffer_copy_hosts(
                            s_hosts, MENU_ZIGBEE_MAX_NODES);
                        if(s_sel < count)
                        {
                            uint8_t previous_channel = s_channel;
                            esp_err_t r = poom_zigbee_sniffer_set_channel(
                                s_hosts[s_sel].channel);
                            if(r == ESP_OK)
                            {
                                s_channel = s_hosts[s_sel].channel;
                                r = poom_zigbee_joiner_start(
                                    s_hosts[s_sel].short_addr,
                                    s_hosts[s_sel].pan_id);
                                if(r != ESP_OK &&
                                   poom_zigbee_sniffer_set_channel(previous_channel) == ESP_OK)
                                    s_channel = previous_channel;
                            }
                            status_("MAC JOIN", r);
                        }
                    }
                }
            }
            else if(s_view == VIEW_MENU)
            {
                n = sizeof(s_options) / sizeof(s_options[0]);
                if(e.button == BUTTON_B)
                    s_view = VIEW_NODES;
                if(e.button == BUTTON_UP && s_menu)
                    s_menu--;
                if(e.button == BUTTON_DOWN && s_menu + 1 < n)
                    s_menu++;
                if(e.button == BUTTON_A || e.button == BUTTON_RIGHT)
                    action_();
            }
            else if(s_view == VIEW_KEYS)
            {
                poom_zigbee_key_t k[MENU_ZIGBEE_MAX_KEYS];
                n = poom_zigbee_keys_copy(k, MENU_ZIGBEE_MAX_KEYS);
                if(e.button == BUTTON_B)
                    s_view = VIEW_MENU;
                if(e.button == BUTTON_UP && s_key)
                    s_key--;
                if(e.button == BUTTON_DOWN && s_key + 1 < n)
                    s_key++;
                if((e.button == BUTTON_A || e.button == BUTTON_RIGHT) && n)
                    s_view = VIEW_KEY;
            }
            else if(s_view == VIEW_KEY)
            {
                if(e.button == BUTTON_B)
                    s_view = VIEW_KEYS;
                if(e.button == BUTTON_RIGHT)
                {
                    poom_zigbee_key_t k[MENU_ZIGBEE_MAX_KEYS];
                    n = poom_zigbee_keys_copy(k, MENU_ZIGBEE_MAX_KEYS);
                    if(s_key < n)
                        status_("DELETE KEY",
                                poom_zigbee_keys_remove(&k[s_key]));
                    s_view = VIEW_KEYS;
                }
            }
        }
        if(s_view == VIEW_REPLAY && s_replay->armed)
        {
            bool armed = false;
            poom_zigbee_replay_frame_t frame;
            if(poom_zigbee_recon_replay_snapshot(&frame, &armed))
            {
                s_replay->frame = frame;
                s_replay->ready = replay_frame_valid_(&frame);
                s_replay->armed = false;
                s_replay->message = s_replay->ready ? "FRAME READY" :
                                   "INVALID FRAME";
            }
            else if(!armed)
            {
                s_replay->armed = false;
                s_replay->message = "CAPTURE STOPPED";
            }
        }
        if(s_view == VIEW_LAB_SUITE)
            lab_update_();
        else if(s_view == VIEW_PING_ALL)
            sweep_update_();
        else if((s_view == VIEW_FIND_LOCK || s_view == VIEW_ENDPOINT) && !s_find_stopped)
            find_lock_update_();
        render_();
    }
    s_live = false;
    if(s_view == VIEW_LAB_SUITE && s_lab->phase != LAB_IDLE &&
       s_lab->phase != LAB_DONE)
        lab_stop_();
    if(s_identity_overridden)
    {
        esp_err_t restored = poom_zigbee_recon_set_identity(NULL);
        if(restored != ESP_OK)
            status_("EUI RESTORE FAILED", restored);
        else
            s_identity_overridden = false;
    }
    free(s_observations);
    s_observations = NULL;
    free(s_joins);
    s_joins = NULL;
    monitor_close_();
    find_lock_close_();
    sweep_close_();
    free(s_descriptor_cache);
    s_descriptor_cache = NULL;
    portENTER_CRITICAL(&s_button_lock);
    s_accept_buttons = false;
    portEXIT_CRITICAL(&s_button_lock);
    poom_sbus_unsubscribe_cb("input/button", button_, (void*)s_user);
    if(started == ESP_OK)
        poom_zigbee_sniffer_stop();
    if(s_btnq)
    {
        vQueueDelete(s_btnq);
        s_btnq = NULL;
    }
    free_session_();
    const uint8_t t = 1;
    (void)poom_sbus_publish(RESUME_TOPIC, &t, sizeof(t), 0);
    vTaskDelete(NULL);
}
void menu_zigbee_recon_show(void)
{
    if(s_live)
        return;
    s_live    = true;
    s_capture = false;
    s_identity_overridden = false;
    s_sel = s_menu = s_key = s_channel = 0;
    s_node_window = s_option_window = s_key_window = s_sweep_window = 0U;
    s_selection_time_ms = (uint32_t)(esp_timer_get_time() / 1000U);
    s_view                             = VIEW_NODES;
    s_session = heap_caps_calloc(
        1U, sizeof(*s_session), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_hosts = s_session ? s_session->hosts : NULL;
    s_replay = s_session ? &s_session->replay : NULL;
    s_lab = s_session ? &s_session->lab : NULL;
    if(!s_hosts)
    {
        s_live              = false;
        const uint8_t token = 1U;
        (void)poom_sbus_publish(RESUME_TOPIC, &token, sizeof(token), 0);
        return;
    }
    s_btnq = xQueueCreate(MENU_ZIGBEE_QUEUE_LENGTH, sizeof(zb_btn_t));
    if(!s_btnq ||
       !poom_sbus_subscribe_cb("input/button", button_, (void*)s_user))
    {
        s_live = false;
        if(s_btnq)
        {
            vQueueDelete(s_btnq);
            s_btnq = NULL;
        }
        free_session_();
        const uint8_t token = 1U;
        (void)poom_sbus_publish(RESUME_TOPIC, &token, sizeof(token), 0);
        return;
    }
    portENTER_CRITICAL(&s_button_lock);
    s_accept_buttons = true;
    portEXIT_CRITICAL(&s_button_lock);
    // Radio startup may calibrate and write NVS, so its caller needs an
    // internal stack.
    if(xTaskCreate(task_, "zb_recon_ui", MENU_ZIGBEE_TASK_STACK, NULL,
                   MENU_ZIGBEE_TASK_PRIORITY, NULL) != pdPASS)
    {
        s_live = false;
        portENTER_CRITICAL(&s_button_lock);
        s_accept_buttons = false;
        portEXIT_CRITICAL(&s_button_lock);
        poom_sbus_unsubscribe_cb("input/button", button_, (void*)s_user);
        vQueueDelete(s_btnq);
        s_btnq = NULL;
        free_session_();
        const uint8_t token = 1U;
        (void)poom_sbus_publish(RESUME_TOPIC, &token, sizeof(token), 0);
    }
}
