// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file chameleon_link.h
 * @brief Sends an Amiibo (NTAG215) dump to a Chameleon Ultra over Bluetooth LE.
 *
 * The POOM acts as a remote: it finds the Chameleon by its advertised name,
 * connects to its Nordic UART service and uses the Chameleon's published
 * command protocol to turn one slot into an NTAG215, write every page, set
 * the UID, version and signature, name the slot and save it. The Chameleon
 * then emulates the Amiibo by itself, so it is the Chameleon that gets tapped
 * on the console.
 *
 * Needs Chameleon firmware v2.1.0 or later (proper NTAG215 emulation) with
 * Bluetooth pairing turned off (the factory setting).
 */

#define CHAMELEON_LINK_SLOT_COUNT (8U)

/** Most nickname bytes kept for display (the Chameleon allows longer). */
#define CHAMELEON_SLOT_NICK_MAX (32U)

typedef enum
{
    CHAMELEON_LINK_OK = 0,
    CHAMELEON_LINK_CANCELLED,
    CHAMELEON_LINK_ERR_FILE,       /**< Dump unreadable or not an NTAG215 */
    CHAMELEON_LINK_ERR_NO_MEM,
    CHAMELEON_LINK_ERR_BT,         /**< Bluetooth stack failed to start */
    CHAMELEON_LINK_ERR_NOT_FOUND,  /**< No Chameleon advertising nearby */
    CHAMELEON_LINK_ERR_CONNECT,    /**< Found, but connecting or discovery failed */
    CHAMELEON_LINK_ERR_PAIRING,    /**< Chameleon asks for a pairing PIN */
    CHAMELEON_LINK_ERR_NO_REPLY,   /**< Connected, but a command got no answer */
    CHAMELEON_LINK_ERR_OLD_FW,     /**< Firmware without NTAG215 slot commands */
    CHAMELEON_LINK_ERR_REFUSED,    /**< A command came back with an error status */
    CHAMELEON_LINK_ERR_UNSUPPORTED,/**< Slot or card is a type this build can't save yet */
    CHAMELEON_LINK_ERR_NO_CARD,    /**< Remote scan found no card on the Chameleon */
    CHAMELEON_LINK_ERR_SD,         /**< Could not write the tag to the SD card */
} chameleon_link_result_t;

/**
 * @brief What a Chameleon slot holds, for the slot picker.
 */
typedef enum
{
    CHAMELEON_SLOT_EMPTY = 0,  /**< No HF or LF tag enabled */
    CHAMELEON_SLOT_NTAG,       /**< NTAG213/215/216 or Ultralight (can be read back) */
    CHAMELEON_SLOT_MIFARE,     /**< MIFARE Classic (not saved yet) */
    CHAMELEON_SLOT_LF,         /**< 125 kHz EM410x / HID (not saved yet) */
    CHAMELEON_SLOT_OTHER,      /**< Some other tag type (not saved yet) */
} chameleon_slot_kind_t;

/**
 * @brief What one Chameleon slot holds, for the slot list.
 */
typedef struct
{
    chameleon_slot_kind_t kind;   /**< Readability class (HF preferred, else LF) */
    uint16_t hf_type;             /**< HF tag type, 0 if none */
    uint16_t lf_type;             /**< LF tag type, 0 if none */
    bool hf_enabled;
    bool lf_enabled;
    bool active;                  /**< True for the Chameleon's active slot */
    char nick[CHAMELEON_SLOT_NICK_MAX + 1]; /**< Printable name, "" if none */
} chameleon_slot_info_t;

/**
 * @brief What a remote scan read off a card, for the "SCANNED" summary screen.
 */
typedef struct
{
    uint8_t  uid[10];     /**< Card UID bytes (as read) */
    uint8_t  uid_len;     /**< UID length, 0 if unknown */
    uint16_t pages;       /**< Pages read back */
    uint16_t bytes;       /**< pages x 4 */
    bool     is_amiibo;   /**< Looks like a Nintendo Amiibo (NTAG215 + amiibo CC) */
    bool     identified_only; /**< Named from ATQA/SAK but not dumped (e.g. Classic) */
    char     type[24];    /**< Chip type text, e.g. "NTAG215" or "MIFARE Classic 1K" */
} chameleon_scan_info_t;

/**
 * @brief Progress callback: a short line for the screen plus step/total.
 */
typedef void (*chameleon_link_progress_cb_t)(const char *line, uint8_t step, uint8_t total, void *ctx);

/**
 * @brief Cancel poll: return true to stop as soon as possible.
 */
typedef bool (*chameleon_link_cancel_cb_t)(void *ctx);

/**
 * @brief Loads an Amiibo dump from the SD card and sends it to a Chameleon slot.
 *
 * Blocks until done, failed or cancelled. Starts Bluetooth and connects if
 * needed; the link stays up afterwards so the next send is quick. Call
 * chameleon_link_close() when leaving the screen.
 *
 * @param abs_path Full path of a Flipper-style .nfc file or a raw 532/540/572
 *                 byte dump.
 * @param slot     Chameleon slot, 0 to 7 (shown as 1 to 8 on the Chameleon).
 * @param nick     Slot nickname (up to 32 bytes are used), may be NULL.
 * @param progress Optional progress callback.
 * @param cancel   Optional cancel poll.
 * @param ctx      Passed to both callbacks.
 */
chameleon_link_result_t chameleon_link_send_amiibo(const char *abs_path,
                                                   uint8_t slot,
                                                   const char *nick,
                                                   chameleon_link_progress_cb_t progress,
                                                   chameleon_link_cancel_cb_t cancel,
                                                   void *ctx);

/**
 * @brief Sends a saved NFC tag (NTAG213/215/216) to a Chameleon slot.
 *
 * Like chameleon_link_send_amiibo(), but reads a POOM-saved `.nfc` tag of any
 * NTAG size, sizes the slot to match and writes every page. Returns
 * CHAMELEON_LINK_ERR_UNSUPPORTED for a saved file this build can't send yet
 * (MIFARE Classic, 125 kHz, or an Ultralight variant it can't size).
 *
 * @param abs_path Full path of a POOM-saved `.nfc` tag file.
 * @param slot     Chameleon slot, 0 to 7.
 * @param nick     Slot nickname (up to 32 bytes used), may be NULL.
 * @param progress Optional progress callback.
 * @param cancel   Optional cancel poll.
 * @param ctx      Passed to both callbacks.
 */
chameleon_link_result_t chameleon_link_send_tag(const char *abs_path,
                                                uint8_t slot,
                                                const char *nick,
                                                chameleon_link_progress_cb_t progress,
                                                chameleon_link_cancel_cb_t cancel,
                                                void *ctx);

/**
 * @brief Send a POOM-saved Flipper "Mifare Classic" dump to a Chameleon slot.
 *
 * Writes the dump's blocks to the slot's MIFARE emulation (1K/4K), sets the
 * anti-collision UID/ATQA/SAK and saves. Returns ERR_UNSUPPORTED if the file
 * is not a Mifare Classic dump.
 */
chameleon_link_result_t chameleon_link_send_mfc(const char *abs_path,
                                                uint8_t slot,
                                                const char *nick,
                                                chameleon_link_progress_cb_t progress,
                                                chameleon_link_cancel_cb_t cancel,
                                                void *ctx);

/**
 * @brief Reads the kind of tag in each of the 8 Chameleon slots.
 *
 * Connects if needed. Fills @p kinds[0..7] so the slot picker can show which
 * slots hold something this build can read back.
 *
 * @param kinds    Array of CHAMELEON_LINK_SLOT_COUNT entries, filled in.
 * @param progress Optional progress callback.
 * @param cancel   Optional cancel poll.
 * @param ctx      Passed to both callbacks.
 */
chameleon_link_result_t chameleon_link_read_slot_kinds(chameleon_slot_kind_t *kinds,
                                                       chameleon_link_progress_cb_t progress,
                                                       chameleon_link_cancel_cb_t cancel,
                                                       void *ctx);

/**
 * @brief Reads a full overview of all 8 slots: type, enabled flags and nickname.
 *
 * Connects if needed, then fills @p slots[0..7] so the slot list can show what
 * each slot holds (its tag type or saved nickname) and which one is active.
 *
 * @param slots    Array of CHAMELEON_LINK_SLOT_COUNT entries, filled in.
 * @param progress Optional progress callback.
 * @param cancel   Optional cancel poll.
 * @param ctx      Passed to both callbacks.
 */
chameleon_link_result_t chameleon_link_read_slots(chameleon_slot_info_t *slots,
                                                  chameleon_link_progress_cb_t progress,
                                                  chameleon_link_cancel_cb_t cancel,
                                                  void *ctx);

/**
 * @brief Builds one short screen line describing a slot.
 *
 * Writes the nickname if the slot has one, otherwise the tag type (e.g.
 * "NTAG215", "MIFARE 1K", "EM410x"), otherwise "empty".
 *
 * @param slot    One slot filled by chameleon_link_read_slots(), may be NULL.
 * @param out     Destination buffer.
 * @param out_len Size of @p out.
 */
void chameleon_link_slot_label(const chameleon_slot_info_t *slot, char *out, size_t out_len);

/**
 * @brief Reads the Chameleon's battery level. Connects if needed; leaves the
 *        link up. Returns CHAMELEON_LINK_ERR_REFUSED on firmware without the
 *        battery command.
 *
 * @param out_pct  Charge percentage 0..100, may be NULL.
 * @param out_mv   Battery voltage in millivolts, may be NULL.
 * @param progress Optional progress callback, reports the connect stages.
 * @param cancel   Optional cancel poll, checked while connecting.
 * @param ctx      Passed to the callbacks.
 */
chameleon_link_result_t chameleon_link_battery(uint8_t *out_pct, uint16_t *out_mv,
                                               chameleon_link_progress_cb_t progress,
                                               chameleon_link_cancel_cb_t cancel,
                                               void *ctx);

/**
 * @brief Makes @p slot (0..7) the Chameleon's active slot and saves it, so the
 *        change survives a power cycle. Connects if needed.
 */
chameleon_link_result_t chameleon_link_set_active_slot(uint8_t slot);

/**
 * @brief Enables or disables a slot's HF or LF field and saves the change.
 * @param slot   Slot index 0..7.
 * @param hf     true for the HF (13.56 MHz) field, false for LF (125 kHz).
 * @param enable true to turn the field on, false to turn it off.
 */
chameleon_link_result_t chameleon_link_set_slot_enabled(uint8_t slot, bool hf, bool enable);

/**
 * @brief Renames a slot (its HF or LF nickname) and saves the change.
 * @param slot Slot index 0..7.
 * @param hf   true to name the HF side, false for the LF side.
 * @param name New nickname, UTF-8, trimmed to the Chameleon's limit.
 */
chameleon_link_result_t chameleon_link_set_slot_nick(uint8_t slot, bool hf, const char *name);

/**
 * @brief Reads one Chameleon slot back and saves it to the SD card.
 *
 * The slot's emulated NTAG/Ultralight data is pulled over Bluetooth and written
 * as a POOM `.nfc` file under @p rel_dir, so it appears in the NFC tags list.
 * Slots that are empty or hold a type this build can't save yet return
 * CHAMELEON_LINK_ERR_UNSUPPORTED.
 *
 * @param slot         Chameleon slot, 0 to 7.
 * @param rel_dir      SD folder from the card root, e.g. "/nfc".
 * @param[out] out_rel Filled with the saved path (e.g. "/nfc/Slot3.nfc"), may be NULL.
 * @param out_rel_len  Size of @p out_rel.
 * @param progress     Optional progress callback.
 * @param cancel       Optional cancel poll.
 * @param ctx          Passed to both callbacks.
 */
chameleon_link_result_t chameleon_link_read_slot(uint8_t slot,
                                                 const char *rel_dir,
                                                 char *out_rel,
                                                 size_t out_rel_len,
                                                 chameleon_link_progress_cb_t progress,
                                                 chameleon_link_cancel_cb_t cancel,
                                                 void *ctx);

/**
 * @brief Uses the Chameleon as a remote reader and saves what it finds.
 *
 * Puts the Chameleon into reader mode, reads a Type 2 (NTAG/Ultralight) card
 * held to it, and writes it to the SD card as a POOM `.nfc` file under
 * @p rel_dir. Returns CHAMELEON_LINK_ERR_NO_CARD if nothing is on the reader,
 * or CHAMELEON_LINK_ERR_UNSUPPORTED for a card type this build can't save yet.
 * The Chameleon is put back into emulator mode before returning.
 *
 * The read is retried continuously until a card is presented or the cancel
 * callback returns true, so the reader stays open rather than giving up after
 * one attempt.
 *
 * @param rel_dir       SD folder from the card root, e.g. "/nfc".
 * @param[out] out_rel  Filled with the saved path, may be NULL.
 * @param out_rel_len   Size of @p out_rel.
 * @param[out] out_info Filled with a summary of the card read, may be NULL.
 * @param progress      Optional progress callback.
 * @param cancel        Optional cancel poll.
 * @param ctx           Passed to both callbacks.
 */
chameleon_link_result_t chameleon_link_remote_scan(const char *rel_dir,
                                                   char *out_rel,
                                                   size_t out_rel_len,
                                                   chameleon_scan_info_t *out_info,
                                                   chameleon_link_progress_cb_t progress,
                                                   chameleon_link_cancel_cb_t cancel,
                                                   void *ctx);

/**
 * @brief True while connected to a Chameleon and ready for commands.
 */
bool chameleon_link_is_connected(void);

/**
 * @brief Firmware version the Chameleon reported, as "2.3", or "" if unknown.
 */
const char *chameleon_link_fw_version(void);

/**
 * @brief Queries the Chameleon's firmware version on the open link and caches
 *        it for chameleon_link_fw_version(). Call after the link is up (e.g.
 *        after chameleon_link_battery()). Returns CHAMELEON_LINK_OK when the
 *        link was reachable, an error otherwise.
 */
chameleon_link_result_t chameleon_link_fetch_fw_version(void);

/**
 * @brief Two short screen lines describing a result.
 */
void chameleon_link_result_text(chameleon_link_result_t result, const char **line1, const char **line2);

/**
 * @brief Disconnects and shuts the Bluetooth stack down.
 */
void chameleon_link_close(void);

#ifdef __cplusplus
}
#endif
