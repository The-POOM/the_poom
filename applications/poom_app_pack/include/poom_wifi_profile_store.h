// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file poom_wifi_profile_store.h
 * @brief Shared saved-Wi-Fi-profile model + NVS persistence.
 *
 * Both Settings > WIFI PROFILES (menu_wifi_profiles.c) and
 * THE BEAST > CONNECTION TEST (menu_conntest.c) read and write the same saved
 * networks through this store, so a profile saved in one appears in the other.
 *
 * The store is a thin library over a caller-owned array: it holds no global
 * state of its own, which keeps the callers' existing UI scaffolding unchanged
 * and makes the logic trivial to host-compile. Persistence uses the same NVS
 * record layout the profiles menu used before this was factored out
 * ("wifiprof/<slot>" record blobs + a "wifi_prof_n" count), so existing saved
 * profiles load unchanged.
 *
 * Each profile can live in one of two places, picked by the user when saving:
 *  - internal memory (NVS, as above): stays on the POOM but is wiped by a full
 *    flash / erase;
 *  - the SD card (POOM_WIFI_PROFILE_SD_FILE, a plain-text file): kept across
 *    flashes, but anyone holding the card can read the passwords.
 * Load merges both into one list (internal first; an SSID saved in both places
 * shows once, from internal memory). A missing or unreadable card hides the SD
 * profiles but never deletes them, and profiles that do not fit in the list
 * stay on the card: the card file is only ever edited line by line (the one
 * profile being saved, moved or deleted), never rewritten from the list.
 * Saving or moving a profile writes it to its new place first and only then
 * removes the old copy, so a failed write never leaves it in neither place.
 */

#ifndef POOM_WIFI_PROFILE_STORE_H
#define POOM_WIFI_PROFILE_STORE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/** @brief Maximum number of saved profiles. */
#define POOM_WIFI_PROFILE_MAX       (12U)
/** @brief SSID buffer capacity (32 chars + NUL). */
#define POOM_WIFI_PROFILE_SSID_CAP  (33U)
/** @brief Password buffer capacity (63 chars + NUL). */
#define POOM_WIFI_PROFILE_PASS_CAP  (64U)

/** @brief SD card file that holds the profiles saved to the card. */
#define POOM_WIFI_PROFILE_SD_FILE   "/sdcard/poom/wifi_profiles.txt"

/** @brief Where one profile is stored. */
typedef enum
{
    POOM_WIFI_PROFILE_LOC_INTERNAL = 0, /**< NVS: wiped by a full flash/erase. */
    POOM_WIFI_PROFILE_LOC_SD = 1,       /**< SD card: kept across flashes, plain text. */
} poom_wifi_profile_loc_t;

/** @brief One saved network. */
typedef struct
{
    char ssid[POOM_WIFI_PROFILE_SSID_CAP];
    char pass[POOM_WIFI_PROFILE_PASS_CAP];
    uint8_t location; /**< poom_wifi_profile_loc_t */
} poom_wifi_profile_t;

/**
 * @brief Loads all saved profiles (NVS first, then the SD card) into the
 *        caller's array.
 *
 * @param[out] arr       Destination array (must hold at least @p cap entries).
 * @param[in]  cap       Capacity of @p arr in entries.
 * @param[out] out_count Number of profiles loaded (0..cap). Must not be NULL.
 */
void poom_wifi_profile_store_load(poom_wifi_profile_t *arr, uint16_t cap,
                                  uint16_t *out_count);

/**
 * @brief Adds a new profile or overwrites the existing one with the same SSID,
 *        stores it at @p location, then persists the whole set.
 *
 * The user picks the location every time a profile is saved: ask with the
 * shared poom_wifi_save_where dialog (poom_wifi_save_where.h) first, so every
 * app that saves a profile shows the same choice and warnings.
 *
 * @param[in,out] arr      Caller's profile array.
 * @param[in,out] count    Current profile count; incremented on a new add.
 * @param[in]     cap      Capacity of @p arr in entries.
 * @param[in]     ssid     SSID to add/update (NUL-terminated).
 * @param[in]     pass     Password (NULL or "" for open networks).
 * @param[in]     location poom_wifi_profile_loc_t chosen by the user.
 * @return ESP_OK on success, ESP_ERR_NO_MEM when full,
 *         ESP_ERR_INVALID_STATE when the SD write failed (this profile was
 *         kept in internal memory instead, so nothing is lost),
 *         else a persistence error (the list is left as it was).
 */
esp_err_t poom_wifi_profile_store_add_or_update(poom_wifi_profile_t *arr,
                                                uint16_t *count, uint16_t cap,
                                                const char *ssid,
                                                const char *pass,
                                                uint8_t location);

/**
 * @brief Returns where the profile for @p ssid is stored now, or internal
 *        memory when it is not saved yet (the dialog's default choice).
 */
uint8_t poom_wifi_profile_store_location_of(const poom_wifi_profile_t *arr,
                                            uint16_t count, const char *ssid);

/**
 * @brief Moves the profile at @p slot to internal memory or the SD card and
 *        persists. The profile is written to its new place before the old
 *        copy is removed.
 *
 * @return ESP_OK on success (or when it is already there), ESP_ERR_INVALID_STATE
 *         when the SD write failed (the profile stays in internal memory),
 *         else a persistence error (the profile stays where it was).
 */
esp_err_t poom_wifi_profile_store_set_location(poom_wifi_profile_t *arr,
                                               uint16_t *count, uint16_t cap,
                                               uint16_t slot, uint8_t location);

/**
 * @brief Returns true when an SD card can be mounted right now (checked before
 *        offering to save a profile to the card).
 */
bool poom_wifi_profile_store_sd_ready(void);

/**
 * @brief Deletes the profile at @p slot (shifting the rest down) and persists.
 *
 * @param[in,out] arr   Caller's profile array.
 * @param[in,out] count Current profile count; decremented on success.
 * @param[in]     slot  Index to delete.
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG when @p slot is out of range,
 *         else a persistence error (the profile is kept and the list is left
 *         as it was).
 */
esp_err_t poom_wifi_profile_store_delete(poom_wifi_profile_t *arr,
                                         uint16_t *count, uint16_t slot);

#ifdef __cplusplus
}
#endif

#endif /* POOM_WIFI_PROFILE_STORE_H */
