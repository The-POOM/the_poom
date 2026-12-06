// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_storage.c
 * @brief VFS persistence for observed nodes, keys and labels.
 *
 * Reads and writes supported inventory and key files and imports labels;
 * saved key files contain sensitive plaintext and require protection.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_storage.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "poom_zigbee.h"
#include "poom_zigbee_keys.h"
#include "poom_zigbee_protocol.h"

#define NODE_STORAGE_VERSION          3U
#define NODE_STORAGE_EXTENDED_VERSION 2U
#define NODE_STORAGE_MAX_RECORDS      48U
#define NODE_STORAGE_LABEL_SCAN       "%46s"
#define LABEL_CSV_LINE_SIZE           96U
#define LABEL_CSV_ADDRESS_MAX_DIGITS  4U

_Static_assert(POOM_ZIGBEE_NODE_LABEL_SIZE == 24U,
               "Update the inventory label scan width when label size changes");

// Line-oriented formats make files inspectable and reject truncated records.
esp_err_t poom_zigbee_storage_save_keys(const char* path)
{
    if(!path)
        return ESP_ERR_INVALID_ARG;
    FILE* f = fopen(path, "w");
    if(!f)
        return ESP_FAIL;
    poom_zigbee_key_t keys[32];
    size_t n = poom_zigbee_keys_copy(keys, 32);
    bool ok  = fprintf(f, "POOM_ZIGBEE_KEYS 1\n") > 0;
    for(size_t i = 0; i < n; i++)
    {
        ok &=
            fprintf(f, "%u %u ", (unsigned)keys[i].type, keys[i].sequence) > 0;
        for(size_t j = 0; j < 16; j++)
            ok &= fprintf(f, "%02X", keys[i].key[j]) == 2;
        ok &= fprintf(f, "\n") > 0;
    }
    if(fclose(f) != 0)
        ok = false;
    return ok ? ESP_OK : ESP_FAIL;
}
/** Convert an ASCII hexadecimal digit. @param c Character to decode. @return Digit value, or -1 if invalid. */
static int hex_(char c)
{
    if(c >= '0' && c <= '9')
        return c - '0';
    if(c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if(c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

esp_err_t poom_zigbee_storage_import_labels(
    const char* path,
    poom_zigbee_label_import_result_t* result)
{
    if(!path || !result)
        return ESP_ERR_INVALID_ARG;
    *result    = (poom_zigbee_label_import_result_t) {0};
    FILE* file = fopen(path, "r");
    if(!file)
        return ESP_ERR_NOT_FOUND;
    poom_zigbee_node_t* nodes =
        heap_caps_calloc(NODE_STORAGE_MAX_RECORDS, sizeof(*nodes),
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!nodes)
    {
        fclose(file);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t status = ESP_OK;
    char line[LABEL_CSV_LINE_SIZE];
    while(fgets(line, sizeof(line), file))
    {
        size_t length = strlen(line);
        if(length && line[length - 1U] != '\n' && !feof(file))
        {
            status = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        while(length &&
              (line[length - 1U] == '\n' || line[length - 1U] == '\r'))
            line[--length] = '\0';
        if(length == 0U)
            continue;
        char* comma = strchr(line, ',');
        if(!comma || comma == line ||
           (size_t)(comma - line) > LABEL_CSV_ADDRESS_MAX_DIGITS ||
           comma[1] == '\0' || comma[2] != ',' ||
           (comma[1] != 'C' && comma[1] != 'R' && comma[1] != 'E') ||
           strlen(comma + 3) >= POOM_ZIGBEE_NODE_LABEL_SIZE)
        {
            status = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        uint16_t address = 0;
        for(const char* c = line; c < comma; c++)
        {
            int digit = hex_(*c);
            if(digit < 0)
            {
                status = ESP_ERR_INVALID_RESPONSE;
                break;
            }
            address = (uint16_t)((address << 4) | (unsigned)digit);
        }
        if(status != ESP_OK || address >= ZB_SHORT_ADDRESS_RESERVED_FIRST)
        {
            status = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        size_t count =
            poom_zigbee_recon_copy_nodes(nodes, NODE_STORAGE_MAX_RECORDS);
        size_t match = count, matches = 0;
        for(size_t i = 0; i < count; i++)
            if(nodes[i].short_addr == address)
            {
                match = i;
                matches++;
            }
        if(matches == 0U)
            result->missing++;
        else if(matches > 1U)
            result->ambiguous++;
        else
        {
            status = poom_zigbee_recon_set_node_label(&nodes[match], comma + 3);
            if(status != ESP_OK)
                break;
            result->applied++;
        }
    }
    if(ferror(file))
        status = ESP_FAIL;
    fclose(file);
    free(nodes);
    return status;
}
esp_err_t poom_zigbee_storage_load_keys(const char* path)
{
    if(!path)
        return ESP_ERR_INVALID_ARG;
    FILE* f = fopen(path, "r");
    if(!f)
        return ESP_ERR_NOT_FOUND;
    char line[96], hex[33], extra;
    unsigned type, seq;
    esp_err_t result = ESP_OK;
    if(!fgets(line, sizeof(line), f) ||
       strcmp(line, "POOM_ZIGBEE_KEYS 1\n") != 0)
        result = ESP_ERR_INVALID_RESPONSE;
    while(result == ESP_OK && fgets(line, sizeof(line), f))
    {
        if(sscanf(line, "%u %u %32s %c", &type, &seq, hex, &extra) != 3 ||
           type > 2 || seq > 255 || strlen(hex) != 32)
        {
            result = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        poom_zigbee_key_t key = {.type     = (poom_zigbee_key_type_t)type,
                                 .sequence = (uint8_t)seq,
                                 .label    = "SD"};
        for(size_t i = 0; i < 16; i++)
        {
            int a = hex_(hex[i * 2]), b = hex_(hex[i * 2 + 1]);
            if(a < 0 || b < 0)
            {
                result = ESP_ERR_INVALID_RESPONSE;
                break;
            }
            key.key[i] = (uint8_t)((a << 4) | b);
        }
        if(result == ESP_OK)
        {
            esp_err_t e = poom_zigbee_keys_add(&key);
            if(e != ESP_OK && e != ESP_ERR_INVALID_STATE)
                result = e;
        }
    }
    if(ferror(f))
        result = ESP_FAIL;
    fclose(f);
    return result;
}
esp_err_t poom_zigbee_storage_save_inventory(const char* path)
{
    if(!path)
        return ESP_ERR_INVALID_ARG;
    poom_zigbee_node_t* nodes =
        heap_caps_calloc(NODE_STORAGE_MAX_RECORDS, sizeof(*nodes),
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!nodes)
        nodes = heap_caps_calloc(NODE_STORAGE_MAX_RECORDS, sizeof(*nodes),
                                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if(!nodes)
        return ESP_ERR_NO_MEM;
    size_t n = poom_zigbee_recon_copy_nodes(nodes, NODE_STORAGE_MAX_RECORDS);
    FILE* f  = fopen(path, "w");
    if(!f)
    {
        free(nodes);
        return ESP_FAIL;
    }
    bool ok = fprintf(f, "POOM_ZIGBEE_NODES %u\n", NODE_STORAGE_VERSION) > 0;
    for(size_t i = 0; i < n; i++)
    {
        poom_zigbee_node_t* x = &nodes[i];
        ok &= fprintf(f,
                      "%u %u %016" PRIx64 " %d %u %u %" PRIu32 " %" PRIu32
                      " %u %u %u %u %016" PRIx64 " %u %u ",
                      x->pan_id, x->short_addr, x->eui64, x->rssi, x->lqi,
                      x->channel, x->frames, x->last_seen_ms, (unsigned)x->role,
                      x->has_eui64, x->association_open, x->security_enabled,
                      x->extended_pan_id, x->has_extended_pan_id,
                      x->observed_protocols) > 0;
        if(x->label[0] == '\0')
            ok &= fputc('-', f) != EOF;
        else
        {
            for(size_t j = 0; j < POOM_ZIGBEE_NODE_LABEL_SIZE && x->label[j];
                j++)
                ok &= fprintf(f, "%02X", (unsigned char)x->label[j]) == 2;
        }
        ok &= fputc('\n', f) != EOF;
    }
    if(fclose(f) != 0)
        ok = false;
    free(nodes);
    return ok ? ESP_OK : ESP_FAIL;
}
esp_err_t poom_zigbee_storage_load_inventory(const char* path)
{
    if(!path)
        return ESP_ERR_INVALID_ARG;
    FILE* f = fopen(path, "r");
    if(!f)
        return ESP_ERR_NOT_FOUND;
    char line[256], extra;
    esp_err_t result = ESP_OK;
    unsigned version = 0U;
    if(!fgets(line, sizeof(line), f) ||
       sscanf(line, "POOM_ZIGBEE_NODES %u", &version) != 1 ||
       (version != 1U && version != NODE_STORAGE_EXTENDED_VERSION &&
        version != NODE_STORAGE_VERSION))
        result = ESP_ERR_INVALID_RESPONSE;
    while(result == ESP_OK && fgets(line, sizeof(line), f))
    {
        unsigned pan, addr, lqi, ch, role, has, assoc, sec, has_extended = 0U;
        unsigned protocols                               = 0U;
        char label_hex[POOM_ZIGBEE_NODE_LABEL_SIZE * 2U] = {0};
        int rssi;
        uint64_t eui, extended_pan = 0U;
        uint32_t frames, last;
        int fields =
            version == 1U ? sscanf(line,
                                   "%u %u %" SCNx64 " %d %u %u %" SCNu32
                                   " %" SCNu32 " %u %u %u %u %c",
                                   &pan, &addr, &eui, &rssi, &lqi, &ch, &frames,
                                   &last, &role, &has, &assoc, &sec, &extra)
            : version == NODE_STORAGE_EXTENDED_VERSION
                ? sscanf(line,
                         "%u %u %" SCNx64 " %d %u %u %" SCNu32 " %" SCNu32
                         " %u %u %u %u %" SCNx64 " %u %c",
                         &pan, &addr, &eui, &rssi, &lqi, &ch, &frames, &last,
                         &role, &has, &assoc, &sec, &extended_pan,
                         &has_extended, &extra)
                : sscanf(line,
                         "%u %u %" SCNx64 " %d %u %u %" SCNu32 " %" SCNu32
                         " %u %u %u %u %" SCNx64
                         " %u %u " NODE_STORAGE_LABEL_SCAN " %c",
                         &pan, &addr, &eui, &rssi, &lqi, &ch, &frames, &last,
                         &role, &has, &assoc, &sec, &extended_pan,
                         &has_extended, &protocols, label_hex, &extra);
        if((version == 1U && fields != 12) ||
           (version == NODE_STORAGE_EXTENDED_VERSION && fields != 14) ||
           (version == NODE_STORAGE_VERSION && fields != 16) ||
           protocols > (POOM_ZIGBEE_PROTOCOL_ZIGBEE |
                        POOM_ZIGBEE_PROTOCOL_LOWPAN_CANDIDATE) ||
           pan > 65535 || addr > 65535 || rssi < -128 || rssi > 127 ||
           lqi > 255 || ch > 26 || role > 2 || has > 1 || assoc > 1 ||
           sec > 1 || has_extended > 1 || !frames)
        {
            result = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        poom_zigbee_node_t x = {.pan_id           = pan,
                                .short_addr       = addr,
                                .eui64            = eui,
                                .rssi             = rssi,
                                .lqi              = lqi,
                                .channel          = ch,
                                .frames           = frames,
                                .last_seen_ms     = last,
                                .role             = role,
                                .has_eui64        = has,
                                .association_open = assoc,
                                .security_enabled = sec,
                                .extended_pan_id  = extended_pan,
                                .has_extended_pan_id =
                                    version >= NODE_STORAGE_EXTENDED_VERSION &&
                                    has_extended,
                                .observed_protocols = (uint8_t)protocols};
        if(version == NODE_STORAGE_VERSION && strcmp(label_hex, "-") != 0)
        {
            size_t label_length = strlen(label_hex);
            if(label_length == 0U || (label_length % 2U) != 0U ||
               label_length / 2U >= sizeof(x.label))
            {
                result = ESP_ERR_INVALID_RESPONSE;
                break;
            }
            for(size_t i = 0; i < label_length / 2U; i++)
            {
                int high = hex_(label_hex[i * 2U]);
                int low  = hex_(label_hex[i * 2U + 1U]);
                if(high < 0 || low < 0 || (high == 0 && low == 0))
                {
                    result = ESP_ERR_INVALID_RESPONSE;
                    break;
                }
                x.label[i] = (char)((high << 4) | low);
            }
            if(result != ESP_OK)
                break;
        }
        result = poom_zigbee_recon_import_node(&x);
    }
    if(ferror(f))
        result = ESP_FAIL;
    fclose(f);
    return result;
}
