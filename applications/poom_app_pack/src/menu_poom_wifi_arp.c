// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "menu_poom_wifi_arp.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "Arduboy2.h"
#include "button_driver.h"
#include "lwip/ip4_addr.h"
#include "poom_secrets_store.h"
#include "poom_wifi_arp.h"
#include "poom_wifi_ctrl.h"
#include "poom_sbus.h"
#include "poom_ui_menu.h"

#define POOM_MENU_RESUME_TOPIC "poom/menu/resume"

#define MENU_POOM_WIFI_ARP_OLED_COL (6)
#define MENU_POOM_WIFI_ARP_BOX_Y (10)
#define MENU_POOM_WIFI_ARP_BOX_H (52)
#define MENU_POOM_WIFI_ARP_REFRESH_MS (250U)
#define MENU_POOM_WIFI_ARP_STATUS_STACK (3584U)
#define MENU_POOM_WIFI_ARP_STATUS_PRIO (4U)

#define MENU_POOM_WIFI_ARP_SSID_MAX_LEN (32U)
#define MENU_POOM_WIFI_ARP_PASS_MAX_LEN (63U)
#define MENU_POOM_WIFI_ARP_TEXT_VIEW_CHARS (16U)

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

#ifndef BUTTON_LONG_PRESS_START
#define BUTTON_LONG_PRESS_START (6U)
#endif

#ifndef BUTTON_LONG_PRESS_HOLD
#define BUTTON_LONG_PRESS_HOLD (7U)
#endif

#ifndef BUTTON_LONG_PRESS_UP
#define BUTTON_LONG_PRESS_UP (8U)
#endif

typedef struct
{
    uint8_t button;
    uint8_t event;
    uint32_t ts_ms;
} menu_poom_wifi_arp_button_msg_t;

typedef enum
{
    MENU_POOM_WIFI_ARP_STATE_MAIN = 0,
    MENU_POOM_WIFI_ARP_STATE_CONFIG,
    MENU_POOM_WIFI_ARP_STATE_START_SELECT,
    MENU_POOM_WIFI_ARP_STATE_EDIT_SSID,
    MENU_POOM_WIFI_ARP_STATE_EDIT_PASS,
    MENU_POOM_WIFI_ARP_STATE_EDIT_PORT,
    MENU_POOM_WIFI_ARP_STATE_SCAN_WAIT,
    MENU_POOM_WIFI_ARP_STATE_SCAN_LIST,
    MENU_POOM_WIFI_ARP_STATE_HOST_SCAN_WAIT,
    MENU_POOM_WIFI_ARP_STATE_HOST_SCAN_RESULT,
    MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_WAIT,
    MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_LIST,
    MENU_POOM_WIFI_ARP_STATE_FIND_SELECT,
    MENU_POOM_WIFI_ARP_STATE_TCP_READY,
    MENU_POOM_WIFI_ARP_STATE_TCP_WAIT,
    MENU_POOM_WIFI_ARP_STATE_TCP_RESULT,
} menu_poom_wifi_arp_state_t;

typedef enum
{
    MENU_POOM_WIFI_ARP_SET_LETTERS = 0,
    MENU_POOM_WIFI_ARP_SET_NUMBERS,
    MENU_POOM_WIFI_ARP_SET_SYMBOLS,
    MENU_POOM_WIFI_ARP_SET_COUNT,
} menu_poom_wifi_arp_char_set_t;

typedef enum
{
    MENU_POOM_WIFI_ARP_FIND_MODE_TCP = 0,
    MENU_POOM_WIFI_ARP_FIND_MODE_UDP,
    MENU_POOM_WIFI_ARP_FIND_MODE_SSH,
    MENU_POOM_WIFI_ARP_FIND_MODE_COUNT,
} menu_poom_wifi_arp_find_mode_t;

typedef enum
{
    MENU_POOM_WIFI_ARP_ITEM_START = 0,
    MENU_POOM_WIFI_ARP_ITEM_CONFIG,
    MENU_POOM_WIFI_ARP_ITEM_COUNT,
} menu_poom_wifi_arp_item_t;

typedef enum
{
    MENU_POOM_WIFI_ARP_CONFIG_SSID = 0,
    MENU_POOM_WIFI_ARP_CONFIG_PASS,
    MENU_POOM_WIFI_ARP_CONFIG_PORT,
    MENU_POOM_WIFI_ARP_CONFIG_COUNT,
} menu_poom_wifi_arp_config_item_t;

typedef enum
{
    MENU_POOM_WIFI_ARP_START_ARP = 0,
    MENU_POOM_WIFI_ARP_START_PING,
    MENU_POOM_WIFI_ARP_START_COUNT,
} menu_poom_wifi_arp_start_item_t;

static bool s_menu_poom_wifi_arp_active = false;
static bool s_menu_poom_wifi_arp_buttons_subscribed = false;
static bool s_menu_poom_wifi_arp_exit_requested = false;
static TaskHandle_t s_menu_poom_wifi_arp_status_task = NULL;
static TaskHandle_t s_menu_poom_wifi_arp_scan_task = NULL;
static TaskHandle_t s_menu_poom_wifi_arp_host_scan_task = NULL;
static char s_menu_poom_wifi_arp_sbus_user[] = "menu_poom_wifi_arp";
static menu_poom_wifi_arp_state_t s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;

static menu_poom_wifi_arp_item_t s_menu_poom_wifi_arp_selected = MENU_POOM_WIFI_ARP_ITEM_START;
static uint8_t s_menu_poom_wifi_arp_config_selected = MENU_POOM_WIFI_ARP_CONFIG_SSID;
static uint8_t s_menu_poom_wifi_arp_start_selected = MENU_POOM_WIFI_ARP_START_ARP;

static char s_menu_poom_wifi_arp_cached_ssid[MENU_POOM_WIFI_ARP_SSID_MAX_LEN + 1U] = {0};
static size_t s_menu_poom_wifi_arp_cached_pass_len = 0U;
static uint16_t s_menu_poom_wifi_arp_target_port = 80U;
static menu_poom_wifi_arp_find_mode_t s_menu_poom_wifi_arp_find_mode = MENU_POOM_WIFI_ARP_FIND_MODE_TCP;
static char s_menu_poom_wifi_arp_port_digits[6] = "00080";
static uint8_t s_menu_poom_wifi_arp_port_cursor = 4U;

static char s_menu_poom_wifi_arp_edit_buf[MENU_POOM_WIFI_ARP_PASS_MAX_LEN + 1U] = {0};
static size_t s_menu_poom_wifi_arp_edit_len = 0U;
static size_t s_menu_poom_wifi_arp_edit_cursor = 0U;
static menu_poom_wifi_arp_char_set_t s_menu_poom_wifi_arp_char_set = MENU_POOM_WIFI_ARP_SET_LETTERS;

static char s_menu_poom_wifi_arp_status[22] = "A:Select  B:Exit";
static uint8_t s_menu_poom_wifi_arp_status_hold_cycles = 0U;

#define MENU_POOM_WIFI_ARP_SCAN_MAX_HOSTS (254U)
#define MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS (4)
#define MENU_POOM_WIFI_ARP_SCAN_LIST_Y0 (14)
#define MENU_POOM_WIFI_ARP_SCAN_ROW_STEP (10)
#define MENU_POOM_WIFI_ARP_SCAN_HILITE_H (9)
#define MENU_POOM_WIFI_ARP_SCAN_CONNECT_TIMEOUT_CYCLES (48U)

static poom_wifi_arp_scan_host_t *s_menu_poom_wifi_arp_scan_hosts = NULL;
static size_t s_menu_poom_wifi_arp_scan_count = 0U;
static int s_menu_poom_wifi_arp_scan_selected = 0;
static int s_menu_poom_wifi_arp_scan_scroll = 0;
static bool s_menu_poom_wifi_arp_scan_started = false;
static bool s_menu_poom_wifi_arp_scan_connect_started = false;
static uint8_t s_menu_poom_wifi_arp_scan_connect_wait_cycles = 0U;

#define MENU_POOM_WIFI_ARP_PORT_SWEEP_MAX_HITS (64U)
static uint8_t s_menu_poom_wifi_arp_port_hit_indices[MENU_POOM_WIFI_ARP_PORT_SWEEP_MAX_HITS];
static size_t s_menu_poom_wifi_arp_port_hit_count = 0U;
static int s_menu_poom_wifi_arp_port_selected = 0;
static int s_menu_poom_wifi_arp_port_scroll = 0;
static bool s_menu_poom_wifi_arp_port_started = false;
static bool s_menu_poom_wifi_arp_port_connect_started = false;
static uint8_t s_menu_poom_wifi_arp_port_connect_wait_cycles = 0U;
static size_t s_menu_poom_wifi_arp_port_total = 0U;
static size_t s_menu_poom_wifi_arp_port_done = 0U;
static TaskHandle_t s_menu_poom_wifi_arp_port_task = NULL;

static char s_menu_poom_wifi_arp_wifi_last_line[22] = {0};

static bool s_menu_poom_wifi_arp_wifi_cb_registered = false;

static poom_wifi_arp_service_probe_result_t s_menu_poom_wifi_arp_host_scan_result;
static char s_menu_poom_wifi_arp_host_scan_ip[16] = {0};
static uint8_t s_menu_poom_wifi_arp_host_scan_mac[6] = {0};
static uint32_t s_menu_poom_wifi_arp_host_scan_seq = 0U;
static uint8_t s_menu_poom_wifi_arp_host_scan_page = 0U;
static menu_poom_wifi_arp_state_t s_menu_poom_wifi_arp_host_scan_return_state = MENU_POOM_WIFI_ARP_STATE_SCAN_LIST;
static portMUX_TYPE s_net_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_net_owned;
static bool s_net_cancel;
static bool s_net_back_pending;
static bool s_ping_discovery;
static TaskHandle_t s_tcp_task;
static poom_wifi_arp_tcp_scan_result_t *s_tcp_result;
static poom_wifi_arp_progress_t s_net_progress;
static esp_err_t s_net_error;
static uint16_t s_tcp_page = 1U;
static uint8_t s_find_choice;
static const char *const s_tcp_preset_names[] = {"CUSTOM", "TELNET", "SMTP", "DNS", "HTTP", "HTTPS", "RDP"};
static const uint16_t s_tcp_preset_ports[] = {0,23,25,53,80,443,3389};
static const char *const s_host_detail_tabs[] = {"HOST", "TCP", "UDP", "SSH"};
static const char *const s_main_items[] = {"START", "CONFIG"};
static const char *const s_start_items[] = {"ARP DISCOVERY", "PING DISCOVERY"};

static void menu_poom_wifi_arp_begin_frame_(void)
{
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
}

static void menu_poom_wifi_arp_finish_frame_(const char *title,
                                             const char *right,
                                             const char *control_ud,
                                             const char *control_a,
                                             const char *control_r,
                                             const char *control_b,
                                             uint8_t page,
                                             uint8_t pages)
{
    poom_ui_frame_t frame;
    poom_ui_frame_init(&frame);
    poom_ui_frame_header(&frame, title);
    frame.right = right;
    if(pages > 1U)
    {
        poom_ui_frame_page(&frame, page, pages);
    }
    poom_ui_frame_controls_ex(&frame, control_ud, control_a, control_r,
                             control_b);
    poom_ui_frame_finish(&frame);
    poom_arduboy_display();
}

static bool menu_net_cancelled_(void *user)
{
    (void)user;
    portENTER_CRITICAL(&s_net_lock);
    const bool cancelled = s_net_cancel;
    portEXIT_CRITICAL(&s_net_lock);
    return cancelled;
}
static void menu_net_cancel_(bool cancel)
{
    portENTER_CRITICAL(&s_net_lock); s_net_cancel = cancel; portEXIT_CRITICAL(&s_net_lock);
}
static bool menu_net_workers_busy_(void)
{
    portENTER_CRITICAL(&s_net_lock);
    const bool busy = s_menu_poom_wifi_arp_scan_task || s_menu_poom_wifi_arp_port_task ||
                      s_menu_poom_wifi_arp_host_scan_task || s_tcp_task;
    portEXIT_CRITICAL(&s_net_lock);
    return busy;
}
static void menu_net_progress_(const poom_wifi_arp_progress_t *progress, void *user)
{
    (void)user;
    portENTER_CRITICAL(&s_net_lock); s_net_progress = *progress; portEXIT_CRITICAL(&s_net_lock);
}
static const poom_wifi_arp_control_t s_net_control = {
    .cancelled = menu_net_cancelled_, .progress = menu_net_progress_,
};

bool menu_poom_wifi_arp_is_active(void)
{
    portENTER_CRITICAL(&s_net_lock); const bool active = s_net_owned; portEXIT_CRITICAL(&s_net_lock);
    return active;
}

bool menu_poom_wifi_arp_stop(void)
{
    menu_net_cancel_(true);
    s_menu_poom_wifi_arp_exit_requested = true;
    if(xTaskGetCurrentTaskHandle() == s_menu_poom_wifi_arp_status_task) return false;
    const TickType_t started = xTaskGetTickCount();
    while(menu_poom_wifi_arp_is_active()) {
        if(xTaskGetTickCount() - started >= pdMS_TO_TICKS(5000U)) return false;
        vTaskDelay(pdMS_TO_TICKS(10U));
    }
    return true;
}

/**
 * @brief Handles an internal callback for this menu module.
 *
 * @param[in] info Parameter passed to the helper.
 * @param[in] user_ctx Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_wifi_evt_cb_(const poom_wifi_ctrl_evt_info_t *info, void *user_ctx)
{
    (void)user_ctx;

    if (info == NULL)
    {
        return;
    }

    switch (info->evt)
    {
        case POOM_WIFI_CTRL_EVT_STA_CONNECTED:
            printf("[BeastMenu] WiFi STA connected\n");
            (void)snprintf(s_menu_poom_wifi_arp_wifi_last_line,
                           sizeof(s_menu_poom_wifi_arp_wifi_last_line),
                           "STA connected");
            break;

        case POOM_WIFI_CTRL_EVT_STA_DISCONNECTED:
            printf("[BeastMenu] WiFi STA disconnected (reason=%ld)\n", (long)info->reason);
            (void)snprintf(s_menu_poom_wifi_arp_wifi_last_line,
                           sizeof(s_menu_poom_wifi_arp_wifi_last_line),
                           "Disc r=%ld",
                           (long)info->reason);
            break;

        case POOM_WIFI_CTRL_EVT_STA_GOT_IP:
        {
            ip4_addr_t ip = {.addr = info->ip.addr};
            char ip_str[16] = {0};
            (void)ip4addr_ntoa_r(&ip, ip_str, sizeof(ip_str));
            printf("[BeastMenu] WiFi STA got IP: %s\n", ip_str);
            (void)snprintf(s_menu_poom_wifi_arp_wifi_last_line,
                           sizeof(s_menu_poom_wifi_arp_wifi_last_line),
                           "IP %s",
                           ip_str);
            break;
        }

        default:
            break;
    }
}

static const char s_menu_poom_wifi_arp_set_letters[] =
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char s_menu_poom_wifi_arp_set_numbers[] = "0123456789";
static const char s_menu_poom_wifi_arp_set_symbols[] = " !@#$%^&*()-_=+[]{};:,.?/\\|";
static const char* const s_menu_poom_wifi_arp_sets[MENU_POOM_WIFI_ARP_SET_COUNT] = {
    s_menu_poom_wifi_arp_set_letters,
    s_menu_poom_wifi_arp_set_numbers,
    s_menu_poom_wifi_arp_set_symbols,
};
static const char* const s_menu_poom_wifi_arp_set_names[MENU_POOM_WIFI_ARP_SET_COUNT] = {
    "LET",
    "NUM",
    "SYM",
};

static void menu_poom_wifi_arp_button_cb_(const poom_sbus_msg_t* msg, void* user_ctx);

/**
 * @brief Internal helper for `menu_poom_wifi_arp_ensure_scan_hosts`.
 *
 * @return bool
 */
static bool menu_poom_wifi_arp_ensure_scan_hosts_(void)
{
    if (s_menu_poom_wifi_arp_scan_hosts != NULL)
    {
        return true;
    }

    s_menu_poom_wifi_arp_scan_hosts = heap_caps_calloc(MENU_POOM_WIFI_ARP_SCAN_MAX_HOSTS,
        sizeof(*s_menu_poom_wifi_arp_scan_hosts), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!s_menu_poom_wifi_arp_scan_hosts)
        s_menu_poom_wifi_arp_scan_hosts = (poom_wifi_arp_scan_host_t *)calloc(MENU_POOM_WIFI_ARP_SCAN_MAX_HOSTS,
                                                                           sizeof(*s_menu_poom_wifi_arp_scan_hosts));
    return (s_menu_poom_wifi_arp_scan_hosts != NULL);
}

/**
 * @brief Internal helper for `menu_poom_wifi_arp_release_scan_hosts`.
 *
 * @return void
 */
static void menu_poom_wifi_arp_release_scan_hosts_(void)
{
    free(s_menu_poom_wifi_arp_scan_hosts);
    s_menu_poom_wifi_arp_scan_hosts = NULL;
}

/**
 * @brief Internal helper for menu_poom_wifi_arp_get_port_hit_host.
 *
 * @param[in] hit_index Parameter passed to the helper.
 * @return const poom_wifi_arp_scan_host_t *
 */
static const poom_wifi_arp_scan_host_t *menu_poom_wifi_arp_get_port_hit_host_(size_t hit_index)
{
    const size_t host_index = (size_t)s_menu_poom_wifi_arp_port_hit_indices[hit_index];

    if ((s_menu_poom_wifi_arp_scan_hosts == NULL) || (host_index >= s_menu_poom_wifi_arp_scan_count))
    {
        return NULL;
    }

    return &s_menu_poom_wifi_arp_scan_hosts[host_index];
}

/**
 * @brief Internal helper for `menu_poom_wifi_arp_is_long_press_event`.
 *
 * @param[in] event Parameter passed to the helper.
 * @return bool
 */
static bool menu_poom_wifi_arp_is_long_press_event_(uint8_t event)
{
    return (event == BUTTON_LONG_PRESS_START) ||
           (event == BUTTON_LONG_PRESS_HOLD) ||
           (event == BUTTON_LONG_PRESS_UP);
}

/**
 * @brief Internal helper for `menu_poom_wifi_arp_find_char_index`.
 *
 * @param[in] haystack Parameter passed to the helper.
 * @param[in] needle Parameter passed to the helper.
 * @return int
 */
static int menu_poom_wifi_arp_find_char_index_(const char* haystack, char needle)
{
    const char* pos;

    if(haystack == NULL)
    {
        return -1;
    }

    pos = strchr(haystack, needle);
    if(pos == NULL)
    {
        return -1;
    }

    return (int)(pos - haystack);
}

/**
 * @brief Internal helper for `menu_poom_wifi_arp_cycle_current_char`.
 *
 * @param[in] direction Parameter passed to the helper.
 * @param[in] max_len Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_cycle_current_char_(int direction, size_t max_len)
{
    const char* set_chars = s_menu_poom_wifi_arp_sets[s_menu_poom_wifi_arp_char_set];
    size_t set_len;
    int index;

    if((set_chars == NULL) || (max_len == 0U))
    {
        return;
    }

    set_len = strlen(set_chars);
    if(set_len == 0U)
    {
        return;
    }

    if((s_menu_poom_wifi_arp_edit_cursor == s_menu_poom_wifi_arp_edit_len) &&
       (s_menu_poom_wifi_arp_edit_len < max_len))
    {
        s_menu_poom_wifi_arp_edit_buf[s_menu_poom_wifi_arp_edit_cursor] =
            (direction >= 0) ? set_chars[0] : set_chars[set_len - 1U];
        s_menu_poom_wifi_arp_edit_len++;
        s_menu_poom_wifi_arp_edit_buf[s_menu_poom_wifi_arp_edit_len] = '\0';
        return;
    }

    if(s_menu_poom_wifi_arp_edit_cursor >= s_menu_poom_wifi_arp_edit_len)
    {
        return;
    }

    index = menu_poom_wifi_arp_find_char_index_(set_chars,
                                                s_menu_poom_wifi_arp_edit_buf[s_menu_poom_wifi_arp_edit_cursor]);
    if(index < 0)
    {
        index = (direction >= 0) ? 0 : (int)(set_len - 1U);
    }
    else if(direction >= 0)
    {
        index = (index + 1) % (int)set_len;
    }
    else
    {
        index = (index + (int)set_len - 1) % (int)set_len;
    }

    s_menu_poom_wifi_arp_edit_buf[s_menu_poom_wifi_arp_edit_cursor] = set_chars[index];
}

/**
 * @brief Internal helper for `menu_poom_wifi_arp_edit_reset`.
 *
 * @return void
 */
static void menu_poom_wifi_arp_edit_reset_(void)
{
    (void)memset(s_menu_poom_wifi_arp_edit_buf, 0, sizeof(s_menu_poom_wifi_arp_edit_buf));
    s_menu_poom_wifi_arp_edit_len = 0U;
    s_menu_poom_wifi_arp_edit_cursor = 0U;
    s_menu_poom_wifi_arp_char_set = MENU_POOM_WIFI_ARP_SET_LETTERS;
}

/**
 * @brief Internal helper for `menu_poom_wifi_arp_set_status`.
 *
 * @param[in] text Parameter passed to the helper.
 * @param[in] hold_cycles Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_set_status_(const char* text, uint8_t hold_cycles)
{
    (void)snprintf(s_menu_poom_wifi_arp_status,
                   sizeof(s_menu_poom_wifi_arp_status),
                   "%.21s",
                   (text != NULL) ? text : "");
    s_menu_poom_wifi_arp_status_hold_cycles = hold_cycles;
}

/**
 * @brief Returns the text representation for the current state.
 *
 * @param[in] mode Parameter passed to the helper.
 * @return const char *
 */
static const char *menu_poom_wifi_arp_find_mode_str_(menu_poom_wifi_arp_find_mode_t mode)
{
    switch (mode)
    {
        case MENU_POOM_WIFI_ARP_FIND_MODE_TCP:
            return "TCP";
        case MENU_POOM_WIFI_ARP_FIND_MODE_UDP:
            return "UDP";
        case MENU_POOM_WIFI_ARP_FIND_MODE_SSH:
            return "SSH";
        default:
            return "?";
    }
}

/**
 * @brief Parses input data for this menu module.
 *
 * @param[in] digits Parameter passed to the helper.
 * @return uint16_t
 */
static uint16_t menu_poom_wifi_arp_parse_port_digits_(const char digits[6])
{
    uint32_t v = 0U;
    if (digits == NULL)
    {
        return 1U;
    }

    for (size_t i = 0; i < 5U; i++)
    {
        const char c = digits[i];
        if ((c < '0') || (c > '9'))
        {
            continue;
        }
        v = (v * 10U) + (uint32_t)(c - '0');
    }

    if (v < 1U)
    {
        v = 1U;
    }
    if (v > 65535U)
    {
        v = 65535U;
    }

    return (uint16_t)v;
}

/**
 * @brief Loads internal data used by this menu module.
 *
 * @return void
 */
static void menu_poom_wifi_arp_load_cached_values_(void)
{
    esp_err_t status;
    size_t ssid_len;
    size_t pass_len;

    status = poom_secrets_init();
    if(status != ESP_OK)
    {
        (void)memset(s_menu_poom_wifi_arp_cached_ssid, 0, sizeof(s_menu_poom_wifi_arp_cached_ssid));
        s_menu_poom_wifi_arp_cached_pass_len = 0U;
        return;
    }

    ssid_len = sizeof(s_menu_poom_wifi_arp_cached_ssid);
    status = poom_secrets_get_wifi_ssid(s_menu_poom_wifi_arp_cached_ssid, &ssid_len);
    if(status != ESP_OK)
    {
        (void)memset(s_menu_poom_wifi_arp_cached_ssid, 0, sizeof(s_menu_poom_wifi_arp_cached_ssid));
    }

    pass_len = sizeof(s_menu_poom_wifi_arp_edit_buf);
    status = poom_secrets_get_wifi_pass(s_menu_poom_wifi_arp_edit_buf, &pass_len);
    if(status == ESP_OK)
    {
        s_menu_poom_wifi_arp_cached_pass_len = strlen(s_menu_poom_wifi_arp_edit_buf);
    }
    else
    {
        s_menu_poom_wifi_arp_cached_pass_len = 0U;
    }
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] right_text Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_draw_title_(const char* right_text)
{
    poom_arduboy_set_cursor(28, 2);
    (void)poom_arduboy_print(F("NET SCAN"));

    if(right_text != NULL && right_text[0] != '\0')
    {
        poom_arduboy_set_cursor(90, 2);
        (void)poom_arduboy_print(right_text);
    }

    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, 11, INVERT);
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] msg Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_draw_scan_wait_(const char* msg)
{
    menu_poom_wifi_arp_begin_frame_();
    poom_arduboy_set_cursor(4, 20);
    (void)poom_arduboy_print((msg != NULL) ? msg : "Working...");

    if (s_menu_poom_wifi_arp_wifi_last_line[0] != '\0')
    {
        poom_arduboy_set_cursor(4, 31);
        const bool limited = s_ping_discovery && s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_SCAN_WAIT && s_net_progress.scope_limited;
        (void)poom_arduboy_print(limited ? "Local /24 only" : s_menu_poom_wifi_arp_wifi_last_line);
    }
    menu_poom_wifi_arp_finish_frame_("SCAN NET",
                                     NULL,
                                     NULL,
                                     NULL,
                                     NULL,
                                     "STOP",
                                     0U,
                                     1U);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_poom_wifi_arp_draw_scan_list_(void)
{
    char count_buf[8];
    int max_scroll;

    if (s_menu_poom_wifi_arp_scan_count == 0U)
    {
        menu_poom_wifi_arp_draw_scan_wait_(s_net_error == ESP_OK ? "No hosts" : "Discovery failed");
        return;
    }

    if (s_menu_poom_wifi_arp_scan_selected < 0)
    {
        s_menu_poom_wifi_arp_scan_selected = 0;
    }
    if (s_menu_poom_wifi_arp_scan_selected > (int)s_menu_poom_wifi_arp_scan_count - 1)
    {
        s_menu_poom_wifi_arp_scan_selected = (int)s_menu_poom_wifi_arp_scan_count - 1;
    }

    if (s_menu_poom_wifi_arp_scan_selected < s_menu_poom_wifi_arp_scan_scroll)
    {
        s_menu_poom_wifi_arp_scan_scroll = s_menu_poom_wifi_arp_scan_selected;
    }
    if (s_menu_poom_wifi_arp_scan_selected >= (s_menu_poom_wifi_arp_scan_scroll + MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS))
    {
        s_menu_poom_wifi_arp_scan_scroll = s_menu_poom_wifi_arp_scan_selected - MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS + 1;
    }

    max_scroll = (int)s_menu_poom_wifi_arp_scan_count - MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS;
    if (max_scroll < 0)
    {
        max_scroll = 0;
    }
    if (s_menu_poom_wifi_arp_scan_scroll < 0)
    {
        s_menu_poom_wifi_arp_scan_scroll = 0;
    }
    if (s_menu_poom_wifi_arp_scan_scroll > max_scroll)
    {
        s_menu_poom_wifi_arp_scan_scroll = max_scroll;
    }

    menu_poom_wifi_arp_begin_frame_();
    (void)snprintf(count_buf,
                   sizeof(count_buf),
                   "N%u",
                   (unsigned)s_menu_poom_wifi_arp_scan_count);

    for (int row = 0; row < MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS; row++)
    {
        const int idx = s_menu_poom_wifi_arp_scan_scroll + row;
        if ((idx < 0) || (idx >= (int)s_menu_poom_wifi_arp_scan_count))
        {
            break;
        }

        const int16_t y = (int16_t)(MENU_POOM_WIFI_ARP_SCAN_LIST_Y0 + row * MENU_POOM_WIFI_ARP_SCAN_ROW_STEP);
        const poom_wifi_arp_scan_host_t *host = &s_menu_poom_wifi_arp_scan_hosts[idx];

        char rtt_line[16];
        if(host->ping_rtt_ms == 0U)
        {
            (void)snprintf(rtt_line, sizeof(rtt_line), "RTT --");
        }
        else
        {
            (void)snprintf(rtt_line,
                           sizeof(rtt_line),
                           "RTT %lu",
                           (unsigned long)host->ping_rtt_ms);
        }
        poom_arduboy_draw_tiny_text(2, (int16_t)(y + 1), host->ip, WHITE);
        poom_arduboy_draw_tiny_text(
            (int16_t)(119 - poom_arduboy_tiny_text_width(rtt_line)),
            (int16_t)(y + 1),
            rtt_line,
            WHITE);

        if (idx == s_menu_poom_wifi_arp_scan_selected)
        {
            poom_arduboy_fill_rect(0, (int16_t)(y - 1), ARDUBOY_WIDTH, MENU_POOM_WIFI_ARP_SCAN_HILITE_H, INVERT);
        }
    }

    poom_ui_scrollbar_draw((size_t)s_menu_poom_wifi_arp_scan_scroll,
                           MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS,
                           s_menu_poom_wifi_arp_scan_count);
    menu_poom_wifi_arp_finish_frame_("HOSTS",
                                     count_buf,
                                     "MOVE",
                                     "DETAIL",
                                     "TCP",
                                     "BACK",
                                     0U,
                                     1U);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_poom_wifi_arp_draw_port_sweep_wait_(void)
{
    char line_1[22];
    char line_2[22];

    menu_poom_wifi_arp_begin_frame_();

    (void)snprintf(line_1, sizeof(line_1), "Port:%u", (unsigned)s_menu_poom_wifi_arp_target_port);
    poom_arduboy_set_cursor(4, 20);
    (void)poom_arduboy_print(line_1);

    if (s_menu_poom_wifi_arp_port_total > 0U)
    {
        (void)snprintf(line_2,
                       sizeof(line_2),
                       "%u/%u hits:%u",
                       (unsigned)s_menu_poom_wifi_arp_port_done,
                       (unsigned)s_menu_poom_wifi_arp_port_total,
                       (unsigned)s_menu_poom_wifi_arp_port_hit_count);
    }
    else
    {
        (void)snprintf(line_2, sizeof(line_2), "Starting...");
    }
    poom_arduboy_set_cursor(4, 31);
    (void)poom_arduboy_print(line_2);

    if (s_menu_poom_wifi_arp_wifi_last_line[0] != '\0')
    {
        poom_arduboy_set_cursor(4, 42);
        (void)poom_arduboy_print(s_menu_poom_wifi_arp_wifi_last_line);
    }
    menu_poom_wifi_arp_finish_frame_("FIND PORT",
                                     menu_poom_wifi_arp_find_mode_str_(s_menu_poom_wifi_arp_find_mode),
                                     NULL,
                                     NULL,
                                     NULL,
                                     "STOP",
                                     0U,
                                     1U);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_poom_wifi_arp_draw_port_sweep_list_(void)
{
    char count_buf[8];
    char port_buf[12];
    int max_scroll;

    if (s_menu_poom_wifi_arp_port_hit_count == 0U)
    {
        menu_poom_wifi_arp_begin_frame_();
        poom_arduboy_set_cursor(4, 25);
        (void)poom_arduboy_print(F("No matching hosts"));
        menu_poom_wifi_arp_finish_frame_("FIND PORT",
                                         menu_poom_wifi_arp_find_mode_str_(s_menu_poom_wifi_arp_find_mode),
                                         NULL,
                                         NULL,
                                         NULL,
                                         "BACK",
                                         0U,
                                         1U);
        return;
    }

    if (s_menu_poom_wifi_arp_port_selected < 0)
    {
        s_menu_poom_wifi_arp_port_selected = 0;
    }
    if (s_menu_poom_wifi_arp_port_selected > (int)s_menu_poom_wifi_arp_port_hit_count - 1)
    {
        s_menu_poom_wifi_arp_port_selected = (int)s_menu_poom_wifi_arp_port_hit_count - 1;
    }

    if (s_menu_poom_wifi_arp_port_selected < s_menu_poom_wifi_arp_port_scroll)
    {
        s_menu_poom_wifi_arp_port_scroll = s_menu_poom_wifi_arp_port_selected;
    }
    if (s_menu_poom_wifi_arp_port_selected >= (s_menu_poom_wifi_arp_port_scroll + MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS))
    {
        s_menu_poom_wifi_arp_port_scroll = s_menu_poom_wifi_arp_port_selected - MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS + 1;
    }

    max_scroll = (int)s_menu_poom_wifi_arp_port_hit_count - MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS;
    if (max_scroll < 0)
    {
        max_scroll = 0;
    }
    if (s_menu_poom_wifi_arp_port_scroll < 0)
    {
        s_menu_poom_wifi_arp_port_scroll = 0;
    }
    if (s_menu_poom_wifi_arp_port_scroll > max_scroll)
    {
        s_menu_poom_wifi_arp_port_scroll = max_scroll;
    }

    (void)snprintf(port_buf, sizeof(port_buf), "%u", (unsigned)s_menu_poom_wifi_arp_target_port);
    (void)snprintf(count_buf, sizeof(count_buf), "%u", (unsigned)s_menu_poom_wifi_arp_port_hit_count);
    menu_poom_wifi_arp_begin_frame_();

    for (int row = 0; row < MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS; row++)
    {
        const int idx = s_menu_poom_wifi_arp_port_scroll + row;
        if ((idx < 0) || (idx >= (int)s_menu_poom_wifi_arp_port_hit_count))
        {
            break;
        }

        const int16_t y = (int16_t)(MENU_POOM_WIFI_ARP_SCAN_LIST_Y0 + row * MENU_POOM_WIFI_ARP_SCAN_ROW_STEP);
        const poom_wifi_arp_scan_host_t *host = menu_poom_wifi_arp_get_port_hit_host_((size_t)idx);
        if (host == NULL)
        {
            continue;
        }

        char port_line[18];
        (void)snprintf(port_line, sizeof(port_line), "%s %s", menu_poom_wifi_arp_find_mode_str_(s_menu_poom_wifi_arp_find_mode), port_buf);
        poom_arduboy_draw_tiny_text(2, (int16_t)(y + 1), host->ip, WHITE);
        poom_arduboy_draw_tiny_text(78, (int16_t)(y + 1), port_line, WHITE);

        if (idx == s_menu_poom_wifi_arp_port_selected)
        {
            poom_arduboy_fill_rect(0, (int16_t)(y - 1), ARDUBOY_WIDTH, MENU_POOM_WIFI_ARP_SCAN_HILITE_H, INVERT);
        }
    }

    (void)snprintf(count_buf, sizeof(count_buf), "N%u", (unsigned)s_menu_poom_wifi_arp_port_hit_count);
    poom_ui_scrollbar_draw((size_t)s_menu_poom_wifi_arp_port_scroll,
                           MENU_POOM_WIFI_ARP_SCAN_VISIBLE_ROWS,
                           s_menu_poom_wifi_arp_port_hit_count);
    menu_poom_wifi_arp_finish_frame_("FIND PORT",
                                     count_buf,
                                     "MOVE",
                                     "DETAIL",
                                     "TCP",
                                     "BACK",
                                     0U,
                                     1U);
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_poom_wifi_arp_draw_host_scan_wait_(void)
{
    char mac_line[24];
    menu_poom_wifi_arp_begin_frame_();
    (void)snprintf(mac_line,
                   sizeof(mac_line),
                   "MAC %02X:%02X:%02X:%02X:%02X:%02X",
                   (unsigned)s_menu_poom_wifi_arp_host_scan_mac[0],
                   (unsigned)s_menu_poom_wifi_arp_host_scan_mac[1],
                   (unsigned)s_menu_poom_wifi_arp_host_scan_mac[2],
                   (unsigned)s_menu_poom_wifi_arp_host_scan_mac[3],
                   (unsigned)s_menu_poom_wifi_arp_host_scan_mac[4],
                   (unsigned)s_menu_poom_wifi_arp_host_scan_mac[5]);
    poom_arduboy_draw_tiny_text(2, 17, s_menu_poom_wifi_arp_host_scan_ip, WHITE);
    poom_arduboy_draw_tiny_text(2, 27, mac_line, WHITE);
    poom_arduboy_draw_tiny_text(2, 39, "CHECK TCP UDP SSH", WHITE);
    menu_poom_wifi_arp_finish_frame_("HOST DETAIL",
                                     NULL,
                                     NULL,
                                     NULL,
                                     NULL,
                                     "STOP",
                                     0U,
                                     1U);
}

/**
 * @brief Internal helper for `menu_poom_wifi_arp_append_port`.
 *
 * @param[in] line Parameter passed to the helper.
 * @param[in] line_size Parameter passed to the helper.
 * @param[in] port Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_append_port_(char *line, size_t line_size, uint16_t port)
{
    char add[8];
    const size_t used = strlen(line);

    if (used >= (line_size - 1U))
    {
        return;
    }

    if (used == 0U)
    {
        (void)snprintf(add, sizeof(add), "%u", (unsigned)port);
    }
    else
    {
        (void)snprintf(add, sizeof(add), " %u", (unsigned)port);
    }

    if ((used + strlen(add)) < line_size)
    {
        (void)strncat(line, add, line_size - used - 1U);
    }
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_poom_wifi_arp_draw_host_scan_result_(void)
{
    char line[24];
    char banner_line[24];
    char port_lines[4][22] = {{0}};
    const poom_wifi_arp_port_probe_result_t *ports = NULL;

    menu_poom_wifi_arp_begin_frame_();
    poom_ui_tabs_draw(s_host_detail_tabs, 4U, s_menu_poom_wifi_arp_host_scan_page, 12);

    if(s_menu_poom_wifi_arp_host_scan_page == 0U)
    {
        (void)snprintf(line, sizeof(line), "IP %s", s_menu_poom_wifi_arp_host_scan_ip);
        poom_arduboy_draw_tiny_text(2, 20, line, WHITE);
        (void)snprintf(line,
                       sizeof(line),
                       "MAC %02X:%02X:%02X:%02X:%02X:%02X",
                       (unsigned)s_menu_poom_wifi_arp_host_scan_mac[0],
                       (unsigned)s_menu_poom_wifi_arp_host_scan_mac[1],
                       (unsigned)s_menu_poom_wifi_arp_host_scan_mac[2],
                       (unsigned)s_menu_poom_wifi_arp_host_scan_mac[3],
                       (unsigned)s_menu_poom_wifi_arp_host_scan_mac[4],
                       (unsigned)s_menu_poom_wifi_arp_host_scan_mac[5]);
        poom_arduboy_draw_tiny_text(2, 29, line, WHITE);
        (void)snprintf(line,
                       sizeof(line),
                       "TCP OPEN %u",
                       (unsigned)s_menu_poom_wifi_arp_host_scan_result.tcp.num_open_ports);
        poom_arduboy_draw_tiny_text(2, 38, line, WHITE);
        (void)snprintf(line,
                       sizeof(line),
                       "UDP RESP %u",
                       (unsigned)s_menu_poom_wifi_arp_host_scan_result.udp.num_open_ports);
        poom_arduboy_draw_tiny_text(70, 38, line, WHITE);
        (void)snprintf(line,
                       sizeof(line),
                       "SSH %s",
                       s_menu_poom_wifi_arp_host_scan_result.ssh_found ? "FOUND" : "NONE");
        poom_arduboy_draw_tiny_text(2, 47, line, WHITE);
    }
    else if(s_menu_poom_wifi_arp_host_scan_page == 1U)
    {
        ports = &s_menu_poom_wifi_arp_host_scan_result.tcp;
    }
    else if(s_menu_poom_wifi_arp_host_scan_page == 2U)
    {
        ports = &s_menu_poom_wifi_arp_host_scan_result.udp;
    }

    if(ports != NULL)
    {
        (void)snprintf(line,
                       sizeof(line),
                       "%s %u",
                       (s_menu_poom_wifi_arp_host_scan_page == 1U) ? "TCP OPEN" : "UDP RESP",
                       (unsigned)ports->num_open_ports);
        poom_arduboy_draw_tiny_text(2, 20, line, WHITE);
        for(size_t i = 0U; i < ports->num_open_ports; ++i)
        {
            menu_poom_wifi_arp_append_port_(port_lines[i / 4U],
                                            sizeof(port_lines[0]),
                                            ports->open_ports[i]);
        }
        for(size_t row = 0U; row < 4U; ++row)
        {
            poom_arduboy_draw_tiny_text(2,
                                        (int16_t)(29 + row * 8U),
                                        port_lines[row][0] != '\0' ? port_lines[row] : "-",
                                        WHITE);
        }
    }
    else if(s_menu_poom_wifi_arp_host_scan_page == 3U)
    {
        if(s_menu_poom_wifi_arp_host_scan_result.ssh_found)
        {
            (void)snprintf(line,
                           sizeof(line),
                           "SSH PORT %u",
                           (unsigned)s_menu_poom_wifi_arp_host_scan_result.ssh_port);
            poom_arduboy_draw_tiny_text(2, 20, line, WHITE);
            (void)snprintf(banner_line,
                           sizeof(banner_line),
                           "%.*s",
                           (int)(sizeof(banner_line) - 1U),
                           s_menu_poom_wifi_arp_host_scan_result.ssh_banner[0] != '\0'
                               ? s_menu_poom_wifi_arp_host_scan_result.ssh_banner
                               : "BANNER NONE");
            poom_arduboy_draw_tiny_text(2,
                                        30,
                                        banner_line,
                                        WHITE);
        }
        else
        {
            poom_arduboy_draw_tiny_text(2, 20, "NO SSH BANNER", WHITE);
        }
    }

    menu_poom_wifi_arp_finish_frame_("HOST DETAIL",
                                     NULL,
                                     "<TAB",
                                     "NEXT",
                                     NULL,
                                     "BACK",
                                     0U,
                                     1U);
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] wifi_ready Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_draw_main_(bool wifi_ready)
{
    char right[12];
    (void)snprintf(right,
                   sizeof(right),
                   "%s",
                   wifi_ready ? "IP" : "NOIP");

    menu_poom_wifi_arp_begin_frame_();
    const poom_ui_list_t list = {
        .items = s_main_items,
        .count = sizeof(s_main_items) / sizeof(s_main_items[0]),
        .selected = (size_t)s_menu_poom_wifi_arp_selected,
        .visible_rows = 3U,
    };
    poom_ui_list_draw(&list);
    if(strcmp(s_menu_poom_wifi_arp_status, "A:Select  B:Exit") != 0)
    {
        poom_arduboy_draw_tiny_text(2, 49, s_menu_poom_wifi_arp_status, WHITE);
    }
    menu_poom_wifi_arp_finish_frame_("SCAN NET",
                                     right,
                                     "MOVE",
                                     "SELECT",
                                     NULL,
                                     "EXIT",
                                     0U,
                                     1U);
}

static void menu_poom_wifi_arp_draw_config_(void)
{
    static const char *const labels[] = {"SSID", "PASSWORD", "PORT SCAN"};
    char value[18];

    menu_poom_wifi_arp_begin_frame_();
    for(size_t row = 0U; row < MENU_POOM_WIFI_ARP_CONFIG_COUNT; ++row)
    {
        const int16_t y = (int16_t)(14 + row * 11U);
        if(row == MENU_POOM_WIFI_ARP_CONFIG_SSID)
        {
            (void)snprintf(value,
                           sizeof(value),
                           "%.14s",
                           s_menu_poom_wifi_arp_cached_ssid[0] != '\0' ? s_menu_poom_wifi_arp_cached_ssid : "<NOT SET>");
        }
        else if(row == MENU_POOM_WIFI_ARP_CONFIG_PASS)
        {
            (void)snprintf(value,
                           sizeof(value),
                           "LEN %u",
                           (unsigned)s_menu_poom_wifi_arp_cached_pass_len);
        }
        else
        {
            (void)snprintf(value,
                           sizeof(value),
                           "%s %u",
                           menu_poom_wifi_arp_find_mode_str_(s_menu_poom_wifi_arp_find_mode),
                           (unsigned)s_menu_poom_wifi_arp_target_port);
        }

        poom_arduboy_draw_tiny_text(4, y, labels[row], WHITE);
        poom_arduboy_draw_tiny_text(64, y, value, WHITE);
        if(row == s_menu_poom_wifi_arp_config_selected)
        {
            poom_arduboy_fill_rect(1, (int16_t)(y - 1), 120, 10, INVERT);
        }
    }

    menu_poom_wifi_arp_finish_frame_("CONFIG",
                                     NULL,
                                     "MOVE",
                                     "SELECT",
                                     NULL,
                                     "BACK",
                                     0U,
                                     1U);
}

static void menu_poom_wifi_arp_draw_start_select_(void)
{
    menu_poom_wifi_arp_begin_frame_();
    const poom_ui_list_t list = {
        .items = s_start_items,
        .count = sizeof(s_start_items) / sizeof(s_start_items[0]),
        .selected = s_menu_poom_wifi_arp_start_selected,
        .visible_rows = 3U,
    };
    poom_ui_list_draw(&list);
    menu_poom_wifi_arp_finish_frame_("START",
                                     NULL,
                                     "MOVE",
                                     "SELECT",
                                     NULL,
                                     "BACK",
                                     0U,
                                     1U);
}

/**
 * @brief Draws the current menu state.
 *
 * @param[in] title Parameter passed to the helper.
 * @param[in] help Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_draw_edit_text_(const char* title, const char* help)
{
    char line_title[22];
    char line_set[22];
    char text_line[MENU_POOM_WIFI_ARP_TEXT_VIEW_CHARS + 1U];
    char cursor_line[MENU_POOM_WIFI_ARP_TEXT_VIEW_CHARS + 1U];
    size_t i;
    size_t view_start = 0U;

    if(s_menu_poom_wifi_arp_edit_cursor >= MENU_POOM_WIFI_ARP_TEXT_VIEW_CHARS)
    {
        view_start = s_menu_poom_wifi_arp_edit_cursor - MENU_POOM_WIFI_ARP_TEXT_VIEW_CHARS + 1U;
    }

    (void)memset(text_line, ' ', sizeof(text_line));
    (void)memset(cursor_line, ' ', sizeof(cursor_line));
    text_line[MENU_POOM_WIFI_ARP_TEXT_VIEW_CHARS] = '\0';
    cursor_line[MENU_POOM_WIFI_ARP_TEXT_VIEW_CHARS] = '\0';

    for(i = 0U; i < MENU_POOM_WIFI_ARP_TEXT_VIEW_CHARS; i++)
    {
        size_t pos = view_start + i;

        if(pos < s_menu_poom_wifi_arp_edit_len)
        {
            text_line[i] = s_menu_poom_wifi_arp_edit_buf[pos];
        }
        else if(pos == s_menu_poom_wifi_arp_edit_len)
        {
            text_line[i] = '_';
        }

        if(pos == s_menu_poom_wifi_arp_edit_cursor)
        {
            cursor_line[i] = '^';
        }
    }

    (void)snprintf(line_title, sizeof(line_title), "%.21s", (title != NULL) ? title : "");
    (void)snprintf(line_set,
                   sizeof(line_set),
                   "Set:%s Len:%u",
                   s_menu_poom_wifi_arp_set_names[s_menu_poom_wifi_arp_char_set],
                   (unsigned)s_menu_poom_wifi_arp_edit_len);

    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    menu_poom_wifi_arp_draw_title_(NULL);

    poom_arduboy_set_cursor(2, 14);
    (void)poom_arduboy_print(line_title);
    poom_arduboy_set_cursor(2, 24);
    (void)poom_arduboy_print(line_set);

    poom_arduboy_set_cursor(2, 36);
    (void)poom_arduboy_print(text_line);
    poom_arduboy_set_cursor(2, 46);
    (void)poom_arduboy_print(cursor_line);

    poom_arduboy_set_cursor(0, 56);
    (void)poom_arduboy_print((help != NULL) ? help : "");

    poom_arduboy_display();
}

/**
 * @brief Draws the current menu state.
 *
 * @return void
 */
static void menu_poom_wifi_arp_draw_edit_port_(void)
{
    char port_value[8];
    char caret_line[8];

    (void)snprintf(port_value, sizeof(port_value), "%.5s", s_menu_poom_wifi_arp_port_digits);
    (void)memset(caret_line, ' ', sizeof(caret_line));
    caret_line[sizeof(caret_line) - 1U] = '\0';
    caret_line[s_menu_poom_wifi_arp_port_cursor % 5U] = '^';

    menu_poom_wifi_arp_begin_frame_();
    poom_arduboy_draw_tiny_text(4, 16, "MODE", WHITE);
    poom_arduboy_draw_tiny_text(68, 16, menu_poom_wifi_arp_find_mode_str_(s_menu_poom_wifi_arp_find_mode), WHITE);
    poom_arduboy_draw_tiny_text(4, 29, "PORT", WHITE);
    poom_arduboy_draw_tiny_text(68, 29, port_value, WHITE);
    poom_arduboy_draw_tiny_text(68, 38, caret_line, WHITE);
    poom_arduboy_draw_tiny_text(4, 47, "U/D DIGIT  HOLD A SAVE", WHITE);
    menu_poom_wifi_arp_finish_frame_("PORT CONFIG",
                                     NULL,
                                     "MOVE",
                                     "MODE",
                                     NULL,
                                     "BACK",
                                     0U,
                                     1U);
}

static void menu_poom_wifi_arp_draw_port_config_select_(void)
{
    const size_t count = sizeof(s_tcp_preset_ports) / sizeof(s_tcp_preset_ports[0]);
    const size_t visible = 4U;
    const size_t selected = (s_find_choice < count) ? s_find_choice : count - 1U;
    const size_t max_top = (count > visible) ? count - visible : 0U;
    const size_t top = (selected > 2U) ?
                           ((selected - 2U < max_top) ? selected - 2U : max_top) :
                           0U;

    menu_poom_wifi_arp_begin_frame_();
    poom_arduboy_draw_tiny_text(2, 13, "SERVICE", WHITE);
    poom_arduboy_draw_tiny_text(64, 13, "PROTO", WHITE);
    poom_arduboy_draw_tiny_text(101, 13, "PORT", WHITE);

    for(size_t row = 0U; row < visible; ++row)
    {
        const size_t index = top + row;
        if(index >= count)
        {
            break;
        }

        char port_value[8];
        const int16_t y = (int16_t)(22 + row * 8U);
        const char *protocol = "TCP";
        if(index == 0U)
        {
            protocol = menu_poom_wifi_arp_find_mode_str_(s_menu_poom_wifi_arp_find_mode);
            (void)snprintf(port_value,
                           sizeof(port_value),
                           "%u",
                           (unsigned)s_menu_poom_wifi_arp_target_port);
        }
        else
        {
            (void)snprintf(port_value,
                           sizeof(port_value),
                           "%u",
                           (unsigned)s_tcp_preset_ports[index]);
        }

        poom_arduboy_draw_tiny_text(2, y, s_tcp_preset_names[index], WHITE);
        poom_arduboy_draw_tiny_text(64, y, protocol, WHITE);
        poom_arduboy_draw_tiny_text(101, y, port_value, WHITE);

        if(index == selected)
        {
            poom_arduboy_fill_rect(1, (int16_t)(y - 1), 120, 7, INVERT);
        }
    }

    poom_ui_scrollbar_draw(top, visible, count);
    menu_poom_wifi_arp_finish_frame_("PORT CONFIG",
                                     NULL,
                                     "MOVE",
                                     "SELECT",
                                     NULL,
                                     "BACK",
                                     0U,
                                     1U);
}

/**
 * @brief Releases internal state before leaving this menu.
 *
 * @return esp_err_t
 */
static esp_err_t menu_poom_wifi_arp_exit_(void)
{
    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();

    s_menu_poom_wifi_arp_active = false;
    s_menu_poom_wifi_arp_exit_requested = false;
    s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;

    menu_net_cancel_(true);
    menu_poom_wifi_arp_draw_scan_wait_("Stopping...");
    while(menu_net_workers_busy_()) vTaskDelay(pdMS_TO_TICKS(20U));

    if(s_menu_poom_wifi_arp_status_task != NULL)
    {
        if(s_menu_poom_wifi_arp_status_task != current_task)
        {
            TaskHandle_t status_task = s_menu_poom_wifi_arp_status_task;
            s_menu_poom_wifi_arp_status_task = NULL;
            vTaskDelete(status_task);
        }
        else
        {
            s_menu_poom_wifi_arp_status_task = NULL;
        }
    }

    if(s_menu_poom_wifi_arp_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", menu_poom_wifi_arp_button_cb_, s_menu_poom_wifi_arp_sbus_user);
        s_menu_poom_wifi_arp_buttons_subscribed = false;
    }

    if (s_menu_poom_wifi_arp_wifi_cb_registered)
    {
        (void)poom_wifi_ctrl_sta_disconnect();

        for (uint8_t i = 0; i < 12U; i++)
        {
            if (!poom_wifi_ctrl_sta_has_ip() && !poom_wifi_ctrl_sta_is_connected())
            {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(100U));
        }

        (void)poom_wifi_ctrl_unregister_cb();
        s_menu_poom_wifi_arp_wifi_cb_registered = false;
    }
    else
    {
        (void)poom_wifi_ctrl_sta_disconnect();
    }

    menu_poom_wifi_arp_release_scan_hosts_();
    free(s_tcp_result); s_tcp_result = NULL;

    const uint8_t token = 1;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
    portENTER_CRITICAL(&s_net_lock); s_net_owned = false; portEXIT_CRITICAL(&s_net_lock);
    return ESP_OK;
}

/**
 * @brief Runs the internal task for this menu module.
 *
 * @param[in] task_arg Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_scan_task_(void* task_arg)
{
    (void)task_arg;

    poom_wifi_arp_scan_ctx_t ctx = {
        .hosts = s_menu_poom_wifi_arp_scan_hosts,
        .num_active_hosts = 0U,
        .max_hosts = MENU_POOM_WIFI_ARP_SCAN_MAX_HOSTS,
        .subnet_prefix = {0},
        .cancelled = menu_net_cancelled_,
    };

    s_net_error = s_ping_discovery ? poom_wifi_arp_ping_subnet(&ctx, &s_net_control) : poom_wifi_arp_scan_subnet(&ctx);

    s_menu_poom_wifi_arp_scan_count = ctx.num_active_hosts;
    s_menu_poom_wifi_arp_scan_selected = 0;
    s_menu_poom_wifi_arp_scan_scroll = 0;

    if(!menu_net_cancelled_(NULL)) s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_SCAN_LIST;
    portENTER_CRITICAL(&s_net_lock);
    s_menu_poom_wifi_arp_scan_task = NULL;
    portEXIT_CRITICAL(&s_net_lock);
    vTaskDelete(NULL);
}

/**
 * @brief Starts the internal runtime for this menu module.
 *
 * @return void
 */
static void menu_poom_wifi_arp_scan_start_if_ready_(void)
{
    if (s_menu_poom_wifi_arp_scan_started)
    {
        return;
    }

    if (!menu_poom_wifi_arp_ensure_scan_hosts_())
    {
        menu_poom_wifi_arp_set_status_("No RAM hosts", 10U);
        s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
        return;
    }

    s_menu_poom_wifi_arp_scan_started = true;
    menu_net_cancel_(false);
    memset(&s_net_progress, 0, sizeof(s_net_progress));
    s_net_error = ESP_OK;
    s_menu_poom_wifi_arp_scan_count = 0U;
    (void)memset(s_menu_poom_wifi_arp_scan_hosts,
                 0,
                 MENU_POOM_WIFI_ARP_SCAN_MAX_HOSTS * sizeof(*s_menu_poom_wifi_arp_scan_hosts));

    if (s_menu_poom_wifi_arp_scan_task == NULL)
    {
        if(xTaskCreate(menu_poom_wifi_arp_scan_task_,
                          "beast_scan",
                          4096,
                          NULL,
                          5,
                          &s_menu_poom_wifi_arp_scan_task) != pdPASS) {
            s_menu_poom_wifi_arp_scan_started = false;
            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
            menu_poom_wifi_arp_set_status_("Scan task failed", 10U);
        }
    }
}

/**
 * @brief Runs the internal task for this menu module.
 *
 * @param[in] task_arg Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_port_sweep_task_(void *task_arg)
{
    (void)task_arg;

    s_menu_poom_wifi_arp_port_hit_count = 0U;
    s_menu_poom_wifi_arp_port_total = 0U;
    s_menu_poom_wifi_arp_port_done = 0U;
    (void)memset(s_menu_poom_wifi_arp_port_hit_indices, 0, sizeof(s_menu_poom_wifi_arp_port_hit_indices));

    poom_wifi_arp_scan_ctx_t ctx = {
        .hosts = s_menu_poom_wifi_arp_scan_hosts,
        .num_active_hosts = 0U,
        .max_hosts = MENU_POOM_WIFI_ARP_SCAN_MAX_HOSTS,
        .subnet_prefix = {0},
        .cancelled = menu_net_cancelled_,
    };

    (void)poom_wifi_arp_scan_subnet(&ctx);
    s_menu_poom_wifi_arp_scan_count = ctx.num_active_hosts;

    s_menu_poom_wifi_arp_port_total = ctx.num_active_hosts;
    for (size_t i = 0; i < ctx.num_active_hosts; i++)
    {
        if(menu_net_cancelled_(NULL)) break;
        bool match = false;
        const poom_wifi_arp_scan_host_t *host = &ctx.hosts[i];
        switch (s_menu_poom_wifi_arp_find_mode)
        {
            case MENU_POOM_WIFI_ARP_FIND_MODE_TCP:
                (void)poom_wifi_arp_probe_tcp_port(host->ip, s_menu_poom_wifi_arp_target_port, &match);
                break;
            case MENU_POOM_WIFI_ARP_FIND_MODE_UDP:
                (void)poom_wifi_arp_probe_udp_port(host->ip, s_menu_poom_wifi_arp_target_port, &match);
                break;
            case MENU_POOM_WIFI_ARP_FIND_MODE_SSH:
                (void)poom_wifi_arp_probe_ssh_port(host->ip, s_menu_poom_wifi_arp_target_port, &match);
                break;
            default:
                match = false;
                break;
        }

        if (match && (s_menu_poom_wifi_arp_port_hit_count < MENU_POOM_WIFI_ARP_PORT_SWEEP_MAX_HITS))
        {
            s_menu_poom_wifi_arp_port_hit_indices[s_menu_poom_wifi_arp_port_hit_count++] = (uint8_t)i;
        }

        s_menu_poom_wifi_arp_port_done = i + 1U;
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    s_menu_poom_wifi_arp_port_selected = 0;
    s_menu_poom_wifi_arp_port_scroll = 0;

    if(!menu_net_cancelled_(NULL)) s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_LIST;
    portENTER_CRITICAL(&s_net_lock);
    s_menu_poom_wifi_arp_port_task = NULL;
    portEXIT_CRITICAL(&s_net_lock);
    vTaskDelete(NULL);
}

/**
 * @brief Starts the internal runtime for this menu module.
 *
 * @return void
 */
static void menu_poom_wifi_arp_port_sweep_start_if_ready_(void)
{
    if (s_menu_poom_wifi_arp_port_started)
    {
        return;
    }

    if (!menu_poom_wifi_arp_ensure_scan_hosts_())
    {
        menu_poom_wifi_arp_set_status_("No RAM hosts", 10U);
        s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
        return;
    }

    s_menu_poom_wifi_arp_port_started = true;
    menu_net_cancel_(false);
    s_menu_poom_wifi_arp_port_hit_count = 0U;
    s_menu_poom_wifi_arp_port_total = 0U;
    s_menu_poom_wifi_arp_port_done = 0U;
    (void)memset(s_menu_poom_wifi_arp_port_hit_indices, 0, sizeof(s_menu_poom_wifi_arp_port_hit_indices));

    if (s_menu_poom_wifi_arp_port_task == NULL)
    {
        if(xTaskCreate(menu_poom_wifi_arp_port_sweep_task_,
                          "beast_find",
                          4096,
                          NULL,
                          5,
                          &s_menu_poom_wifi_arp_port_task) != pdPASS) {
            s_menu_poom_wifi_arp_port_started = false;
            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
            menu_poom_wifi_arp_set_status_("Scan task failed", 10U);
        }
    }
}

/**
 * @brief Runs the internal task for this menu module.
 *
 * @param[in] task_arg Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_host_scan_task_(void *task_arg)
{
    const uint32_t seq = (uint32_t)(uintptr_t)task_arg;

    (void)poom_wifi_arp_probe_host_services_cancelable(s_menu_poom_wifi_arp_host_scan_ip,
        &s_menu_poom_wifi_arp_host_scan_result, menu_net_cancelled_, NULL);

    if (!menu_net_cancelled_(NULL) && (seq == s_menu_poom_wifi_arp_host_scan_seq) && (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_HOST_SCAN_WAIT))
    {
        s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_HOST_SCAN_RESULT;
    }

    portENTER_CRITICAL(&s_net_lock);
    s_menu_poom_wifi_arp_host_scan_task = NULL;
    portEXIT_CRITICAL(&s_net_lock);
    vTaskDelete(NULL);
}

/**
 * @brief Starts the internal runtime for this menu module.
 *
 * @param[in] host Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_host_scan_start_(const poom_wifi_arp_scan_host_t *host)
{
    if (host == NULL)
    {
        return;
    }

    if (!poom_wifi_ctrl_sta_has_ip())
    {
        menu_poom_wifi_arp_set_status_("No WiFi IP", 10U);
        s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
        return;
    }

    (void)snprintf(s_menu_poom_wifi_arp_host_scan_ip, sizeof(s_menu_poom_wifi_arp_host_scan_ip), "%.15s", host->ip);
    memcpy(s_menu_poom_wifi_arp_host_scan_mac, host->mac, sizeof(s_menu_poom_wifi_arp_host_scan_mac));
    (void)memset(&s_menu_poom_wifi_arp_host_scan_result, 0, sizeof(s_menu_poom_wifi_arp_host_scan_result));
    s_menu_poom_wifi_arp_host_scan_page = 0U;

    s_menu_poom_wifi_arp_host_scan_seq++;
    menu_net_cancel_(false);
    const uint32_t seq = s_menu_poom_wifi_arp_host_scan_seq;

    if (s_menu_poom_wifi_arp_host_scan_task == NULL)
    {
        s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_HOST_SCAN_WAIT;
        if(xTaskCreate(menu_poom_wifi_arp_host_scan_task_,
                          "beast_probe",
                          4096,
                          (void *)(uintptr_t)seq,
                          5,
                          &s_menu_poom_wifi_arp_host_scan_task) != pdPASS) {
            s_menu_poom_wifi_arp_state = s_menu_poom_wifi_arp_host_scan_return_state;
            menu_poom_wifi_arp_set_status_("Probe task failed", 10U);
        }
    }

}

/**
 * @brief Runs the internal task for this menu module.
 *
 * @param[in] task_arg Parameter passed to the helper.
 * @return void
 */
static uint16_t menu_net_next_open_(uint32_t first)
{
    for(uint32_t port = first; port <= 65535U; ++port)
        if(poom_wifi_arp_tcp_port_open(s_tcp_result, (uint16_t)port)) return (uint16_t)port;
    return 0U;
}

static void menu_net_tcp_prepare_(const poom_wifi_arp_scan_host_t *host)
{
    if(!host || menu_net_workers_busy_()) return;
    (void)snprintf(s_menu_poom_wifi_arp_host_scan_ip, sizeof(s_menu_poom_wifi_arp_host_scan_ip), "%.15s", host->ip);
    s_net_error = ESP_OK;
    s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_TCP_READY;
}

static void menu_net_tcp_task_(void *arg)
{
    (void)arg;
    s_net_error = poom_wifi_arp_scan_tcp_range(s_menu_poom_wifi_arp_host_scan_ip, 1U, 65535U,
                                             &s_net_control, s_tcp_result);
    s_tcp_page = 1U;
    if(s_menu_poom_wifi_arp_active) s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_TCP_RESULT;
    portENTER_CRITICAL(&s_net_lock); s_tcp_task = NULL; portEXIT_CRITICAL(&s_net_lock);
    vTaskDelete(NULL);
}

static void menu_net_tcp_start_(void)
{
    if(menu_net_workers_busy_()) return;
    if(!s_tcp_result) s_tcp_result = heap_caps_calloc(1U, sizeof(*s_tcp_result), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!s_tcp_result) s_tcp_result = calloc(1U, sizeof(*s_tcp_result));
    if(!s_tcp_result) { menu_poom_wifi_arp_set_status_("No RAM for ports", 10U); s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN; return; }
    memset(s_tcp_result, 0, sizeof(*s_tcp_result));
    memset(&s_net_progress, 0, sizeof(s_net_progress)); s_net_progress.total = 65535U;
    s_net_error = ESP_OK; menu_net_cancel_(false);
    s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_TCP_WAIT;
    if(xTaskCreate(menu_net_tcp_task_, "beast_tcp_all", 4096U, NULL, 5U, &s_tcp_task) != pdPASS) {
        s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_TCP_READY;
        s_net_error = ESP_ERR_NO_MEM;
    }
}

static void menu_net_draw_tcp_(void)
{
    char line[32];
    poom_wifi_arp_progress_t progress;
    portENTER_CRITICAL(&s_net_lock); progress = s_net_progress; portEXIT_CRITICAL(&s_net_lock);
    const char *control_ud = NULL;
    const char *control_a = NULL;
    const char *control_b = "BACK";
    menu_poom_wifi_arp_begin_frame_();
    if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_TCP_READY) {
        poom_arduboy_draw_tiny_text(2, 18, s_menu_poom_wifi_arp_host_scan_ip, WHITE);
        poom_arduboy_draw_tiny_text(2, 28, "TCP PORTS 1-65535", WHITE);
        poom_arduboy_draw_tiny_text(2,
                                    39,
                                    s_net_error == ESP_ERR_NO_MEM ? "TASK NEEDS MEMORY" : "MAY TAKE MINUTES",
                                    WHITE);
        control_a = "START";
    } else if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_TCP_WAIT) {
        poom_arduboy_draw_tiny_text(2, 17, s_menu_poom_wifi_arp_host_scan_ip, WHITE);
        (void)snprintf(line, sizeof(line), "%lu/%lu scanned", (unsigned long)progress.completed, (unsigned long)progress.total);
        poom_arduboy_draw_tiny_text(2, 27, line, WHITE);
        (void)snprintf(line, sizeof(line), "Open %lu  Errors %lu", (unsigned long)progress.found, (unsigned long)progress.errors);
        poom_arduboy_draw_tiny_text(2, 38, line, WHITE);
        poom_arduboy_draw_tiny_text(2,
                                    47,
                                    menu_net_cancelled_(NULL) ? "STOPPING..." : "CHECKING HOST",
                                    WHITE);
        control_b = "STOP";
    } else {
        (void)snprintf(line, sizeof(line), "%s %lu/%lu", progress.cancelled ? "Stopped" : s_net_error == ESP_OK ? "Done" : "Error",
                       (unsigned long)progress.completed, (unsigned long)progress.total);
        poom_arduboy_draw_tiny_text(2, 17, line, WHITE);
        uint32_t port = s_tcp_page;
        for(unsigned row = 0U; row < 3U; ++row) {
            const uint16_t found = menu_net_next_open_(port);
            if(!found) {
                if(row == 0U) {
                    poom_arduboy_draw_tiny_text(2,
                                                28,
                                                progress.errors ? "PROBE ERRORS" : "NO OPEN PORTS",
                                                WHITE);
                }
                break;
            }
            (void)snprintf(line, sizeof(line), "TCP %u OPEN", found);
            poom_arduboy_draw_tiny_text(2, (int16_t)(27 + row * 9U), line, WHITE);
            port = (uint32_t)found + 1U;
        }
        control_ud = "MOVE";
    }
    menu_poom_wifi_arp_finish_frame_("FULL TCP",
                                     NULL,
                                     control_ud,
                                     control_a,
                                     NULL,
                                     control_b,
                                     0U,
                                     1U);
}

static void menu_poom_wifi_arp_status_task_(void* task_arg)
{
    (void)task_arg;

    while(s_menu_poom_wifi_arp_active)
    {
        bool wifi_ready = poom_wifi_ctrl_sta_has_ip();

        if(s_menu_poom_wifi_arp_exit_requested)
        {
            (void)menu_poom_wifi_arp_exit_();
            break;
        }
        if(s_net_back_pending) {
            if(menu_net_workers_busy_()) {
                menu_poom_wifi_arp_draw_scan_wait_("Stopping...");
                vTaskDelay(pdMS_TO_TICKS(50U)); continue;
            }
            s_net_back_pending = false; menu_net_cancel_(false);
            s_menu_poom_wifi_arp_state = s_menu_poom_wifi_arp_host_scan_return_state;
        }

        if((s_menu_poom_wifi_arp_status_hold_cycles > 0U) &&
           (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_MAIN))
        {
            s_menu_poom_wifi_arp_status_hold_cycles--;
            if(s_menu_poom_wifi_arp_status_hold_cycles == 0U)
            {
                (void)snprintf(s_menu_poom_wifi_arp_status, sizeof(s_menu_poom_wifi_arp_status), "A:Select  B:Exit");
            }
        }

        switch(s_menu_poom_wifi_arp_state)
        {
            case MENU_POOM_WIFI_ARP_STATE_MAIN:
                menu_poom_wifi_arp_draw_main_(wifi_ready);
                break;
            case MENU_POOM_WIFI_ARP_STATE_CONFIG:
                menu_poom_wifi_arp_draw_config_();
                break;
            case MENU_POOM_WIFI_ARP_STATE_START_SELECT:
                menu_poom_wifi_arp_draw_start_select_();
                break;
            case MENU_POOM_WIFI_ARP_STATE_EDIT_SSID:
                menu_poom_wifi_arp_draw_edit_text_("Edit SSID", "A:Set HoldA:Save");
                break;
            case MENU_POOM_WIFI_ARP_STATE_EDIT_PASS:
                menu_poom_wifi_arp_draw_edit_text_("Edit PASS", "A:Set HoldA:Save");
                break;
            case MENU_POOM_WIFI_ARP_STATE_EDIT_PORT:
                menu_poom_wifi_arp_draw_edit_port_();
                break;
            case MENU_POOM_WIFI_ARP_STATE_FIND_SELECT:
                menu_poom_wifi_arp_draw_port_config_select_();
                break;
            case MENU_POOM_WIFI_ARP_STATE_SCAN_WAIT: {
                const bool sta_connected = poom_wifi_ctrl_sta_is_connected();
                if (!wifi_ready)
                {
                    if (!s_menu_poom_wifi_arp_scan_connect_started)
                    {
                        char pass[MENU_POOM_WIFI_ARP_PASS_MAX_LEN + 1U] = {0};
                        size_t pass_len = sizeof(pass);
                        esp_err_t status = poom_secrets_init();
                        if ((status == ESP_OK) && (s_menu_poom_wifi_arp_cached_ssid[0] != '\0') &&
                            (poom_secrets_get_wifi_pass(pass, &pass_len) == ESP_OK))
                        {
                            esp_err_t c = poom_wifi_ctrl_sta_connect(
                                s_menu_poom_wifi_arp_cached_ssid,
                                (strlen(pass) > 0U) ? pass : NULL);
                            printf("[BeastMenu] Connecting to SSID='%s' (%s)\n",
                                   s_menu_poom_wifi_arp_cached_ssid,
                                   (c == ESP_OK) ? "OK" : esp_err_to_name(c));
                            s_menu_poom_wifi_arp_scan_connect_started = true;
                            s_menu_poom_wifi_arp_scan_connect_wait_cycles = 0U;
                        }
                        else
                        {
                            menu_poom_wifi_arp_set_status_("Set SSID/PASS", 10U);
                            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
                            break;
                        }
                    }
                    else
                    {
                        s_menu_poom_wifi_arp_scan_connect_wait_cycles++;
                        if (s_menu_poom_wifi_arp_scan_connect_wait_cycles > MENU_POOM_WIFI_ARP_SCAN_CONNECT_TIMEOUT_CYCLES)
                        {
                            menu_poom_wifi_arp_set_status_("WiFi timeout", 10U);
                            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
                            break;
                        }
                    }

                    menu_poom_wifi_arp_draw_scan_wait_(sta_connected ? "Connected (DHCP...)" : "Connecting...");
                    break;
                }

                menu_poom_wifi_arp_scan_start_if_ready_();
                if(s_ping_discovery) {
                    poom_wifi_arp_progress_t progress;
                    portENTER_CRITICAL(&s_net_lock); progress = s_net_progress; portEXIT_CRITICAL(&s_net_lock);
                    char line[22];
                    (void)snprintf(line, sizeof(line), "Ping %lu/%lu", (unsigned long)progress.completed, (unsigned long)progress.total);
                    menu_poom_wifi_arp_draw_scan_wait_(line);
                } else menu_poom_wifi_arp_draw_scan_wait_("ARP scanning...");
                break;
            }
            case MENU_POOM_WIFI_ARP_STATE_SCAN_LIST:
                menu_poom_wifi_arp_draw_scan_list_();
                break;
            case MENU_POOM_WIFI_ARP_STATE_HOST_SCAN_WAIT:
                menu_poom_wifi_arp_draw_host_scan_wait_();
                break;
            case MENU_POOM_WIFI_ARP_STATE_HOST_SCAN_RESULT:
                menu_poom_wifi_arp_draw_host_scan_result_();
                break;
            case MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_WAIT: {
                const bool sta_connected = poom_wifi_ctrl_sta_is_connected();
                if (!wifi_ready)
                {
                    if (!s_menu_poom_wifi_arp_port_connect_started)
                    {
                        char pass[MENU_POOM_WIFI_ARP_PASS_MAX_LEN + 1U] = {0};
                        size_t pass_len = sizeof(pass);
                        esp_err_t status = poom_secrets_init();
                        if ((status == ESP_OK) && (s_menu_poom_wifi_arp_cached_ssid[0] != '\0') &&
                            (poom_secrets_get_wifi_pass(pass, &pass_len) == ESP_OK))
                        {
                            esp_err_t c = poom_wifi_ctrl_sta_connect(
                                s_menu_poom_wifi_arp_cached_ssid,
                                (strlen(pass) > 0U) ? pass : NULL);
                            printf("[BeastMenu] Connecting to SSID='%s' (%s)\n",
                                   s_menu_poom_wifi_arp_cached_ssid,
                                   (c == ESP_OK) ? "OK" : esp_err_to_name(c));
                            s_menu_poom_wifi_arp_port_connect_started = true;
                            s_menu_poom_wifi_arp_port_connect_wait_cycles = 0U;
                        }
                        else
                        {
                            menu_poom_wifi_arp_set_status_("Set SSID/PASS", 10U);
                            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
                            break;
                        }
                    }
                    else
                    {
                        s_menu_poom_wifi_arp_port_connect_wait_cycles++;
                        if (s_menu_poom_wifi_arp_port_connect_wait_cycles > MENU_POOM_WIFI_ARP_SCAN_CONNECT_TIMEOUT_CYCLES)
                        {
                            menu_poom_wifi_arp_set_status_("WiFi timeout", 10U);
                            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
                            break;
                        }
                    }

                    menu_poom_wifi_arp_draw_scan_wait_(sta_connected ? "Connected (DHCP...)" : "Connecting...");
                    break;
                }

                menu_poom_wifi_arp_port_sweep_start_if_ready_();
                menu_poom_wifi_arp_draw_port_sweep_wait_();
                break;
            }
            case MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_LIST:
                menu_poom_wifi_arp_draw_port_sweep_list_();
                break;
            case MENU_POOM_WIFI_ARP_STATE_TCP_READY:
            case MENU_POOM_WIFI_ARP_STATE_TCP_WAIT:
            case MENU_POOM_WIFI_ARP_STATE_TCP_RESULT:
                menu_net_draw_tcp_();
                break;
            default:
                break;
        }

        vTaskDelay(pdMS_TO_TICKS(MENU_POOM_WIFI_ARP_REFRESH_MS));
    }

    /* exit_ already cleared this task's handle before releasing ownership. */
    vTaskDelete(NULL);
}

/**
 * @brief Internal helper for `menu_poom_wifi_arp_enter_edit_ssid`.
 *
 * @return void
 */
static void menu_poom_wifi_arp_enter_edit_ssid_(void)
{
    size_t len;
    esp_err_t status;

    menu_poom_wifi_arp_edit_reset_();

    status = poom_secrets_init();
    if(status == ESP_OK)
    {
        len = MENU_POOM_WIFI_ARP_SSID_MAX_LEN + 1U;
        status = poom_secrets_get_wifi_ssid(s_menu_poom_wifi_arp_edit_buf, &len);
        if(status == ESP_OK)
        {
            s_menu_poom_wifi_arp_edit_len = strlen(s_menu_poom_wifi_arp_edit_buf);
            if(s_menu_poom_wifi_arp_edit_len > MENU_POOM_WIFI_ARP_SSID_MAX_LEN)
            {
                s_menu_poom_wifi_arp_edit_len = MENU_POOM_WIFI_ARP_SSID_MAX_LEN;
                s_menu_poom_wifi_arp_edit_buf[s_menu_poom_wifi_arp_edit_len] = '\0';
            }
            s_menu_poom_wifi_arp_edit_cursor = s_menu_poom_wifi_arp_edit_len;
        }
    }

    s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_EDIT_SSID;
}

/**
 * @brief Internal helper for `menu_poom_wifi_arp_enter_edit_pass`.
 *
 * @return void
 */
static void menu_poom_wifi_arp_enter_edit_pass_(void)
{
    size_t len;
    esp_err_t status;

    menu_poom_wifi_arp_edit_reset_();

    status = poom_secrets_init();
    if(status == ESP_OK)
    {
        len = MENU_POOM_WIFI_ARP_PASS_MAX_LEN + 1U;
        status = poom_secrets_get_wifi_pass(s_menu_poom_wifi_arp_edit_buf, &len);
        if(status == ESP_OK)
        {
            s_menu_poom_wifi_arp_edit_len = strlen(s_menu_poom_wifi_arp_edit_buf);
            if(s_menu_poom_wifi_arp_edit_len > MENU_POOM_WIFI_ARP_PASS_MAX_LEN)
            {
                s_menu_poom_wifi_arp_edit_len = MENU_POOM_WIFI_ARP_PASS_MAX_LEN;
                s_menu_poom_wifi_arp_edit_buf[s_menu_poom_wifi_arp_edit_len] = '\0';
            }
            s_menu_poom_wifi_arp_edit_cursor = s_menu_poom_wifi_arp_edit_len;
        }
    }

    s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_EDIT_PASS;
}

/**
 * @brief Internal helper for `menu_poom_wifi_arp_enter_edit_port`.
 *
 * @return void
 */
static void menu_poom_wifi_arp_enter_edit_port_(void)
{
    (void)snprintf(s_menu_poom_wifi_arp_port_digits,
                   sizeof(s_menu_poom_wifi_arp_port_digits),
                   "%05u",
                   (unsigned)s_menu_poom_wifi_arp_target_port);
    s_menu_poom_wifi_arp_port_cursor = 4U;
    s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_EDIT_PORT;
}

/**
 * @brief Handles the current menu action.
 *
 * @param[in] button Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_handle_edit_port_button_(uint8_t button)
{
    if (button == BTN_LEFT)
    {
        if (s_menu_poom_wifi_arp_port_cursor > 0U)
        {
            s_menu_poom_wifi_arp_port_cursor--;
        }
        return;
    }

    if (button == BTN_RIGHT)
    {
        if (s_menu_poom_wifi_arp_port_cursor < 4U)
        {
            s_menu_poom_wifi_arp_port_cursor++;
        }
        return;
    }

    if (button == BTN_UP)
    {
        const uint8_t idx = (uint8_t)(s_menu_poom_wifi_arp_port_cursor % 5U);
        char c = s_menu_poom_wifi_arp_port_digits[idx];
        if ((c < '0') || (c > '9'))
        {
            c = '0';
        }
        c = (c == '9') ? '0' : (char)(c + 1);
        s_menu_poom_wifi_arp_port_digits[idx] = c;
        return;
    }

    if (button == BTN_DOWN)
    {
        const uint8_t idx = (uint8_t)(s_menu_poom_wifi_arp_port_cursor % 5U);
        char c = s_menu_poom_wifi_arp_port_digits[idx];
        if ((c < '0') || (c > '9'))
        {
            c = '0';
        }
        c = (c == '0') ? '9' : (char)(c - 1);
        s_menu_poom_wifi_arp_port_digits[idx] = c;
        return;
    }

    if (button == BTN_A)
    {
        s_menu_poom_wifi_arp_find_mode =
            (menu_poom_wifi_arp_find_mode_t)((s_menu_poom_wifi_arp_find_mode + 1U) % MENU_POOM_WIFI_ARP_FIND_MODE_COUNT);
        return;
    }
}

/**
 * @brief Handles the current menu action.
 *
 * @param[in] button Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_handle_main_button_(uint8_t button)
{
    if(button == BTN_UP || button == BTN_DOWN)
    {
        const int delta = (button == BTN_UP) ? -1 : 1;
        s_menu_poom_wifi_arp_selected =
            (menu_poom_wifi_arp_item_t)poom_ui_list_step(s_menu_poom_wifi_arp_selected,
                                                         MENU_POOM_WIFI_ARP_ITEM_COUNT,
                                                         delta,
                                                         true);
        return;
    }

    if(button == BTN_A)
    {
        if(s_menu_poom_wifi_arp_selected == MENU_POOM_WIFI_ARP_ITEM_START)
        {
            s_menu_poom_wifi_arp_start_selected = MENU_POOM_WIFI_ARP_START_ARP;
            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_START_SELECT;
        }
        else if(s_menu_poom_wifi_arp_selected == MENU_POOM_WIFI_ARP_ITEM_CONFIG)
        {
            s_menu_poom_wifi_arp_config_selected = MENU_POOM_WIFI_ARP_CONFIG_SSID;
            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_CONFIG;
        }
    }
}

static void menu_poom_wifi_arp_start_discovery_(bool ping)
{
    s_ping_discovery = ping;
    s_menu_poom_wifi_arp_scan_started = false;
    s_menu_poom_wifi_arp_scan_connect_started = false;
    s_menu_poom_wifi_arp_scan_connect_wait_cycles = 0U;
    s_menu_poom_wifi_arp_scan_count = 0U;
    s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_SCAN_WAIT;
}

static void menu_poom_wifi_arp_handle_start_select_button_(uint8_t button)
{
    if(button == BTN_UP || button == BTN_DOWN)
    {
        s_menu_poom_wifi_arp_start_selected =
            (uint8_t)poom_ui_list_step(s_menu_poom_wifi_arp_start_selected,
                                       MENU_POOM_WIFI_ARP_START_COUNT,
                                       (button == BTN_UP) ? -1 : 1,
                                       true);
    }
    else if(button == BTN_A)
    {
        if(s_menu_poom_wifi_arp_start_selected == MENU_POOM_WIFI_ARP_START_ARP)
        {
            menu_poom_wifi_arp_start_discovery_(false);
        }
        else
        {
            menu_poom_wifi_arp_start_discovery_(true);
        }
    }
    else if(button == BTN_B)
    {
        s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
    }
}

static void menu_poom_wifi_arp_handle_config_button_(uint8_t button)
{
    if(button == BTN_UP || button == BTN_DOWN)
    {
        s_menu_poom_wifi_arp_config_selected =
            (uint8_t)poom_ui_list_step(s_menu_poom_wifi_arp_config_selected,
                                       MENU_POOM_WIFI_ARP_CONFIG_COUNT,
                                       (button == BTN_UP) ? -1 : 1,
                                       true);
    }
    else if(button == BTN_A)
    {
        if(s_menu_poom_wifi_arp_config_selected == MENU_POOM_WIFI_ARP_CONFIG_SSID)
        {
            menu_poom_wifi_arp_enter_edit_ssid_();
        }
        else if(s_menu_poom_wifi_arp_config_selected == MENU_POOM_WIFI_ARP_CONFIG_PASS)
        {
            menu_poom_wifi_arp_enter_edit_pass_();
        }
        else
        {
            s_find_choice = 0U;
            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_FIND_SELECT;
        }
    }
    else if(button == BTN_B)
    {
        s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
    }
}

/**
 * @brief Handles the current menu action.
 *
 * @param[in] button Parameter passed to the helper.
 * @param[in] max_len Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_handle_edit_text_button_(uint8_t button, size_t max_len)
{
    if(button == BTN_LEFT)
    {
        if(s_menu_poom_wifi_arp_edit_cursor > 0U)
        {
            s_menu_poom_wifi_arp_edit_cursor--;
        }
    }
    else if(button == BTN_RIGHT)
    {
        if(s_menu_poom_wifi_arp_edit_cursor < s_menu_poom_wifi_arp_edit_len)
        {
            s_menu_poom_wifi_arp_edit_cursor++;
        }
    }
    else if(button == BTN_UP)
    {
        menu_poom_wifi_arp_cycle_current_char_(1, max_len);
    }
    else if(button == BTN_DOWN)
    {
        menu_poom_wifi_arp_cycle_current_char_(-1, max_len);
    }
    else if(button == BTN_A)
    {
        s_menu_poom_wifi_arp_char_set =
            (menu_poom_wifi_arp_char_set_t)((s_menu_poom_wifi_arp_char_set + 1U) % MENU_POOM_WIFI_ARP_SET_COUNT);
    }
}

/**
 * @brief Saves internal data used by this menu module.
 *
 * @return void
 */
static void menu_poom_wifi_arp_save_ssid_(void)
{
    esp_err_t status;
    char ssid_buf[MENU_POOM_WIFI_ARP_SSID_MAX_LEN + 1U] = {0};
    size_t ssid_len;

    status = poom_secrets_init();
    if(status != ESP_OK)
    {
        menu_poom_wifi_arp_set_status_("NVS error", 8U);
        return;
    }

    ssid_len = strlen(s_menu_poom_wifi_arp_edit_buf);
    if(ssid_len > MENU_POOM_WIFI_ARP_SSID_MAX_LEN)
    {
        ssid_len = MENU_POOM_WIFI_ARP_SSID_MAX_LEN;
    }

    (void)memcpy(ssid_buf, s_menu_poom_wifi_arp_edit_buf, ssid_len);
    ssid_buf[ssid_len] = '\0';

    status = poom_secrets_set_wifi_ssid(ssid_buf);
    if(status == ESP_OK)
    {
        (void)memcpy(s_menu_poom_wifi_arp_cached_ssid, ssid_buf, ssid_len);
        s_menu_poom_wifi_arp_cached_ssid[ssid_len] = '\0';
        menu_poom_wifi_arp_set_status_("SSID saved", 6U);
    }
    else
    {
        menu_poom_wifi_arp_set_status_("Save failed", 8U);
    }
}

/**
 * @brief Saves internal data used by this menu module.
 *
 * @return void
 */
static void menu_poom_wifi_arp_save_pass_(void)
{
    esp_err_t status;

    status = poom_secrets_init();
    if(status != ESP_OK)
    {
        menu_poom_wifi_arp_set_status_("NVS error", 8U);
        return;
    }

    status = poom_secrets_set_wifi_pass(s_menu_poom_wifi_arp_edit_buf);
    if(status == ESP_OK)
    {
        s_menu_poom_wifi_arp_cached_pass_len = strlen(s_menu_poom_wifi_arp_edit_buf);
        menu_poom_wifi_arp_set_status_("PASS saved", 6U);
    }
    else
    {
        menu_poom_wifi_arp_set_status_("Save failed", 8U);
    }
}

/**
 * @brief Handles button events for this menu module.
 *
 * @param[in] msg Parameter passed to the helper.
 * @param[in] user_ctx Parameter passed to the helper.
 * @return void
 */
static void menu_poom_wifi_arp_button_cb_(const poom_sbus_msg_t* msg, void* user_ctx)
{
    menu_poom_wifi_arp_button_msg_t button_msg;

    (void)user_ctx;

    if(!s_menu_poom_wifi_arp_active || (msg == NULL) || (msg->len < sizeof(button_msg)))
    {
        return;
    }

    (void)memcpy(&button_msg, msg->data, sizeof(button_msg));

    if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_FIND_SELECT && button_msg.event == BUTTON_SINGLE_CLICK) {
        if(button_msg.button == BTN_B) s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
        else if(button_msg.button == BTN_UP) s_find_choice = (uint8_t)((s_find_choice + 6U) % 7U);
        else if(button_msg.button == BTN_DOWN) s_find_choice = (uint8_t)((s_find_choice + 1U) % 7U);
        else if(button_msg.button == BTN_A) {
            if(s_find_choice == 0U) menu_poom_wifi_arp_enter_edit_port_();
            else {
                s_menu_poom_wifi_arp_target_port = s_tcp_preset_ports[s_find_choice];
                s_menu_poom_wifi_arp_find_mode = MENU_POOM_WIFI_ARP_FIND_MODE_TCP;
                s_menu_poom_wifi_arp_port_started = false;
                s_menu_poom_wifi_arp_port_connect_started = false;
                s_menu_poom_wifi_arp_port_connect_wait_cycles = 0U;
                s_menu_poom_wifi_arp_port_hit_count = s_menu_poom_wifi_arp_port_total = s_menu_poom_wifi_arp_port_done = 0U;
                s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_WAIT;
            }
        }
        return;
    }

    if(button_msg.event == BUTTON_SINGLE_CLICK &&
       s_menu_poom_wifi_arp_state >= MENU_POOM_WIFI_ARP_STATE_TCP_READY) {
        if(button_msg.button == BTN_B) {
            if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_TCP_WAIT) menu_net_cancel_(true);
            else s_menu_poom_wifi_arp_state = s_menu_poom_wifi_arp_host_scan_return_state;
        } else if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_TCP_READY && button_msg.button == BTN_A) menu_net_tcp_start_();
        else if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_TCP_RESULT) {
            if(button_msg.button == BTN_DOWN) {
                uint32_t next = s_tcp_page;
                for(unsigned row = 0; row < 3U; ++row) { uint16_t found = menu_net_next_open_(next); if(!found) { next = 65536U; break; } next = (uint32_t)found + 1U; }
                const uint16_t found = menu_net_next_open_(next); if(found) s_tcp_page = found;
            } else if(button_msg.button == BTN_UP) {
                unsigned count = 0U;
                for(uint32_t p = s_tcp_page; p > 1U;) {
                    --p;
                    if(poom_wifi_arp_tcp_port_open(s_tcp_result, (uint16_t)p)) { s_tcp_page = (uint16_t)p; if(++count == 3U) break; }
                }
            }
        }
        return;
    }

    if((button_msg.button == BTN_B) && (button_msg.event == BUTTON_SINGLE_CLICK))
    {
        if ((s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_HOST_SCAN_WAIT) ||
            (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_HOST_SCAN_RESULT))
        {
            if (s_menu_poom_wifi_arp_host_scan_task != NULL)
            {
                s_menu_poom_wifi_arp_host_scan_seq++;
                menu_net_cancel_(true); s_net_back_pending = true;
                return;
            }
            s_menu_poom_wifi_arp_state = s_menu_poom_wifi_arp_host_scan_return_state;
            return;
        }

        if((s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_SCAN_WAIT) ||
           (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_SCAN_LIST) ||
           (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_WAIT) ||
           (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_LIST))
        {
            if(s_menu_poom_wifi_arp_status_task == NULL)
            {
                (void)menu_poom_wifi_arp_exit_();
            }
            else
            {
                s_menu_poom_wifi_arp_exit_requested = true;
            }
            return;
        }

        if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_MAIN)
        {
            if(s_menu_poom_wifi_arp_status_task == NULL)
            {
                (void)menu_poom_wifi_arp_exit_();
            }
            else
            {
                s_menu_poom_wifi_arp_exit_requested = true;
            }
        }
        else
        {
            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
        }
        return;
    }

    if(button_msg.event == BUTTON_SINGLE_CLICK)
    {
        if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_CONFIG)
        {
            menu_poom_wifi_arp_handle_config_button_(button_msg.button);
            return;
        }

        if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_START_SELECT)
        {
            menu_poom_wifi_arp_handle_start_select_button_(button_msg.button);
            return;
        }

        if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_SCAN_LIST)
        {
            if (button_msg.button == BTN_UP)
            {
                s_menu_poom_wifi_arp_scan_selected--;
                return;
            }
            if (button_msg.button == BTN_DOWN)
            {
                s_menu_poom_wifi_arp_scan_selected++;
                return;
            }
            if (button_msg.button == BTN_A || button_msg.button == BTN_RIGHT)
            {
                if (s_menu_poom_wifi_arp_scan_count == 0U)
                {
                    return;
                }

                if (s_menu_poom_wifi_arp_scan_selected < 0)
                {
                    s_menu_poom_wifi_arp_scan_selected = 0;
                }
                if (s_menu_poom_wifi_arp_scan_selected > (int)s_menu_poom_wifi_arp_scan_count - 1)
                {
                    s_menu_poom_wifi_arp_scan_selected = (int)s_menu_poom_wifi_arp_scan_count - 1;
                }

                const poom_wifi_arp_scan_host_t *host = &s_menu_poom_wifi_arp_scan_hosts[s_menu_poom_wifi_arp_scan_selected];
                s_menu_poom_wifi_arp_host_scan_return_state = MENU_POOM_WIFI_ARP_STATE_SCAN_LIST;
                if(button_msg.button == BTN_RIGHT) menu_net_tcp_prepare_(host);
                else menu_poom_wifi_arp_host_scan_start_(host);
                return;
            }
        }

        if (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_LIST)
        {
            if (button_msg.button == BTN_UP)
            {
                s_menu_poom_wifi_arp_port_selected--;
                return;
            }
            if (button_msg.button == BTN_DOWN)
            {
                s_menu_poom_wifi_arp_port_selected++;
                return;
            }
            if (button_msg.button == BTN_A || button_msg.button == BTN_RIGHT)
            {
                if (s_menu_poom_wifi_arp_port_hit_count == 0U)
                {
                    return;
                }

                if (s_menu_poom_wifi_arp_port_selected < 0)
                {
                    s_menu_poom_wifi_arp_port_selected = 0;
                }
                if (s_menu_poom_wifi_arp_port_selected > (int)s_menu_poom_wifi_arp_port_hit_count - 1)
                {
                    s_menu_poom_wifi_arp_port_selected = (int)s_menu_poom_wifi_arp_port_hit_count - 1;
                }

                const poom_wifi_arp_scan_host_t *host =
                    menu_poom_wifi_arp_get_port_hit_host_((size_t)s_menu_poom_wifi_arp_port_selected);
                if (host == NULL)
                {
                    return;
                }
                s_menu_poom_wifi_arp_host_scan_return_state = MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_LIST;
                if(button_msg.button == BTN_RIGHT) menu_net_tcp_prepare_(host);
                else menu_poom_wifi_arp_host_scan_start_(host);
                return;
            }
        }

        if (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_HOST_SCAN_RESULT)
        {
            if (button_msg.button == BTN_LEFT)
            {
                s_menu_poom_wifi_arp_host_scan_page =
                    (uint8_t)((s_menu_poom_wifi_arp_host_scan_page + 3U) % 4U);
            }
            else if (button_msg.button == BTN_RIGHT || button_msg.button == BTN_A)
            {
                s_menu_poom_wifi_arp_host_scan_page =
                    (uint8_t)((s_menu_poom_wifi_arp_host_scan_page + 1U) % 4U);
            }
            return;
        }

        if (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_SCAN_WAIT)
        {
            return;
        }

        if (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_WAIT)
        {
            return;
        }

        if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_MAIN)
        {
            menu_poom_wifi_arp_handle_main_button_(button_msg.button);
            return;
        }

        if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_EDIT_SSID)
        {
            menu_poom_wifi_arp_handle_edit_text_button_(button_msg.button, MENU_POOM_WIFI_ARP_SSID_MAX_LEN);
            return;
        }

        if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_EDIT_PASS)
        {
            menu_poom_wifi_arp_handle_edit_text_button_(button_msg.button, MENU_POOM_WIFI_ARP_PASS_MAX_LEN);
            return;
        }

        if (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_EDIT_PORT)
        {
            menu_poom_wifi_arp_handle_edit_port_button_(button_msg.button);
            return;
        }
    }
    else if((button_msg.button == BTN_A) && menu_poom_wifi_arp_is_long_press_event_(button_msg.event))
    {
        if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_EDIT_SSID)
        {
            menu_poom_wifi_arp_save_ssid_();
            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
            return;
        }

        if(s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_EDIT_PASS)
        {
            menu_poom_wifi_arp_save_pass_();
            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
            return;
        }

        if (s_menu_poom_wifi_arp_state == MENU_POOM_WIFI_ARP_STATE_EDIT_PORT)
        {
            s_menu_poom_wifi_arp_target_port = menu_poom_wifi_arp_parse_port_digits_(s_menu_poom_wifi_arp_port_digits);
            s_menu_poom_wifi_arp_port_started = false;
            s_menu_poom_wifi_arp_port_connect_started = false;
            s_menu_poom_wifi_arp_port_connect_wait_cycles = 0U;
            s_menu_poom_wifi_arp_port_hit_count = 0U;
            s_menu_poom_wifi_arp_port_total = 0U;
            s_menu_poom_wifi_arp_port_done = 0U;
            s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_PORT_SWEEP_WAIT;
            return;
        }
    }
}

void menu_poom_wifi_arp_show(void)
{
    if(menu_poom_wifi_arp_is_active()) return;
    portENTER_CRITICAL(&s_net_lock); s_net_owned = true; portEXIT_CRITICAL(&s_net_lock);
    menu_net_cancel_(false); s_net_back_pending = false; s_ping_discovery = false; s_net_error = ESP_OK;
    s_menu_poom_wifi_arp_active = true;
    s_menu_poom_wifi_arp_exit_requested = false;
    s_menu_poom_wifi_arp_state = MENU_POOM_WIFI_ARP_STATE_MAIN;
    s_menu_poom_wifi_arp_selected = MENU_POOM_WIFI_ARP_ITEM_START;
    s_menu_poom_wifi_arp_config_selected = MENU_POOM_WIFI_ARP_CONFIG_SSID;
    s_menu_poom_wifi_arp_start_selected = MENU_POOM_WIFI_ARP_START_ARP;
    (void)snprintf(s_menu_poom_wifi_arp_status, sizeof(s_menu_poom_wifi_arp_status), "A:Select  B:Exit");
    s_menu_poom_wifi_arp_status_hold_cycles = 0U;

    s_menu_poom_wifi_arp_scan_started = false;
    s_menu_poom_wifi_arp_scan_connect_started = false;
    s_menu_poom_wifi_arp_scan_connect_wait_cycles = 0U;
    s_menu_poom_wifi_arp_scan_count = 0U;

    s_menu_poom_wifi_arp_port_started = false;
    s_menu_poom_wifi_arp_port_connect_started = false;
    s_menu_poom_wifi_arp_port_connect_wait_cycles = 0U;
    s_menu_poom_wifi_arp_port_hit_count = 0U;
    s_menu_poom_wifi_arp_port_total = 0U;
    s_menu_poom_wifi_arp_port_done = 0U;
    s_menu_poom_wifi_arp_host_scan_return_state = MENU_POOM_WIFI_ARP_STATE_SCAN_LIST;
    s_menu_poom_wifi_arp_find_mode = MENU_POOM_WIFI_ARP_FIND_MODE_TCP;

    s_menu_poom_wifi_arp_wifi_cb_registered = false;

    menu_poom_wifi_arp_load_cached_values_();
    if (poom_wifi_ctrl_register_cb(menu_poom_wifi_arp_wifi_evt_cb_, NULL) == ESP_OK)
    {
        s_menu_poom_wifi_arp_wifi_cb_registered = true;
    }

    if(!s_menu_poom_wifi_arp_buttons_subscribed)
    {
        if(poom_sbus_subscribe_cb("input/button", menu_poom_wifi_arp_button_cb_, s_menu_poom_wifi_arp_sbus_user))
        {
            s_menu_poom_wifi_arp_buttons_subscribed = true;
        }
        else
        {
            (void)menu_poom_wifi_arp_exit_();
            return;
        }
    }

    if(s_menu_poom_wifi_arp_status_task == NULL)
    {
        if(xTaskCreate(menu_poom_wifi_arp_status_task_,
                          "menu_wifi_arp",
                          MENU_POOM_WIFI_ARP_STATUS_STACK,
                          NULL,
                          MENU_POOM_WIFI_ARP_STATUS_PRIO,
                          &s_menu_poom_wifi_arp_status_task) != pdPASS) (void)menu_poom_wifi_arp_exit_();
    }
}
