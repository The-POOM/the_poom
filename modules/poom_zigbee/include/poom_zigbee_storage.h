// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.
/** @file poom_zigbee_storage.h
 * @brief SD/VFS persistence of inventory, keys and labels.
 *
 * Declares file operations for saved records and imported labels. The
 * caller mounts the storage; key files contain sensitive plaintext.
 * @note Intended for research and testing on authorized systems only.
 */
#pragma once
#include "esp_err.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Save keys to an absolute VFS path; caller mounts SD. Keys are plaintext. */
esp_err_t poom_zigbee_storage_save_keys(const char* path);
/** @brief Load keys from an absolute VFS path into the current key table. */
esp_err_t poom_zigbee_storage_load_keys(const char* path);
/** @brief Save the current inventory to an absolute VFS path. */
esp_err_t poom_zigbee_storage_save_inventory(const char* path);
/** @brief Merge a stored inventory from an absolute VFS path. */
esp_err_t poom_zigbee_storage_load_inventory(const char* path);
/** @brief Number of applied, missing and ambiguous CSV label records. */
typedef struct
{
    size_t applied, missing, ambiguous;
} poom_zigbee_label_import_result_t;
/** @brief Import CSV records formatted as hex short address,C|R|E,label.
 * @details Applies only unambiguous
 * addresses already in the current inventory. Earlier rows remain applied
 * if a later row is invalid. */
esp_err_t poom_zigbee_storage_import_labels(
    const char* path, poom_zigbee_label_import_result_t* result);

#ifdef __cplusplus
}
#endif
