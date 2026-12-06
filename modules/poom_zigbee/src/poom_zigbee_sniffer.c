// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/** @file poom_zigbee_sniffer.c
 * @brief Sniffer interface backed by the shared Zigbee recon worker.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_sniffer.h"

esp_err_t poom_zigbee_sniffer_start(uint32_t hop_interval_ms)
{
    return poom_zigbee_recon_start(hop_interval_ms);
}

void poom_zigbee_sniffer_stop(void)
{
    poom_zigbee_recon_stop();
}

bool poom_zigbee_sniffer_is_running(void)
{
    return poom_zigbee_recon_is_running();
}

esp_err_t poom_zigbee_sniffer_set_channel(uint8_t channel)
{
    return poom_zigbee_recon_set_channel(channel);
}

esp_err_t poom_zigbee_sniffer_send_beacon_request(void)
{
    return poom_zigbee_recon_request_beacons();
}

esp_err_t poom_zigbee_sniffer_send_raw_frame(const uint8_t* frame,
                                              size_t length)
{
    return poom_zigbee_recon_send_frame(frame, length);
}

esp_err_t poom_zigbee_sniffer_set_own_eui64(const uint8_t address[8])
{
    return address ? poom_zigbee_recon_set_identity(address) : ESP_ERR_INVALID_ARG;
}

esp_err_t poom_zigbee_sniffer_restore_own_eui64(void)
{
    return poom_zigbee_recon_set_identity(NULL);
}

esp_err_t poom_zigbee_sniffer_start_pcap(void)
{
    return poom_zigbee_recon_capture_start();
}

esp_err_t poom_zigbee_sniffer_stop_pcap(void)
{
    return poom_zigbee_recon_capture_stop();
}

size_t poom_zigbee_sniffer_copy_hosts(
    poom_zigbee_host_record_t* out, size_t capacity)
{
    return poom_zigbee_recon_copy_nodes(out, capacity);
}

esp_err_t poom_zigbee_sniffer_label_host(
    const poom_zigbee_host_record_t* host, const char* label)
{
    return poom_zigbee_recon_set_node_label(host, label);
}

uint32_t poom_zigbee_sniffer_get_frame_count(void)
{
    return poom_zigbee_recon_packet_count();
}

uint32_t poom_zigbee_sniffer_get_dropped_count(void)
{
    return poom_zigbee_recon_drop_count();
}
