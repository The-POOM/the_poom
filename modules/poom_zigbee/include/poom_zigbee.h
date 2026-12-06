// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/**
 * @file poom_zigbee.h
 * @brief Shared types and lifecycle for Zigbee reconnaissance and MAC joining.
 *
 * Defines session nodes, channel and link statistics, radio lifecycle and
 * active laboratory operations. The radio is shared with other features.
 * @note Intended for research and testing on authorized systems only.
 *
 * The runtime is a singleton and shares the 2.4 GHz radio with other firmware
 * features. Reconnaissance maintains a bounded, session-only inventory.
 * @see poom_zigbee_sniffer.h for the sniffer-oriented C interface.
 */
#pragma once
#include "esp_err.h"
#include "poom_zigbee_lab.h"
#include "poom_zigbee_parser.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define POOM_ZIGBEE_CHANNEL_MIN               11U
#define POOM_ZIGBEE_CHANNEL_MAX               26U
#define POOM_ZIGBEE_NODE_LABEL_SIZE           24U
#define POOM_ZIGBEE_PROTOCOL_ZIGBEE           0x01U
#define POOM_ZIGBEE_PROTOCOL_LOWPAN_CANDIDATE 0x02U
/** @brief Maximum IEEE 802.15.4 MAC frame length excluding FCS. */
#define POOM_ZIGBEE_REPLAY_FRAME_MAX          125U
/** @brief Coarse observed role; it does not distinguish router/end device. */
typedef enum
{
    POOM_ZIGBEE_NODE_UNKNOWN = 0,
    POOM_ZIGBEE_NODE_COORDINATOR,
    POOM_ZIGBEE_NODE_DEVICE
} poom_zigbee_node_role_t;
/** @brief Observed host, equivalent in purpose (not layout) to a host record. */
typedef struct
{
    uint16_t pan_id;             /**< Observed 16-bit PAN identifier. */
    uint64_t extended_pan_id;    /**< Extended PAN identifier when available. */
    uint16_t short_addr;         /**< Short address, or a reserved unknown value. */
    uint64_t eui64;              /**< Extended address when available. */
    int8_t rssi;                 /**< Most recent RSSI in dBm. */
    uint8_t lqi;                 /**< Most recent link-quality indicator. */
    uint8_t channel;             /**< Most recent observation channel. */
    uint8_t last_beacon_channel; /**< Channel of the latest live beacon. */
    uint32_t frames;             /**< Observed frame count. */
    uint32_t last_seen_ms;       /**< Most recent observation, milliseconds since boot. */
    uint32_t last_beacon_ms;     /**< Latest live beacon, milliseconds since boot. */
    poom_zigbee_node_role_t role; /**< Coarse role inferred from observations. */
    bool has_eui64;              /**< Whether @ref eui64 is known. */
    bool has_extended_pan_id;    /**< Whether @ref extended_pan_id is known. */
    bool association_open;       /**< Latest observed beacon permitted association. */
    bool beacon_observed;        /**< A beacon was received during this session. */
    bool security_enabled;       /**< Security was observed at least once. */
    uint8_t observed_protocols;  /**< Bitmask of POOM_ZIGBEE_PROTOCOL_* observations. */
    char label[POOM_ZIGBEE_NODE_LABEL_SIZE]; /**< NUL-terminated user label. */
} poom_zigbee_node_t;
/** A directed, observed MAC link. Broadcasts are excluded. */
typedef struct
{
    uint16_t pan_id; /**< PAN identifier for this observed link. */
    uint16_t source; /**< MAC source short address. */
    uint16_t destination; /**< MAC destination short address. */
    uint32_t frames; /**< Number of frames observed on the link. */
    uint32_t last_seen_ms; /**< Last observation, milliseconds since boot. */
    int8_t rssi; /**< Most recent RSSI in dBm. */
    uint8_t lqi; /**< Most recent link-quality indicator. */
    uint8_t channel; /**< Most recent observation channel. */
    bool has_source_route; /**< A complete NWK source-route header was observed. */
    uint16_t route_nwk_source; /**< NWK source in that observation. */
    uint16_t route_nwk_destination; /**< NWK destination in that observation. */
    uint8_t route_relay_total; /**< Number of relays advertised. */
    uint8_t route_relay_count; /**< Number of relays copied below. */
    uint8_t route_relay_index; /**< Index advertised in the source-route header. */
    uint16_t route_relays[POOM_ZIGBEE_MAX_ROUTE_RELAYS]; /**< Prefix of relay list, in wire order. */
    bool has_lowpan_mesh; /**< A candidate 6LoWPAN mesh header was observed. */
    poom_zigbee_lowpan_mesh_t lowpan_mesh; /**< Latest candidate mesh header on this link. */
} poom_zigbee_link_t;
/** @brief Counts of successfully parsed frames, not all radio traffic. */
typedef struct
{
    uint32_t frames; /**< Parsed frames on the selected channel. */
    uint32_t zigbee; /**< Frames recognized as Zigbee NWK. */
    uint32_t lowpan_candidate; /**< Heuristic candidates, not confirmed Thread. */
    uint32_t nwk_unsecured; /**< Zigbee frames without NWK security; APS may be secured. */
    int8_t last_rssi; /**< Last RSSI, meaningful only for a single channel with frames. */
} poom_zigbee_channel_stats_t;
/** @brief MAC association phase, not complete Zigbee network membership. */
typedef enum
{
    POOM_ZIGBEE_JOIN_IDLE,
    POOM_ZIGBEE_JOIN_WAIT,
    POOM_ZIGBEE_JOIN_ASSOCIATED,
    POOM_ZIGBEE_JOIN_FAILED
} poom_zigbee_join_phase_t;
/** @brief Snapshot of the current MAC association attempt. */
typedef struct
{
    poom_zigbee_join_phase_t phase; /**< MAC association phase. */
    uint16_t parent; /**< Parent short address. */
    uint16_t pan_id; /**< Parent PAN identifier. */
    uint16_t short_address; /**< Assigned short address after association. */
    uint8_t status; /**< MAC association response status. */
} poom_zigbee_join_status_t;
/**
 * @brief Start a MAC association attempt on the current fixed channel.
 * @param pan_id PAN identifier of the parent.
 * @param parent Parent's unicast short address.
 * @return ESP_OK when the request was sent, not when association completes.
 * @note This is not a complete Zigbee network join. Check the status separately.
 */
esp_err_t poom_zigbee_join_start(uint16_t pan_id, uint16_t parent);
/** @brief Abort a pending MAC association; does not leave an associated network. */
void poom_zigbee_join_abort(void);
/** @brief Copy MAC association status to @p status, if non-NULL. */
void poom_zigbee_join_get_status(poom_zigbee_join_status_t* status);
/** @brief Start recon; @p hop_ms is the channel dwell in ms, or 0 for default. */
esp_err_t poom_zigbee_recon_start(uint32_t hop_ms);
/** @brief Stop recon, its worker and capture; release the session inventory. */
void poom_zigbee_recon_stop(void);
/** @brief Fix channel 11–26 or use 0 to resume hopping. */
esp_err_t poom_zigbee_recon_set_channel(uint8_t channel);
/** @brief Transmit a beacon request on the currently fixed channel. */
esp_err_t poom_zigbee_recon_request_beacons(void);
/**
 * @brief Transmit one caller-provided IEEE 802.15.4 MAC frame.
 * @param frame MAC bytes, without the PHY length byte or FCS.
 * @param length Number of bytes, from 1 to 125.
 * @return ESP_OK on successful transmission; otherwise argument, radio or timeout error.
 * @note Requires a running scanner on a fixed channel. Call from task context;
 * this operation transmits on air and is intended only for authorized networks.
 */
esp_err_t poom_zigbee_recon_send_frame(const uint8_t* frame, size_t length);
/** @brief Received MAC data frame for authorized replay-resistance research. */
typedef struct
{
    uint16_t pan_id; /**< Source PAN identifier. */
    uint16_t source; /**< Source short address. */
    uint16_t destination; /**< Destination short address when present. */
    uint8_t channel; /**< Received IEEE 802.15.4 channel. */
    uint8_t sequence; /**< Received MAC sequence number. */
    uint8_t length; /**< MAC bytes excluding PHY length and FCS. */
    int8_t rssi; /**< Received signal strength. */
    uint8_t lqi; /**< Link-quality indicator. */
    bool has_destination; /**< True when a short destination is present. */
    uint8_t data[POOM_ZIGBEE_REPLAY_FRAME_MAX]; /**< Captured MAC bytes. */
} poom_zigbee_replay_frame_t;
/** @brief Arm capture of the next Zigbee data frame from a specific source.
 * @param pan_id Source PAN identifier.
 * @param source Source short address.
 * @return ESP_OK when armed; otherwise an argument or state error.
 */
esp_err_t poom_zigbee_recon_replay_arm(uint16_t pan_id, uint16_t source);
/** @brief Disarm capture without discarding an already captured frame. */
void poom_zigbee_recon_replay_disarm(void);
/** @brief Copy a captured frame and optionally report whether capture is armed.
 * @param[out] out Optional destination for the frame.
 * @param[out] armed Optional capture-state destination.
 * @return True if a captured frame is available.
 */
bool poom_zigbee_recon_replay_snapshot(poom_zigbee_replay_frame_t* out,
                                       bool* armed);
/**
 * @brief Transmit one legacy IEEE 802.15.4 ACK on the fixed channel.
 * @param sequence MAC sequence number to put in the ACK.
 * @return Radio submission result; it does not establish that a sender accepted it.
 * @warning Task-context manual injection only: it is not a real-time ACK race.
 * Use only against systems you are authorized to test.
 */
esp_err_t poom_zigbee_recon_send_ack(uint8_t sequence);
/** @brief Snapshot of the optional, task-context ACK injection experiment. */
typedef struct
{
    bool active; /**< New matching frames are eligible for injection. */
    bool in_flight; /**< A transmission may still finish after stopping. */
    uint16_t pan_id; /**< Destination PAN being tested. */
    uint16_t target; /**< Destination unicast short address. */
    uint8_t channel; /**< Fixed IEEE 802.15.4 channel. */
    uint32_t matched; /**< Matching frames seen by the worker. */
    uint32_t sent; /**< Transmissions reported successful by the driver. */
    uint32_t failed; /**< Transmissions reported unsuccessful. */
    uint32_t limited; /**< Matching frames skipped by the rate limiter. */
} poom_zigbee_ack_test_status_t;
/**
 * @brief Start an opt-in ACK injection experiment against one destination.
 * @param pan_id Destination PAN; the broadcast PAN is rejected.
 * @param target Destination unicast short address.
 * @param channel Channel 11–26; this fixes the scanner to that channel.
 * @return ESP_OK when armed; does not imply a frame was sent or accepted.
 * @warning Task scheduling is not real-time: this is not an ACK race and is
 * unlikely to meet the IEEE 802.15.4 acknowledgement turnaround. It may
 * disrupt traffic and cause capture drops. Use only on authorized networks.
 * The caller must not change channels or start other radio operations while
 * this test is active. Stopping leaves the scanner on the fixed channel.
 */
esp_err_t poom_zigbee_ack_test_start(uint16_t pan_id, uint16_t target,
                                     uint8_t channel);
/** @brief Disarm the test; an already started transmission may still finish. */
void poom_zigbee_ack_test_stop(void);
/** @brief Copy a consistent status snapshot to @p status when non-NULL. */
void poom_zigbee_ack_test_get_status(poom_zigbee_ack_test_status_t* status);
/**
 * @brief Enable the radio's hardware auto-ACK with a selected PAN and address.
 * @param pan_id Destination PAN, excluding broadcast.
 * @param target Target unicast short address.
 * @param channel Fixed channel from 11 to 26.
 * @return ESP_OK when configured, not proof an ACK was sent or accepted.
 * @warning Actively transmits and may disrupt the network. The hardware may
 * acknowledge any accepted ACK-requesting frame, not just data frames; its
 * filtering also includes other addresses accepted by the radio. Capture is
 * filtered while active. Use only on systems you are authorized to test.
 * Timing and races must be verified with independent hardware. Call stop to
 * restore receiver settings; do not change other radio operations concurrently.
 */
esp_err_t poom_zigbee_ack_hardware_start(uint16_t pan_id, uint16_t target,
                                         uint8_t channel);
/** @brief Disable hardware auto-ACK and restore the scanner configuration. */
esp_err_t poom_zigbee_ack_hardware_stop(void);
/**
 * @brief Set a temporary receiver EUI-64, or restore the original address.
 * @param address Eight bytes in driver order, or NULL to restore.
 * @return ESP_OK on success; state, driver or timeout error otherwise.
 * @warning Overriding is rejected during association or a pending ZDO request.
 * Do not start another network operation until the address is restored. This
 * setting does not by itself send a frame or prove a device was impersonated.
 */
esp_err_t poom_zigbee_recon_set_identity(const uint8_t* address);
/** @brief Start writing captured frames to PCAP. */
esp_err_t poom_zigbee_recon_capture_start(void);
/** @brief Stop the current PCAP capture. */
esp_err_t poom_zigbee_recon_capture_stop(void);
/** @brief Merge an inventory record; imported beacon timestamps are not live. */
esp_err_t poom_zigbee_recon_import_node(const poom_zigbee_node_t* node);
/** @brief Set or clear a node label by PAN and address; not persisted automatically. */
esp_err_t poom_zigbee_recon_set_node_label(const poom_zigbee_node_t* node,
                                           const char* label);
/** @return True while the recon worker is running. */
bool poom_zigbee_recon_is_running(void);
/** @return Number of host records currently in the inventory. */
size_t poom_zigbee_recon_node_count(void);
/** @brief Copy at most @p capacity hosts to caller-owned @p out; return count copied. */
size_t poom_zigbee_recon_copy_nodes(poom_zigbee_node_t* out, size_t capacity);
/** @brief Find a known EUI-64 by PAN and short address; return whether found. */
bool poom_zigbee_recon_find_eui64(uint16_t pan_id, uint16_t address,
                                   uint64_t* eui64);
/** @brief Copy directed observed links to @p out; return count copied. */
size_t poom_zigbee_recon_copy_links(poom_zigbee_link_t* out, size_t capacity);
/** @brief Snapshot parsed-frame statistics for channel 11–26, or totals for 0.
 * @param channel Channel number, or 0 to aggregate all channels.
 * @param out Caller-owned output; unchanged on failure.
 * @return True for a valid channel while reconnaissance is running.
 * @note Totals can exclude undecodable or dropped frames; aggregate RSSI is not meaningful.
 */
bool poom_zigbee_recon_channel_stats(uint8_t channel,
                                      poom_zigbee_channel_stats_t* out);
/** @brief Copy ACK observation counts; missing does not prove a lost frame. */
void poom_zigbee_recon_get_ack_report(poom_zigbee_ack_report_t* report);
/** @return Number of frames successfully enqueued by the RX callback. */
uint32_t poom_zigbee_recon_packet_count(void);
/** @return Number of frames dropped because the RX queue was full. */
uint32_t poom_zigbee_recon_drop_count(void);
#ifdef __cplusplus
}
#endif
