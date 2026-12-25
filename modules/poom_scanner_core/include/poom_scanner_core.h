#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    POOM_SCANNER_CORE_MODE_NONE = 0,
    POOM_SCANNER_CORE_MODE_WIFI,
    POOM_SCANNER_CORE_MODE_WIFI_2G = POOM_SCANNER_CORE_MODE_WIFI, /* legacy alias */
    POOM_SCANNER_CORE_MODE_IEEE802154,
} poom_scanner_core_mode_t;

#if defined(CONFIG_IDF_TARGET_ESP32C5)
  #define POOM_SCANNER_CORE_WIFI_CH_MIN (1U)
  #define POOM_SCANNER_CORE_WIFI_CH_MAX (165U)
  #define POOM_SCANNER_CORE_WIFI_CH_COUNT (38U)
#else
  #define POOM_SCANNER_CORE_WIFI_CH_MIN (1U)
  #define POOM_SCANNER_CORE_WIFI_CH_MAX (13U)
  #define POOM_SCANNER_CORE_WIFI_CH_COUNT (13U)
#endif

#define POOM_SCANNER_CORE_IEEE802154_CH_MIN (11U)
#define POOM_SCANNER_CORE_IEEE802154_CH_MAX (26U)
#define POOM_SCANNER_CORE_IEEE802154_CH_COUNT (16U)

typedef struct
{
    uint8_t channel_min;
    uint8_t channel_max;
    uint8_t current_channel;
    uint32_t hop_ms;

    uint8_t channel_count;
    uint8_t channels[POOM_SCANNER_CORE_WIFI_CH_COUNT];

    uint32_t packet_count[POOM_SCANNER_CORE_WIFI_CH_COUNT];
    int16_t rssi_avg_dbm[POOM_SCANNER_CORE_WIFI_CH_COUNT];
    int8_t rssi_max_dbm[POOM_SCANNER_CORE_WIFI_CH_COUNT];
} poom_scanner_core_wifi_stats_t;

typedef struct
{
    uint8_t channel_min;
    uint8_t channel_max;
    uint8_t current_channel;
    uint32_t hop_ms;

    uint32_t packet_count[POOM_SCANNER_CORE_IEEE802154_CH_COUNT];
    int16_t rssi_avg_dbm[POOM_SCANNER_CORE_IEEE802154_CH_COUNT];
    int8_t rssi_max_dbm[POOM_SCANNER_CORE_IEEE802154_CH_COUNT];
} poom_scanner_core_ieee802154_stats_t;

/** @brief Completion callback for an asynchronous IEEE 802.15.4 energy reading. */
typedef void (*poom_scanner_core_ieee802154_energy_done_cb_t)(int8_t power, void *user);

typedef struct
{
    uint8_t channel;
    uint32_t packet_count;
    uint8_t packet_pct;
    int16_t rssi_avg_dbm;
    int8_t rssi_max_dbm;
} poom_scanner_core_top_channel_t;

typedef struct
{
    uint8_t channel;
    uint32_t window_ms;
    uint32_t total_frames;
    uint32_t management_frames;
    uint32_t control_frames;
    uint32_t data_frames;
    uint32_t retry_frames;
    uint32_t retry_eligible_frames;
    uint32_t deauth_frames;
    uint32_t rts_frames;
    uint32_t cts_frames;
} poom_scanner_core_wifi_air_stats_t;

/**
 * @brief Reset internal counters (does not stop scanning).
 */
void poom_scanner_core_reset_stats(void);

/**
 * @brief Start scanning Wi-Fi channels using promiscuous RX.
 *
 * - ESP32-C6: scans 2.4GHz channels 1..13.
 * - ESP32-C5: scans 2.4GHz (1..13) + 5GHz common channels.
 *
 * Uses a FreeRTOS software timer to hop channels with `esp_wifi_set_channel()`.
 */
esp_err_t poom_scanner_core_start_wifi(uint32_t hop_ms);

/**
 * @brief Start scanning IEEE 802.15.4 channels 11..26 (Zigbee/Matter).
 *
 * Uses a FreeRTOS software timer to hop channels with
 * `esp_ieee802154_set_channel()`. Packets are processed in
 * `esp_ieee802154_receive_done()` to extract RSSI and update per-channel stats.
 */
esp_err_t poom_scanner_core_start_ieee802154(uint32_t hop_ms);
/** Start the IEEE 802.15.4 radio for serialized raw energy measurements without channel hopping. */
esp_err_t poom_scanner_core_start_ieee802154_energy(
    poom_scanner_core_ieee802154_energy_done_cb_t callback,
    void *user);
/** Set channel 11..26, or 0 to resume hopping. */
esp_err_t poom_scanner_core_ieee802154_set_channel(uint8_t channel);
/** Start one raw energy measurement while the energy radio session owns the radio. */
esp_err_t poom_scanner_core_ieee802154_energy_detect(uint32_t symbols);
/** Send an 802.15.4 frame without FCS while the scanner is fixed to a channel. */
esp_err_t poom_scanner_core_ieee802154_transmit(const uint8_t* frame, size_t length);
/**
 * @brief Override the receiver EUI-64 or restore its saved address.
 * @param address Eight bytes in driver order, or NULL to restore.
 * @return ESP_OK on success, otherwise a radio, state or timeout error.
 * @note Task context only. Do not change identity during a network operation.
 * The scanner attempts restoration on stop; check its return value.
 */
esp_err_t poom_scanner_core_ieee802154_set_identity(const uint8_t* address);
/**
 * @brief Enable exclusive hardware auto-ACK with a selected PAN and short address.
 * @param pan_id Non-broadcast PAN identifier to configure on the receiver.
 * @param short_address Unicast receiver short address to configure.
 * @return ESP_OK if configured; otherwise a state, driver or timeout error.
 * @warning Transmits automatically. Filtering and ACK generation are performed
 * by hardware, not restricted to data frames. Use only on authorized networks.
 * A fixed channel is required. Normal TX, channel and identity changes are
 * rejected until @ref poom_scanner_core_ieee802154_auto_ack_stop succeeds.
 * Configurations with multi-PAN support enabled are rejected.
 */
esp_err_t poom_scanner_core_ieee802154_auto_ack_start(uint16_t pan_id,
                                                       uint16_t short_address);
/** @brief Disable auto-ACK and restore the saved PAN, address and promiscuity. */
esp_err_t poom_scanner_core_ieee802154_auto_ack_stop(void);

/**
 * @brief Stop scanning and release radio resources.
 */
esp_err_t poom_scanner_core_stop(void);

/**
 * @brief Return current running mode.
 */
poom_scanner_core_mode_t poom_scanner_core_get_mode(void);

/**
 * @brief Snapshot Wi-Fi stats (thread-safe copy).
 */
bool poom_scanner_core_get_wifi_stats(poom_scanner_core_wifi_stats_t* out);

/**
 * @brief Snapshot IEEE 802.15.4 stats (thread-safe copy).
 */
bool poom_scanner_core_get_ieee802154_stats(poom_scanner_core_ieee802154_stats_t* out);

/**
 * @brief Return the top Wi-Fi channels ordered by packet_count (descending).
 *
 * Only channels with packet_count > 0 are returned.
 *
 * @param[out] out_entries Output array to fill.
 * @param[in] out_len Capacity of @p out_entries.
 * @return Number of entries written (0..out_len).
 */
size_t poom_scanner_core_get_wifi_top_channels(poom_scanner_core_top_channel_t* out_entries, size_t out_len);

/**
 * @brief Return the top IEEE 802.15.4 channels ordered by packet_count (descending).
 *
 * Only channels with packet_count > 0 are returned.
 *
 * @param[out] out_entries Output array to fill.
 * @param[in] out_len Capacity of @p out_entries.
 * @return Number of entries written (0..out_len).
 */
size_t poom_scanner_core_get_ieee802154_top_channels(poom_scanner_core_top_channel_t* out_entries, size_t out_len);

/** Stops channel hopping and begins a fresh statistics window on one channel. */
esp_err_t poom_scanner_core_wifi_focus_channel(uint8_t channel);

/** Leaves fixed-channel analysis and resumes the existing channel survey. */
esp_err_t poom_scanner_core_wifi_resume_hopping(void);

/** Copies the current fixed-channel window and optionally starts a new one. */
bool poom_scanner_core_get_wifi_air_stats(
    poom_scanner_core_wifi_air_stats_t* out,
    bool reset_window);

#ifdef __cplusplus
}
#endif
