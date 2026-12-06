// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/**
 * @file poom_zigbee_sniffer.h
 * @brief C interface for IEEE 802.15.4/Zigbee sniffer operations.
 *
 * Exposes aliases and wrappers for the shared recon worker, frame parsing,
 * channel selection, node inventory and PCAP capture.
 * @note Intended for research and testing on authorized systems only.
 *
 * The sniffer is a singleton backed by the recon worker. These names provide a
 * C equivalent to the original sniffer operations; they do not introduce a
 * second radio instance or change the layout of the underlying records.
 */
#pragma once

#include "poom_zigbee.h"
#include "poom_zigbee_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Observed host record; fields use the existing C naming convention. */
typedef poom_zigbee_node_t poom_zigbee_host_record_t;
/** @brief Parsed frame fields; RSSI, LQI and timestamp are not included. */
typedef poom_zb_frame_info_t poom_zigbee_frame_info_t;

/** @brief Optional parsed-frame observer, called from the receive worker.
 * @param frame Parsed fields valid only until the callback returns.
 * @param channel Receive channel.
 * @param rssi Received signal strength in dBm.
 * @param context Caller-owned context.
 * @warning The callback must not block or stop the scanner. It must not retain
 * the frame pointer. A slow callback can cause receive-queue drops.
 */
typedef void (*poom_zigbee_frame_observer_t)(const poom_zigbee_frame_info_t* frame,
                                             uint8_t channel, int8_t rssi,
                                             void* context);

/** @brief Set or clear an optional frame observer.
 * @param observer Callback, or NULL to disable observation.
 * @param context Caller-owned context kept valid until the scanner stops and
 * any in-flight callback has returned.
 * @param include_broadcast Include MAC and NWK broadcast frames when true.
 * @return ESP_OK, or ESP_ERR_NOT_SUPPORTED on unsupported targets.
 * @note Clearing an observer does not wait for a callback already in flight.
 */
esp_err_t poom_zigbee_sniffer_set_frame_observer(poom_zigbee_frame_observer_t observer,
                                                void* context, bool include_broadcast);

/**
 * @brief Start the sniffer and channel hopping.
 * @param hop_interval_ms Time per channel in milliseconds; 0 selects the default.
 * @return ESP_OK on success; otherwise a resource or radio error.
 */
esp_err_t poom_zigbee_sniffer_start(uint32_t hop_interval_ms);

/** @brief Stop the sniffer and release its radio and session inventory. */
void poom_zigbee_sniffer_stop(void);

/** @return True while the sniffer worker is running. */
bool poom_zigbee_sniffer_is_running(void);

/**
 * @brief Select a fixed 2.4 GHz channel or resume hopping.
 * @param channel IEEE 802.15.4 channel 11–26, or 0 for hopping.
 * @return ESP_OK on success; otherwise a radio or argument error.
 */
esp_err_t poom_zigbee_sniffer_set_channel(uint8_t channel);

/** @brief Send a beacon request on the fixed channel. @return ESP_OK on success. */
esp_err_t poom_zigbee_sniffer_send_beacon_request(void);
/**
 * @brief Transmit an IEEE 802.15.4 MAC frame on a fixed channel.
 * @param frame MAC bytes without PHY length or FCS.
 * @param length Number of bytes available at @p frame.
 * @return Transmission status from the shared scanner.
 * @see poom_zigbee_recon_send_frame
 */
esp_err_t poom_zigbee_sniffer_send_raw_frame(const uint8_t* frame,
                                              size_t length);

/**
 * @brief Temporarily override the local receiver EUI-64 for authorized tests.
 * @param address Eight bytes in driver order; must not be NULL.
 * @return Status from the shared radio controller.
 * @see poom_zigbee_recon_set_identity
 */
esp_err_t poom_zigbee_sniffer_set_own_eui64(const uint8_t address[8]);

/** @brief Restore the receiver EUI-64 saved at scanner startup.
 * @return Status from the shared radio controller. */
esp_err_t poom_zigbee_sniffer_restore_own_eui64(void);

/** @brief Start PCAP capture. @return ESP_OK on success. */
esp_err_t poom_zigbee_sniffer_start_pcap(void);

/** @brief Stop PCAP capture. @return ESP_OK on success. */
esp_err_t poom_zigbee_sniffer_stop_pcap(void);

/**
 * @brief Copy observed hosts into caller-owned storage.
 * @param out Destination array; it is not retained by the sniffer.
 * @param capacity Number of records available in @p out.
 * @return Number of copied records, at most @p capacity.
 */
size_t poom_zigbee_sniffer_copy_hosts(
    poom_zigbee_host_record_t* out, size_t capacity);

/**
 * @brief Set or clear a host label; save the inventory separately to persist it.
 * @param host Host identity containing PAN and short address or EUI-64.
 * @param label NUL-terminated label; an empty string clears it.
 * @return ESP_OK on success; otherwise an argument, state or lookup error.
 */
esp_err_t poom_zigbee_sniffer_label_host(
    const poom_zigbee_host_record_t* host, const char* label);

/** @return Number of frames queued by the receive callback this session. */
uint32_t poom_zigbee_sniffer_get_frame_count(void);

/** @return Number of frames dropped by the receive queue this session. */
uint32_t poom_zigbee_sniffer_get_dropped_count(void);

#ifdef __cplusplus
}
#endif
