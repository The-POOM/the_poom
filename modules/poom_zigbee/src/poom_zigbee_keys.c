// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_keys.c
 * @brief Key inventory and Transport Key observation.
 *
 * Manages bounded TCLK and network-key records and attempts supported APS
 * Transport Key decoding; stored and recovered key material is sensitive.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_keys.h"
#include "poom_zigbee_parser.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "psa/crypto.h"

#define MAX_KEYS 32U
static poom_zigbee_key_t* s_keys;
static size_t s_count;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_coordinator_known;
static uint16_t s_coordinator_pan;
static uint64_t s_coordinator_eui;

void poom_zigbee_keys_reset_observations(void)
{
    portENTER_CRITICAL(&s_lock);
    s_coordinator_known = false;
    s_coordinator_pan = 0;
    s_coordinator_eui = 0;
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t poom_zigbee_keys_init(void)
{
    portENTER_CRITICAL(&s_lock);
    bool ready = s_keys != NULL;
    portEXIT_CRITICAL(&s_lock);
    if(ready)
        return ESP_OK;

    poom_zigbee_key_t* keys = heap_caps_calloc(
        MAX_KEYS, sizeof(*keys), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!keys)
        keys = heap_caps_calloc(MAX_KEYS, sizeof(*keys),
                                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if(!keys)
        return ESP_ERR_NO_MEM;
    portENTER_CRITICAL(&s_lock);
    if(!s_keys)
    {
        s_keys = keys;
        keys   = NULL;
    }
    portEXIT_CRITICAL(&s_lock);
    free(keys);
    return ESP_OK;
}

esp_err_t poom_zigbee_keys_add(const poom_zigbee_key_t* key)
{
    if(!key || key->type > POOM_ZIGBEE_KEY_APP || (int)key->type < 0)
        return ESP_ERR_INVALID_ARG;
    esp_err_t err = poom_zigbee_keys_init();
    if(err != ESP_OK)
        return err;
    portENTER_CRITICAL(&s_lock);
    if(!s_keys)
    {
        portEXIT_CRITICAL(&s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    for(size_t i = 0; i < s_count; i++)
        if(s_keys[i].type == key->type &&
           memcmp(s_keys[i].key, key->key, 16) == 0 &&
           (key->type != POOM_ZIGBEE_KEY_NETWORK ||
            s_keys[i].sequence == key->sequence))
        {
            portEXIT_CRITICAL(&s_lock);
            return ESP_ERR_INVALID_STATE;
        }
    if(s_count == MAX_KEYS)
    {
        portEXIT_CRITICAL(&s_lock);
        return ESP_ERR_NO_MEM;
    }
    s_keys[s_count]                                         = *key;
    s_keys[s_count++].label[POOM_ZIGBEE_KEY_LABEL_SIZE - 1] = '\0';
    portEXIT_CRITICAL(&s_lock);
    return ESP_OK;
}
void poom_zigbee_keys_clear(void)
{
    portENTER_CRITICAL(&s_lock);
    if(s_keys)
        memset(s_keys, 0, MAX_KEYS * sizeof(*s_keys));
    s_count = 0;
    portEXIT_CRITICAL(&s_lock);
}
esp_err_t poom_zigbee_keys_remove(const poom_zigbee_key_t* key)
{
    if(!key)
        return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&s_lock);
    for(size_t i = 0; i < s_count; i++)
    {
        if(s_keys[i].type == key->type && s_keys[i].sequence == key->sequence &&
           memcmp(s_keys[i].key, key->key, 16) == 0)
        {
            memmove(&s_keys[i], &s_keys[i + 1],
                    (s_count - i - 1) * sizeof(s_keys[0]));
            memset(&s_keys[--s_count], 0, sizeof(s_keys[0]));
            portEXIT_CRITICAL(&s_lock);
            return ESP_OK;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return ESP_ERR_NOT_FOUND;
}
size_t poom_zigbee_keys_copy(poom_zigbee_key_t* out, size_t capacity)
{
    if(!out || !capacity)
        return 0;
    portENTER_CRITICAL(&s_lock);
    size_t n = s_count < capacity ? s_count : capacity;
    if(n)
        memcpy(out, s_keys, n * sizeof(*out));
    portEXIT_CRITICAL(&s_lock);
    return n;
}
bool poom_zigbee_keys_get_latest_network(poom_zigbee_key_t* out)
{
    if(!out)
        return false;
    bool found = false;
    portENTER_CRITICAL(&s_lock);
    for(size_t i = 0; i < s_count; i++)
    {
        if(s_keys[i].type == POOM_ZIGBEE_KEY_NETWORK &&
           (!found || s_keys[i].sequence >= out->sequence))
        {
            *out  = s_keys[i];
            found = true;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return found;
}
bool poom_zigbee_keys_get_network_sequence(uint8_t sequence, size_t index,
                                            poom_zigbee_key_t* out)
{
    if(!out)
        return false;
    bool found = false;
    portENTER_CRITICAL(&s_lock);
    for(size_t i = 0; i < s_count; i++)
        if(s_keys[i].type == POOM_ZIGBEE_KEY_NETWORK &&
           s_keys[i].sequence == sequence)
        {
            if(index > 0U)
            {
                index--;
                continue;
            }
            *out = s_keys[i];
            found = true;
            break;
        }
    portEXIT_CRITICAL(&s_lock);
    return found;
}
void poom_zigbee_keys_load_defaults(void)
{
    static const poom_zigbee_key_t defaults[] = {
        {POOM_ZIGBEE_KEY_TCLK,
         {0x5a, 0x69, 0x67, 0x42, 0x65, 0x65, 0x41, 0x6c, 0x6c, 0x69, 0x61,
          0x6e, 0x63, 0x65, 0x30, 0x39},
         0,
         "ZigBeeAlliance09"},
        {POOM_ZIGBEE_KEY_TCLK, {0}, 1, "Zero-TCLK"},
        {POOM_ZIGBEE_KEY_TCLK,
         {1, 3, 5, 7, 9, 11, 13, 15, 0, 2, 4, 6, 8, 10, 12, 13},
         2,
         "Seq-TCLK"},
        {POOM_ZIGBEE_KEY_TCLK,
         {0x01, 0xa4, 0x10, 0x62, 0xbf, 0x9e, 0xad, 0x7a, 0x8f, 0xe7, 0x2a,
          0xbd, 0xb6, 0xf8, 0x18, 0x83},
         3,
         "eISY-TCLK"}};
    for(size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); i++)
        (void)poom_zigbee_keys_add(&defaults[i]);
}
/**
 * Calculate the Zigbee AES-MMO hash used in transport-key derivation.
 * @param input Input buffer, readable for len bytes.
 * @param len Input length in bytes; at most 32.
 * @param hash Output buffer of 16 bytes; contents are unspecified on failure.
 * @return True on success, false for an excessive length or AES failure.
 */
static bool mmo_(const uint8_t* input, size_t len, uint8_t hash[16])
{
    uint8_t data[48] = {0}, block[16];
    if(len > 32)
        return false;
    memcpy(data, input, len);
    data[len]        = 0x80;
    size_t padded    = ((len + 3 + 15) / 16) * 16;
    data[padded - 2] = (uint8_t)((len * 8) >> 8);
    data[padded - 1] = (uint8_t)(len * 8);
    memset(hash, 0, 16);
    if(psa_crypto_init() != PSA_SUCCESS)
        return false;
    for(size_t off = 0; off < padded; off += 16)
    {
        psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
        psa_key_id_t key_id;
        size_t output_length = 0;
        psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
        psa_set_key_bits(&attributes, 128);
        psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_ENCRYPT);
        psa_set_key_algorithm(&attributes, PSA_ALG_ECB_NO_PADDING);
        psa_status_t status = psa_import_key(&attributes, hash, 16, &key_id);
        psa_reset_key_attributes(&attributes);
        if(status != PSA_SUCCESS)
            return false;
        status = psa_cipher_encrypt(key_id, PSA_ALG_ECB_NO_PADDING,
                                    data + off, 16, block, sizeof(block),
                                    &output_length);
        psa_status_t destroy_status = psa_destroy_key(key_id);
        if(status != PSA_SUCCESS || destroy_status != PSA_SUCCESS ||
           output_length != sizeof(block))
            return false;
        for(size_t i = 0; i < 16; i++)
            hash[i] = block[i] ^ data[off + i];
    }
    return true;
}
/**
 * Derive the transport key from a trust-center link key using keyed AES-MMO.
 * @param key Input 16-byte link key.
 * @param out Output 16-byte derived key; unspecified on failure.
 * @return True on success, false if hashing fails.
 */
static bool transport_key_(const uint8_t key[16], uint8_t out[16])
{
    uint8_t buf[32], inner[16];
    for(size_t i = 0; i < 16; i++)
        buf[i] = key[i] ^ 0x36;
    buf[16] = 0;
    if(!mmo_(buf, 17, inner))
        return false;
    for(size_t i = 0; i < 16; i++)
        buf[i] = key[i] ^ 0x5c;
    memcpy(buf + 16, inner, 16);
    return mmo_(buf, 32, out);
}
/**
 * Extract and store a network key from a decoded APS Transport Key command.
 * @param p Command payload, readable for n bytes.
 * @param n Payload length in bytes.
 * @return True if the key was added or was already present; false otherwise.
 */
static bool store_command_(const uint8_t* p, size_t n)
{
    if(n < 35 || p[0] != 5 || p[1] != 1)
        return false;
    poom_zigbee_key_t key = {.type     = POOM_ZIGBEE_KEY_NETWORK,
                             .sequence = p[18],
                             .label    = "Transport Key"};
    memcpy(key.key, p + 2, 16);
    esp_err_t result = poom_zigbee_keys_add(&key);
    return result == ESP_OK || result == ESP_ERR_INVALID_STATE;
}
bool poom_zigbee_keys_observe_frame(const uint8_t* f, size_t n)
{
    if(!f || n < 3 || n > 125)
        return false;
    uint16_t fc = f[0] | ((uint16_t)f[1] << 8);
    unsigned dm = (fc >> 10) & 3, sm = (fc >> 14) & 3;
    // Only legacy, unsecured MAC data frames have the addressing layout below.
    if((fc & 7) != 1 || (fc & 0x0008) || ((fc >> 12) & 3) > 1 || dm == 1 ||
       sm == 1)
        return false;
    size_t o = 3;
    if(dm)
        o += 2 + (dm == 2 ? 2 : 8);
    if(sm)
        o += ((fc & 0x40) ? 0 : 2) + (sm == 2 ? 2 : 8);
    if(o + 8 > n)
        return false;
    const uint8_t* nwk = f + o;
    size_t nn          = n - o;
    uint16_t nf        = nwk[0] | ((uint16_t)nwk[1] << 8);
    if((nf & 3) != 0 || (nf & 0x0200))
        return false;  // encrypted NWK is not APS plaintext
    poom_zb_frame_info_t info;
    if(!poom_zigbee_parse_frame(f, n, &info) || !info.has_src_pan)
        return false;
    uint16_t nwk_source = (uint16_t)nwk[4] | ((uint16_t)nwk[5] << 8);
    size_t a = 8;
    if(nf & 0x0800)
        a += 8;
    if(nf & 0x1000)
    {
        if(a + 8U > nn)
            return false;
        if(nwk_source == 0U)
        {
            uint64_t eui = 0;
            for(size_t i = 0; i < 8U; ++i)
                eui |= (uint64_t)nwk[a + i] << (8U * i);
            portENTER_CRITICAL(&s_lock);
            s_coordinator_pan = info.pan_id;
            s_coordinator_eui = eui;
            s_coordinator_known = true;
            portEXIT_CRITICAL(&s_lock);
        }
        a += 8;
    }
    if(nf & 0x0100)
        a++;
    if(a > nn)
        return false;
    if(nf & 0x0400)
    {
        if(a + 2 > nn)
            return false;
        size_t count = nwk[a];
        a += 2 + count * 2;
    }
    if(a + 2 > nn || (nwk[a] & 3) != 1)
        return false;
    const uint8_t* aps = nwk + a;
    size_t an          = nn - a;
    if(!(aps[0] & 0x20))
        return store_command_(aps + 2, an - 2);
    size_t aux = 2;
    if(an < aux + 5U)
        return false;
    uint8_t control = aps[aux], level = control & 7,
            key_id = (control >> 3) & 3;
    if(key_id != 0 && key_id != 2)
        return false;
    bool extended_nonce = (control & 0x20U) != 0U;
    size_t start = aux + (extended_nonce ? 13U : 5U);
    if(start > an)
        return false;
    uint64_t coordinator_eui = 0;
    if(!extended_nonce)
    {
        portENTER_CRITICAL(&s_lock);
        bool known = s_coordinator_known && s_coordinator_pan == info.pan_id;
        coordinator_eui = s_coordinator_eui;
        portEXIT_CRITICAL(&s_lock);
        if(!known || nwk_source != 0U)
            return false;
    }
    if(level == 0)
        level = 5;  // Zigbee transmits zero security level
    // Encrypted Zigbee APS frames can carry MIC-32, MIC-64 or MIC-128.
    // Level zero on the wire denotes Zigbee's usual ENC-MIC-32 setting.
    size_t mic_len;
    switch(level)
    {
        case 5:
            mic_len = 4;
            break;
        case 6:
            mic_len = 8;
            break;
        case 7:
            mic_len = 16;
            break;
        default:
            return false;
    }
    if(start + mic_len > an)
        return false;
    uint8_t nonce[13], aad[125], plain[125];
    if(extended_nonce)
        memcpy(nonce, aps + aux + 5, 8);
    else
        for(size_t i = 0; i < 8U; ++i)
            nonce[i] = (uint8_t)(coordinator_eui >> (8U * i));
    memcpy(nonce + 8, aps + aux + 1, 4);
    nonce[12] = (control & 0xf8) | level;
    memcpy(aad, aps, start);
    aad[aux]      = nonce[12];
    size_t ct_len = an - start - mic_len;
    if(psa_crypto_init() != PSA_SUCCESS)
        return false;
    poom_zigbee_key_t keys[MAX_KEYS];
    size_t count = poom_zigbee_keys_copy(keys, MAX_KEYS);
    for(size_t i = 0; i < count; i++)
    {
        if(keys[i].type != POOM_ZIGBEE_KEY_TCLK)
            continue;
        uint8_t derived[16];
        const uint8_t* key = keys[i].key;
        if(key_id == 2)
        {
            if(!transport_key_(key, derived))
                continue;
            key = derived;
        }
        // Authenticated Zigbee CCM* uses CCM with the transmitted MIC length.
        psa_algorithm_t alg = PSA_ALG_AEAD_WITH_SHORTENED_TAG(PSA_ALG_CCM,
                                                               mic_len);
        psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
        psa_key_id_t key_id_handle;
        size_t plain_len = 0;
        psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
        psa_set_key_bits(&attributes, 128);
        psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_DECRYPT);
        psa_set_key_algorithm(&attributes, alg);
        psa_status_t status = psa_import_key(&attributes, key, 16,
                                              &key_id_handle);
        psa_reset_key_attributes(&attributes);
        if(status != PSA_SUCCESS)
            continue;
        status = psa_aead_decrypt(key_id_handle, alg, nonce, sizeof(nonce),
                                  aad, start, aps + start, ct_len + mic_len,
                                  plain, sizeof(plain), &plain_len);
        psa_status_t destroy_status = psa_destroy_key(key_id_handle);
        if(status == PSA_SUCCESS && destroy_status == PSA_SUCCESS &&
           plain_len == ct_len && store_command_(plain, plain_len))
            return true;
    }
    return false;
}
