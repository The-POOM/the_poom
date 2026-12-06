// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee.c
 * @brief Reconnaissance runtime and shared IEEE 802.15.4 radio integration.
 *
 * Owns the receive queue, session inventory, channel statistics and capture
 * lifecycle; also connects ACK experiments and the association worker.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "poom_pcap_manager.h"
#include "poom_scanner_core.h"
#include "poom_scanner_core_ieee802154_isr.h"
#include "poom_zigbee_ack.h"
#include "poom_zigbee_join_internal.h"
#include "poom_zigbee_keys.h"
#include "poom_zigbee_lab.h"
#include "poom_zigbee_nodes.h"
#include "poom_zigbee_parser.h"
#include "poom_zigbee_passive_join.h"
#include "poom_zigbee_ping.h"
#include "poom_zigbee_protocol.h"
#include "poom_zigbee_security.h"
#include "poom_zigbee_sniffer.h"

#if defined(CONFIG_IDF_TARGET_ESP32C5) || defined(CONFIG_IDF_TARGET_ESP32C6)
#define ZB_MAX_NODES 48U
#define ZB_QUEUE_LEN 8U
#define ZB_MAX_CONSECUTIVE_FRAMES 8U
#define ZB_FRAME_MAX ZB_CCM_AAD_BUFFER_LENGTH
/* RX SFD timestamps include frame airtime, not only ACK turnaround time. */
#define ZB_ACK_OBSERVATION_WINDOW_US 10000U
/* Limit task-context test traffic and the time the capture worker spends in TX. */
#define ZB_ACK_TEST_INTERVAL_MS 250U
#define ZB_CHANNEL_COUNT (POOM_ZIGBEE_CHANNEL_MAX - POOM_ZIGBEE_CHANNEL_MIN + 1U)
#define ZB_MAC_BROADCAST_ADDRESS 0xffffU
#define ZB_NWK_BROADCAST_MIN 0xfff8U
typedef struct
{
    poom_zigbee_node_t nodes[ZB_MAX_NODES];
    poom_zigbee_channel_stats_t channels[ZB_CHANNEL_COUNT];
    poom_zigbee_replay_frame_t replay_frame;
    poom_zigbee_passive_join_tracker_t passive_joins;
} zb_inventory_t;
typedef struct
{
    uint8_t len, channel, lqi;
    int8_t rssi;
    bool timestamp_valid;
    uint32_t timestamp_us;
    uint8_t data[ZB_FRAME_MAX];
} zb_frame_t;
typedef struct
{
    poom_zigbee_node_t* nodes;
    poom_zigbee_channel_stats_t* channels;
    QueueHandle_t queue;
    TaskHandle_t task;
    portMUX_TYPE lock;
    volatile bool running;
    volatile bool capturing;
    bool task_external;
    volatile uint32_t packets, drops;
    poom_zb_ack_monitor_t ack_monitor;
    poom_zigbee_ack_test_status_t ack_test;
    uint32_t ack_test_last_ms;
    bool ack_test_has_sent;
    bool ack_test_starting;
    uint32_t ack_test_generation;
    bool replay_armed;
    bool replay_ready;
    uint16_t replay_pan;
    uint16_t replay_source;
    poom_zigbee_replay_frame_t* replay_frame;
    poom_zigbee_passive_join_tracker_t* passive_joins;
    poom_zigbee_frame_observer_t observer;
    void* observer_context;
    bool observer_include_broadcast;
} zb_ctx_t;
static zb_ctx_t s_zb = {.lock = portMUX_INITIALIZER_UNLOCKED};
/** @return Monotonic milliseconds truncated to 32 bits; wraps approximately every 49 days. */
static uint32_t now_ms_(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/** Process one candidate in task context, with bounded transmit frequency.
 * @param frame Parsed MAC header.
 * @param channel Reception channel.
 */
static void zb_ack_test_observe_(const poom_zb_frame_info_t* frame, uint8_t channel)
{
    uint32_t now = now_ms_();
    bool transmit = false;
    portENTER_CRITICAL(&s_zb.lock);
    poom_zigbee_ack_test_status_t* status = &s_zb.ack_test;
    if(s_zb.running && status->active && channel == status->channel &&
       poom_zb_ack_test_matches(frame, status->pan_id, status->target))
    {
        if(status->matched != UINT32_MAX)
            status->matched++;
        if(s_zb.ack_test_has_sent &&
           now - s_zb.ack_test_last_ms < ZB_ACK_TEST_INTERVAL_MS)
        {
            if(status->limited != UINT32_MAX)
                status->limited++;
        }
        else
        {
            status->in_flight = true;
            s_zb.ack_test_has_sent = true;
            s_zb.ack_test_last_ms = now;
            transmit = true;
        }
    }
    portEXIT_CRITICAL(&s_zb.lock);
    if(!transmit)
        return;
    esp_err_t result = poom_zigbee_recon_send_ack(frame->mac_sequence);
    portENTER_CRITICAL(&s_zb.lock);
    uint32_t* count = result == ESP_OK ? &s_zb.ack_test.sent : &s_zb.ack_test.failed;
    if(*count != UINT32_MAX)
        ++*count;
    s_zb.ack_test.in_flight = false;
    portEXIT_CRITICAL(&s_zb.lock);
}

/**
 * Process one queued frame in task context: feed capture and observers, then
 * update ACK statistics and the node inventory when parsing succeeds.
 * @param f Non-null frame and reception metadata copied from the ISR queue.
 */
static void zb_update_(const zb_frame_t* f)
{
    if(f->len < 3U || s_zb.nodes == NULL)
        return;
    if(s_zb.capturing)
        (void)poom_pcap_manager_write_packet(f->data, f->len,
                                             POOM_PCAP_CAPTURE_IEEE802154);
    poom_zigbee_join_observe_(f->data, f->len);
    poom_zigbee_ping_observe(f->data, f->len);
    bool key_observed = poom_zigbee_keys_observe_frame(f->data, f->len);
    poom_zb_frame_info_t parsed = {0};
    if(!poom_zigbee_parse_frame(f->data, f->len, &parsed))
        return;
    bool broadcast = (parsed.has_dst_short && parsed.dst_short == ZB_MAC_BROADCAST_ADDRESS) ||
                     (parsed.is_zigbee && parsed.nwk_dst >= ZB_NWK_BROADCAST_MIN);
    portENTER_CRITICAL(&s_zb.lock);
    poom_zigbee_frame_observer_t observer = s_zb.observer;
    void* observer_context = s_zb.observer_context;
    bool include_broadcast = s_zb.observer_include_broadcast;
    portEXIT_CRITICAL(&s_zb.lock);
    if(observer && (include_broadcast || !broadcast))
        observer(&parsed, f->channel, f->rssi, observer_context);
    uint32_t observed_ms = now_ms_();
    portENTER_CRITICAL(&s_zb.lock);
    poom_zigbee_passive_join_observe(s_zb.passive_joins, &parsed, f->data,
                                     f->len, observed_ms, key_observed);
    portEXIT_CRITICAL(&s_zb.lock);
    if(parsed.type == POOM_ZB_FRAME_DATA && parsed.is_zigbee &&
       parsed.has_src_short &&
       f->len <= POOM_ZIGBEE_REPLAY_FRAME_MAX)
    {
        portENTER_CRITICAL(&s_zb.lock);
        if(s_zb.replay_armed && s_zb.replay_frame &&
           parsed.pan_id == s_zb.replay_pan &&
           parsed.src_short == s_zb.replay_source)
        {
            poom_zigbee_replay_frame_t* frame = s_zb.replay_frame;
            memset(frame, 0, sizeof(*frame));
            frame->pan_id = parsed.pan_id;
            frame->source = parsed.src_short;
            frame->destination = parsed.dst_short;
            frame->has_destination = parsed.has_dst_short;
            frame->channel = f->channel;
            frame->sequence = parsed.mac_sequence;
            frame->length = f->len;
            frame->rssi = f->rssi;
            frame->lqi = f->lqi;
            memcpy(frame->data, f->data, f->len);
            s_zb.replay_ready = true;
            s_zb.replay_armed = false;
        }
        portEXIT_CRITICAL(&s_zb.lock);
    }
    zb_ack_test_observe_(&parsed, f->channel);
    if(f->channel >= POOM_ZIGBEE_CHANNEL_MIN &&
       f->channel <= POOM_ZIGBEE_CHANNEL_MAX)
    {
        portENTER_CRITICAL(&s_zb.lock);
        poom_zigbee_channel_stats_t* stats =
            &s_zb.channels[f->channel - POOM_ZIGBEE_CHANNEL_MIN];
        if(stats->frames != UINT32_MAX)
            stats->frames++;
        if(parsed.is_zigbee && stats->zigbee != UINT32_MAX)
            stats->zigbee++;
        if(parsed.is_lowpan_candidate && stats->lowpan_candidate != UINT32_MAX)
            stats->lowpan_candidate++;
        if(parsed.is_zigbee && !parsed.security_enabled &&
           stats->nwk_unsecured != UINT32_MAX)
            stats->nwk_unsecured++;
        stats->last_rssi = f->rssi;
        portEXIT_CRITICAL(&s_zb.lock);
    }
    if(parsed.type == POOM_ZB_FRAME_ACK || parsed.ack_requested)
    {
        portENTER_CRITICAL(&s_zb.lock);
        poom_zb_ack_observe(&s_zb.ack_monitor, parsed.type == POOM_ZB_FRAME_ACK,
                            parsed.ack_requested, parsed.mac_sequence,
                            f->channel, f->timestamp_us,
                            f->timestamp_valid ? ZB_ACK_OBSERVATION_WINDOW_US
                                               : 0U);
        portEXIT_CRITICAL(&s_zb.lock);
    }
    portENTER_CRITICAL(&s_zb.lock);
    poom_zigbee_nodes_observe_data_request(&parsed, now_ms_());
    portEXIT_CRITICAL(&s_zb.lock);
    uint16_t pan = parsed.pan_id;
    uint16_t src = parsed.has_src_short ? parsed.src_short : 0xffffU;
    uint64_t ext = parsed.src_eui64;
    bool has_ext = parsed.has_src_eui64;
    if(src == 0xffffU && !has_ext)
        return;
    portENTER_CRITICAL(&s_zb.lock);
    poom_zigbee_nodes_observe(&parsed, f->rssi, f->lqi, f->channel,
                              (uint32_t)(esp_timer_get_time() / 1000));
    size_t slot = ZB_MAX_NODES;
    for(size_t i = 0; i < ZB_MAX_NODES; i++)
    {
        if(s_zb.nodes[i].frames != 0U && s_zb.nodes[i].pan_id == pan &&
           ((src != 0xffffU && s_zb.nodes[i].short_addr == src) ||
            (has_ext && s_zb.nodes[i].has_eui64 && s_zb.nodes[i].eui64 == ext)))
        {
            slot = i;
            break;
        }
        if(slot == ZB_MAX_NODES && s_zb.nodes[i].frames == 0U)
            slot = i;
    }
    if(slot < ZB_MAX_NODES)
    {
        poom_zigbee_node_t* n = &s_zb.nodes[slot];
        if(n->frames == 0U)
        {
            n->pan_id     = pan;
            n->short_addr = src;
        }
        if(has_ext)
        {
            n->eui64     = ext;
            n->has_eui64 = true;
        }
        if(parsed.has_extended_pan_id)
        {
            n->extended_pan_id     = parsed.extended_pan_id;
            n->has_extended_pan_id = true;
        }
        if(parsed.type == POOM_ZB_FRAME_BEACON)
        {
            n->association_open = parsed.association_permit;
            n->beacon_observed = true;
            n->last_beacon_ms = now_ms_();
            n->last_beacon_channel = f->channel;
        }
        if(parsed.security_enabled)
            n->security_enabled = true;
        if(parsed.is_zigbee)
            n->observed_protocols |= POOM_ZIGBEE_PROTOCOL_ZIGBEE;
        if(parsed.is_lowpan_candidate)
            n->observed_protocols |= POOM_ZIGBEE_PROTOCOL_LOWPAN_CANDIDATE;
        n->rssi    = f->rssi;
        n->lqi     = f->lqi;
        n->channel = f->channel;
        n->frames++;
        n->last_seen_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if(parsed.type == POOM_ZB_FRAME_BEACON)
            n->role = POOM_ZIGBEE_NODE_COORDINATOR;
        else if(n->role == POOM_ZIGBEE_NODE_UNKNOWN)
            n->role = POOM_ZIGBEE_NODE_DEVICE;
    }
    portEXIT_CRITICAL(&s_zb.lock);
}
/**
 * Drain received frames and advance join and ping state machines until stopped.
 * Suspends itself on exit so the owner can delete the task and its stack.
 * @param arg Unused FreeRTOS task argument.
 */
static void zb_task_(void* arg)
{
    (void)arg;
    zb_frame_t f;
    unsigned consecutive_frames = 0U;
    while(s_zb.running)
    {
        if(xQueueReceive(s_zb.queue, &f, pdMS_TO_TICKS(150)) == pdTRUE)
        {
            zb_update_(&f);
            ++consecutive_frames;
        }
        else
            consecutive_frames = 0U;
        poom_zigbee_join_update_();
        poom_zigbee_ping_update();
        /* A permanently nonempty queue must not starve lower-priority tasks. */
        if(consecutive_frames >= ZB_MAX_CONSECUTIVE_FRAMES)
        {
            consecutive_frames = 0U;
            vTaskDelay(1U);
        }
    }
    // The owner deletes the suspended task and its stack after it stops.
    vTaskSuspend(NULL);
}
/**
 * Copy an IEEE 802.15.4 receive frame into the task queue from interrupt context.
 * Increments the packet or drop count according to the queue result.
 * @param frame Driver frame with length in its first byte; may be NULL.
 * @param info Reception metadata, or NULL when unavailable.
 * @param woken FreeRTOS ISR wake flag; required for queue submission.
 * @param user Unused scanner callback context.
 */
static void IRAM_ATTR zb_isr_(uint8_t* frame,
                              esp_ieee802154_frame_info_t* info,
                              BaseType_t* woken,
                              void* user)
{
    (void)user;
    if(!s_zb.running || frame == NULL || s_zb.queue == NULL || woken == NULL)
        return;
    uint8_t raw = frame[0];
    if(raw < 2U)
        return;
    zb_frame_t f = {0};
    f.len        = (uint8_t)(raw - 2U);
    if(f.len > ZB_FRAME_MAX)
        f.len = ZB_FRAME_MAX;
    f.channel         = info ? info->channel : 0U;
    f.rssi            = info ? info->rssi : (int8_t)frame[raw - 1U];
    f.lqi             = info ? info->lqi : 0U;
    f.timestamp_valid = info != NULL;
    f.timestamp_us    = info ? (uint32_t)info->timestamp : 0U;
    memcpy(f.data, frame + 1, f.len);
    if(xQueueSendFromISR(s_zb.queue, &f, woken) != pdTRUE)
        s_zb.drops++;
    else
        s_zb.packets++;
}
esp_err_t poom_zigbee_recon_start(uint32_t hop_ms)
{
    if(s_zb.running)
        return ESP_ERR_INVALID_STATE;
    esp_err_t key_err = poom_zigbee_keys_init();
    if(key_err != ESP_OK)
        return key_err;
    zb_inventory_t* inventory = heap_caps_calloc(1U, sizeof(*inventory),
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!inventory)
        return ESP_ERR_NO_MEM;
    s_zb.nodes = inventory->nodes;
    s_zb.channels = inventory->channels;
    esp_err_t nodes_err = poom_zigbee_nodes_init();
    if(nodes_err != ESP_OK)
    {
        free(s_zb.nodes);
        s_zb.nodes = NULL;
        s_zb.channels = NULL;
        return nodes_err;
    }
    s_zb.queue = xQueueCreate(ZB_QUEUE_LEN, sizeof(zb_frame_t));
    if(!s_zb.queue)
    {
        free(s_zb.nodes);
        s_zb.nodes = NULL;
        s_zb.channels = NULL;
        return ESP_ERR_NO_MEM;
    }
    esp_err_t ret = poom_scanner_core_start_ieee802154(hop_ms ? hop_ms : 220U);
    if(ret != ESP_OK)
    {
        vQueueDelete(s_zb.queue);
        free(s_zb.nodes);
        s_zb.queue = NULL;
        s_zb.nodes = NULL;
        s_zb.channels = NULL;
        return ret;
    }
    s_zb.packets = s_zb.drops = 0U;
    s_zb.replay_frame = &inventory->replay_frame;
    s_zb.passive_joins = &inventory->passive_joins;
    s_zb.replay_armed = false;
    s_zb.replay_ready = false;
    memset(&s_zb.ack_test, 0, sizeof(s_zb.ack_test));
    s_zb.ack_test_has_sent = false;
    poom_zb_ack_reset(&s_zb.ack_monitor);
    poom_zigbee_join_reset_();
    poom_zigbee_ping_reset();
    poom_zigbee_keys_reset_observations();
    portENTER_CRITICAL(&s_zb.lock);
    poom_zigbee_nodes_reset();
    portEXIT_CRITICAL(&s_zb.lock);
    poom_zigbee_keys_load_defaults();
    s_zb.running = true;
    ret = poom_scanner_core_ieee802154_register_isr_consumer(zb_isr_, NULL);
    if(ret != ESP_OK)
    {
        s_zb.running = false;
        poom_scanner_core_stop();
        vQueueDelete(s_zb.queue);
        free(s_zb.nodes);
        s_zb.queue = NULL;
        s_zb.nodes = NULL;
        s_zb.channels = NULL;
        s_zb.replay_frame = NULL;
        s_zb.passive_joins = NULL;
        return ret;
    }
    BaseType_t created = pdFAIL;
    s_zb.task_external = false;
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM && CONFIG_SPIRAM
    s_zb.task_external = true;
    created =
        xTaskCreateWithCaps(zb_task_, "zb_recon", 6144U, NULL, 5U, &s_zb.task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(created != pdPASS)
        s_zb.task_external = false;
#endif
    if(created != pdPASS)
        created =
            xTaskCreate(zb_task_, "zb_recon", 6144U, NULL, 5U, &s_zb.task);
    if(created != pdPASS)
    {
        poom_zigbee_recon_stop();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
void poom_zigbee_recon_stop(void)
{
    if(!s_zb.running)
        return;
    s_zb.running = false;
    poom_zigbee_ack_test_stop();
    poom_zigbee_ping_reset();
    poom_scanner_core_ieee802154_unregister_isr_consumer(zb_isr_);
    poom_scanner_core_stop();
    if(s_zb.task)
    {
        while(eTaskGetState(s_zb.task) != eSuspended)
            vTaskDelay(pdMS_TO_TICKS(10));
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM && CONFIG_SPIRAM
        if(s_zb.task_external)
            vTaskDeleteWithCaps(s_zb.task);
        else
#endif
            vTaskDelete(s_zb.task);
        s_zb.task = NULL;
    }
    (void)poom_zigbee_recon_capture_stop();
    if(s_zb.queue)
    {
        vQueueDelete(s_zb.queue);
        s_zb.queue = NULL;
    }
    portENTER_CRITICAL(&s_zb.lock);
    poom_zigbee_node_t* nodes = s_zb.nodes;
    s_zb.nodes                = NULL;
    s_zb.channels             = NULL;
    s_zb.replay_armed = false;
    s_zb.replay_ready = false;
    s_zb.replay_frame = NULL;
    s_zb.passive_joins = NULL;
    portEXIT_CRITICAL(&s_zb.lock);
    free(nodes);
}
esp_err_t poom_zigbee_recon_capture_start(void)
{
    if(!s_zb.running || s_zb.capturing || poom_pcap_manager_is_active())
        return ESP_ERR_INVALID_STATE;
    esp_err_t e = poom_pcap_manager_init(NULL);
    if(e == ESP_OK)
        e = poom_pcap_manager_start_file("zigbee", "/pcaps",
                                         POOM_PCAP_CAPTURE_IEEE802154, false);
    if(e == ESP_OK)
        s_zb.capturing = true;
    return e;
}
esp_err_t poom_zigbee_recon_send_frame(const uint8_t* frame, size_t length)
{
    if(!frame || length == 0U || length > ZB_FRAME_MAX)
        return ESP_ERR_INVALID_ARG;
    if(!s_zb.running)
        return ESP_ERR_INVALID_STATE;
    return poom_scanner_core_ieee802154_transmit(frame, length);
}
esp_err_t poom_zigbee_recon_replay_arm(uint16_t pan_id, uint16_t source)
{
    if(pan_id == ZB_PAN_ID_BROADCAST ||
       source >= ZB_SHORT_ADDRESS_RESERVED_FIRST)
        return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&s_zb.lock);
    if(!s_zb.running || !s_zb.replay_frame)
    {
        portEXIT_CRITICAL(&s_zb.lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_zb.replay_pan = pan_id;
    s_zb.replay_source = source;
    s_zb.replay_ready = false;
    s_zb.replay_armed = true;
    memset(s_zb.replay_frame, 0, sizeof(*s_zb.replay_frame));
    portEXIT_CRITICAL(&s_zb.lock);
    return ESP_OK;
}
void poom_zigbee_recon_replay_disarm(void)
{
    portENTER_CRITICAL(&s_zb.lock);
    s_zb.replay_armed = false;
    portEXIT_CRITICAL(&s_zb.lock);
}
bool poom_zigbee_recon_replay_snapshot(poom_zigbee_replay_frame_t* out,
                                       bool* armed)
{
    portENTER_CRITICAL(&s_zb.lock);
    if(armed)
        *armed = s_zb.replay_armed;
    bool ready = s_zb.replay_ready;
    if(out && ready && s_zb.replay_frame)
        *out = *s_zb.replay_frame;
    portEXIT_CRITICAL(&s_zb.lock);
    return ready;
}
esp_err_t poom_zigbee_recon_send_ack(uint8_t sequence)
{
    const uint8_t frame[ZB_MAC_MIN_HEADER_LENGTH] = {
        ZB_MAC_FRAME_ACK, 0U, sequence};
    return poom_zigbee_recon_send_frame(frame, sizeof(frame));
}
esp_err_t poom_zigbee_ack_test_start(uint16_t pan_id, uint16_t target,
                                     uint8_t channel)
{
    if(pan_id == ZB_PAN_ID_BROADCAST || target >= ZB_SHORT_ADDRESS_RESERVED_FIRST ||
       channel < POOM_ZIGBEE_CHANNEL_MIN || channel > POOM_ZIGBEE_CHANNEL_MAX)
        return ESP_ERR_INVALID_ARG;
    poom_zigbee_join_status_t join;
    poom_zigbee_join_get_status(&join);
    if(!s_zb.running || join.phase == POOM_ZIGBEE_JOIN_WAIT ||
       join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED || poom_zigbee_ping_is_busy())
        return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_zb.lock);
    bool busy = s_zb.ack_test.active || s_zb.ack_test.in_flight ||
                s_zb.ack_test_starting;
    uint32_t generation = s_zb.ack_test_generation;
    if(!busy)
        s_zb.ack_test_starting = true;
    portEXIT_CRITICAL(&s_zb.lock);
    if(busy)
        return ESP_ERR_INVALID_STATE;
    esp_err_t result = poom_zigbee_recon_set_channel(channel);
    portENTER_CRITICAL(&s_zb.lock);
    s_zb.ack_test_starting = false;
    if(result == ESP_OK && s_zb.running && generation == s_zb.ack_test_generation)
    {
        s_zb.ack_test = (poom_zigbee_ack_test_status_t){
            .active = true, .pan_id = pan_id, .target = target, .channel = channel};
        s_zb.ack_test_has_sent = false;
    }
    else if(result == ESP_OK)
        result = ESP_ERR_INVALID_STATE;
    portEXIT_CRITICAL(&s_zb.lock);
    return result;
}
void poom_zigbee_ack_test_stop(void)
{
    portENTER_CRITICAL(&s_zb.lock);
    s_zb.ack_test.active = false;
    s_zb.ack_test_generation++;
    portEXIT_CRITICAL(&s_zb.lock);
}
void poom_zigbee_ack_test_get_status(poom_zigbee_ack_test_status_t* status)
{
    if(!status)
        return;
    portENTER_CRITICAL(&s_zb.lock);
    *status = s_zb.ack_test;
    portEXIT_CRITICAL(&s_zb.lock);
}
esp_err_t poom_zigbee_ack_hardware_start(uint16_t pan_id, uint16_t target,
                                         uint8_t channel)
{
    if(pan_id == ZB_PAN_ID_BROADCAST || target >= ZB_SHORT_ADDRESS_RESERVED_FIRST ||
       channel < POOM_ZIGBEE_CHANNEL_MIN || channel > POOM_ZIGBEE_CHANNEL_MAX)
        return ESP_ERR_INVALID_ARG;
    poom_zigbee_join_status_t join;
    poom_zigbee_join_get_status(&join);
    poom_zigbee_ack_test_status_t test;
    poom_zigbee_ack_test_get_status(&test);
    if(!s_zb.running || join.phase == POOM_ZIGBEE_JOIN_WAIT ||
       join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED || poom_zigbee_ping_is_busy() ||
       test.active || test.in_flight)
        return ESP_ERR_INVALID_STATE;
    esp_err_t result = poom_zigbee_recon_set_channel(channel);
    if(result == ESP_OK)
        result = poom_scanner_core_ieee802154_auto_ack_start(pan_id, target);
    return result;
}
esp_err_t poom_zigbee_ack_hardware_stop(void)
{
    return poom_scanner_core_ieee802154_auto_ack_stop();
}
esp_err_t poom_zigbee_recon_set_identity(const uint8_t* address)
{
    if(!s_zb.running)
        return ESP_ERR_INVALID_STATE;
    if(address)
    {
        poom_zigbee_join_status_t join;
        poom_zigbee_join_get_status(&join);
        if(join.phase == POOM_ZIGBEE_JOIN_WAIT ||
           join.phase == POOM_ZIGBEE_JOIN_ASSOCIATED ||
           poom_zigbee_ping_is_busy())
            return ESP_ERR_INVALID_STATE;
    }
    return poom_scanner_core_ieee802154_set_identity(address);
}
esp_err_t poom_zigbee_recon_capture_stop(void)
{
    if(!s_zb.capturing)
        return ESP_OK;
    s_zb.capturing = false;
    return poom_pcap_manager_close();
}
esp_err_t poom_zigbee_recon_request_beacons(void)
{
    static uint8_t sequence;
    uint8_t frame[] = {(uint8_t)ZB_MAC_BEACON_REQUEST_FCF,
                       (uint8_t)(ZB_MAC_BEACON_REQUEST_FCF >> 8),
                       0U,
                       (uint8_t)ZB_PAN_ID_BROADCAST,
                       (uint8_t)(ZB_PAN_ID_BROADCAST >> 8),
                       (uint8_t)ZB_SHORT_ADDRESS_BROADCAST,
                       (uint8_t)(ZB_SHORT_ADDRESS_BROADCAST >> 8),
                       0x07U};
    if(!s_zb.running)
        return ESP_ERR_INVALID_STATE;
    frame[2] = sequence++;
    return poom_scanner_core_ieee802154_transmit(frame, sizeof(frame));
}
esp_err_t poom_zigbee_recon_set_channel(uint8_t channel)
{
    return poom_scanner_core_ieee802154_set_channel(channel);
}
esp_err_t poom_zigbee_recon_import_node(const poom_zigbee_node_t* node)
{
    if(!node || !node->frames ||
       !memchr(node->label, '\0', sizeof(node->label)) ||
       (node->observed_protocols & ~(POOM_ZIGBEE_PROTOCOL_ZIGBEE |
                                     POOM_ZIGBEE_PROTOCOL_LOWPAN_CANDIDATE)) !=
           0U)
        return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&s_zb.lock);
    if(!s_zb.nodes)
    {
        portEXIT_CRITICAL(&s_zb.lock);
        return ESP_ERR_INVALID_STATE;
    }
    for(size_t i = 0; i < ZB_MAX_NODES; i++)
    {
        if(!s_zb.nodes[i].frames ||
           (s_zb.nodes[i].pan_id == node->pan_id &&
            ((node->has_eui64 && s_zb.nodes[i].has_eui64 &&
              node->eui64 == s_zb.nodes[i].eui64) ||
             (node->short_addr != 0xffff &&
              node->short_addr == s_zb.nodes[i].short_addr))))
        {
            s_zb.nodes[i] = *node;
            /* A loaded record cannot prove that a beacon was seen now. */
            s_zb.nodes[i].beacon_observed = false;
            s_zb.nodes[i].last_beacon_ms = 0U;
            s_zb.nodes[i].last_beacon_channel = 0U;
            portEXIT_CRITICAL(&s_zb.lock);
            return ESP_OK;
        }
    }
    portEXIT_CRITICAL(&s_zb.lock);
    return ESP_ERR_NO_MEM;
}

esp_err_t poom_zigbee_recon_set_node_label(const poom_zigbee_node_t* node,
                                           const char* label)
{
    if(!node || !label)
        return ESP_ERR_INVALID_ARG;
    size_t length = strlen(label);
    if(length >= POOM_ZIGBEE_NODE_LABEL_SIZE)
        return ESP_ERR_INVALID_SIZE;
    portENTER_CRITICAL(&s_zb.lock);
    if(!s_zb.nodes)
    {
        portEXIT_CRITICAL(&s_zb.lock);
        return ESP_ERR_INVALID_STATE;
    }
    for(size_t i = 0; i < ZB_MAX_NODES; i++)
    {
        poom_zigbee_node_t* current = &s_zb.nodes[i];
        if(current->frames && current->pan_id == node->pan_id &&
           ((node->has_eui64 && current->has_eui64 &&
             node->eui64 == current->eui64) ||
            (node->short_addr < ZB_SHORT_ADDRESS_RESERVED_FIRST &&
             node->short_addr == current->short_addr)))
        {
            memcpy(current->label, label, length + 1U);
            portEXIT_CRITICAL(&s_zb.lock);
            return ESP_OK;
        }
    }
    portEXIT_CRITICAL(&s_zb.lock);
    return ESP_ERR_NOT_FOUND;
}

esp_err_t poom_zigbee_sniffer_set_frame_observer(poom_zigbee_frame_observer_t observer,
                                                void* context, bool include_broadcast)
{
    portENTER_CRITICAL(&s_zb.lock);
    s_zb.observer = observer;
    s_zb.observer_context = context;
    s_zb.observer_include_broadcast = include_broadcast;
    portEXIT_CRITICAL(&s_zb.lock);
    return ESP_OK;
}
bool poom_zigbee_recon_is_running(void)
{
    return s_zb.running;
}
size_t poom_zigbee_recon_node_count(void)
{
    size_t n = 0;
    portENTER_CRITICAL(&s_zb.lock);
    if(s_zb.nodes)
        for(size_t i = 0; i < ZB_MAX_NODES; i++)
            if(s_zb.nodes[i].frames)
                n++;
    portEXIT_CRITICAL(&s_zb.lock);
    return n;
}
size_t poom_zigbee_recon_copy_passive_joins(poom_zigbee_passive_join_t* out, size_t cap)
{
    if(!out || !cap)
        return 0;
    size_t n = 0;
    uint32_t now = now_ms_();
    portENTER_CRITICAL(&s_zb.lock);
    if(s_zb.passive_joins)
    {
        poom_zigbee_passive_join_expire(s_zb.passive_joins, now);
        for(size_t i = 0; i < POOM_ZIGBEE_PASSIVE_JOIN_CAPACITY && n < cap; ++i)
            if(s_zb.passive_joins->entries[i].active)
                out[n++] = s_zb.passive_joins->entries[i];
    }
    portEXIT_CRITICAL(&s_zb.lock);
    return n;
}
size_t poom_zigbee_recon_copy_nodes(poom_zigbee_node_t* out, size_t cap)
{
    if(!out || !cap)
        return 0;
    size_t n = 0;
    portENTER_CRITICAL(&s_zb.lock);
    if(s_zb.nodes)
        for(size_t i = 0; i < ZB_MAX_NODES && n < cap; i++)
            if(s_zb.nodes[i].frames)
                out[n++] = s_zb.nodes[i];
    portEXIT_CRITICAL(&s_zb.lock);
    return n;
}
bool poom_zigbee_recon_find_eui64(uint16_t pan_id, uint16_t address,
                                   uint64_t* eui64)
{
    if(!eui64)
        return false;
    bool found = false;
    portENTER_CRITICAL(&s_zb.lock);
    if(s_zb.nodes)
        for(size_t i = 0; i < ZB_MAX_NODES; i++)
            if(s_zb.nodes[i].frames && s_zb.nodes[i].pan_id == pan_id &&
               s_zb.nodes[i].short_addr == address && s_zb.nodes[i].has_eui64)
            {
                *eui64 = s_zb.nodes[i].eui64;
                found = true;
                break;
            }
    portEXIT_CRITICAL(&s_zb.lock);
    return found;
}
size_t poom_zigbee_recon_copy_links(poom_zigbee_link_t* out, size_t cap)
{
    portENTER_CRITICAL(&s_zb.lock);
    size_t n = s_zb.nodes ? poom_zigbee_nodes_copy_links(out, cap) : 0;
    portEXIT_CRITICAL(&s_zb.lock);
    return n;
}
size_t poom_zigbee_recon_copy_lock_candidates(poom_zigbee_lock_candidate_t* out,
                                               size_t cap)
{
    portENTER_CRITICAL(&s_zb.lock);
    size_t n = s_zb.nodes ? poom_zigbee_nodes_copy_lock_candidates(out, cap) : 0;
    portEXIT_CRITICAL(&s_zb.lock);
    return n;
}
bool poom_zigbee_recon_channel_stats(uint8_t channel,
                                      poom_zigbee_channel_stats_t* out)
{
    if(!out || (channel != 0U && (channel < POOM_ZIGBEE_CHANNEL_MIN ||
                                  channel > POOM_ZIGBEE_CHANNEL_MAX)))
        return false;
    portENTER_CRITICAL(&s_zb.lock);
    if(!s_zb.nodes || !s_zb.channels)
    {
        portEXIT_CRITICAL(&s_zb.lock);
        return false;
    }
    poom_zigbee_channel_stats_t result = {0};
    if(channel)
        result = s_zb.channels[channel - POOM_ZIGBEE_CHANNEL_MIN];
    else
    {
        for(size_t i = 0; i < ZB_CHANNEL_COUNT; ++i)
        {
            const poom_zigbee_channel_stats_t* item = &s_zb.channels[i];
            result.frames = UINT32_MAX - result.frames < item->frames
                                ? UINT32_MAX : result.frames + item->frames;
            result.zigbee = UINT32_MAX - result.zigbee < item->zigbee
                                ? UINT32_MAX : result.zigbee + item->zigbee;
            result.lowpan_candidate = UINT32_MAX - result.lowpan_candidate < item->lowpan_candidate
                                ? UINT32_MAX : result.lowpan_candidate + item->lowpan_candidate;
            result.nwk_unsecured = UINT32_MAX - result.nwk_unsecured < item->nwk_unsecured
                                ? UINT32_MAX : result.nwk_unsecured + item->nwk_unsecured;
        }
    }
    *out = result;
    portEXIT_CRITICAL(&s_zb.lock);
    return true;
}
void poom_zigbee_recon_get_ack_report(poom_zigbee_ack_report_t* report)
{
    if(!report)
        return;
    portENTER_CRITICAL(&s_zb.lock);
    *report = (poom_zigbee_ack_report_t) {
        .matched      = s_zb.ack_monitor.stats.matched,
        .missing      = s_zb.ack_monitor.stats.unobserved,
        .mismatch     = 0U,
        .inconclusive = s_zb.ack_monitor.stats.ambiguous +
                        s_zb.ack_monitor.stats.timing_unknown};
    portEXIT_CRITICAL(&s_zb.lock);
}
uint32_t poom_zigbee_recon_packet_count(void)
{
    return s_zb.packets;
}
uint32_t poom_zigbee_recon_drop_count(void)
{
    return s_zb.drops;
}
#else
esp_err_t poom_zigbee_sniffer_set_frame_observer(poom_zigbee_frame_observer_t observer,
                                                void* context, bool include_broadcast)
{
    (void)observer;
    (void)context;
    (void)include_broadcast;
    return ESP_ERR_NOT_SUPPORTED;
}
size_t poom_zigbee_recon_copy_passive_joins(poom_zigbee_passive_join_t* out, size_t cap)
{
    (void)out;
    (void)cap;
    return 0;
}
esp_err_t poom_zigbee_recon_start(uint32_t h)
{
    (void)h;
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_recon_send_frame(const uint8_t* frame, size_t length)
{
    (void)frame;
    (void)length;
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_recon_replay_arm(uint16_t pan_id, uint16_t source)
{
    (void)pan_id;
    (void)source;
    return ESP_ERR_NOT_SUPPORTED;
}
void poom_zigbee_recon_replay_disarm(void)
{
}
bool poom_zigbee_recon_replay_snapshot(poom_zigbee_replay_frame_t* out,
                                       bool* armed)
{
    (void)out;
    if(armed)
        *armed = false;
    return false;
}
esp_err_t poom_zigbee_recon_send_ack(uint8_t sequence)
{
    (void)sequence;
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_ack_test_start(uint16_t pan_id, uint16_t target, uint8_t channel)
{
    (void)pan_id;
    (void)target;
    (void)channel;
    return ESP_ERR_NOT_SUPPORTED;
}
void poom_zigbee_ack_test_stop(void)
{
}
void poom_zigbee_ack_test_get_status(poom_zigbee_ack_test_status_t* status)
{
    if(status)
        memset(status, 0, sizeof(*status));
}
esp_err_t poom_zigbee_ack_hardware_start(uint16_t pan_id, uint16_t target,
                                         uint8_t channel)
{
    (void)pan_id;
    (void)target;
    (void)channel;
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_ack_hardware_stop(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_recon_set_identity(const uint8_t* address)
{
    (void)address;
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_recon_capture_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_recon_capture_stop(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_recon_request_beacons(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_recon_set_channel(uint8_t c)
{
    (void)c;
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_recon_import_node(const poom_zigbee_node_t* n)
{
    (void)n;
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t poom_zigbee_recon_set_node_label(const poom_zigbee_node_t* node,
                                           const char* label)
{
    (void)node;
    (void)label;
    return ESP_ERR_NOT_SUPPORTED;
}
void poom_zigbee_recon_stop(void)
{
}
bool poom_zigbee_recon_is_running(void)
{
    return false;
}
size_t poom_zigbee_recon_node_count(void)
{
    return 0;
}
size_t poom_zigbee_recon_copy_links(poom_zigbee_link_t* o, size_t c)
{
    (void)o;
    (void)c;
    return 0;
}
bool poom_zigbee_recon_channel_stats(uint8_t channel,
                                      poom_zigbee_channel_stats_t* out)
{
    (void)channel;
    (void)out;
    return false;
}
size_t poom_zigbee_recon_copy_lock_candidates(poom_zigbee_lock_candidate_t* out,
                                               size_t cap)
{
    (void)out;
    (void)cap;
    return 0;
}
size_t poom_zigbee_recon_copy_nodes(poom_zigbee_node_t* o, size_t c)
{
    (void)o;
    (void)c;
    return 0;
}
bool poom_zigbee_recon_find_eui64(uint16_t pan_id, uint16_t address,
                                   uint64_t* eui64)
{
    (void)pan_id;
    (void)address;
    (void)eui64;
    return false;
}
void poom_zigbee_recon_get_ack_report(poom_zigbee_ack_report_t* report)
{
    if(report)
        memset(report, 0, sizeof(*report));
}
uint32_t poom_zigbee_recon_packet_count(void)
{
    return 0;
}
uint32_t poom_zigbee_recon_drop_count(void)
{
    return 0;
}
#endif
