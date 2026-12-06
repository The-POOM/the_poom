// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_keys.h
 * @brief Bounded key inventory and passive Transport Key observation.
 *
 * Defines key types, key records and management and observation APIs.
 * Key material and any exported key files require protection.
 * @note Intended for research and testing on authorized systems only.
 * @warning Key bytes are sensitive; saved key files are plaintext.
 */
#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define POOM_ZIGBEE_KEY_SIZE       16U
#define POOM_ZIGBEE_KEY_LABEL_SIZE 20U
/** @brief Zigbee key category. */
typedef enum
{
    POOM_ZIGBEE_KEY_TCLK,
    POOM_ZIGBEE_KEY_NETWORK,
    POOM_ZIGBEE_KEY_APP
} poom_zigbee_key_type_t;
/** @brief Key material, network key sequence and human-readable label. */
typedef struct
{
    poom_zigbee_key_type_t type; /**< Key category. */
    uint8_t key[POOM_ZIGBEE_KEY_SIZE]; /**< Sensitive 128-bit key material. */
    uint8_t sequence; /**< On-air network key sequence, when applicable. */
    char label[POOM_ZIGBEE_KEY_LABEL_SIZE]; /**< NUL-terminated display label. */
} poom_zigbee_key_t;
/** @brief Initialize the key table; keys survive recon stop/start. */
esp_err_t poom_zigbee_keys_init(void);
/** @brief Add the built-in trust-center link key defaults. */
void poom_zigbee_keys_load_defaults(void);
/** @brief Clear transient coordinator observations without removing stored keys. */
void poom_zigbee_keys_reset_observations(void);
/** @brief Clear all cached keys from the in-memory table. */
void poom_zigbee_keys_clear(void);
/** @brief Add a key; returns an error if invalid, duplicated or full. */
esp_err_t poom_zigbee_keys_add(const poom_zigbee_key_t* key);
/** @brief Remove an exact key entry. */
esp_err_t poom_zigbee_keys_remove(const poom_zigbee_key_t* key);
/** @brief Copy up to @p capacity keys into @p out; return count copied. */
size_t poom_zigbee_keys_copy(poom_zigbee_key_t* out, size_t capacity);
/** @brief Copy the available network key with the highest sequence; return success. */
bool poom_zigbee_keys_get_latest_network(poom_zigbee_key_t* out);
/** @brief Copy the @p index-th network key with the specified on-air sequence. */
bool poom_zigbee_keys_get_network_sequence(uint8_t sequence, size_t index,
                                            poom_zigbee_key_t* out);
/** @brief Observe an 802.15.4 frame without length byte or FCS for a key. */
bool poom_zigbee_keys_observe_frame(const uint8_t* frame, size_t length);
#ifdef __cplusplus
}
#endif
