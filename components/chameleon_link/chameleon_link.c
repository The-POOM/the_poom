// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

#include "chameleon_link.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_gap_ble_api.h"
#include "esp_gattc_api.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "poom_ble_detector.h"
#include "poom_ble_gatt_client.h"
#include "poom_ble_scan.h"
#include "poom_ble_spam.h"
#include "poom_ble_tracker.h"
#include "poom_nfc_card_ident.h"
#include "poom_nfc_dump.h"
#include "sd_card.h"

/* ---------------------------------------------------------------------------
 * Chameleon Ultra protocol (RfidResearchGroup/ChameleonUltra, docs/protocol.md)
 *
 * Frame: SOF 0x11 | LRC1 0xEF | CMD u16 | STATUS u16 | LEN u16 | LRC2 | DATA | LRC3
 * Multi-byte fields are big-endian. LRC is the two's complement of the byte sum.
 * ------------------------------------------------------------------------- */
#define CHAM_SOF                        (0x11U)
#define CHAM_FRAME_OVERHEAD             (10U)
#define CHAM_MAX_DATA                   (512U)

#define CHAM_CMD_GET_APP_VERSION        (1000U)
#define CHAM_CMD_CHANGE_DEVICE_MODE     (1001U)
#define CHAM_CMD_SET_ACTIVE_SLOT        (1003U)
#define CHAM_CMD_SET_SLOT_TAG_TYPE      (1004U)
#define CHAM_CMD_SET_SLOT_DATA_DEFAULT  (1005U)
#define CHAM_CMD_SET_SLOT_ENABLE        (1006U)
#define CHAM_CMD_SET_SLOT_TAG_NICK      (1007U)
#define CHAM_CMD_SLOT_DATA_CONFIG_SAVE  (1009U)
#define CHAM_CMD_GET_SLOT_INFO          (1019U)
#define CHAM_CMD_HF14A_SCAN             (2000U)
#define CHAM_CMD_HF14A_RAW              (2010U)
#define CHAM_CMD_HF14A_SET_ANTI_COLL    (4001U)
#define CHAM_CMD_HF14A_GET_ANTI_COLL    (4018U)
#define CHAM_CMD_MF0_READ_PAGES         (4021U)
#define CHAM_CMD_MF0_WRITE_PAGES        (4022U)
#define CHAM_CMD_MF0_GET_VERSION        (4023U)
#define CHAM_CMD_MF0_SET_VERSION        (4024U)
#define CHAM_CMD_MF0_GET_SIGNATURE      (4025U)
#define CHAM_CMD_MF0_SET_SIGNATURE      (4026U)
#define CHAM_CMD_MF0_GET_PAGE_COUNT     (4030U)
#define CHAM_CMD_GET_SLOT_TAG_NICK      (1008U)
#define CHAM_CMD_GET_ACTIVE_SLOT        (1018U)
#define CHAM_CMD_GET_ENABLED_SLOTS      (1023U)
#define CHAM_CMD_GET_BATTERY_INFO       (1025U)
#define CHAM_CMD_MF1_WRITE_EMU_BLOCK_DATA (4000U)

/* Chameleon tag_specific_type_t values (tag_base_type.h). */
#define CHAM_TT_NONE                    (0U)
#define CHAM_TT_MIFARE_FIRST            (1000U)
#define CHAM_TT_MIFARE_LAST             (1003U)
#define CHAM_TT_NTAG_FIRST              (1100U)   /* NTAG213 .. NTAG212 block */
#define CHAM_TT_NTAG_LAST               (1108U)
#define CHAM_TT_LF_EM_FIRST             (100U)
#define CHAM_TT_LF_LAST                 (399U)

/* HF14A_RAW option bits (see rc522.c raw cmd bitfield). */
#define CHAM_RAW_CHECK_CRC              (0x04U)
#define CHAM_RAW_KEEP_FIELD             (0x08U)
#define CHAM_RAW_AUTO_SELECT            (0x10U)
#define CHAM_RAW_APPEND_CRC             (0x20U)
#define CHAM_RAW_WAIT_RESP              (0x40U)
#define CHAM_RAW_ACTIVATE_FIELD         (0x80U)

#define CHAM_MODE_READER                (1U)
#define CHAM_READ_PAGES_PER_CMD         (32U)   /* 32 pages = 128 bytes per reply */

#define CHAM_STATUS_HF_TAG_OK           (0x00U)
#define CHAM_STATUS_HF_TAG_NO           (0x01U)
#define CHAM_STATUS_LF_TAG_OK           (0x40U)
#define CHAM_STATUS_LF_TAG_NO_FOUND     (0x41U)
#define CHAM_STATUS_PAR_ERR             (0x60U)
#define CHAM_STATUS_INVALID_CMD         (0x67U)
#define CHAM_STATUS_SUCCESS             (0x68U)
#define CHAM_STATUS_NOT_IMPLEMENTED     (0x69U)
#define CHAM_STATUS_INVALID_SLOT_TYPE   (0x72U)

#define CHAM_TAG_TYPE_NTAG_213          (1100U)
#define CHAM_TAG_TYPE_NTAG_215          (1101U)
#define CHAM_TAG_TYPE_NTAG_216          (1102U)
#define CHAM_SENSE_LF                   (1U)
#define CHAM_SENSE_HF                   (2U)
#define CHAM_MODE_TAG                   (0U)
#define CHAM_NICK_MAX                   (32U)

/* Status returned by GET_SLOT_TAG_NICK when a slot has no saved nickname. */
#define CHAM_STATUS_FLASH_READ_FAIL     (0x71U)

/* Largest NTAG this build can send from a saved tag (NTAG216 = 231 pages). */
#define CHAM_TAG_MAX_PAGES              (231U)
#define NTAG213_PAGES                   (45U)
#define NTAG216_PAGES                   (231U)

/* NTAG215 layout */
#define NTAG215_PAGES                   (135U)
#define NTAG215_PAGE_SIZE               (4U)
#define NTAG215_BYTES                   (NTAG215_PAGES * NTAG215_PAGE_SIZE)
#define NTAG215_DYN_LOCK_PAGE           (130U)
#define NTAG215_CFG0_PAGE               (131U)
#define NTAG215_CFG1_PAGE               (132U)
#define NTAG215_PWD_PAGE                (133U)
#define NTAG215_PACK_PAGE               (134U)
#define NTAG_SIG_SIZE                   (32U)
#define NTAG_VERSION_SIZE               (8U)
#define CHAM_PAGES_PER_WRITE            (16U)

/* Nordic UART Service, little-endian as Bluedroid stores 128-bit UUIDs. */
#define NUS_UUID128(short_lo)                                                   \
    { 0x9EU, 0xCAU, 0xDCU, 0x24U, 0x0EU, 0xE5U, 0xA9U, 0xE0U,                   \
      0x93U, 0xF3U, 0xA3U, 0xB5U, (short_lo), 0x00U, 0x40U, 0x6EU }

static const uint8_t k_nus_service_uuid[16] = NUS_UUID128(0x01U);
static const uint8_t k_nus_rx_uuid[16] = NUS_UUID128(0x02U);      /* POOM writes here */
static const uint8_t k_nus_tx_uuid[16] = NUS_UUID128(0x03U);      /* Chameleon notifies */

#define CHAM_NAME_PREFIX                "Chameleon"

#define CHAM_FIND_TIMEOUT_MS            (20000U)
#define CHAM_CONNECT_TIMEOUT_MS         (12000U)
#define CHAM_WRITE_TIMEOUT_MS           (3000U)
#define CHAM_REPLY_TIMEOUT_MS           (4000U)
#define CHAM_SAVE_REPLY_TIMEOUT_MS      (8000U)
#define CHAM_POLL_MS                    (100U)

#define BIT_FOUND                       (1U << 0)
#define BIT_READY                       (1U << 1)
#define BIT_WRITE_DONE                  (1U << 2)
#define BIT_REPLY                       (1U << 3)
#define BIT_DISCONNECTED                (1U << 4)
#define BIT_OPEN_FAILED                 (1U << 5)
#define BIT_NEEDS_PAIRING               (1U << 6)

typedef struct
{
    uint8_t pages[NTAG215_PAGES][NTAG215_PAGE_SIZE];
    uint8_t uid[7];
    uint8_t version[NTAG_VERSION_SIZE];
    uint8_t signature[NTAG_SIG_SIZE];
    bool signature_set;
} cham_dump_t;

typedef struct
{
    EventGroupHandle_t events;
    portMUX_TYPE lock;
    bool started;
    bool ready;
    bool found;
    esp_bd_addr_t bda;
    esp_gatt_if_t gattc_if;
    uint16_t conn_id;
    uint16_t svc_start;
    uint16_t svc_end;
    uint16_t rx_handle;
    uint16_t mtu;
    esp_gatt_status_t write_status;
    /* Reply reassembly: notifications may split one frame. */
    uint8_t rx_buf[CHAM_FRAME_OVERHEAD + CHAM_MAX_DATA];
    uint16_t rx_len;
    uint8_t reply[CHAM_FRAME_OVERHEAD + CHAM_MAX_DATA];
    uint16_t reply_len;
    char fw_version[8];
} cham_link_t;

EXT_RAM_BSS_ATTR static cham_link_t s_link;
static bool s_link_init = false;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static uint8_t cham_lrc_(const uint8_t *data, size_t len)
{
    uint8_t sum = 0U;
    for(size_t i = 0U; i < len; i++)
    {
        sum = (uint8_t)(sum + data[i]);
    }
    return (uint8_t)(0x100U - sum);
}

static void cham_progress_(chameleon_link_progress_cb_t cb, void *ctx, const char *line,
                           uint8_t step, uint8_t total)
{
    if(cb != NULL)
    {
        cb(line, step, total, ctx);
    }
}

static bool cham_cancelled_(chameleon_link_cancel_cb_t cb, void *ctx)
{
    return (cb != NULL) && cb(ctx);
}

static bool cham_uuid128_eq_(const esp_bt_uuid_t *uuid, const uint8_t want[16])
{
    return (uuid != NULL) && (uuid->len == ESP_UUID_LEN_128) &&
           (memcmp(uuid->uuid.uuid128, want, 16U) == 0);
}

static void cham_link_init_once_(void)
{
    if(s_link_init)
    {
        return;
    }
    memset(&s_link, 0, sizeof(s_link));
    portMUX_INITIALIZE(&s_link.lock);
    s_link.events = xEventGroupCreate();
    s_link.gattc_if = ESP_GATT_IF_NONE;
    s_link_init = (s_link.events != NULL);
}

static void cham_link_reset_session_(void)
{
    taskENTER_CRITICAL(&s_link.lock);
    s_link.ready = false;
    s_link.found = false;
    memset(s_link.bda, 0, sizeof(s_link.bda));
    s_link.gattc_if = ESP_GATT_IF_NONE;
    s_link.conn_id = 0U;
    s_link.svc_start = 0U;
    s_link.svc_end = 0U;
    s_link.rx_handle = 0U;
    s_link.mtu = 23U;
    s_link.rx_len = 0U;
    s_link.reply_len = 0U;
    taskEXIT_CRITICAL(&s_link.lock);
    (void)xEventGroupClearBits(s_link.events, 0x00FFFFFFU);
}

/* ------------------------------------------------------------------------- */
/* Dump loading                                                              */
/* ------------------------------------------------------------------------- */

static bool cham_hex_bytes_(const char *text, uint8_t *out, size_t count)
{
    size_t n = 0U;
    const char *p = text;

    while((*p != '\0') && (n < count))
    {
        while((*p == ' ') || (*p == '\t'))
        {
            p++;
        }
        if(!isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1]))
        {
            break;
        }
        char pair[3] = {p[0], p[1], '\0'};
        out[n++] = (uint8_t)strtoul(pair, NULL, 16);
        p += 2;
    }
    return n == count;
}

static bool cham_dump_load_text_(FILE *f, cham_dump_t *dump)
{
    char line[320];
    bool is_mful = false;
    uint16_t pages_seen = 0U;

    rewind(f);
    while(fgets(line, sizeof(line), f) != NULL)
    {
        char *value = strchr(line, ':');
        if((strstr(line, "Mifare Ultralight") != NULL) || (strstr(line, "NTAG") != NULL))
        {
            is_mful = true;
        }
        if(value == NULL)
        {
            continue;
        }
        *value++ = '\0';
        while((*value == ' ') || (*value == '\t'))
        {
            value++;
        }

        if(strcmp(line, "Signature") == 0)
        {
            dump->signature_set = cham_hex_bytes_(value, dump->signature, NTAG_SIG_SIZE);
        }
        else if((strcmp(line, "Mifare version") == 0) || (strcmp(line, "Version bytes") == 0))
        {
            uint8_t version[NTAG_VERSION_SIZE];
            if(cham_hex_bytes_(value, version, sizeof(version)) &&
               (version[0] == 0x00U) && (version[1] == 0x04U))
            {
                memcpy(dump->version, version, sizeof(version));
            }
        }
        else if(strncmp(line, "Page ", 5U) == 0)
        {
            const unsigned long page = strtoul(&line[5], NULL, 10);
            if((page < NTAG215_PAGES) && cham_hex_bytes_(value, dump->pages[page], NTAG215_PAGE_SIZE))
            {
                if((page + 1U) > pages_seen)
                {
                    pages_seen = (uint16_t)(page + 1U);
                }
            }
        }
    }

    /* 135 pages is a full NTAG215; older POOM saves have 136 (the extra one is
     * a wrapped copy of page 0, ignored above). A dump that stops at page 129
     * still holds every Amiibo byte, so accept it too. */
    return is_mful && (pages_seen >= 130U);
}

static bool cham_dump_load_(const char *path, cham_dump_t *dump)
{
    static const uint8_t ntag215_version[NTAG_VERSION_SIZE] =
        {0x00U, 0x04U, 0x04U, 0x02U, 0x01U, 0x00U, 0x11U, 0x03U};
    FILE *f;
    long size;
    bool ok;

    memset(dump, 0, sizeof(*dump));
    memcpy(dump->version, ntag215_version, sizeof(dump->version));

    if(!sd_card_is_mounted() && (sd_card_mount() != ESP_OK))
    {
        return false;
    }
    f = fopen(path, "rb");
    if(f == NULL)
    {
        return false;
    }
    if(fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return false;
    }
    size = ftell(f);
    rewind(f);

    if((size == 532L) || (size == 540L) || (size == 572L))
    {
        /* Raw Amiibo dumps: 532 lacks PWD/PACK, 572 adds 32 bytes we skip. */
        const size_t want = (size == 532L) ? 532U : NTAG215_BYTES;
        ok = fread(dump->pages, 1U, want, f) == want;
    }
    else
    {
        ok = cham_dump_load_text_(f, dump);
    }
    fclose(f);

    if(!ok || (dump->version[6] != 0x11U))
    {
        return false; /* Not an NTAG215 */
    }

    /* The anti-collision UID must match pages 0-1, so take it from them. */
    dump->uid[0] = dump->pages[0][0];
    dump->uid[1] = dump->pages[0][1];
    dump->uid[2] = dump->pages[0][2];
    dump->uid[3] = dump->pages[1][0];
    dump->uid[4] = dump->pages[1][1];
    dump->uid[5] = dump->pages[1][2];
    dump->uid[6] = dump->pages[1][3];

    if(!dump->signature_set)
    {
        for(size_t i = 0U; i < NTAG_SIG_SIZE; i++)
        {
            if(dump->signature[i] != 0U)
            {
                dump->signature_set = true;
                break;
            }
        }
    }
    return true;
}

static bool cham_dump_is_amiibo_(const cham_dump_t *dump)
{
    static const uint8_t amiibo_cc[4] = {0xF1U, 0x10U, 0xFFU, 0xEEU};
    return memcmp(dump->pages[3], amiibo_cc, sizeof(amiibo_cc)) == 0;
}

/**
 * A reader never sees PWD and PACK, so dumps hold zeros there. Amiibo use a
 * password derived from the UID and PACK 80 80, which the console checks.
 */
static void cham_dump_fix_amiibo_(cham_dump_t *dump)
{
    static const uint8_t cfg_dyn_lock[4] = {0x01U, 0x00U, 0x0FU, 0xBDU};
    static const uint8_t cfg0[4] = {0x00U, 0x00U, 0x00U, 0x04U};
    static const uint8_t cfg1[4] = {0x5FU, 0x00U, 0x00U, 0x00U};
    static const uint8_t zero[12] = {0};
    const uint8_t *u = dump->uid;

    if(!cham_dump_is_amiibo_(dump))
    {
        return;
    }

    if(memcmp(dump->pages[NTAG215_DYN_LOCK_PAGE], zero, sizeof(zero)) == 0)
    {
        memcpy(dump->pages[NTAG215_DYN_LOCK_PAGE], cfg_dyn_lock, 4U);
        memcpy(dump->pages[NTAG215_CFG0_PAGE], cfg0, 4U);
        memcpy(dump->pages[NTAG215_CFG1_PAGE], cfg1, 4U);
    }

    dump->pages[NTAG215_PWD_PAGE][0] = (uint8_t)(0xAAU ^ u[1] ^ u[3]);
    dump->pages[NTAG215_PWD_PAGE][1] = (uint8_t)(0x55U ^ u[2] ^ u[4]);
    dump->pages[NTAG215_PWD_PAGE][2] = (uint8_t)(0xAAU ^ u[3] ^ u[5]);
    dump->pages[NTAG215_PWD_PAGE][3] = (uint8_t)(0x55U ^ u[4] ^ u[6]);
    dump->pages[NTAG215_PACK_PAGE][0] = 0x80U;
    dump->pages[NTAG215_PACK_PAGE][1] = 0x80U;
    dump->pages[NTAG215_PACK_PAGE][2] = 0x00U;
    dump->pages[NTAG215_PACK_PAGE][3] = 0x00U;
}

/* ------------------------------------------------------------------------- */
/* Bluetooth callbacks (run in the Bluedroid task)                           */
/* ------------------------------------------------------------------------- */

static void cham_rx_bytes_(const uint8_t *data, uint16_t len)
{
    bool complete = false;

    taskENTER_CRITICAL(&s_link.lock);
    for(uint16_t i = 0U; i < len; i++)
    {
        if((s_link.rx_len == 0U) && (data[i] != CHAM_SOF))
        {
            continue; /* resync on SOF */
        }
        if(s_link.rx_len >= sizeof(s_link.rx_buf))
        {
            s_link.rx_len = 0U;
            continue;
        }
        s_link.rx_buf[s_link.rx_len++] = data[i];
        if(s_link.rx_len >= CHAM_FRAME_OVERHEAD)
        {
            const uint16_t data_len = (uint16_t)(((uint16_t)s_link.rx_buf[6] << 8) | s_link.rx_buf[7]);
            if(data_len > CHAM_MAX_DATA)
            {
                s_link.rx_len = 0U;
                continue;
            }
            if(s_link.rx_len == (uint16_t)(CHAM_FRAME_OVERHEAD + data_len))
            {
                memcpy(s_link.reply, s_link.rx_buf, s_link.rx_len);
                s_link.reply_len = s_link.rx_len;
                s_link.rx_len = 0U;
                complete = true;
            }
        }
    }
    taskEXIT_CRITICAL(&s_link.lock);

    if(complete)
    {
        (void)xEventGroupSetBits(s_link.events, BIT_REPLY);
    }
}

static bool cham_status_is_pairing_(esp_gatt_status_t status)
{
    return (status == ESP_GATT_INSUF_AUTHENTICATION) || (status == ESP_GATT_INSUF_ENCRYPTION) ||
           (status == ESP_GATT_INSUF_AUTHORIZATION);
}

static void cham_gattc_cb_(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                           esp_ble_gattc_cb_param_t *p)
{
    if(!s_link_init || (p == NULL))
    {
        return;
    }

    switch(event)
    {
        case ESP_GATTC_CONNECT_EVT:
            s_link.gattc_if = gattc_if;
            s_link.conn_id = p->connect.conn_id;
            break;

        case ESP_GATTC_OPEN_EVT:
            if(p->open.status != ESP_GATT_OK)
            {
                (void)xEventGroupSetBits(s_link.events, BIT_OPEN_FAILED);
            }
            break;

        case ESP_GATTC_CFG_MTU_EVT:
            if(p->cfg_mtu.status == ESP_GATT_OK)
            {
                s_link.mtu = p->cfg_mtu.mtu;
            }
            break;

        case ESP_GATTC_SEARCH_RES_EVT:
            if(cham_uuid128_eq_(&p->search_res.srvc_id.uuid, k_nus_service_uuid))
            {
                s_link.svc_start = p->search_res.start_handle;
                s_link.svc_end = p->search_res.end_handle;
            }
            break;

        case ESP_GATTC_SEARCH_CMPL_EVT:
            if((p->search_cmpl.status == ESP_GATT_OK) && (s_link.svc_start != 0U))
            {
                esp_bt_uuid_t uuid = {.len = ESP_UUID_LEN_128};
                esp_gattc_char_elem_t elem = {0};
                uint16_t count = 1U;
                memcpy(uuid.uuid.uuid128, k_nus_rx_uuid, 16U);
                if((esp_ble_gattc_get_char_by_uuid(gattc_if, p->search_cmpl.conn_id,
                                                   s_link.svc_start, s_link.svc_end,
                                                   uuid, &elem, &count) == ESP_GATT_OK) &&
                   (count > 0U))
                {
                    s_link.rx_handle = elem.char_handle;
                }
            }
            if(s_link.rx_handle == 0U)
            {
                (void)xEventGroupSetBits(s_link.events, BIT_OPEN_FAILED);
            }
            break;

        case ESP_GATTC_WRITE_DESCR_EVT:
            /* The GATT client helper turns on notifications for the TX
             * characteristic; once that lands the link is usable. */
            if(p->write.status == ESP_GATT_OK)
            {
                if(s_link.rx_handle != 0U)
                {
                    s_link.ready = true;
                    (void)xEventGroupSetBits(s_link.events, BIT_READY);
                }
            }
            else if(cham_status_is_pairing_(p->write.status))
            {
                (void)xEventGroupSetBits(s_link.events, BIT_NEEDS_PAIRING);
            }
            else
            {
                (void)xEventGroupSetBits(s_link.events, BIT_OPEN_FAILED);
            }
            break;

        case ESP_GATTC_WRITE_CHAR_EVT:
            s_link.write_status = p->write.status;
            if(cham_status_is_pairing_(p->write.status))
            {
                (void)xEventGroupSetBits(s_link.events, BIT_NEEDS_PAIRING);
            }
            (void)xEventGroupSetBits(s_link.events, BIT_WRITE_DONE);
            break;

        case ESP_GATTC_NOTIFY_EVT:
            if(p->notify.handle != s_link.rx_handle)
            {
                cham_rx_bytes_(p->notify.value, p->notify.value_len);
            }
            break;

        case ESP_GATTC_DISCONNECT_EVT:
            s_link.ready = false;
            (void)xEventGroupSetBits(s_link.events, BIT_DISCONNECTED);
            break;

        default:
            break;
    }
}

static void cham_gap_cb_(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
    uint8_t *name;
    uint8_t name_len = 0U;
    const size_t prefix_len = sizeof(CHAM_NAME_PREFIX) - 1U;

    if(!s_link_init || (param == NULL) || (event != ESP_GAP_BLE_SCAN_RESULT_EVT) ||
       (param->scan_rst.search_evt != ESP_GAP_SEARCH_INQ_RES_EVT) || s_link.found)
    {
        return;
    }

    name = esp_ble_resolve_adv_data_by_type(param->scan_rst.ble_adv,
                                            (uint16_t)(param->scan_rst.adv_data_len +
                                                       param->scan_rst.scan_rsp_len),
                                            ESP_BLE_AD_TYPE_NAME_CMPL, &name_len);
    if(name == NULL)
    {
        name = esp_ble_resolve_adv_data_by_type(param->scan_rst.ble_adv,
                                                (uint16_t)(param->scan_rst.adv_data_len +
                                                           param->scan_rst.scan_rsp_len),
                                                ESP_BLE_AD_TYPE_NAME_SHORT, &name_len);
    }
    if((name == NULL) || (name_len < prefix_len) ||
       (memcmp(name, CHAM_NAME_PREFIX, prefix_len) != 0))
    {
        return;
    }

    /* The helper connects when it next hears this address. */
    memcpy(s_link.bda, param->scan_rst.bda, sizeof(s_link.bda));
    s_link.found = true;
    poom_ble_gatt_client_set_remote_bda(s_link.bda);
    (void)xEventGroupSetBits(s_link.events, BIT_FOUND);
}

/* ------------------------------------------------------------------------- */
/* Link management                                                           */
/* ------------------------------------------------------------------------- */

static void cham_stop_other_ble_users_(void)
{
    poom_ble_spam_app_stop();
    poom_ble_tracker_stop();
    (void)poom_ble_detector_stop();
    (void)poom_ble_scan_stop();
    (void)poom_ble_gatt_client_stop();
}

void chameleon_link_close(void)
{
    const poom_ble_gatt_client_event_cb_t empty_cb = {0};

    if(!s_link_init || !s_link.started)
    {
        return;
    }
    /* Clear our callbacks first so no scan-result/GATTC callback runs into a
     * half-torn-down stack. Then explicitly stop any active BLE scan and let
     * in-flight host events drain before the (heavy) stack teardown below.
     * Cancelling (B) during the "Looking for it" scan used to call
     * poom_ble_gatt_client_stop() - which disables and deinits bluedroid - while
     * a scan-result callback was still in flight, which rebooted the device. */
    poom_ble_gatt_client_set_callbacks(empty_cb);
    (void)esp_ble_gap_stop_scanning();
    vTaskDelay(pdMS_TO_TICKS(60));
    (void)poom_ble_gatt_client_stop();
    poom_ble_gatt_client_set_remote_bda(NULL);
    s_link.started = false;
    cham_link_reset_session_();
}

bool chameleon_link_is_connected(void)
{
    return s_link_init && s_link.started && s_link.ready;
}

const char *chameleon_link_fw_version(void)
{
    return s_link_init ? s_link.fw_version : "";
}

/** Waits for any of @p bits, polling for cancel. Returns the bits seen, 0 on timeout. */
static EventBits_t cham_wait_(EventBits_t bits, uint32_t timeout_ms,
                              chameleon_link_cancel_cb_t cancel, void *ctx, bool *cancelled)
{
    uint32_t waited = 0U;
    *cancelled = false;

    while(waited < timeout_ms)
    {
        const EventBits_t got = xEventGroupWaitBits(s_link.events, bits, pdFALSE, pdFALSE,
                                                    pdMS_TO_TICKS(CHAM_POLL_MS));
        if((got & bits) != 0U)
        {
            return got & bits;
        }
        if(cham_cancelled_(cancel, ctx))
        {
            *cancelled = true;
            return 0U;
        }
        waited += CHAM_POLL_MS;
    }
    return 0U;
}

static chameleon_link_result_t cham_open_(chameleon_link_progress_cb_t progress,
                                          chameleon_link_cancel_cb_t cancel, void *ctx)
{
    poom_ble_gatt_client_scan_params_t params;
    poom_ble_gatt_client_event_cb_t cb = {0};
    EventBits_t got;
    bool cancelled = false;

    if(chameleon_link_is_connected())
    {
        return CHAMELEON_LINK_OK;
    }

    chameleon_link_close();
    cham_progress_(progress, ctx, "Starting Bluetooth", 0U, 4U);
    cham_stop_other_ble_users_();
    cham_link_reset_session_();

    memset(&params, 0, sizeof(params));
    params.remote_filter_service_uuid.len = ESP_UUID_LEN_128;
    memcpy(params.remote_filter_service_uuid.uuid.uuid128, k_nus_service_uuid, 16U);
    params.remote_filter_char_uuid.len = ESP_UUID_LEN_128;
    memcpy(params.remote_filter_char_uuid.uuid.uuid128, k_nus_tx_uuid, 16U);
    params.notify_descr_uuid = poom_ble_gatt_client_default_notify_descr_uuid();
    params.ble_scan_params = poom_ble_gatt_client_default_scan_params();
    params.ble_scan_params.scan_type = BLE_SCAN_TYPE_ACTIVE;

    cb.handler_client_cb = cham_gattc_cb_;
    cb.handler_gap_cb = cham_gap_cb_;

    poom_ble_gatt_client_set_remote_device_name(NULL);
    poom_ble_gatt_client_set_remote_bda(NULL);
    poom_ble_gatt_client_set_bonding(false);
    poom_ble_gatt_client_set_recon_mode(false);
    poom_ble_gatt_client_set_scan_params(&params);
    poom_ble_gatt_client_set_callbacks(cb);

    if(poom_ble_gatt_client_start() != ESP_OK)
    {
        chameleon_link_close();
        (void)poom_ble_gatt_client_stop();
        return CHAMELEON_LINK_ERR_BT;
    }
    s_link.started = true;

    cham_progress_(progress, ctx, "Looking for it", 1U, 4U);
    got = cham_wait_(BIT_FOUND, CHAM_FIND_TIMEOUT_MS, cancel, ctx, &cancelled);
    if(cancelled)
    {
        chameleon_link_close();
        return CHAMELEON_LINK_CANCELLED;
    }
    if(got == 0U)
    {
        chameleon_link_close();
        return CHAMELEON_LINK_ERR_NOT_FOUND;
    }

    cham_progress_(progress, ctx, "Connecting", 2U, 4U);
    got = cham_wait_(BIT_READY | BIT_OPEN_FAILED | BIT_DISCONNECTED | BIT_NEEDS_PAIRING,
                     CHAM_CONNECT_TIMEOUT_MS, cancel, ctx, &cancelled);
    if(cancelled)
    {
        chameleon_link_close();
        return CHAMELEON_LINK_CANCELLED;
    }
    if((got & BIT_NEEDS_PAIRING) != 0U)
    {
        chameleon_link_close();
        return CHAMELEON_LINK_ERR_PAIRING;
    }
    if((got & BIT_READY) == 0U)
    {
        chameleon_link_close();
        return CHAMELEON_LINK_ERR_CONNECT;
    }
    return CHAMELEON_LINK_OK;
}

/** Writes one frame in MTU-sized chunks, each acknowledged. */
static chameleon_link_result_t cham_write_frame_(const uint8_t *frame, uint16_t len)
{
    const uint16_t chunk_max = (s_link.mtu > 3U) ? (uint16_t)(s_link.mtu - 3U) : 20U;
    uint16_t off = 0U;

    while(off < len)
    {
        const uint16_t n = (uint16_t)(((len - off) > chunk_max) ? chunk_max : (len - off));
        EventBits_t got;

        (void)xEventGroupClearBits(s_link.events, BIT_WRITE_DONE);
        if(esp_ble_gattc_write_char(s_link.gattc_if, s_link.conn_id, s_link.rx_handle, n,
                                    (uint8_t *)&frame[off], ESP_GATT_WRITE_TYPE_RSP,
                                    ESP_GATT_AUTH_REQ_NONE) != ESP_OK)
        {
            return CHAMELEON_LINK_ERR_NO_REPLY;
        }
        got = xEventGroupWaitBits(s_link.events, BIT_WRITE_DONE | BIT_DISCONNECTED, pdFALSE,
                                  pdFALSE, pdMS_TO_TICKS(CHAM_WRITE_TIMEOUT_MS));
        if((got & BIT_DISCONNECTED) != 0U)
        {
            return CHAMELEON_LINK_ERR_CONNECT;
        }
        if((got & BIT_WRITE_DONE) == 0U)
        {
            return CHAMELEON_LINK_ERR_NO_REPLY;
        }
        if(s_link.write_status != ESP_GATT_OK)
        {
            return cham_status_is_pairing_(s_link.write_status) ? CHAMELEON_LINK_ERR_PAIRING :
                                                                  CHAMELEON_LINK_ERR_NO_REPLY;
        }
        off = (uint16_t)(off + n);
    }
    return CHAMELEON_LINK_OK;
}

/**
 * Sends one command and waits for its reply.
 *
 * @param[out] status    Status from the reply.
 * @param[out] resp      Optional reply data buffer.
 * @param      resp_max  Size of @p resp.
 * @param[out] resp_len  Optional reply data length.
 */
static chameleon_link_result_t cham_cmd_(uint16_t cmd, const uint8_t *data, uint16_t len,
                                         uint16_t *status, uint8_t *resp, uint16_t resp_max,
                                         uint16_t *resp_len, uint32_t timeout_ms)
{
    uint8_t frame[CHAM_FRAME_OVERHEAD + CHAM_MAX_DATA];
    chameleon_link_result_t r;
    EventBits_t got;
    uint16_t reply_cmd;
    uint16_t reply_data_len;

    if((len > CHAM_MAX_DATA) || !chameleon_link_is_connected())
    {
        return CHAMELEON_LINK_ERR_CONNECT;
    }

    frame[0] = CHAM_SOF;
    frame[1] = cham_lrc_(frame, 1U);
    frame[2] = (uint8_t)(cmd >> 8);
    frame[3] = (uint8_t)cmd;
    frame[4] = 0x00U;
    frame[5] = 0x00U;
    frame[6] = (uint8_t)(len >> 8);
    frame[7] = (uint8_t)len;
    frame[8] = cham_lrc_(&frame[2], 6U);
    if(len > 0U)
    {
        memcpy(&frame[9], data, len);
    }
    frame[9U + len] = cham_lrc_(&frame[9], len);

    taskENTER_CRITICAL(&s_link.lock);
    s_link.rx_len = 0U;
    s_link.reply_len = 0U;
    taskEXIT_CRITICAL(&s_link.lock);
    (void)xEventGroupClearBits(s_link.events, BIT_REPLY);

    r = cham_write_frame_(frame, (uint16_t)(CHAM_FRAME_OVERHEAD + len));
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    for(;;)
    {
        got = xEventGroupWaitBits(s_link.events, BIT_REPLY | BIT_DISCONNECTED, pdTRUE, pdFALSE,
                                  pdMS_TO_TICKS(timeout_ms));
        if((got & BIT_DISCONNECTED) != 0U)
        {
            (void)xEventGroupSetBits(s_link.events, BIT_DISCONNECTED);
            return CHAMELEON_LINK_ERR_CONNECT;
        }
        if((got & BIT_REPLY) == 0U)
        {
            return CHAMELEON_LINK_ERR_NO_REPLY;
        }

        taskENTER_CRITICAL(&s_link.lock);
        memcpy(frame, s_link.reply, s_link.reply_len);
        taskEXIT_CRITICAL(&s_link.lock);

        reply_cmd = (uint16_t)(((uint16_t)frame[2] << 8) | frame[3]);
        if(reply_cmd == cmd)
        {
            break; /* ignore anything that is not our reply */
        }
    }

    reply_data_len = (uint16_t)(((uint16_t)frame[6] << 8) | frame[7]);
    if(status != NULL)
    {
        *status = (uint16_t)(((uint16_t)frame[4] << 8) | frame[5]);
    }
    if(resp_len != NULL)
    {
        *resp_len = reply_data_len;
    }
    if((resp != NULL) && (resp_max > 0U))
    {
        memcpy(resp, &frame[9], (reply_data_len < resp_max) ? reply_data_len : resp_max);
    }
    return CHAMELEON_LINK_OK;
}

/** Sends a command that must answer SUCCESS (or HF_TAG_OK). */
static chameleon_link_result_t cham_cmd_ok_(uint16_t cmd, const uint8_t *data, uint16_t len,
                                            uint32_t timeout_ms)
{
    uint16_t status = 0U;
    const chameleon_link_result_t r =
        cham_cmd_(cmd, data, len, &status, NULL, 0U, NULL, timeout_ms);

    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    if((status == CHAM_STATUS_SUCCESS) || (status == CHAM_STATUS_HF_TAG_OK))
    {
        return CHAMELEON_LINK_OK;
    }
    if((status == CHAM_STATUS_INVALID_CMD) || (status == CHAM_STATUS_NOT_IMPLEMENTED))
    {
        return CHAMELEON_LINK_ERR_OLD_FW;
    }
    printf("[W] [chameleon] cmd %u status 0x%02X\r\n", (unsigned)cmd, (unsigned)status);
    return CHAMELEON_LINK_ERR_REFUSED;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

chameleon_link_result_t chameleon_link_send_amiibo(const char *abs_path,
                                                   uint8_t slot,
                                                   const char *nick,
                                                   chameleon_link_progress_cb_t progress,
                                                   chameleon_link_cancel_cb_t cancel,
                                                   void *ctx)
{
    cham_dump_t *dump;
    chameleon_link_result_t r;
    uint8_t buf[2U + (CHAM_PAGES_PER_WRITE * NTAG215_PAGE_SIZE)];
    uint8_t version[2] = {0};
    uint16_t status = 0U;
    uint16_t resp_len = 0U;
    char line[24];

    if((abs_path == NULL) || (slot >= CHAMELEON_LINK_SLOT_COUNT))
    {
        return CHAMELEON_LINK_ERR_FILE;
    }

    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }

    dump = (cham_dump_t *)heap_caps_calloc(1U, sizeof(*dump), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(dump == NULL)
    {
        dump = (cham_dump_t *)calloc(1U, sizeof(*dump));
    }
    if(dump == NULL)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }
    if(!cham_dump_load_(abs_path, dump))
    {
        free(dump);
        return CHAMELEON_LINK_ERR_FILE;
    }
    cham_dump_fix_amiibo_(dump);

    r = cham_open_(progress, cancel, ctx);
    if(r != CHAMELEON_LINK_OK)
    {
        free(dump);
        return r;
    }

    (void)snprintf(line, sizeof(line), "Setting up slot %u", (unsigned)(slot + 1U));
    cham_progress_(progress, ctx, line, 3U, 4U);

    /* Firmware version, for the result screen. */
    r = cham_cmd_(CHAM_CMD_GET_APP_VERSION, NULL, 0U, &status, version, sizeof(version),
                  &resp_len, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK)
    {
        goto done;
    }
    if((status == CHAM_STATUS_SUCCESS) && (resp_len >= 2U))
    {
        (void)snprintf(s_link.fw_version, sizeof(s_link.fw_version), "%u.%u",
                       (unsigned)version[0], (unsigned)version[1]);
    }

    /* Emulator mode, then the chosen slot as an NTAG215 with fresh data. */
    buf[0] = CHAM_MODE_TAG;
    r = cham_cmd_ok_(CHAM_CMD_CHANGE_DEVICE_MODE, buf, 1U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    buf[0] = slot;
    r = cham_cmd_ok_(CHAM_CMD_SET_ACTIVE_SLOT, buf, 1U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    buf[0] = slot;
    buf[1] = (uint8_t)(CHAM_TAG_TYPE_NTAG_215 >> 8);
    buf[2] = (uint8_t)CHAM_TAG_TYPE_NTAG_215;
    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_TAG_TYPE, buf, 3U, CHAM_REPLY_TIMEOUT_MS);
    if(r == CHAMELEON_LINK_ERR_REFUSED)
    {
        r = CHAMELEON_LINK_ERR_OLD_FW; /* PAR_ERR here means NTAG215 is unknown */
    }
    if(r != CHAMELEON_LINK_OK) goto done;

    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_DATA_DEFAULT, buf, 3U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    buf[0] = slot;
    buf[1] = CHAM_SENSE_HF;
    buf[2] = 1U;
    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_ENABLE, buf, 3U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    /* The slot must now report a full NTAG215. */
    r = cham_cmd_(CHAM_CMD_MF0_GET_PAGE_COUNT, NULL, 0U, &status, buf, 1U, &resp_len,
                  CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;
    if(status == CHAM_STATUS_INVALID_CMD)
    {
        r = CHAMELEON_LINK_ERR_OLD_FW;
        goto done;
    }
    if((status != CHAM_STATUS_SUCCESS) || (resp_len < 1U) || (buf[0] < NTAG215_PAGES))
    {
        printf("[W] [chameleon] page count status 0x%02X pages %u\r\n", (unsigned)status,
               (unsigned)buf[0]);
        r = CHAMELEON_LINK_ERR_REFUSED;
        goto done;
    }

    /* Pages, 16 at a time. */
    for(uint16_t page = 0U; page < NTAG215_PAGES; page = (uint16_t)(page + CHAM_PAGES_PER_WRITE))
    {
        const uint16_t count = (uint16_t)(((NTAG215_PAGES - page) > CHAM_PAGES_PER_WRITE) ?
                                          CHAM_PAGES_PER_WRITE : (NTAG215_PAGES - page));
        if(cham_cancelled_(cancel, ctx))
        {
            r = CHAMELEON_LINK_CANCELLED;
            goto done;
        }
        (void)snprintf(line, sizeof(line), "Writing %u%%",
                       (unsigned)((page * 100U) / NTAG215_PAGES));
        cham_progress_(progress, ctx, line, 3U, 4U);

        buf[0] = (uint8_t)page;
        buf[1] = (uint8_t)count;
        memcpy(&buf[2], dump->pages[page], (size_t)count * NTAG215_PAGE_SIZE);
        r = cham_cmd_ok_(CHAM_CMD_MF0_WRITE_PAGES, buf,
                         (uint16_t)(2U + (count * NTAG215_PAGE_SIZE)), CHAM_REPLY_TIMEOUT_MS);
        if(r != CHAMELEON_LINK_OK) goto done;
    }

    /* UID / ATQA 0x0044 / SAK 0x00, no ATS: fixed for every NTAG215. */
    buf[0] = 7U;
    memcpy(&buf[1], dump->uid, 7U);
    buf[8] = 0x44U;
    buf[9] = 0x00U;
    buf[10] = 0x00U;
    buf[11] = 0U;
    r = cham_cmd_ok_(CHAM_CMD_HF14A_SET_ANTI_COLL, buf, 12U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    r = cham_cmd_ok_(CHAM_CMD_MF0_SET_VERSION, dump->version, NTAG_VERSION_SIZE,
                     CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    if(dump->signature_set)
    {
        r = cham_cmd_ok_(CHAM_CMD_MF0_SET_SIGNATURE, dump->signature, NTAG_SIG_SIZE,
                         CHAM_REPLY_TIMEOUT_MS);
        if(r != CHAMELEON_LINK_OK) goto done;
    }

    if((nick != NULL) && (nick[0] != '\0'))
    {
        uint8_t nick_buf[2U + CHAM_NICK_MAX];
        size_t n = strlen(nick);
        if(n > CHAM_NICK_MAX)
        {
            n = CHAM_NICK_MAX;
            /* Do not cut a UTF-8 character in half. */
            while((n > 0U) && (((uint8_t)nick[n] & 0xC0U) == 0x80U))
            {
                n--;
            }
        }
        nick_buf[0] = slot;
        nick_buf[1] = CHAM_SENSE_HF;
        memcpy(&nick_buf[2], nick, n);
        /* A nickname is a nicety: carry on if it is refused. */
        (void)cham_cmd_ok_(CHAM_CMD_SET_SLOT_TAG_NICK, nick_buf, (uint16_t)(2U + n),
                           CHAM_SAVE_REPLY_TIMEOUT_MS);
    }

    cham_progress_(progress, ctx, "Saving", 4U, 4U);
    r = cham_cmd_ok_(CHAM_CMD_SLOT_DATA_CONFIG_SAVE, NULL, 0U, CHAM_SAVE_REPLY_TIMEOUT_MS);

done:
    free(dump);
    if((r == CHAMELEON_LINK_ERR_CONNECT) || (r == CHAMELEON_LINK_ERR_NO_REPLY) ||
       (r == CHAMELEON_LINK_ERR_PAIRING))
    {
        /* Start clean next time. */
        chameleon_link_close();
    }
    return r;
}

/* ------------------------------------------------------------------------- */
/* Sending a saved NFC tag (any NTAG size) to a slot                         */
/* ------------------------------------------------------------------------- */

typedef struct
{
    uint8_t  pages[CHAM_TAG_MAX_PAGES][NTAG215_PAGE_SIZE];
    uint16_t pages_count;
    uint8_t  version[NTAG_VERSION_SIZE];
    bool     has_version;
    uint8_t  signature[NTAG_SIG_SIZE];
    bool     has_signature;
    uint16_t cham_type;
} cham_tag_t;

/** Loads a POOM-saved Flipper `.nfc` tag of any NTAG size into a cham_tag_t. */
static bool cham_tag_load_(const char *path, cham_tag_t *tag)
{
    char line[320];
    FILE *f;
    uint16_t dev_type = 0U;

    memset(tag, 0, sizeof(*tag));

    if(!sd_card_is_mounted() && (sd_card_mount() != ESP_OK))
    {
        return false;
    }
    f = fopen(path, "rb");
    if(f == NULL)
    {
        return false;
    }

    while(fgets(line, sizeof(line), f) != NULL)
    {
        char *value;
        if(strstr(line, "Device type") != NULL)
        {
            if(strstr(line, "NTAG213") != NULL)      dev_type = CHAM_TAG_TYPE_NTAG_213;
            else if(strstr(line, "NTAG215") != NULL) dev_type = CHAM_TAG_TYPE_NTAG_215;
            else if(strstr(line, "NTAG216") != NULL) dev_type = CHAM_TAG_TYPE_NTAG_216;
        }
        value = strchr(line, ':');
        if(value == NULL)
        {
            continue;
        }
        *value++ = '\0';
        while((*value == ' ') || (*value == '\t'))
        {
            value++;
        }

        if(strcmp(line, "Signature") == 0)
        {
            tag->has_signature = cham_hex_bytes_(value, tag->signature, NTAG_SIG_SIZE);
        }
        else if((strcmp(line, "Mifare version") == 0) || (strcmp(line, "Version bytes") == 0))
        {
            if(cham_hex_bytes_(value, tag->version, NTAG_VERSION_SIZE) &&
               (tag->version[0] == 0x00U) && (tag->version[1] == 0x04U))
            {
                tag->has_version = true;
            }
        }
        else if(strncmp(line, "Page ", 5U) == 0)
        {
            const unsigned long page = strtoul(&line[5], NULL, 10);
            if((page < CHAM_TAG_MAX_PAGES) &&
               cham_hex_bytes_(value, tag->pages[page], NTAG215_PAGE_SIZE))
            {
                if((uint16_t)(page + 1U) > tag->pages_count)
                {
                    tag->pages_count = (uint16_t)(page + 1U);
                }
            }
        }
    }
    fclose(f);

    /* Pick the Chameleon tag type: version byte 6, then the header, then size. */
    if(tag->has_version)
    {
        switch(tag->version[6])
        {
            case 0x0FU: tag->cham_type = CHAM_TAG_TYPE_NTAG_213; break;
            case 0x11U: tag->cham_type = CHAM_TAG_TYPE_NTAG_215; break;
            case 0x13U: tag->cham_type = CHAM_TAG_TYPE_NTAG_216; break;
            default: break;
        }
    }
    if(tag->cham_type == 0U)
    {
        tag->cham_type = dev_type;
    }
    if(tag->cham_type == 0U)
    {
        if(tag->pages_count >= NTAG216_PAGES)      tag->cham_type = CHAM_TAG_TYPE_NTAG_216;
        else if(tag->pages_count >= NTAG215_PAGES) tag->cham_type = CHAM_TAG_TYPE_NTAG_215;
        else if(tag->pages_count >= NTAG213_PAGES) tag->cham_type = CHAM_TAG_TYPE_NTAG_213;
    }

    if((tag->cham_type == 0U) || (tag->pages_count < 16U))
    {
        return false;
    }

    /* Never send more pages than the chosen type can hold. */
    {
        uint16_t cap = NTAG215_PAGES;
        if(tag->cham_type == CHAM_TAG_TYPE_NTAG_213)      cap = NTAG213_PAGES;
        else if(tag->cham_type == CHAM_TAG_TYPE_NTAG_216) cap = NTAG216_PAGES;
        if(tag->pages_count > cap)
        {
            tag->pages_count = cap;
        }
    }

    /* Fill in a plausible version if the file had none. */
    if(!tag->has_version)
    {
        static const uint8_t v213[NTAG_VERSION_SIZE] = {0x00U, 0x04U, 0x04U, 0x02U, 0x01U, 0x00U, 0x0FU, 0x03U};
        static const uint8_t v215[NTAG_VERSION_SIZE] = {0x00U, 0x04U, 0x04U, 0x02U, 0x01U, 0x00U, 0x11U, 0x03U};
        static const uint8_t v216[NTAG_VERSION_SIZE] = {0x00U, 0x04U, 0x04U, 0x02U, 0x01U, 0x00U, 0x13U, 0x03U};
        const uint8_t *v = v215;
        if(tag->cham_type == CHAM_TAG_TYPE_NTAG_213)      v = v213;
        else if(tag->cham_type == CHAM_TAG_TYPE_NTAG_216) v = v216;
        memcpy(tag->version, v, NTAG_VERSION_SIZE);
    }
    return true;
}

chameleon_link_result_t chameleon_link_send_tag(const char *abs_path,
                                                uint8_t slot,
                                                const char *nick,
                                                chameleon_link_progress_cb_t progress,
                                                chameleon_link_cancel_cb_t cancel,
                                                void *ctx)
{
    cham_tag_t *tag;
    chameleon_link_result_t r;
    uint8_t buf[2U + (CHAM_PAGES_PER_WRITE * NTAG215_PAGE_SIZE)];
    uint8_t version[2] = {0};
    uint16_t status = 0U;
    uint16_t resp_len = 0U;
    char line[24];
    uint8_t uid[7];

    if((abs_path == NULL) || (slot >= CHAMELEON_LINK_SLOT_COUNT))
    {
        return CHAMELEON_LINK_ERR_FILE;
    }
    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }

    tag = (cham_tag_t *)heap_caps_calloc(1U, sizeof(*tag), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(tag == NULL)
    {
        tag = (cham_tag_t *)calloc(1U, sizeof(*tag));
    }
    if(tag == NULL)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }
    if(!cham_tag_load_(abs_path, tag))
    {
        free(tag);
        return CHAMELEON_LINK_ERR_UNSUPPORTED;
    }

    /* The anti-collision UID must match pages 0-1, so take it from them. */
    uid[0] = tag->pages[0][0];
    uid[1] = tag->pages[0][1];
    uid[2] = tag->pages[0][2];
    uid[3] = tag->pages[1][0];
    uid[4] = tag->pages[1][1];
    uid[5] = tag->pages[1][2];
    uid[6] = tag->pages[1][3];

    r = cham_open_(progress, cancel, ctx);
    if(r != CHAMELEON_LINK_OK)
    {
        free(tag);
        return r;
    }

    (void)snprintf(line, sizeof(line), "Setting up slot %u", (unsigned)(slot + 1U));
    cham_progress_(progress, ctx, line, 3U, 4U);

    r = cham_cmd_(CHAM_CMD_GET_APP_VERSION, NULL, 0U, &status, version, sizeof(version),
                  &resp_len, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;
    if((status == CHAM_STATUS_SUCCESS) && (resp_len >= 2U))
    {
        (void)snprintf(s_link.fw_version, sizeof(s_link.fw_version), "%u.%u",
                       (unsigned)version[0], (unsigned)version[1]);
    }

    buf[0] = CHAM_MODE_TAG;
    r = cham_cmd_ok_(CHAM_CMD_CHANGE_DEVICE_MODE, buf, 1U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    buf[0] = slot;
    r = cham_cmd_ok_(CHAM_CMD_SET_ACTIVE_SLOT, buf, 1U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    buf[0] = slot;
    buf[1] = (uint8_t)(tag->cham_type >> 8);
    buf[2] = (uint8_t)tag->cham_type;
    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_TAG_TYPE, buf, 3U, CHAM_REPLY_TIMEOUT_MS);
    if(r == CHAMELEON_LINK_ERR_REFUSED)
    {
        r = CHAMELEON_LINK_ERR_OLD_FW; /* PAR_ERR here means this NTAG is unknown */
    }
    if(r != CHAMELEON_LINK_OK) goto done;

    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_DATA_DEFAULT, buf, 3U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    buf[0] = slot;
    buf[1] = CHAM_SENSE_HF;
    buf[2] = 1U;
    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_ENABLE, buf, 3U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    r = cham_cmd_(CHAM_CMD_MF0_GET_PAGE_COUNT, NULL, 0U, &status, buf, 1U, &resp_len,
                  CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;
    if(status == CHAM_STATUS_INVALID_CMD)
    {
        r = CHAMELEON_LINK_ERR_OLD_FW;
        goto done;
    }
    if((status != CHAM_STATUS_SUCCESS) || (resp_len < 1U) || (buf[0] < tag->pages_count))
    {
        r = CHAMELEON_LINK_ERR_REFUSED;
        goto done;
    }

    for(uint16_t page = 0U; page < tag->pages_count; page = (uint16_t)(page + CHAM_PAGES_PER_WRITE))
    {
        const uint16_t count = (uint16_t)(((tag->pages_count - page) > CHAM_PAGES_PER_WRITE) ?
                                          CHAM_PAGES_PER_WRITE : (tag->pages_count - page));
        if(cham_cancelled_(cancel, ctx))
        {
            r = CHAMELEON_LINK_CANCELLED;
            goto done;
        }
        (void)snprintf(line, sizeof(line), "Writing %u%%",
                       (unsigned)((page * 100U) / tag->pages_count));
        cham_progress_(progress, ctx, line, 3U, 4U);

        buf[0] = (uint8_t)page;
        buf[1] = (uint8_t)count;
        memcpy(&buf[2], tag->pages[page], (size_t)count * NTAG215_PAGE_SIZE);
        r = cham_cmd_ok_(CHAM_CMD_MF0_WRITE_PAGES, buf,
                         (uint16_t)(2U + (count * NTAG215_PAGE_SIZE)), CHAM_REPLY_TIMEOUT_MS);
        if(r != CHAMELEON_LINK_OK) goto done;
    }

    buf[0] = 7U;
    memcpy(&buf[1], uid, 7U);
    buf[8] = 0x44U;
    buf[9] = 0x00U;
    buf[10] = 0x00U;
    buf[11] = 0U;
    r = cham_cmd_ok_(CHAM_CMD_HF14A_SET_ANTI_COLL, buf, 12U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    r = cham_cmd_ok_(CHAM_CMD_MF0_SET_VERSION, tag->version, NTAG_VERSION_SIZE,
                     CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    if(tag->has_signature)
    {
        r = cham_cmd_ok_(CHAM_CMD_MF0_SET_SIGNATURE, tag->signature, NTAG_SIG_SIZE,
                         CHAM_REPLY_TIMEOUT_MS);
        if(r != CHAMELEON_LINK_OK) goto done;
    }

    if((nick != NULL) && (nick[0] != '\0'))
    {
        uint8_t nick_buf[2U + CHAM_NICK_MAX];
        size_t n = strlen(nick);
        if(n > CHAM_NICK_MAX)
        {
            n = CHAM_NICK_MAX;
            while((n > 0U) && (((uint8_t)nick[n] & 0xC0U) == 0x80U))
            {
                n--;
            }
        }
        nick_buf[0] = slot;
        nick_buf[1] = CHAM_SENSE_HF;
        memcpy(&nick_buf[2], nick, n);
        (void)cham_cmd_ok_(CHAM_CMD_SET_SLOT_TAG_NICK, nick_buf, (uint16_t)(2U + n),
                           CHAM_SAVE_REPLY_TIMEOUT_MS);
    }

    cham_progress_(progress, ctx, "Saving", 4U, 4U);
    r = cham_cmd_ok_(CHAM_CMD_SLOT_DATA_CONFIG_SAVE, NULL, 0U, CHAM_SAVE_REPLY_TIMEOUT_MS);

done:
    free(tag);
    if((r == CHAMELEON_LINK_ERR_CONNECT) || (r == CHAMELEON_LINK_ERR_NO_REPLY) ||
       (r == CHAMELEON_LINK_ERR_PAIRING))
    {
        chameleon_link_close();
    }
    return r;
}

/* ------------------------------------------------------------------------- */
/* Sending a MIFARE Classic dump to a slot                                   */
/* ------------------------------------------------------------------------- */

#define CHAM_MFC_BLOCK_SIZE   (16U)
#define CHAM_MFC_MAX_BLOCKS   (256U)
#define CHAM_BLOCKS_PER_WRITE (4U)

typedef struct
{
    uint8_t  blocks[CHAM_MFC_MAX_BLOCKS][CHAM_MFC_BLOCK_SIZE];
    uint16_t block_count;
    uint8_t  uid[10];
    uint8_t  uid_len;
    uint8_t  atqa[2];
    uint8_t  sak;
    uint16_t cham_type;
} cham_mfc_t;

static int cham_mfc_nib_(char c)
{
    if((c >= '0') && (c <= '9')) { return c - '0'; }
    if((c >= 'a') && (c <= 'f')) { return (c - 'a') + 10; }
    if((c >= 'A') && (c <= 'F')) { return (c - 'A') + 10; }
    return -1;
}

/* Parse a space-separated hex byte row (Flipper style), treating "??" as 0x00.
 * Returns how many bytes were stored (at most max). */
static uint8_t cham_mfc_hex_row_(const char *s, uint8_t *out, uint8_t max)
{
    uint8_t n = 0U;
    while(n < max)
    {
        while((*s == ' ') || (*s == '\t')) { s++; }
        if((*s == '\0') || (*s == '\r') || (*s == '\n')) { break; }
        if((s[0] == '?') && (s[1] == '?'))
        {
            out[n] = 0x00U;
            n++;
            s += 2;
            continue;
        }
        {
            const int hi = cham_mfc_nib_(s[0]);
            const int lo = (hi >= 0) ? cham_mfc_nib_(s[1]) : -1;
            if(lo < 0) { break; }
            out[n] = (uint8_t)(((unsigned)hi << 4) | (unsigned)lo);
            n++;
            s += 2;
        }
    }
    return n;
}

/* Reads a POOM-saved Flipper "Mifare Classic" dump into blocks + UID/ATQA/SAK. */
static bool cham_mfc_load_(const char *path, cham_mfc_t *mfc)
{
    char line[160];
    FILE *f;
    bool is_classic = false;

    memset(mfc, 0, sizeof(*mfc));

    if(!sd_card_is_mounted() && (sd_card_mount() != ESP_OK))
    {
        return false;
    }
    f = fopen(path, "rb");
    if(f == NULL)
    {
        return false;
    }

    while(fgets(line, sizeof(line), f) != NULL)
    {
        char *value;
        if(strstr(line, "Device type: Mifare Classic") != NULL)
        {
            is_classic = true;
        }
        value = strchr(line, ':');
        if(value == NULL)
        {
            continue;
        }
        *value++ = '\0';
        while((*value == ' ') || (*value == '\t'))
        {
            value++;
        }

        if(strcmp(line, "UID") == 0)
        {
            mfc->uid_len = cham_mfc_hex_row_(value, mfc->uid, (uint8_t)sizeof(mfc->uid));
        }
        else if(strcmp(line, "ATQA") == 0)
        {
            (void)cham_mfc_hex_row_(value, mfc->atqa, 2U);
        }
        else if(strcmp(line, "SAK") == 0)
        {
            uint8_t b = 0U;
            if(cham_mfc_hex_row_(value, &b, 1U) == 1U)
            {
                mfc->sak = b;
            }
        }
        else if(strncmp(line, "Block ", 6U) == 0)
        {
            const unsigned long blk = strtoul(&line[6], NULL, 10);
            if(blk < CHAM_MFC_MAX_BLOCKS)
            {
                (void)cham_mfc_hex_row_(value, mfc->blocks[blk], CHAM_MFC_BLOCK_SIZE);
                if((uint16_t)(blk + 1U) > mfc->block_count)
                {
                    mfc->block_count = (uint16_t)(blk + 1U);
                }
            }
        }
    }
    fclose(f);

    if(!is_classic || (mfc->block_count == 0U))
    {
        return false;
    }

    /* Pick the Chameleon MIFARE type from the block count and pad to its full
     * size (any block the dump didn't carry stays zero). */
    if(mfc->block_count <= 20U)       { mfc->cham_type = 1000U; mfc->block_count = 20U; }
    else if(mfc->block_count <= 64U)  { mfc->cham_type = 1001U; mfc->block_count = 64U; }
    else if(mfc->block_count <= 128U) { mfc->cham_type = 1002U; mfc->block_count = 128U; }
    else                              { mfc->cham_type = 1003U; mfc->block_count = 256U; }

    if(mfc->uid_len == 0U)
    {
        memcpy(mfc->uid, mfc->blocks[0], 4U);
        mfc->uid_len = 4U;
    }
    if((mfc->atqa[0] == 0U) && (mfc->atqa[1] == 0U))
    {
        mfc->atqa[0] = 0x04U;
        mfc->atqa[1] = 0x00U;
    }
    return true;
}

chameleon_link_result_t chameleon_link_send_mfc(const char *abs_path,
                                                uint8_t slot,
                                                const char *nick,
                                                chameleon_link_progress_cb_t progress,
                                                chameleon_link_cancel_cb_t cancel,
                                                void *ctx)
{
    cham_mfc_t *mfc;
    chameleon_link_result_t r;
    uint8_t buf[1U + (CHAM_BLOCKS_PER_WRITE * CHAM_MFC_BLOCK_SIZE)];
    uint8_t setup[3];
    uint8_t ac[1U + 10U + 2U + 1U + 1U];
    char line[24];

    if((abs_path == NULL) || (slot >= CHAMELEON_LINK_SLOT_COUNT))
    {
        return CHAMELEON_LINK_ERR_FILE;
    }
    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }

    mfc = (cham_mfc_t *)heap_caps_calloc(1U, sizeof(*mfc), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(mfc == NULL)
    {
        mfc = (cham_mfc_t *)calloc(1U, sizeof(*mfc));
    }
    if(mfc == NULL)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }
    if(!cham_mfc_load_(abs_path, mfc))
    {
        free(mfc);
        return CHAMELEON_LINK_ERR_UNSUPPORTED;
    }

    r = cham_open_(progress, cancel, ctx);
    if(r != CHAMELEON_LINK_OK)
    {
        free(mfc);
        return r;
    }

    (void)snprintf(line, sizeof(line), "Setting up slot %u", (unsigned)(slot + 1U));
    cham_progress_(progress, ctx, line, 3U, 4U);

    buf[0] = CHAM_MODE_TAG;
    r = cham_cmd_ok_(CHAM_CMD_CHANGE_DEVICE_MODE, buf, 1U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    setup[0] = slot;
    r = cham_cmd_ok_(CHAM_CMD_SET_ACTIVE_SLOT, setup, 1U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    setup[0] = slot;
    setup[1] = (uint8_t)(mfc->cham_type >> 8);
    setup[2] = (uint8_t)mfc->cham_type;
    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_TAG_TYPE, setup, 3U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_DATA_DEFAULT, setup, 3U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    setup[0] = slot;
    setup[1] = CHAM_SENSE_HF;
    setup[2] = 1U;
    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_ENABLE, setup, 3U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK) goto done;

    for(uint16_t blk = 0U; blk < mfc->block_count; blk = (uint16_t)(blk + CHAM_BLOCKS_PER_WRITE))
    {
        const uint16_t count = (uint16_t)(((mfc->block_count - blk) > CHAM_BLOCKS_PER_WRITE) ?
                                          CHAM_BLOCKS_PER_WRITE : (mfc->block_count - blk));
        if(cham_cancelled_(cancel, ctx))
        {
            r = CHAMELEON_LINK_CANCELLED;
            goto done;
        }
        (void)snprintf(line, sizeof(line), "Writing %u%%",
                       (unsigned)(((uint32_t)blk * 100U) / mfc->block_count));
        cham_progress_(progress, ctx, line, 3U, 4U);

        buf[0] = (uint8_t)blk;
        memcpy(&buf[1], mfc->blocks[blk], (size_t)count * CHAM_MFC_BLOCK_SIZE);
        r = cham_cmd_ok_(CHAM_CMD_MF1_WRITE_EMU_BLOCK_DATA, buf,
                         (uint16_t)(1U + (count * CHAM_MFC_BLOCK_SIZE)), CHAM_REPLY_TIMEOUT_MS);
        if(r != CHAMELEON_LINK_OK) goto done;
    }

    {
        const uint8_t n = (mfc->uid_len <= 10U) ? mfc->uid_len : 10U;
        uint16_t p = 0U;
        ac[p++] = n;
        memcpy(&ac[p], mfc->uid, n);
        p = (uint16_t)(p + n);
        ac[p++] = mfc->atqa[0];
        ac[p++] = mfc->atqa[1];
        ac[p++] = mfc->sak;
        ac[p++] = 0U;
        r = cham_cmd_ok_(CHAM_CMD_HF14A_SET_ANTI_COLL, ac, p, CHAM_REPLY_TIMEOUT_MS);
        if(r != CHAMELEON_LINK_OK) goto done;
    }

    if((nick != NULL) && (nick[0] != '\0'))
    {
        uint8_t nick_buf[2U + CHAM_NICK_MAX];
        size_t nlen = strlen(nick);
        if(nlen > CHAM_NICK_MAX)
        {
            nlen = CHAM_NICK_MAX;
            while((nlen > 0U) && (((uint8_t)nick[nlen] & 0xC0U) == 0x80U))
            {
                nlen--;
            }
        }
        nick_buf[0] = slot;
        nick_buf[1] = CHAM_SENSE_HF;
        memcpy(&nick_buf[2], nick, nlen);
        (void)cham_cmd_ok_(CHAM_CMD_SET_SLOT_TAG_NICK, nick_buf, (uint16_t)(2U + nlen),
                           CHAM_SAVE_REPLY_TIMEOUT_MS);
    }

    cham_progress_(progress, ctx, "Saving", 4U, 4U);
    r = cham_cmd_ok_(CHAM_CMD_SLOT_DATA_CONFIG_SAVE, NULL, 0U, CHAM_SAVE_REPLY_TIMEOUT_MS);

done:
    free(mfc);
    if((r == CHAMELEON_LINK_ERR_CONNECT) || (r == CHAMELEON_LINK_ERR_NO_REPLY) ||
       (r == CHAMELEON_LINK_ERR_PAIRING))
    {
        chameleon_link_close();
    }
    return r;
}

/* ------------------------------------------------------------------------- */
/* Reading slots and remote scanning                                         */
/* ------------------------------------------------------------------------- */

static chameleon_slot_kind_t cham_kind_from_type_(uint16_t t)
{
    if(t == CHAM_TT_NONE)
    {
        return CHAMELEON_SLOT_EMPTY;
    }
    if((t >= CHAM_TT_NTAG_FIRST) && (t <= CHAM_TT_NTAG_LAST))
    {
        return CHAMELEON_SLOT_NTAG; /* NTAG and Ultralight family */
    }
    if((t >= CHAM_TT_MIFARE_FIRST) && (t <= CHAM_TT_MIFARE_LAST))
    {
        return CHAMELEON_SLOT_MIFARE;
    }
    if((t >= CHAM_TT_LF_EM_FIRST) && (t <= CHAM_TT_LF_LAST))
    {
        return CHAMELEON_SLOT_LF;
    }
    return CHAMELEON_SLOT_OTHER;
}

/** Reads the 8 slots' (hf, lf) tag types with GET_SLOT_INFO. */
static chameleon_link_result_t cham_get_slot_types_(uint16_t hf[CHAMELEON_LINK_SLOT_COUNT],
                                                    uint16_t lf[CHAMELEON_LINK_SLOT_COUNT])
{
    uint8_t resp[4U * CHAMELEON_LINK_SLOT_COUNT];
    uint16_t status = 0U;
    uint16_t rlen = 0U;
    const chameleon_link_result_t r =
        cham_cmd_(CHAM_CMD_GET_SLOT_INFO, NULL, 0U, &status, resp, sizeof(resp), &rlen,
                  CHAM_REPLY_TIMEOUT_MS);

    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    if((status == CHAM_STATUS_INVALID_CMD) || (status == CHAM_STATUS_NOT_IMPLEMENTED))
    {
        return CHAMELEON_LINK_ERR_OLD_FW;
    }
    if((status != CHAM_STATUS_SUCCESS) || (rlen < sizeof(resp)))
    {
        return CHAMELEON_LINK_ERR_REFUSED;
    }
    for(uint8_t i = 0U; i < CHAMELEON_LINK_SLOT_COUNT; i++)
    {
        hf[i] = (uint16_t)(((uint16_t)resp[i * 4U] << 8) | resp[i * 4U + 1U]);
        lf[i] = (uint16_t)(((uint16_t)resp[i * 4U + 2U] << 8) | resp[i * 4U + 3U]);
    }
    return CHAMELEON_LINK_OK;
}

chameleon_link_result_t chameleon_link_read_slot_kinds(chameleon_slot_kind_t *kinds,
                                                       chameleon_link_progress_cb_t progress,
                                                       chameleon_link_cancel_cb_t cancel,
                                                       void *ctx)
{
    uint16_t hf[CHAMELEON_LINK_SLOT_COUNT];
    uint16_t lf[CHAMELEON_LINK_SLOT_COUNT];
    chameleon_link_result_t r;

    if(kinds == NULL)
    {
        return CHAMELEON_LINK_ERR_FILE;
    }
    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }

    r = cham_open_(progress, cancel, ctx);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    r = cham_get_slot_types_(hf, lf);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    for(uint8_t i = 0U; i < CHAMELEON_LINK_SLOT_COUNT; i++)
    {
        chameleon_slot_kind_t kind = cham_kind_from_type_(hf[i]);
        if((kind == CHAMELEON_SLOT_EMPTY) && (lf[i] != CHAM_TT_NONE))
        {
            kind = cham_kind_from_type_(lf[i]);
        }
        kinds[i] = kind;
    }
    return CHAMELEON_LINK_OK;
}

/** A short display name for a Chameleon tag_specific_type_t value. */
static const char *cham_type_name_(uint16_t t)
{
    switch(t)
    {
        case 0U:    return "empty";
        /* NTAG / Ultralight block (1100..1108) */
        case 1100U: return "NTAG213";
        case 1101U: return "NTAG215";
        case 1102U: return "NTAG216";
        case 1103U: return "Ultralight";
        case 1104U: return "Ultralight C";
        case 1105U: return "UL EV1";
        case 1106U: return "UL EV1";
        case 1107U: return "NTAG210";
        case 1108U: return "NTAG212";
        /* MIFARE Classic (1000..1003) */
        case 1000U: return "MIFARE Mini";
        case 1001U: return "MIFARE 1K";
        case 1002U: return "MIFARE 2K";
        case 1003U: return "MIFARE 4K";
        /* 125 kHz */
        case 100U: case 101U: case 102U: case 103U: case 104U: return "EM410x";
        case 150U: return "PAC";
        case 170U: return "Viking";
        case 180U: return "Jablotron";
        case 200U: return "HID Prox";
        case 201U: return "IOProx";
        case 202U: return "Pyramid";
        case 310U: return "IDTeck";
        /* Legacy common types (1..8) from older Chameleon firmware */
        case 1U: return "EM410x";
        case 2U: return "MIFARE Mini";
        case 3U: return "MIFARE 1K";
        case 4U: return "MIFARE 2K";
        case 5U: return "MIFARE 4K";
        case 6U: return "NTAG213";
        case 7U: return "NTAG215";
        case 8U: return "NTAG216";
        default: break;
    }
    return "Tag";
}

void chameleon_link_slot_label(const chameleon_slot_info_t *slot, char *out, size_t out_len)
{
    if((out == NULL) || (out_len == 0U))
    {
        return;
    }
    if(slot == NULL)
    {
        out[0] = '\0';
        return;
    }
    if(slot->nick[0] != '\0')
    {
        (void)snprintf(out, out_len, "%s", slot->nick);
        return;
    }
    {
        const uint16_t t = (slot->hf_type != 0U) ? slot->hf_type : slot->lf_type;
        (void)snprintf(out, out_len, "%s", cham_type_name_(t));
    }
}

/** Reads one slot's nickname for a sense (HF/LF) into a printable ASCII string. */
static void cham_read_nick_(uint8_t slot, uint8_t sense, char *out, size_t out_len)
{
    uint8_t req[2];
    uint8_t resp[40];
    uint16_t status = 0U;
    uint16_t rlen = 0U;
    size_t n;
    size_t w = 0U;

    if((out == NULL) || (out_len == 0U))
    {
        return;
    }
    out[0] = '\0';
    req[0] = slot;
    req[1] = sense;
    if(cham_cmd_(CHAM_CMD_GET_SLOT_TAG_NICK, req, 2U, &status, resp, sizeof(resp), &rlen,
                 CHAM_REPLY_TIMEOUT_MS) != CHAMELEON_LINK_OK)
    {
        return;
    }
    if((status != CHAM_STATUS_SUCCESS) || (rlen == 0U))
    {
        return; /* FLASH_READ_FAIL simply means no nickname is set */
    }
    n = rlen;
    if(n > (out_len - 1U))
    {
        n = out_len - 1U;
    }
    for(size_t i = 0U; i < n; i++)
    {
        const uint8_t c = resp[i];
        out[w++] = ((c >= 0x20U) && (c <= 0x7EU)) ? (char)c : '?';
    }
    out[w] = '\0';
}

chameleon_link_result_t chameleon_link_read_slots(chameleon_slot_info_t *slots,
                                                  chameleon_link_progress_cb_t progress,
                                                  chameleon_link_cancel_cb_t cancel,
                                                  void *ctx)
{
    uint16_t hf[CHAMELEON_LINK_SLOT_COUNT];
    uint16_t lf[CHAMELEON_LINK_SLOT_COUNT];
    uint8_t enabled[2U * CHAMELEON_LINK_SLOT_COUNT];
    bool have_enabled = false;
    uint8_t active = 0xFFU;
    uint16_t status = 0U;
    uint16_t rlen = 0U;
    chameleon_link_result_t r;

    if(slots == NULL)
    {
        return CHAMELEON_LINK_ERR_FILE;
    }
    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }

    r = cham_open_(progress, cancel, ctx);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    cham_progress_(progress, ctx, "Reading slots", 1U, 2U);
    r = cham_get_slot_types_(hf, lf);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    /* Enabled flags and active slot are a nicety: carry on if unsupported. */
    if((cham_cmd_(CHAM_CMD_GET_ENABLED_SLOTS, NULL, 0U, &status, enabled, sizeof(enabled),
                  &rlen, CHAM_REPLY_TIMEOUT_MS) == CHAMELEON_LINK_OK) &&
       (status == CHAM_STATUS_SUCCESS) && (rlen >= sizeof(enabled)))
    {
        have_enabled = true;
    }
    status = 0U;
    rlen = 0U;
    {
        uint8_t a[1];
        if((cham_cmd_(CHAM_CMD_GET_ACTIVE_SLOT, NULL, 0U, &status, a, sizeof(a), &rlen,
                      CHAM_REPLY_TIMEOUT_MS) == CHAMELEON_LINK_OK) &&
           (status == CHAM_STATUS_SUCCESS) && (rlen >= 1U))
        {
            active = a[0];
        }
    }

    for(uint8_t i = 0U; i < CHAMELEON_LINK_SLOT_COUNT; i++)
    {
        chameleon_slot_kind_t kind = cham_kind_from_type_(hf[i]);
        if((kind == CHAMELEON_SLOT_EMPTY) && (lf[i] != CHAM_TT_NONE))
        {
            kind = cham_kind_from_type_(lf[i]);
        }
        slots[i].kind = kind;
        slots[i].hf_type = hf[i];
        slots[i].lf_type = lf[i];
        slots[i].hf_enabled = have_enabled ? (enabled[i * 2U] != 0U) : (hf[i] != CHAM_TT_NONE);
        slots[i].lf_enabled = have_enabled ? (enabled[i * 2U + 1U] != 0U) : (lf[i] != CHAM_TT_NONE);
        slots[i].active = (i == active);
        slots[i].nick[0] = '\0';

        if(cham_cancelled_(cancel, ctx))
        {
            return CHAMELEON_LINK_CANCELLED;
        }
        cham_progress_(progress, ctx, "Reading slots", 2U, 2U);

        /* Pull the nickname for whichever sense actually holds a tag. */
        if(hf[i] != CHAM_TT_NONE)
        {
            cham_read_nick_(i, CHAM_SENSE_HF, slots[i].nick, sizeof(slots[i].nick));
        }
        else if(lf[i] != CHAM_TT_NONE)
        {
            cham_read_nick_(i, CHAM_SENSE_LF, slots[i].nick, sizeof(slots[i].nick));
        }
    }
    return CHAMELEON_LINK_OK;
}

chameleon_link_result_t chameleon_link_fetch_fw_version(void)
{
    uint8_t version[2] = {0};
    uint16_t status = 0U;
    uint16_t rlen = 0U;
    chameleon_link_result_t r;

    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }
    r = cham_open_(NULL, NULL, NULL);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    r = cham_cmd_(CHAM_CMD_GET_APP_VERSION, NULL, 0U, &status, version, sizeof(version), &rlen,
                  CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    if((status == CHAM_STATUS_SUCCESS) && (rlen >= 2U))
    {
        (void)snprintf(s_link.fw_version, sizeof(s_link.fw_version), "%u.%u",
                       (unsigned)version[0], (unsigned)version[1]);
    }
    return CHAMELEON_LINK_OK;
}

chameleon_link_result_t chameleon_link_battery(uint8_t *out_pct, uint16_t *out_mv,
                                               chameleon_link_progress_cb_t progress,
                                               chameleon_link_cancel_cb_t cancel,
                                               void *ctx)
{
    uint8_t resp[8];
    uint16_t status = 0U;
    uint16_t rlen = 0U;
    chameleon_link_result_t r;

    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }
    r = cham_open_(progress, cancel, ctx);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    r = cham_cmd_(CHAM_CMD_GET_BATTERY_INFO, NULL, 0U, &status, resp, sizeof(resp), &rlen,
                  CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    if(status != CHAM_STATUS_SUCCESS)
    {
        return CHAMELEON_LINK_ERR_REFUSED;
    }
    /* Reply is 2 bytes voltage (mV, big-endian) then 1 byte percentage. */
    if(rlen < 3U)
    {
        return CHAMELEON_LINK_ERR_REFUSED;
    }
    if(out_mv != NULL)
    {
        *out_mv = (uint16_t)(((uint16_t)resp[0] << 8) | (uint16_t)resp[1]);
    }
    if(out_pct != NULL)
    {
        *out_pct = (resp[2] > 100U) ? 100U : resp[2];
    }
    return CHAMELEON_LINK_OK;
}

chameleon_link_result_t chameleon_link_set_active_slot(uint8_t slot)
{
    uint8_t buf[1];
    chameleon_link_result_t r;

    if(slot >= CHAMELEON_LINK_SLOT_COUNT)
    {
        return CHAMELEON_LINK_ERR_FILE;
    }
    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }
    r = cham_open_(NULL, NULL, NULL);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    buf[0] = slot;
    r = cham_cmd_ok_(CHAM_CMD_SET_ACTIVE_SLOT, buf, 1U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    /* Persist so the change survives a power cycle. */
    (void)cham_cmd_ok_(CHAM_CMD_SLOT_DATA_CONFIG_SAVE, NULL, 0U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    return CHAMELEON_LINK_OK;
}

chameleon_link_result_t chameleon_link_set_slot_enabled(uint8_t slot, bool hf, bool enable)
{
    uint8_t buf[3];
    chameleon_link_result_t r;

    if(slot >= CHAMELEON_LINK_SLOT_COUNT)
    {
        return CHAMELEON_LINK_ERR_FILE;
    }
    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }
    r = cham_open_(NULL, NULL, NULL);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    buf[0] = slot;
    buf[1] = hf ? CHAM_SENSE_HF : CHAM_SENSE_LF;
    buf[2] = enable ? 1U : 0U;
    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_ENABLE, buf, 3U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    (void)cham_cmd_ok_(CHAM_CMD_SLOT_DATA_CONFIG_SAVE, NULL, 0U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    return CHAMELEON_LINK_OK;
}

chameleon_link_result_t chameleon_link_set_slot_nick(uint8_t slot, bool hf, const char *name)
{
    uint8_t nick_buf[2U + CHAM_NICK_MAX];
    size_t n;
    chameleon_link_result_t r;

    if((slot >= CHAMELEON_LINK_SLOT_COUNT) || (name == NULL))
    {
        return CHAMELEON_LINK_ERR_FILE;
    }
    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }
    r = cham_open_(NULL, NULL, NULL);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    n = strlen(name);
    if(n > CHAM_NICK_MAX)
    {
        n = CHAM_NICK_MAX;
        /* Do not cut a UTF-8 character in half. */
        while((n > 0U) && (((uint8_t)name[n] & 0xC0U) == 0x80U))
        {
            n--;
        }
    }
    nick_buf[0] = slot;
    nick_buf[1] = hf ? CHAM_SENSE_HF : CHAM_SENSE_LF;
    if(n > 0U)
    {
        memcpy(&nick_buf[2], name, n);
    }
    r = cham_cmd_ok_(CHAM_CMD_SET_SLOT_TAG_NICK, nick_buf, (uint16_t)(2U + n),
                     CHAM_SAVE_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    (void)cham_cmd_ok_(CHAM_CMD_SLOT_DATA_CONFIG_SAVE, NULL, 0U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    return CHAMELEON_LINK_OK;
}

/** Fills a dump's UID/ATQA/SAK from the active slot's anti-collision data. */
static void cham_fill_id_from_anti_coll_(poom_nfc_dump_t *dump)
{
    uint8_t resp[64];
    uint16_t status = 0U;
    uint16_t rlen = 0U;

    if(cham_cmd_(CHAM_CMD_HF14A_GET_ANTI_COLL, NULL, 0U, &status, resp, sizeof(resp), &rlen,
                 CHAM_REPLY_TIMEOUT_MS) != CHAMELEON_LINK_OK)
    {
        return;
    }
    if((status != CHAM_STATUS_SUCCESS) || (rlen < 1U))
    {
        return;
    }
    const uint8_t uid_len = resp[0];
    if((uid_len == 0U) || (uid_len > 10U) || (rlen < (uint16_t)(1U + uid_len + 3U)))
    {
        return;
    }
    dump->id.uid_len = (uid_len > POOM_NFC_CARD_UID_MAX) ? POOM_NFC_CARD_UID_MAX : uid_len;
    memcpy(dump->id.uid, &resp[1], dump->id.uid_len);
    dump->id.atqa[0] = resp[1U + uid_len];
    dump->id.atqa[1] = resp[1U + uid_len + 1U];
    dump->id.sak = resp[1U + uid_len + 2U];
}

chameleon_link_result_t chameleon_link_read_slot(uint8_t slot,
                                                 const char *rel_dir,
                                                 char *out_rel,
                                                 size_t out_rel_len,
                                                 chameleon_link_progress_cb_t progress,
                                                 chameleon_link_cancel_cb_t cancel,
                                                 void *ctx)
{
    poom_nfc_dump_t *dump;
    uint16_t hf[CHAMELEON_LINK_SLOT_COUNT];
    uint16_t lf[CHAMELEON_LINK_SLOT_COUNT];
    uint8_t buf[8];
    uint8_t resp[CHAM_READ_PAGES_PER_CMD * NTAG215_PAGE_SIZE];
    uint16_t status = 0U;
    uint16_t rlen = 0U;
    chameleon_link_result_t r;
    char name[24];
    char line[24];
    uint16_t nr_pages;

    if((slot >= CHAMELEON_LINK_SLOT_COUNT) || (rel_dir == NULL))
    {
        return CHAMELEON_LINK_ERR_FILE;
    }
    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }

    r = cham_open_(progress, cancel, ctx);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    buf[0] = CHAM_MODE_TAG;
    (void)cham_cmd_ok_(CHAM_CMD_CHANGE_DEVICE_MODE, buf, 1U, CHAM_REPLY_TIMEOUT_MS);

    r = cham_get_slot_types_(hf, lf);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    if(cham_kind_from_type_(hf[slot]) != CHAMELEON_SLOT_NTAG)
    {
        return CHAMELEON_LINK_ERR_UNSUPPORTED;
    }

    (void)snprintf(line, sizeof(line), "Reading slot %u", (unsigned)(slot + 1U));
    cham_progress_(progress, ctx, line, 1U, 3U);

    buf[0] = slot;
    r = cham_cmd_ok_(CHAM_CMD_SET_ACTIVE_SLOT, buf, 1U, CHAM_SAVE_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    r = cham_cmd_(CHAM_CMD_MF0_GET_PAGE_COUNT, NULL, 0U, &status, resp, 1U, &rlen,
                  CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    if((status == CHAM_STATUS_INVALID_CMD) || (status == CHAM_STATUS_NOT_IMPLEMENTED))
    {
        return CHAMELEON_LINK_ERR_OLD_FW;
    }
    if(status == CHAM_STATUS_INVALID_SLOT_TYPE)
    {
        return CHAMELEON_LINK_ERR_UNSUPPORTED;
    }
    if((status != CHAM_STATUS_SUCCESS) || (rlen < 1U) || (resp[0] == 0U))
    {
        return CHAMELEON_LINK_ERR_REFUSED;
    }
    nr_pages = resp[0];
    if(nr_pages > POOM_NFC_DUMP_MAX_PAGES)
    {
        nr_pages = POOM_NFC_DUMP_MAX_PAGES;
    }

    dump = (poom_nfc_dump_t *)heap_caps_calloc(1U, sizeof(*dump), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(dump == NULL)
    {
        dump = (poom_nfc_dump_t *)calloc(1U, sizeof(*dump));
    }
    if(dump == NULL)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }
    dump->read_mode = POOM_NFC_DUMP_READ_FULL;
    dump->read_ok = true;
    dump->page_size = POOM_NFC_DUMP_PAGE_SIZE;
    dump->id.type = 10U; /* NFC-A */

    for(uint16_t page = 0U; page < nr_pages; page = (uint16_t)(page + CHAM_READ_PAGES_PER_CMD))
    {
        const uint16_t count = (uint16_t)(((nr_pages - page) > CHAM_READ_PAGES_PER_CMD) ?
                                          CHAM_READ_PAGES_PER_CMD : (nr_pages - page));
        if(cham_cancelled_(cancel, ctx))
        {
            free(dump);
            return CHAMELEON_LINK_CANCELLED;
        }
        (void)snprintf(line, sizeof(line), "Reading %u%%",
                       (unsigned)((page * 100U) / nr_pages));
        cham_progress_(progress, ctx, line, 1U, 3U);

        buf[0] = (uint8_t)page;
        buf[1] = (uint8_t)count;
        r = cham_cmd_(CHAM_CMD_MF0_READ_PAGES, buf, 2U, &status, resp, sizeof(resp), &rlen,
                      CHAM_REPLY_TIMEOUT_MS);
        if(r != CHAMELEON_LINK_OK)
        {
            free(dump);
            return r;
        }
        if(status == CHAM_STATUS_INVALID_SLOT_TYPE)
        {
            free(dump);
            return CHAMELEON_LINK_ERR_UNSUPPORTED;
        }
        if((status != CHAM_STATUS_SUCCESS) || (rlen < (uint16_t)(count * NTAG215_PAGE_SIZE)))
        {
            free(dump);
            return CHAMELEON_LINK_ERR_REFUSED;
        }
        memcpy(dump->pages[page], resp, (size_t)count * NTAG215_PAGE_SIZE);
    }
    dump->pages_total = nr_pages;
    dump->pages_read = nr_pages;

    cham_progress_(progress, ctx, "Saving", 2U, 3U);

    /* Version and signature, so a re-emulated Amiibo is complete. */
    if((cham_cmd_(CHAM_CMD_MF0_GET_VERSION, NULL, 0U, &status, dump->version_bytes,
                  sizeof(dump->version_bytes), &rlen, CHAM_REPLY_TIMEOUT_MS) == CHAMELEON_LINK_OK) &&
       (status == CHAM_STATUS_SUCCESS) && (rlen >= sizeof(dump->version_bytes)))
    {
        dump->has_version_bytes = true;
    }
    if((cham_cmd_(CHAM_CMD_MF0_GET_SIGNATURE, NULL, 0U, &status, dump->signature,
                  sizeof(dump->signature), &rlen, CHAM_REPLY_TIMEOUT_MS) == CHAMELEON_LINK_OK) &&
       (status == CHAM_STATUS_SUCCESS) && (rlen >= sizeof(dump->signature)))
    {
        for(size_t i = 0U; i < sizeof(dump->signature); i++)
        {
            if(dump->signature[i] != 0U)
            {
                dump->has_signature = true;
                break;
            }
        }
    }

    cham_fill_id_from_anti_coll_(dump);
    if(dump->id.uid_len == 0U)
    {
        /* Fall back to the UID in pages 0-1. */
        dump->id.uid_len = 7U;
        dump->id.uid[0] = dump->pages[0][0];
        dump->id.uid[1] = dump->pages[0][1];
        dump->id.uid[2] = dump->pages[0][2];
        dump->id.uid[3] = dump->pages[1][0];
        dump->id.uid[4] = dump->pages[1][1];
        dump->id.uid[5] = dump->pages[1][2];
        dump->id.uid[6] = dump->pages[1][3];
        dump->id.atqa[0] = 0x44U;
        dump->id.atqa[1] = 0x00U;
        dump->id.sak = 0x00U;
    }

    (void)snprintf(name, sizeof(name), "Chameleon slot %u", (unsigned)(slot + 1U));
    r = (poom_nfc_dump_save_mful_named_to_sd(dump, rel_dir, name, out_rel, out_rel_len) == ESP_OK) ?
        CHAMELEON_LINK_OK : CHAMELEON_LINK_ERR_SD;
    free(dump);
    return r;
}

/** Sends one HF14A_RAW command; returns reader status in @p status_out. */
static chameleon_link_result_t cham_raw_(const uint8_t *payload, uint8_t plen, uint8_t opt,
                                         uint8_t *resp, uint16_t resp_max, uint16_t *rlen,
                                         uint16_t *status_out)
{
    uint8_t data[5U + 64U];

    if(plen > 64U)
    {
        return CHAMELEON_LINK_ERR_REFUSED;
    }
    data[0] = opt;
    data[1] = 0x00U;
    data[2] = 0xC8U; /* response timeout 200 ms, big-endian */
    data[3] = (uint8_t)(((uint16_t)plen * 8U) >> 8);
    data[4] = (uint8_t)((uint16_t)plen * 8U);
    if(plen > 0U)
    {
        memcpy(&data[5], payload, plen);
    }
    return cham_cmd_(CHAM_CMD_HF14A_RAW, data, (uint16_t)(5U + plen), status_out, resp, resp_max,
                     rlen, CHAM_REPLY_TIMEOUT_MS);
}

/*
 * The reader's RF field only stays on between HF14A_RAW commands while the
 * keep_field bit is set, and auto_select re-runs the anti-collision each time.
 * So every read below keeps the field on and selects the card only on the
 * first command; the field is powered down for us when we switch the Chameleon
 * back to tag mode at the end of the scan.
 */
#define CHAM_RAW_READ_BASE (CHAM_RAW_WAIT_RESP | CHAM_RAW_APPEND_CRC | \
                            CHAM_RAW_CHECK_CRC | CHAM_RAW_KEEP_FIELD)

/** Reads one Type-2 page group (4 pages) over the Chameleon's reader. */
static chameleon_link_result_t cham_raw_read4_(uint8_t page, bool select,
                                               uint8_t out16[16], bool *got)
{
    uint8_t payload[2] = {0x30U, page};
    uint8_t opt = (uint8_t)CHAM_RAW_READ_BASE;
    uint16_t status = 0U;
    uint16_t rlen = 0U;
    chameleon_link_result_t r;

    if(select)
    {
        opt |= CHAM_RAW_AUTO_SELECT;
    }
    *got = false;
    r = cham_raw_(payload, 2U, opt, out16, 16U, &rlen, &status);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }
    *got = (status == CHAM_STATUS_HF_TAG_OK) && (rlen >= 16U);
    return CHAMELEON_LINK_OK;
}

/** NTAG/Ultralight total page count from the storage-size byte of GET_VERSION. */
static uint16_t cham_t2t_pages_from_version_(const uint8_t version[8])
{
    switch(version[6])
    {
        case 0x0FU: return 45U;  /* NTAG213 */
        case 0x11U: return 135U; /* NTAG215 */
        case 0x13U: return 231U; /* NTAG216 */
        case 0x0BU: return 20U;  /* Ultralight EV1 48 bytes */
        case 0x0EU: return 41U;  /* Ultralight EV1 128 bytes */
        default:    return 0U;
    }
}

/** NTAG total page count from the capability container in page 3. */
static uint16_t cham_t2t_pages_from_cc_(const uint8_t page3[4])
{
    if((page3[0] == 0xE1U) && (page3[1] == 0x10U))
    {
        switch(page3[2])
        {
            case 0x12U: return 45U;  /* NTAG213 */
            case 0x3EU: return 135U; /* NTAG215 */
            case 0x6DU: return 231U; /* NTAG216 */
            default:    break;
        }
    }
    return 0U;
}

chameleon_link_result_t chameleon_link_remote_scan(const char *rel_dir,
                                                   char *out_rel,
                                                   size_t out_rel_len,
                                                   chameleon_scan_info_t *out_info,
                                                   chameleon_link_progress_cb_t progress,
                                                   chameleon_link_cancel_cb_t cancel,
                                                   void *ctx)
{
    poom_nfc_dump_t *dump = NULL;
    uint8_t buf[4];
    uint8_t resp[64];
    uint8_t page16[16];
    uint16_t status = 0U;
    uint16_t rlen = 0U;
    chameleon_link_result_t r;
    uint16_t total_pages;
    uint8_t uid_len;
    bool got = false;
    char line[24];

    if(rel_dir == NULL)
    {
        return CHAMELEON_LINK_ERR_FILE;
    }
    cham_link_init_once_();
    if(!s_link_init)
    {
        return CHAMELEON_LINK_ERR_NO_MEM;
    }

    r = cham_open_(progress, cancel, ctx);
    if(r != CHAMELEON_LINK_OK)
    {
        return r;
    }

    buf[0] = CHAM_MODE_READER;
    r = cham_cmd_ok_(CHAM_CMD_CHANGE_DEVICE_MODE, buf, 1U, CHAM_REPLY_TIMEOUT_MS);
    if(r != CHAMELEON_LINK_OK)
    {
        goto restore;
    }

    /*
     * Keep asking the reader for a card until one is presented or the user
     * cancels (B). A single scan gives up almost instantly when nothing is on
     * the reader, which read as "it stopped scanning too quickly" - so loop,
     * polling the cancel flag between tries, and stay in reader mode. A real
     * transport error (link dropped) still bails out.
     */
    uid_len = 0U;
    for(;;)
    {
        if(cham_cancelled_(cancel, ctx))
        {
            r = CHAMELEON_LINK_CANCELLED;
            goto restore;
        }

        cham_progress_(progress, ctx, "Hold card - B cancel", 1U, 3U);

        r = cham_cmd_(CHAM_CMD_HF14A_SCAN, NULL, 0U, &status, resp, sizeof(resp),
                      &rlen, CHAM_REPLY_TIMEOUT_MS);
        if(r != CHAMELEON_LINK_OK)
        {
            goto restore;   /* link/transport error - stop, don't spin */
        }

        if((status == CHAM_STATUS_HF_TAG_OK) && (rlen >= 1U))
        {
            uid_len = resp[0];
            if((uid_len != 0U) && (uid_len <= 10U) &&
               (rlen >= (uint16_t)(1U + uid_len + 3U)))
            {
                break;   /* got a usable tag */
            }
            uid_len = 0U;
        }

        /* nothing usable yet: wait briefly (polling cancel) and try again */
        {
            uint32_t waited;
            for(waited = 0U; waited < 300U; waited += 60U)
            {
                if(cham_cancelled_(cancel, ctx))
                {
                    r = CHAMELEON_LINK_CANCELLED;
                    goto restore;
                }
                vTaskDelay(pdMS_TO_TICKS(60));
            }
        }
    }

    dump = (poom_nfc_dump_t *)heap_caps_calloc(1U, sizeof(*dump), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(dump == NULL)
    {
        dump = (poom_nfc_dump_t *)calloc(1U, sizeof(*dump));
    }
    if(dump == NULL)
    {
        r = CHAMELEON_LINK_ERR_NO_MEM;
        goto restore;
    }
    dump->read_mode = POOM_NFC_DUMP_READ_FULL;
    dump->read_ok = true;
    dump->page_size = POOM_NFC_DUMP_PAGE_SIZE;
    dump->id.type = 10U; /* NFC-A */
    dump->id.uid_len = (uid_len > POOM_NFC_CARD_UID_MAX) ? POOM_NFC_CARD_UID_MAX : uid_len;
    memcpy(dump->id.uid, &resp[1], dump->id.uid_len);
    dump->id.atqa[0] = resp[1U + uid_len];
    dump->id.atqa[1] = resp[1U + uid_len + 1U];
    dump->id.sak = resp[1U + uid_len + 2U];

    /*
     * Only ISO14443A Type 2 (SAK 0x00, Ultralight/NTAG) is page-dumped in this
     * build. Anything else (MIFARE Classic, DESFire, ...) we still identify from
     * its ATQA/SAK and show on the SCANNED screen, rather than a bare error, so
     * the user always learns what chip is on the reader.
     */
    if(dump->id.sak != 0x00U)
    {
        if(out_info != NULL)
        {
            const uint16_t atqa16 = (uint16_t)(dump->id.atqa[0] |
                                               ((uint16_t)dump->id.atqa[1] << 8));
            const nfc_card_type_t ct = nfc_ident_detect_nfca(atqa16, dump->id.sak);
            (void)memset(out_info, 0, sizeof(*out_info));
            out_info->uid_len = (uid_len > (uint8_t)sizeof(out_info->uid))
                                    ? (uint8_t)sizeof(out_info->uid)
                                    : uid_len;
            (void)memcpy(out_info->uid, &resp[1], out_info->uid_len);
            out_info->identified_only = true;
            /* to_str is at most "MIFARE DESFire (ISO-DEP)" = 24 chars; cap at the
             * field's 23 usable bytes so the compiler can bound the copy. */
            (void)snprintf(out_info->type, sizeof(out_info->type), "%.23s",
                           nfc_ident_card_type_to_str(ct));
        }
        r = CHAMELEON_LINK_OK;
        goto restore;
    }

    cham_progress_(progress, ctx, "Reading card", 2U, 3U);

    /*
     * Size the tag first with GET_VERSION; this is also the command that opens
     * the field and selects the card, and it keeps the field on for the page
     * reads that follow. Fall back to the capability container, then NTAG215.
     */
    {
        uint8_t version[8];
        uint16_t vlen = 0U;
        uint16_t vstatus = 0U;
        const uint8_t vopt = (uint8_t)(CHAM_RAW_READ_BASE | CHAM_RAW_AUTO_SELECT);
        const uint8_t vcmd = 0x60U;
        total_pages = 0U;
        if((cham_raw_(&vcmd, 1U, vopt, version, sizeof(version), &vlen, &vstatus) ==
            CHAMELEON_LINK_OK) && (vstatus == CHAM_STATUS_HF_TAG_OK) && (vlen >= 8U))
        {
            total_pages = cham_t2t_pages_from_version_(version);
            memcpy(dump->version_bytes, version, sizeof(dump->version_bytes));
            dump->has_version_bytes = true;
        }
    }

    /* Pages 0-3: re-select cleanly, then the CC in page 3 sizes NTAG tags. */
    r = cham_raw_read4_(0U, true, page16, &got);
    if(r != CHAMELEON_LINK_OK)
    {
        goto restore;
    }
    if(!got)
    {
        r = CHAMELEON_LINK_ERR_NO_CARD;
        goto restore;
    }
    memcpy(dump->pages[0], page16, 16U);

    if(total_pages == 0U)
    {
        total_pages = cham_t2t_pages_from_cc_(dump->pages[3]);
    }
    if(total_pages == 0U)
    {
        total_pages = 135U; /* assume NTAG215 */
    }
    if(total_pages > POOM_NFC_DUMP_MAX_PAGES)
    {
        total_pages = POOM_NFC_DUMP_MAX_PAGES;
    }

    for(uint16_t page = 4U; page < total_pages; page = (uint16_t)(page + 4U))
    {
        if(cham_cancelled_(cancel, ctx))
        {
            r = CHAMELEON_LINK_CANCELLED;
            goto restore;
        }
        (void)snprintf(line, sizeof(line), "Reading %u%%",
                       (unsigned)((page * 100U) / total_pages));
        cham_progress_(progress, ctx, line, 2U, 3U);

        r = cham_raw_read4_((uint8_t)page, false, page16, &got);
        if(r != CHAMELEON_LINK_OK)
        {
            goto restore;
        }
        if(!got)
        {
            /* Stop at the first unreadable page; keep what we have. */
            total_pages = page;
            break;
        }
        {
            const uint16_t copy_pages =
                (uint16_t)(((total_pages - page) > 4U) ? 4U : (total_pages - page));
            memcpy(dump->pages[page], page16, (size_t)copy_pages * NTAG215_PAGE_SIZE);
        }
    }
    dump->pages_total = total_pages;
    dump->pages_read = total_pages;

    /* Signature, best effort. The card is still selected and the field is on. */
    {
        uint8_t sig_payload[2] = {0x3CU, 0x00U};
        uint16_t slen = 0U;
        uint16_t sstatus = 0U;
        const uint8_t sopt = (uint8_t)CHAM_RAW_READ_BASE;
        if((cham_raw_(sig_payload, 2U, sopt, dump->signature, sizeof(dump->signature), &slen,
                      &sstatus) == CHAMELEON_LINK_OK) && (sstatus == CHAM_STATUS_HF_TAG_OK) &&
           (slen >= sizeof(dump->signature)))
        {
            for(size_t i = 0U; i < sizeof(dump->signature); i++)
            {
                if(dump->signature[i] != 0U)
                {
                    dump->has_signature = true;
                    break;
                }
            }
        }
    }

    /* Summarise the card for the SCANNED screen before we hand the radio back:
     * chip type from the page count, the UID, the size, and whether the CC +
     * size look like a Nintendo Amiibo (NTAG215). */
    if(out_info != NULL)
    {
        static const uint8_t amiibo_cc[4] = {0xE1U, 0x10U, 0x3EU, 0x00U};
        const char *tname;
        (void)memset(out_info, 0, sizeof(*out_info));
        out_info->uid_len = (uid_len > (uint8_t)sizeof(out_info->uid))
                                ? (uint8_t)sizeof(out_info->uid)
                                : uid_len;
        (void)memcpy(out_info->uid, &resp[1], out_info->uid_len);
        out_info->pages = total_pages;
        out_info->bytes = (uint16_t)(total_pages * NTAG215_PAGE_SIZE);
        out_info->is_amiibo = (total_pages == NTAG215_PAGES) &&
                              (memcmp(dump->pages[3], amiibo_cc, 4U) == 0);
        if(total_pages == NTAG213_PAGES)      tname = "NTAG213";
        else if(total_pages == NTAG215_PAGES) tname = "NTAG215";
        else if(total_pages == NTAG216_PAGES) tname = "NTAG216";
        else                                  tname = "Ultralight";
        (void)snprintf(out_info->type, sizeof(out_info->type), "%s", tname);
    }

    cham_progress_(progress, ctx, "Saving", 3U, 3U);
    r = (poom_nfc_dump_save_mful_named_to_sd(dump, rel_dir, "Chameleon scan", out_rel,
                                             out_rel_len) == ESP_OK) ?
        CHAMELEON_LINK_OK : CHAMELEON_LINK_ERR_SD;

restore:
    /* Always hand the Chameleon back as a tag. */
    buf[0] = CHAM_MODE_TAG;
    (void)cham_cmd_ok_(CHAM_CMD_CHANGE_DEVICE_MODE, buf, 1U, CHAM_REPLY_TIMEOUT_MS);
    if(dump != NULL)
    {
        free(dump);
    }
    if((r == CHAMELEON_LINK_ERR_CONNECT) || (r == CHAMELEON_LINK_ERR_NO_REPLY))
    {
        chameleon_link_close();
    }
    return r;
}

void chameleon_link_result_text(chameleon_link_result_t result, const char **line1, const char **line2)
{
    const char *a = "Error";
    const char *b = "";

    switch(result)
    {
        case CHAMELEON_LINK_OK:            a = "Sent!";            b = "Tap the Chameleon"; break;
        case CHAMELEON_LINK_CANCELLED:     a = "Cancelled";        b = ""; break;
        case CHAMELEON_LINK_ERR_FILE:      a = "Not an NTAG215";   b = "Check the file"; break;
        case CHAMELEON_LINK_ERR_NO_MEM:    a = "Out of memory";    b = ""; break;
        case CHAMELEON_LINK_ERR_BT:        a = "Bluetooth failed"; b = "Restart POOM"; break;
        case CHAMELEON_LINK_ERR_NOT_FOUND: a = "No Chameleon";     b = "Press its button"; break;
        case CHAMELEON_LINK_ERR_CONNECT:   a = "Connect failed";   b = "Close phone app"; break;
        case CHAMELEON_LINK_ERR_PAIRING:   a = "Pairing is on";    b = "Turn it off in app"; break;
        case CHAMELEON_LINK_ERR_NO_REPLY:  a = "No reply";         b = "Try again"; break;
        case CHAMELEON_LINK_ERR_OLD_FW:    a = "Old firmware";     b = "Update Chameleon"; break;
        case CHAMELEON_LINK_ERR_REFUSED:   a = "Chameleon refused"; b = "See serial log"; break;
        case CHAMELEON_LINK_ERR_UNSUPPORTED: a = "Not an NTAG";     b = "Can't save yet"; break;
        case CHAMELEON_LINK_ERR_NO_CARD:   a = "No card";          b = "Hold one to it"; break;
        case CHAMELEON_LINK_ERR_SD:        a = "SD write failed";  b = "Check the card"; break;
        default: break;
    }
    if(line1 != NULL) *line1 = a;
    if(line2 != NULL) *line2 = b;
}
