// SPDX-License-Identifier: GPL-3.0-or-later
/** @file menu_wifi_observer.c
 * @brief Passive Wi-Fi Guard and Recon screens and session lifecycle.
 *
 * The UI owns one bounded observer session and button queue. Reports contain
 * observed network data and are saved only on request. The worker releases
 * its resources before returning to the launcher or opening Fox Hunt.
 */
#include "menu_wifi_guard.h"

#include "Arduboy2.h"
#include "button_driver.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "input_events.h"
#include "menu_fox_hunt.h"
#include "poom_sbus.h"
#include "poom_wifi_observer.h"
#include "sd_card.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WIFI_OBSERVER_STOP_ATTEMPTS     500U
#define WIFI_OBSERVER_STOP_POLL_MS      10U
#define WIFI_OBSERVER_NOTICE_MS         2000U
#define WIFI_OBSERVER_EVENT_WAIT_MS     30U
#define WIFI_OBSERVER_TEARDOWN_RETRY_MS 250U
#define WIFI_OBSERVER_QUEUE_LENGTH      12U
#define WIFI_OBSERVER_TASK_STACK        6144U
#define WIFI_OBSERVER_TASK_PRIORITY     4U
#define WIFI_OBSERVER_LIST_ROWS         4U
#define WIFI_OBSERVER_LIST_FIRST_Y      14U
#define WIFI_OBSERVER_LIST_ROW_HEIGHT   10U
#define WIFI_OBSERVER_HEADER_HEIGHT     11U
#define WIFI_OBSERVER_FOOTER_Y          56U
#define WIFI_OBSERVER_TEXT_X            2U
#define WIFI_OBSERVER_TEXT_CHARS        20U
#define WIFI_OBSERVER_FONT_WIDTH        6U
#define WIFI_OBSERVER_FOOTER_RIGHT_X    72U
#define WIFI_OBSERVER_AP_NAME_CHARS     13U
#define WIFI_OBSERVER_SCROLL_STEP_MS    350U
#define WIFI_OBSERVER_SCROLL_GAP_CHARS  3U

typedef enum
{
    RECON_OVERVIEW,
    RECON_APS,
    RECON_STATIONS,
    RECON_PROBES,
    RECON_DIAGNOSTICS,
    RECON_SAVE,
    RECON_PAGE_COUNT
} recon_page_t;

typedef enum
{
    GUARD_OVERVIEW,
    GUARD_PWN,
    GUARD_PINE,
    GUARD_MULTI_SSID,
    GUARD_FLOCK,
    GUARD_INDICATORS,
    GUARD_ACTIVITY,
    GUARD_DIAGNOSTICS,
    GUARD_SAVE,
    GUARD_PAGE_COUNT
} guard_page_t;

typedef enum
{
    ROW_AP,
    ROW_STATION,
    ROW_PROBE,
    ROW_ACTIVITY
} row_kind_t;
typedef struct
{
    row_kind_t kind;
    uint8_t index;
} row_t;
typedef struct
{
    poom_wifi_observer_t* observer;
    QueueHandle_t buttons;
    uint8_t page;
    uint8_t selected;
    uint8_t menu_selected;
    uint8_t row_count;
    row_t rows[POOM_OBSERVER_APS + POOM_OBSERVER_PROBES +
               POOM_OBSERVER_ACTIVITY_COUNT];
    row_t detail;
    bool recon;
    bool in_menu;
    bool details;
    bool names;
    bool focused;
    bool subscribed;
    esp_err_t error;
    uint32_t notice_until;
    uint32_t selection_ms;
    char notice[22];
} observer_ui_t;
static observer_ui_t* s_ui;
static portMUX_TYPE s_input_lock = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t s_input_queue;
static bool s_stop_requested;
_Static_assert(POOM_OBSERVER_APS + POOM_OBSERVER_PROBES +
                       POOM_OBSERVER_ACTIVITY_COUNT >=
                   POOM_OBSERVER_STATIONS,
               "Rows must also fit every station");
static const char s_user[]               = "wifi_observer";
static const char* const s_guard_pages[] = {
    "OVERVIEW",   "PWNAGOTCHI", "PINE-LIKE",   "MULTI SSID", "FLOCK CANDIDATES",
    "INDICATORS", "ACTIVITY",   "DIAGNOSTICS", "SAVE REPORT"};
static const char* const s_recon_pages[] = {"OVERVIEW",    "ACCESS POINTS",
                                            "STATIONS",    "PROBES",
                                            "DIAGNOSTICS", "SAVE REPORT"};

/** @brief Return monotonic milliseconds modulo 2^32.
 * @return Milliseconds since boot, truncated to 32 bits.
 */
static uint32_t wifi_observer_now_ms_(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}
/** @brief Check whether a session currently owns the UI state.
 * @return True while a session is active or completing teardown.
 */
bool menu_wifi_observer_is_active(void)
{
    portENTER_CRITICAL(&s_input_lock);
    const bool active = s_ui != NULL;
    portEXIT_CRITICAL(&s_input_lock);
    return active;
}
/** @brief Request shutdown and wait up to approximately five seconds.
 * @return True if ownership was released; false if shutdown is still pending.
 */
bool menu_wifi_observer_stop(void)
{
    portENTER_CRITICAL(&s_input_lock);
    s_stop_requested = true;
    portEXIT_CRITICAL(&s_input_lock);
    for(unsigned i = 0;
        i < WIFI_OBSERVER_STOP_ATTEMPTS && menu_wifi_observer_is_active(); ++i)
    {
        vTaskDelay(pdMS_TO_TICKS(WIFI_OBSERVER_STOP_POLL_MS));
    }
    return !menu_wifi_observer_is_active();
}
/** @brief Notify the launcher that this application has released control. */
static void wifi_observer_resume_menu_(void)
{
    const uint8_t token = 1U;
    (void)poom_sbus_publish("poom/menu/resume", &token, sizeof(token), 0U);
}
/** @brief Draw one clipped display line at the supplied vertical position.
 * @param y Vertical position in display pixels.
 * @param text Non-null NUL-terminated text to draw.
 */
static void wifi_observer_draw_line_(unsigned y, const char* text)
{
    char clipped[WIFI_OBSERVER_TEXT_CHARS + 1U];
    snprintf(clipped, sizeof(clipped), "%.*s", (int)WIFI_OBSERVER_TEXT_CHARS,
             text);
    const size_t width = strlen(clipped) * WIFI_OBSERVER_FONT_WIDTH;
    const unsigned x =
        y == 0U ? (ARDUBOY_WIDTH - width) / 2U : WIFI_OBSERVER_TEXT_X;
    poom_arduboy_set_cursor(x, y == 0U ? 2U : y);
    (void)poom_arduboy_print(clipped);
}
/** @brief Format six MAC address bytes into caller-owned storage.
 * @param out Destination string buffer.
 * @param capacity Destination capacity in bytes.
 * @param mac Address containing six readable bytes.
 */
static void wifi_observer_format_mac_(char* out,
                                      size_t capacity,
                                      const uint8_t* mac)
{
    snprintf(out, capacity, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1],
             mac[2], mac[3], mac[4], mac[5]);
}
/** @brief Queue a button click while the session accepts input.
 * @param msg Bus message containing a button event.
 * @param user Unused subscriber context.
 */
static void wifi_observer_button_cb_(const poom_sbus_msg_t* msg, void* user)
{
    (void)user;
    if(!msg || msg->len < sizeof(button_event_msg_t))
    {
        return;
    }
    button_event_msg_t event;
    memcpy(&event, msg->data, sizeof(event));
    if(event.event != BUTTON_SINGLE_CLICK)
    {
        return;
    }
    portENTER_CRITICAL(&s_input_lock);
    if(s_input_queue)
    {
        (void)xQueueSend(s_input_queue, &event.button, 0U);
    }
    portEXIT_CRITICAL(&s_input_lock);
}
/** @brief Set a temporary message on the active session.
 * @param s Active UI session.
 * @param message Non-null NUL-terminated notice text.
 */
static void wifi_observer_set_notice_(observer_ui_t* s, const char* message)
{
    snprintf(s->notice, sizeof(s->notice), "%.21s", message);
    s->notice_until = wifi_observer_now_ms_() + WIFI_OBSERVER_NOTICE_MS;
}
/** @brief Write a uniquely named JSONL report to the SD card.
 * @param s Active UI session and report source.
 * @return True when report writing and file closing both succeed.
 */
static bool wifi_observer_save_report_(observer_ui_t* s)
{
    if(sd_card_is_not_mounted())
    {
        sd_card_begin();
        if(sd_card_mount() != ESP_OK)
        {
            return false;
        }
    }
    const char* dir = s->recon ? "/wifi_recon" : "/wifi_guard";
    if(sd_card_create_dir(dir) != ESP_OK)
    {
        return false;
    }
    char path[96];
    int descriptor       = -1;
    const uint32_t stamp = wifi_observer_now_ms_();
    for(unsigned sequence = 0; sequence < 256U; ++sequence)
    {
        snprintf(path, sizeof(path),
                 SD_CARD_PATH "%s/session_%010lu_%03u.jsonl", dir,
                 (unsigned long)stamp, sequence);
        descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if(descriptor >= 0)
        {
            break;
        }
        if(errno != EEXIST)
        {
            return false;
        }
    }
    if(descriptor < 0)
    {
        return false;
    }
    FILE* file = fdopen(descriptor, "w");
    if(!file)
    {
        close(descriptor);
        return false;
    }
    const bool ok = poom_observer_model_write_report(
        poom_wifi_observer_model(s->observer), file, wifi_observer_now_ms_(),
        poom_wifi_observer_dropped(s->observer),
        poom_wifi_observer_tune_errors(s->observer));
    return fclose(file) == 0 && ok;
}
/** @brief Return the first applicable observation label for an access point.
 * @param a Observed access point whose flags select the label.
 * @return Pointer to static, NUL-terminated text.
 */
static const char* wifi_observer_ap_marker_(const poom_observer_ap_t* a)
{
    if(a->flags & POOM_OBSERVER_PWNAGOTCHI)
    {
        return "PWN JSON";
    }
    if(a->flags & POOM_OBSERVER_MULTI_SSID)
    {
        return "MULTI SSID";
    }
    if(a->flags & POOM_OBSERVER_SECURITY_CONFLICT)
    {
        return "SEC CONFLICT";
    }
    if(a->flags & POOM_OBSERVER_PINE_CONFIRMED)
    {
        return "PINE HEURISTIC";
    }
    if(a->flags & POOM_OBSERVER_FLOCK_NAME)
    {
        return "FLOCK NAME CANDIDATE";
    }
    if(a->flags & POOM_OBSERVER_FLOCK_OUI)
    {
        return "SHARED OUI CANDIDATE";
    }
    return "PINE CANDIDATE";
}
/** @brief Rebuild the bounded row list for the currently selected page.
 * @param s Active UI session updated by the worker task.
 */
static void wifi_observer_collect_rows_(observer_ui_t* s)
{
    const poom_observer_model_t* m = poom_wifi_observer_model(s->observer);
    const uint8_t previous_count   = s->row_count;
    s->row_count                   = 0;
    if(!m || !s->page)
    {
        return;
    }
    if((!s->recon && s->page <= GUARD_INDICATORS) ||
       (s->recon && s->page == RECON_APS))
    {
        for(uint8_t i = 0; i < POOM_OBSERVER_APS; ++i)
        {
            const poom_observer_ap_t* a = &m->aps[i];
            bool include                = s->recon;
            if(!s->recon)
            {
                if(s->page == GUARD_PWN)
                {
                    include = (a->flags & POOM_OBSERVER_PWNAGOTCHI) != 0;
                }
                else if(s->page == GUARD_PINE)
                {
                    include = (a->flags & (POOM_OBSERVER_PINE_OUI |
                                           POOM_OBSERVER_PINE_PATTERN)) != 0;
                }
                else if(s->page == GUARD_MULTI_SSID)
                {
                    include = (a->flags & POOM_OBSERVER_MULTI_SSID) != 0;
                }
                else if(s->page == GUARD_FLOCK)
                {
                    include = (a->flags & (POOM_OBSERVER_FLOCK_NAME |
                                           POOM_OBSERVER_FLOCK_OUI)) != 0;
                }
                else if(s->page == GUARD_INDICATORS)
                {
                    include = a->flags != 0;
                }
            }
            if(a->used && include)
            {
                s->rows[s->row_count++] = (row_t) {ROW_AP, i};
            }
        }
        if(!s->recon && (s->page == GUARD_FLOCK || s->page == GUARD_INDICATORS))
        {
            for(uint8_t i = 0; i < POOM_OBSERVER_PROBES; ++i)
            {
                if(m->probes[i].used && m->probes[i].flags)
                {
                    s->rows[s->row_count++] = (row_t) {ROW_PROBE, i};
                }
            }
        }
    }
    else if(!s->recon && s->page == GUARD_ACTIVITY)
    {
        for(uint8_t i = 0; i < POOM_OBSERVER_ACTIVITY_COUNT; ++i)
        {
            if(poom_observer_activity_alert(&m->activity[i],
                                            (poom_observer_activity_kind_t)i,
                                            wifi_observer_now_ms_()))
            {
                s->rows[s->row_count++] = (row_t) {ROW_ACTIVITY, i};
            }
        }
    }
    else if(s->recon && s->page == RECON_STATIONS)
    {
        for(uint8_t i = 0; i < POOM_OBSERVER_STATIONS; ++i)
        {
            if(m->stations[i].used)
            {
                s->rows[s->row_count++] = (row_t) {ROW_STATION, i};
            }
        }
    }
    else if(s->recon && s->page == RECON_PROBES)
    {
        for(uint8_t i = 0; i < POOM_OBSERVER_PROBES; ++i)
        {
            if(m->probes[i].used)
            {
                s->rows[s->row_count++] = (row_t) {ROW_PROBE, i};
            }
        }
    }
    if(s->selected >= s->row_count)
    {
        if(s->selected != 0U)
        {
            s->selection_ms = wifi_observer_now_ms_();
        }
        s->selected = 0;
    }
    if(previous_count == 0U && s->row_count != 0U)
    {
        s->selection_ms = wifi_observer_now_ms_();
    }
}
/** @brief Return the selected observation's channel.
 * @param s Active UI session with a valid selected observation.
 * @return Observed channel, or zero for an unrecognized row type.
 */
static uint8_t wifi_observer_detail_channel_(const observer_ui_t* s)
{
    const poom_observer_model_t* m = poom_wifi_observer_model(s->observer);
    switch(s->detail.kind)
    {
        case ROW_AP:
            return m->aps[s->detail.index].channel;
        case ROW_STATION:
            return m->stations[s->detail.index].channel;
        case ROW_PROBE:
            return m->probes[s->detail.index].channel;
        case ROW_ACTIVITY:
            return m->activity[s->detail.index].channel;
    }
    return 0;
}
/** @brief Draw the selected observation using the current model.
 * @param s Active UI session with a valid detail selection.
 * @param m Observer-owned model, valid for the duration of this call.
 */
static void wifi_observer_draw_detail_(const observer_ui_t* s,
                                       const poom_observer_model_t* m)
{
    char text[64];
    char mac[18];
    if(s->detail.kind == ROW_AP)
    {
        const poom_observer_ap_t* a = &m->aps[s->detail.index];
        wifi_observer_draw_line_(0, a->ssid[0] ? a->ssid : "HIDDEN AP");
        wifi_observer_format_mac_(mac, sizeof(mac), a->bssid);
        wifi_observer_draw_line_(14, mac);
        if(s->recon)
        {
            snprintf(text, sizeof(text), "CH:%u  RSSI:%ddBm", a->channel,
                     a->rssi);
            wifi_observer_draw_line_(22, text);
            snprintf(text, sizeof(text), "SECURITY:%s",
                     poom_observer_security_name(a->security));
            wifi_observer_draw_line_(30, text);
            snprintf(text, sizeof(text), "FRAMES:%lu",
                     (unsigned long)a->observations);
            wifi_observer_draw_line_(38, text);
            snprintf(text, sizeof(text), "LAST:%lus AGO",
                     (unsigned long)((wifi_observer_now_ms_() - a->last_ms) /
                                     1000U));
            wifi_observer_draw_line_(46, text);
        }
        else if(s->names && a->name_count)
        {
            for(uint8_t i = 0; i < a->name_count; ++i)
            {
                wifi_observer_draw_line_(22U + 8U * i, a->names[i]);
            }
            wifi_observer_draw_line_(46, "U/D:INFO L:FOX HUNT");
        }
        else
        {
            snprintf(text, sizeof(text), "CH%u %ddBm %s", a->channel, a->rssi,
                     poom_observer_security_name(a->security));
            wifi_observer_draw_line_(22, text);
            if(a->flags & POOM_OBSERVER_PWNAGOTCHI)
            {
                snprintf(text, sizeof(text), "PWN %.16s", a->pwn_name);
                wifi_observer_draw_line_(30, text);
                snprintf(text, sizeof(text), "PWND:%lu V:%.8s",
                         (unsigned long)a->pwn_total, a->pwn_version);
                wifi_observer_draw_line_(38, text);
            }
            else
            {
                wifi_observer_draw_line_(
                    30, a->flags ? wifi_observer_ap_marker_(a) : "OBSERVED AP");
                snprintf(text, sizeof(text), "NAMES:%u SEEN:%lu", a->name_count,
                         (unsigned long)a->observations);
                wifi_observer_draw_line_(38, text);
            }
            wifi_observer_draw_line_(46, "U/D:NAMES L:FOX HUNT");
        }
    }
    else if(s->detail.kind == ROW_STATION)
    {
        const poom_observer_station_t* a = &m->stations[s->detail.index];
        wifi_observer_draw_line_(0, "STATION RELATION");
        wifi_observer_format_mac_(mac, sizeof(mac), a->mac);
        wifi_observer_draw_line_(14, mac);
        if(a->has_ap)
        {
            wifi_observer_format_mac_(mac, sizeof(mac), a->bssid);
            wifi_observer_draw_line_(22, mac);
        }
        else
        {
            wifi_observer_draw_line_(22, "AP NOT OBSERVED");
        }
        snprintf(text, sizeof(text), "CH%u %ddBm %s", a->channel, a->rssi,
                 a->active ? "SEEN" : "STALE");
        wifi_observer_draw_line_(30, text);
        snprintf(text, sizeof(text), "AP CHANGES:%lu",
                 (unsigned long)a->relationship_changes);
        wifi_observer_draw_line_(38, text);
        snprintf(text, sizeof(text), "FRAMES:%lu",
                 (unsigned long)a->observations);
        wifi_observer_draw_line_(46, text);
    }
    else if(s->detail.kind == ROW_PROBE)
    {
        const poom_observer_probe_t* a = &m->probes[s->detail.index];
        wifi_observer_draw_line_(0, a->ssid[0] ? a->ssid : "WILDCARD PROBE");
        wifi_observer_format_mac_(mac, sizeof(mac), a->mac);
        wifi_observer_draw_line_(14, mac);
        snprintf(text, sizeof(text), "CH%u %ddBm", a->channel, a->rssi);
        wifi_observer_draw_line_(22, text);
        snprintf(text, sizeof(text), "REPEATS:%lu",
                 (unsigned long)(a->count - 1U));
        wifi_observer_draw_line_(30, text);
        snprintf(
            text, sizeof(text), "LAST:%lus AGO",
            (unsigned long)((wifi_observer_now_ms_() - a->last_ms) / 1000U));
        wifi_observer_draw_line_(38, text);
        wifi_observer_draw_line_(
            46, a->flags & POOM_OBSERVER_FLOCK_NAME  ? "FLOCK NAME CANDIDATE"
                : a->flags & POOM_OBSERVER_FLOCK_OUI ? "SHARED OUI CANDIDATE"
                                                     : "PASSIVE OBSERVATION");
    }
    else
    {
        const poom_observer_activity_t* a = &m->activity[s->detail.index];
        wifi_observer_draw_line_(
            0, poom_observer_activity_name(
                   (poom_observer_activity_kind_t)s->detail.index));
        wifi_observer_format_mac_(mac, sizeof(mac), a->bssid);
        wifi_observer_draw_line_(14, mac);
        snprintf(text, sizeof(text), "WINDOW:%lu / 5s",
                 (unsigned long)a->window_count);
        wifi_observer_draw_line_(22, text);
        snprintf(text, sizeof(text), "SESSION:%lu CH%u",
                 (unsigned long)a->count, a->channel);
        wifi_observer_draw_line_(30, text);
        wifi_observer_draw_line_(38, "PATTERN, NOT PROOF");
        wifi_observer_draw_line_(46, "COUNTS ACROSS APS");
    }
}
/** @brief Draw the mode-specific summary using the current observation model.
 * @param s Active UI session.
 * @param m Current observation model.
 */
static void wifi_observer_draw_overview_(const observer_ui_t* s,
                                         const poom_observer_model_t* m)
{
    char text[64];
    if(s->recon)
    {
        snprintf(text, sizeof(text), "APS REC/ALL %u/%u", m->active_aps,
                 m->ap_count);
        wifi_observer_draw_line_(14, text);
        snprintf(text, sizeof(text), "STA REC/ALL %u/%u", m->active_stations,
                 m->station_count);
        wifi_observer_draw_line_(24, text);
        snprintf(text, sizeof(text), "PROBES %lu",
                 (unsigned long)m->probe_count);
        wifi_observer_draw_line_(34, text);
        snprintf(text, sizeof(text), "SCAN CH%u %s",
                 poom_wifi_observer_channel(s->observer),
                 s->focused ? "LOCK" : "HOP");
        wifi_observer_draw_line_(44, text);
    }
    else
    {
        unsigned indicators = 0U;
        unsigned patterns   = 0U;
        for(size_t i = 0; i < POOM_OBSERVER_APS; ++i)
        {
            if(m->aps[i].used && m->aps[i].flags)
            {
                ++indicators;
            }
        }
        for(size_t i = 0; i < POOM_OBSERVER_PROBES; ++i)
        {
            if(m->probes[i].used && m->probes[i].flags)
            {
                ++indicators;
            }
        }
        const uint32_t now = wifi_observer_now_ms_();
        for(size_t i = 0; i < POOM_OBSERVER_ACTIVITY_COUNT; ++i)
        {
            if(poom_observer_activity_alert(
                   &m->activity[i], (poom_observer_activity_kind_t)i, now))
            {
                ++patterns;
            }
        }
        snprintf(text, sizeof(text), "APS OBSERVED %u", m->ap_count);
        wifi_observer_draw_line_(14, text);
        snprintf(text, sizeof(text), "FLAGGED ITEMS %u", indicators);
        wifi_observer_draw_line_(24, text);
        snprintf(text, sizeof(text), "ACTIVE PATTERNS %u", patterns);
        wifi_observer_draw_line_(34, text);
        wifi_observer_draw_line_(44, "PASSIVE MONITOR");
    }
}
/** @brief Format an AP name, scrolling only the selected long name.
 * @param out Output buffer with room for the visible name and terminator.
 * @param name NUL-terminated display name.
 * @param selected Whether this row is selected.
 * @param selection_ms Time at which the selection became active.
 */
static void wifi_observer_format_ap_name_(
    char out[WIFI_OBSERVER_AP_NAME_CHARS + 1U],
    const char* name,
    bool selected,
    uint32_t selection_ms)
{
    const size_t length = strlen(name);
    if(!selected || length <= WIFI_OBSERVER_AP_NAME_CHARS)
    {
        snprintf(out, WIFI_OBSERVER_AP_NAME_CHARS + 1U, "%.*s",
                 (int)WIFI_OBSERVER_AP_NAME_CHARS, name);
        return;
    }
    const size_t cycle = length + WIFI_OBSERVER_SCROLL_GAP_CHARS;
    const size_t phase = ((wifi_observer_now_ms_() - selection_ms) /
                          WIFI_OBSERVER_SCROLL_STEP_MS) %
                         cycle;
    for(size_t i = 0; i < WIFI_OBSERVER_AP_NAME_CHARS; ++i)
    {
        const size_t position = (phase + i) % cycle;
        out[i]                = position < length ? name[position] : ' ';
    }
    out[WIFI_OBSERVER_AP_NAME_CHARS] = '\0';
}
/** @brief Draw one page of observations with the current selection highlighted.
 * @param s Active UI session.
 * @param m Current observation model.
 */
static void wifi_observer_draw_list_(const observer_ui_t* s,
                                     const poom_observer_model_t* m)
{
    const uint8_t first =
        (s->selected / WIFI_OBSERVER_LIST_ROWS) * WIFI_OBSERVER_LIST_ROWS;
    for(uint8_t i = first;
        i < s->row_count && i < first + WIFI_OBSERVER_LIST_ROWS; ++i)
    {
        const row_t row = s->rows[i];
        char label[48];
        if(row.kind == ROW_AP)
        {
            const poom_observer_ap_t* a = &m->aps[row.index];
            wifi_observer_format_ap_name_(label,
                                          a->ssid[0] ? a->ssid : "HIDDEN",
                                          i == s->selected, s->selection_ms);
        }
        else if(row.kind == ROW_STATION)
        {
            wifi_observer_format_mac_(label, sizeof(label),
                                      m->stations[row.index].mac);
        }
        else if(row.kind == ROW_PROBE)
        {
            snprintf(label, sizeof(label), "%s x%lu",
                     m->probes[row.index].ssid[0] ? m->probes[row.index].ssid
                                                  : "WILDCARD",
                     (unsigned long)m->probes[row.index].count);
        }
        else
        {
            snprintf(label, sizeof(label), "%s",
                     poom_observer_activity_name(
                         (poom_observer_activity_kind_t)row.index));
        }
        const unsigned y = WIFI_OBSERVER_LIST_FIRST_Y +
                           (i - first) * WIFI_OBSERVER_LIST_ROW_HEIGHT;
        wifi_observer_draw_line_(y, label);
        if(row.kind == ROW_AP)
        {
            char rssi[10];
            snprintf(rssi, sizeof(rssi), "%ddBm", m->aps[row.index].rssi);
            poom_arduboy_set_cursor(84, y);
            (void)poom_arduboy_print(rssi);
        }
        if(i == s->selected)
        {
            poom_arduboy_fill_rect(0, (int16_t)(y - 1U), ARDUBOY_WIDTH, 9,
                                   INVERT);
        }
    }
}
/** @brief Draw the application's page selector using the standard list layout.
 * @param s Active UI session with the selected page.
 */
static void wifi_observer_draw_menu_(const observer_ui_t* s)
{
    const char* const* pages = s->recon ? s_recon_pages : s_guard_pages;
    const uint8_t count      = s->recon ? RECON_PAGE_COUNT : GUARD_PAGE_COUNT;
    const uint8_t first =
        (s->menu_selected / WIFI_OBSERVER_LIST_ROWS) * WIFI_OBSERVER_LIST_ROWS;
    wifi_observer_draw_line_(0, s->recon ? "WIFI RECON" : "WIFI GUARD");
    for(uint8_t i = first; i < count && i < first + WIFI_OBSERVER_LIST_ROWS;
        ++i)
    {
        const unsigned y = WIFI_OBSERVER_LIST_FIRST_Y +
                           (i - first) * WIFI_OBSERVER_LIST_ROW_HEIGHT;
        wifi_observer_draw_line_(y, pages[i]);
        if(i == s->menu_selected)
        {
            poom_arduboy_fill_rect(0, (int16_t)(y - 1U), ARDUBOY_WIDTH, 9,
                                   INVERT);
        }
    }
    if(first > 0U)
    {
        poom_arduboy_fill_triangle(124, 12, 120, 16, 127, 16, WHITE);
    }
    if(first + WIFI_OBSERVER_LIST_ROWS < count)
    {
        poom_arduboy_fill_triangle(120, 48, 127, 48, 124, 52, WHITE);
    }
}
/** @brief Render the active page, error, detail, and optional notice.
 * @param s Active UI session owned by the worker task.
 */
static void wifi_observer_draw_(observer_ui_t* s)
{
    char text[64];
    const char* footer_left  = NULL;
    const char* footer_right = "B:BACK";
    poom_arduboy_clear();
    poom_arduboy_set_text_size(1);
    if(s->error != ESP_OK)
    {
        wifi_observer_draw_line_(0, s->recon ? "WIFI RECON" : "WIFI GUARD");
        wifi_observer_draw_line_(19, "RADIO NOT READY");
        wifi_observer_draw_line_(28, esp_err_to_name(s->error));
        footer_left  = "A:RETRY";
        footer_right = "B:EXIT";
    }
    else
    {
        const poom_observer_model_t* m = poom_wifi_observer_model(s->observer);
        if(s->in_menu)
        {
            wifi_observer_draw_menu_(s);
            footer_left  = "A:SELECT";
            footer_right = "B:EXIT";
        }
        else if(s->details)
        {
            wifi_observer_draw_detail_(s, m);
            if(s->recon && s->detail.kind == ROW_AP)
            {
                footer_left = s->focused ? "A:HOP L:FH" : "A:LOCK L:FH";
            }
            else
            {
                footer_left = s->focused ? "A:HOP" : "A:LOCK";
            }
        }
        else
        {
            wifi_observer_draw_line_(0, s->recon ? s_recon_pages[s->page]
                                                 : s_guard_pages[s->page]);
            if(!s->page)
            {
                wifi_observer_draw_overview_(s, m);
            }
            else if(s->page ==
                    (s->recon ? RECON_DIAGNOSTICS : GUARD_DIAGNOSTICS))
            {
                snprintf(text, sizeof(text), "FRAMES %lu",
                         (unsigned long)m->frames);
                wifi_observer_draw_line_(14, text);
                snprintf(
                    text, sizeof(text), "RX DROPPED %lu",
                    (unsigned long)poom_wifi_observer_dropped(s->observer));
                wifi_observer_draw_line_(24, text);
                snprintf(text, sizeof(text), "FULL %lu/%lu/%lu",
                         (unsigned long)m->ap_overflow,
                         (unsigned long)m->station_overflow,
                         (unsigned long)m->probe_overflow);
                wifi_observer_draw_line_(34, text);
                snprintf(
                    text, sizeof(text), "TUNE ERRORS %lu",
                    (unsigned long)poom_wifi_observer_tune_errors(s->observer));
                wifi_observer_draw_line_(44, text);
            }
            else if(s->page == (s->recon ? RECON_SAVE : GUARD_SAVE))
            {
                wifi_observer_draw_line_(19, "SAVE SESSION TO SD");
                wifi_observer_draw_line_(34, s->recon ? "/wifi_recon/*.jsonl"
                                                      : "/wifi_guard/*.jsonl");
                footer_left = "A:SAVE";
            }
            else if(!s->row_count)
            {
                wifi_observer_draw_line_(24, m->frames ? "NO MATCHES"
                                                       : "WAITING FOR FRAMES");
            }
            else
            {
                wifi_observer_draw_list_(s, m);
                footer_left = "A:DETAIL";
            }
        }
    }
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, WIFI_OBSERVER_HEADER_HEIGHT,
                           INVERT);
    if((int32_t)(s->notice_until - wifi_observer_now_ms_()) > 0)
    {
        footer_left  = s->notice;
        footer_right = NULL;
    }
    if(footer_left != NULL)
    {
        poom_arduboy_set_cursor(0, WIFI_OBSERVER_FOOTER_Y);
        (void)poom_arduboy_print(footer_left);
    }
    if(footer_right != NULL)
    {
        poom_arduboy_set_cursor(WIFI_OBSERVER_FOOTER_RIGHT_X,
                                WIFI_OBSERVER_FOOTER_Y);
        (void)poom_arduboy_print(footer_right);
    }
    poom_arduboy_display();
}
/** @brief Run observation, input handling, rendering, and orderly session
 * teardown.
 * @param arg Session owned by this task until teardown completes.
 * @note Teardown retries until the radio owner reports a successful stop.
 */
static void wifi_observer_task_(void* arg)
{
    observer_ui_t* s      = arg;
    bool running          = true;
    bool hunt             = false;
    uint8_t hunt_bssid[6] = {0};
    uint8_t hunt_channel  = 0;
    char hunt_name[33]    = {0};
    s->error              = poom_wifi_observer_start(&s->observer);
    while(running)
    {
        portENTER_CRITICAL(&s_input_lock);
        const bool stop = s_stop_requested;
        portEXIT_CRITICAL(&s_input_lock);
        if(stop)
        {
            hunt = false;
            break;
        }
        if(s->observer)
        {
            poom_wifi_observer_poll(s->observer);
            wifi_observer_collect_rows_(s);
        }
        uint8_t button;
        if(xQueueReceive(s->buttons, &button,
                         pdMS_TO_TICKS(WIFI_OBSERVER_EVENT_WAIT_MS)) == pdTRUE)
        {
            if(button == BUTTON_B)
            {
                if(s->details)
                {
                    s->details      = false;
                    s->names        = false;
                    s->selection_ms = wifi_observer_now_ms_();
                }
                else if(!s->in_menu && s->error == ESP_OK)
                {
                    s->in_menu  = true;
                    s->selected = 0U;
                }
                else
                {
                    running = false;
                }
            }
            else if(s->error != ESP_OK)
            {
                if(button == BUTTON_A)
                {
                    s->error = poom_wifi_observer_stop(&s->observer);
                    if(s->error == ESP_OK)
                    {
                        s->error = poom_wifi_observer_start(&s->observer);
                    }
                }
            }
            else if(s->in_menu)
            {
                const uint8_t pages =
                    s->recon ? RECON_PAGE_COUNT : GUARD_PAGE_COUNT;
                if(button == BUTTON_UP || button == BUTTON_DOWN)
                {
                    s->menu_selected =
                        (s->menu_selected +
                         (button == BUTTON_UP ? pages - 1U : 1U)) %
                        pages;
                }
                else if(button == BUTTON_A)
                {
                    s->page         = s->menu_selected;
                    s->selected     = 0U;
                    s->in_menu      = false;
                    s->selection_ms = wifi_observer_now_ms_();
                }
            }
            else if(s->details)
            {
                if(button == BUTTON_A)
                {
                    const esp_err_t error = poom_wifi_observer_focus(
                        s->observer,
                        s->focused ? 0U : wifi_observer_detail_channel_(s));
                    if(error == ESP_OK)
                    {
                        s->focused = !s->focused;
                    }
                    else
                    {
                        wifi_observer_set_notice_(s, "CHANNEL REJECTED");
                    }
                }
                else if(button == BUTTON_RIGHT)
                {
                    wifi_observer_set_notice_(s, wifi_observer_save_report_(s)
                                                     ? "REPORT SAVED"
                                                     : "SD WRITE FAILED");
                }
                else if(button == BUTTON_LEFT && s->detail.kind == ROW_AP)
                {
                    const poom_observer_ap_t* a =
                        &poom_wifi_observer_model(s->observer)
                             ->aps[s->detail.index];
                    if(poom_wifi_observer_focus(s->observer, a->channel) !=
                       ESP_OK)
                    {
                        wifi_observer_set_notice_(s, "CHANNEL REJECTED");
                    }
                    else
                    {
                        memcpy(hunt_bssid, a->bssid, 6U);
                        memcpy(hunt_name, a->ssid, sizeof(hunt_name));
                        hunt_channel = a->channel;
                        hunt         = true;
                        running      = false;
                    }
                }
                else if(!s->recon &&
                        (button == BUTTON_UP || button == BUTTON_DOWN))
                {
                    s->names = !s->names;
                }
            }
            else if(button == BUTTON_UP || button == BUTTON_DOWN)
            {
                if(s->row_count)
                {
                    s->selected =
                        (s->selected +
                         (button == BUTTON_UP ? s->row_count - 1U : 1U)) %
                        s->row_count;
                    s->selection_ms = wifi_observer_now_ms_();
                }
            }
            else if(button == BUTTON_A)
            {
                if(s->page == (s->recon ? RECON_SAVE : GUARD_SAVE))
                {
                    wifi_observer_set_notice_(s, wifi_observer_save_report_(s)
                                                     ? "REPORT SAVED"
                                                     : "SD WRITE FAILED");
                }
                else if(s->row_count)
                {
                    s->detail  = s->rows[s->selected];
                    s->details = true;
                }
            }
        }
        if(running)
        {
            wifi_observer_collect_rows_(s);
            wifi_observer_draw_(s);
        }
    }
    esp_err_t stop_error;
    while((stop_error = poom_wifi_observer_stop(&s->observer)) != ESP_OK)
    {
        poom_arduboy_clear();
        wifi_observer_draw_line_(0, "RADIO STOP FAILED");
        wifi_observer_draw_line_(19, esp_err_to_name(stop_error));
        wifi_observer_draw_line_(37, "RETRYING TEARDOWN");
        poom_arduboy_display();
        vTaskDelay(pdMS_TO_TICKS(WIFI_OBSERVER_TEARDOWN_RETRY_MS));
    }
    portENTER_CRITICAL(&s_input_lock);
    s_input_queue = NULL;
    portEXIT_CRITICAL(&s_input_lock);
    if(s->subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", wifi_observer_button_cb_,
                                       (void*)s_user);
    }
    vQueueDelete(s->buttons);
    portENTER_CRITICAL(&s_input_lock);
    s_ui = NULL;
    if(s_stop_requested)
    {
        hunt = false;
    }
    portEXIT_CRITICAL(&s_input_lock);
    free(s);
    if(hunt)
    {
        app_fox_hunt_wifi_ap(hunt_bssid, hunt_channel, hunt_name);
    }
    else
    {
        wifi_observer_resume_menu_();
    }
    vTaskDelete(NULL);
}
/** @brief Allocate and start a Guard or Recon UI session.
 * @param recon True selects Recon; false selects Guard.
 */
static void wifi_observer_show_(bool recon)
{
    if(menu_wifi_observer_is_active())
    {
        return;
    }
    observer_ui_t* s = calloc(1, sizeof(*s));
    if(!s)
    {
        wifi_observer_resume_menu_();
        return;
    }
    portENTER_CRITICAL(&s_input_lock);
    s_ui             = s;
    s_stop_requested = false;
    portEXIT_CRITICAL(&s_input_lock);
    s->recon   = recon;
    s->in_menu = true;
    s->buttons = xQueueCreate(WIFI_OBSERVER_QUEUE_LENGTH, sizeof(uint8_t));
    if(s->buttons)
    {
        portENTER_CRITICAL(&s_input_lock);
        s_input_queue = s->buttons;
        portEXIT_CRITICAL(&s_input_lock);
        s->subscribed = poom_sbus_subscribe_cb(
            "input/button", wifi_observer_button_cb_, (void*)s_user);
        if(s->subscribed &&
           xTaskCreate(wifi_observer_task_, "wifi_observer_ui",
                       WIFI_OBSERVER_TASK_STACK, s, WIFI_OBSERVER_TASK_PRIORITY,
                       NULL) == pdPASS)
        {
            return;
        }
    }
    portENTER_CRITICAL(&s_input_lock);
    s_input_queue = NULL;
    portEXIT_CRITICAL(&s_input_lock);
    if(s->subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", wifi_observer_button_cb_,
                                       (void*)s_user);
    }
    if(s->buttons)
    {
        vQueueDelete(s->buttons);
    }
    free(s);
    portENTER_CRITICAL(&s_input_lock);
    s_ui = NULL;
    portEXIT_CRITICAL(&s_input_lock);
    wifi_observer_resume_menu_();
}
/** @brief Open the passive Wi-Fi Guard session. */
void menu_wifi_guard_show(void)
{
    wifi_observer_show_(false);
}
/** @brief Open the passive Wi-Fi Recon session. */
void menu_wifi_recon_show(void)
{
    wifi_observer_show_(true);
}
