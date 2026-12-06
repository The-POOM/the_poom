// SPDX-License-Identifier: GPL-3.0-only
// POOM Zigbee: security research and authorized testing.

/**
 * @file poom_zigbee_ping.c
 * @brief Active encrypted ZDO discovery and Door Lock command transport.
 *
 * Builds requests, authenticates supported responses and manages request
 * state and persistent security counters; active operations affect networks.
 * @note Intended for research and testing on authorized systems only.
 */
#include "poom_zigbee_ping.h"

#include <string.h>

#include "esp_ieee802154.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "psa/crypto.h"
#include "nvs.h"
#include "poom_scanner_core.h"
#include "poom_zigbee.h"
#include "poom_zigbee_keys.h"
#include "poom_zigbee_protocol.h"
#include "poom_zigbee_security.h"
#include "poom_zigbee_zdo.h"
#include "poom_zigbee_zcl.h"

static poom_zigbee_ping_status_t s_ping;
static uint32_t s_started;
static uint32_t s_counter;
static uint8_t s_mac_seq, s_nwk_seq, s_aps_seq, s_zdo_seq;
static bool s_sending;
static portMUX_TYPE s_ping_lock = portMUX_INITIALIZER_UNLOCKED;

#define ZB_PING_NVS_NAMESPACE   "zb_ping"
#define ZB_PING_NVS_COUNTER_KEY "nwk_counter"

/**
 * Persist the next network frame counter before transmission to avoid reuse
 * after a reboot. The counter is not usable unless this function succeeds.
 * @param counter Non-null output for the reserved value.
 * @return ESP_OK on successful commit, an NVS error on failure, or
 * ESP_ERR_INVALID_STATE if the counter is exhausted.
 */
static esp_err_t reserve_frame_counter_(uint32_t* counter)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(ZB_PING_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if(err != ESP_OK)
        return err;
    uint32_t previous = 0U;
    err               = nvs_get_u32(handle, ZB_PING_NVS_COUNTER_KEY, &previous);
    if(err == ESP_ERR_NVS_NOT_FOUND)
        err = ESP_OK;
    if(err == ESP_OK && previous == UINT32_MAX)
        err = ESP_ERR_INVALID_STATE;
    if(err == ESP_OK)
    {
        *counter = previous + 1U;
        err      = nvs_set_u32(handle, ZB_PING_NVS_COUNTER_KEY, *counter);
        if(err == ESP_OK)
            err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

/** Read a little-endian 16-bit value. @param p At least two readable bytes. @return Decoded value. */
static uint16_t le16_(const uint8_t* p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
/** Write a little-endian 16-bit value. @param p At least two writable bytes. @param v Value to encode. */
static void put16_(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
/** @return Monotonic milliseconds truncated to 32 bits; wraps approximately every 49 days. */
static uint32_t now_ms_(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/**
 * Read the local IEEE 802.15.4 extended address.
 * @param eui Output buffer of ZB_EUI64_LENGTH bytes.
 * @return True when the driver returns an address.
 */
static bool own_eui_(uint8_t eui[ZB_EUI64_LENGTH])
{
    return esp_ieee802154_get_extended_address(eui) == ESP_OK;
}

/**
 * Build, encrypt and transmit a discovery or Door Lock request.
 * Requires an associated MAC state, a network key and a local extended address.
 * Uses the previously reserved network frame counter and advances sequences.
 * @param pan Destination PAN identifier.
 * @param target Destination short address and address of interest.
 * @param request Selects the discovery or unlock request.
 * @param endpoint Endpoint for a simple descriptor or unlock request.
 * @param profile_id Destination profile for unlock, ignored for discovery.
 * @param pin Optional PIN for unlock, ignored for discovery.
 * @param pin_length PIN length in bytes.
 * @return ESP_OK on successful submission, ESP_ERR_INVALID_STATE when required
 * state is unavailable, or an encryption or transmit error.
 */
static esp_err_t send_request_(uint16_t pan,
                               uint16_t target,
                               poom_zigbee_request_t request,
                               uint8_t endpoint,
                               uint16_t profile_id,
                               const uint8_t* pin,
                               size_t pin_length,
                               bool on_off_value)
{
    poom_zigbee_join_status_t join;
    poom_zigbee_join_get_status(&join);
    poom_zigbee_key_t key = {0};
    uint8_t eui[ZB_EUI64_LENGTH];
    if(join.phase != POOM_ZIGBEE_JOIN_ASSOCIATED || join.pan_id != pan ||
       !poom_zigbee_keys_get_latest_network(&key) || !own_eui_(eui))
        return ESP_ERR_INVALID_STATE;

    bool unlock = request == POOM_ZIGBEE_REQUEST_UNLOCK_DOOR;
    bool on_off = request == POOM_ZIGBEE_REQUEST_READ_ON_OFF ||
                  request == POOM_ZIGBEE_REQUEST_SET_ON_OFF;
    bool application = unlock || on_off;
    uint16_t cluster = unlock ? ZB_ZCL_DOOR_LOCK_CLUSTER :
                       on_off ? ZB_ZCL_ON_OFF_CLUSTER :
                       request == POOM_ZIGBEE_REQUEST_ACTIVE_ENDPOINTS
                           ? ZB_ZDO_ACTIVE_ENDPOINT_REQUEST
                       : request == POOM_ZIGBEE_REQUEST_SIMPLE_DESCRIPTOR
                           ? ZB_ZDO_SIMPLE_DESCRIPTOR_REQUEST
                           : ZB_ZDO_NODE_DESCRIPTOR_REQUEST;
    uint16_t profile = application ? profile_id : ZB_ZDO_PROFILE_ID;
    uint8_t aps[ZB_APS_TX_BUFFER_LENGTH] = {
        ZB_APS_FRAME_DATA,
        application ? endpoint : ZB_ZDO_ENDPOINT,
        (uint8_t)cluster,
        (uint8_t)(cluster >> 8),
        (uint8_t)profile,
        (uint8_t)(profile >> 8),
        application ? ZB_UNLOCK_SOURCE_ENDPOINT : ZB_ZDO_ENDPOINT,
        s_aps_seq++};
    size_t aps_length = ZB_APS_ZDO_HEADER_LENGTH;
    if(unlock)
    {
        size_t zcl_length = poom_zigbee_zcl_build_unlock(s_zdo_seq, pin, pin_length,
                            aps + aps_length, sizeof(aps) - aps_length);
        if(!zcl_length)
            return ESP_ERR_INVALID_ARG;
        aps_length += zcl_length;
    }
    else if(on_off)
    {
        aps[aps_length++] = request == POOM_ZIGBEE_REQUEST_READ_ON_OFF
                                ? ZB_ZCL_FRAME_GLOBAL
                                : ZB_ZCL_FRAME_CLUSTER_SPECIFIC;
        aps[aps_length++] = s_zdo_seq;
        aps[aps_length++] = request == POOM_ZIGBEE_REQUEST_READ_ON_OFF
                                ? ZB_ZCL_READ_ATTRIBUTES_COMMAND
                                : on_off_value ? ZB_ZCL_ON_OFF_ON_COMMAND
                                               : ZB_ZCL_ON_OFF_OFF_COMMAND;
        if(request == POOM_ZIGBEE_REQUEST_READ_ON_OFF)
        {
            aps[aps_length++] = (uint8_t)ZB_ZCL_ON_OFF_ATTRIBUTE;
            aps[aps_length++] = (uint8_t)(ZB_ZCL_ON_OFF_ATTRIBUTE >> 8U);
        }
    }
    else
    {
        aps[aps_length++] = s_zdo_seq;
        put16_(aps + aps_length, target);
        aps_length += ZB_MAC_SHORT_ADDRESS_LENGTH;
        if(request == POOM_ZIGBEE_REQUEST_SIMPLE_DESCRIPTOR)
            aps[aps_length++] = endpoint;
    }

    const uint16_t nwk_fcf = ZB_NWK_FRAME_DATA | ZB_NWK_PROTOCOL_VERSION_2 |
                             ZB_NWK_DISCOVER_ROUTE | ZB_NWK_SECURITY_ENABLED;
    uint8_t nwk[ZB_NWK_BASE_HEADER_LENGTH] = {
        (uint8_t)nwk_fcf, (uint8_t)(nwk_fcf >> 8), 0, 0, 0, 0, ZB_NWK_DEFAULT_RADIUS,
        s_nwk_seq++};
    put16_(nwk + 2, target);
    put16_(nwk + 4, join.short_address);
    uint8_t aux[ZB_NWK_AUX_SECURITY_HEADER_LENGTH] = {0};
    aux[0] = ZB_NWK_SECURITY_LEVEL_ENC_MIC_32 |
             (ZB_NWK_SECURITY_KEY_ID_NETWORK << ZB_NWK_SECURITY_KEY_ID_SHIFT) |
             ZB_NWK_SECURITY_EXTENDED_NONCE;
    memcpy(aux + 1, &s_counter, 4);
    memcpy(aux + 5, eui, 8);
    aux[13] = key.sequence;
    uint8_t nonce[ZB_CCM_NONCE_LENGTH];
    uint8_t aad[ZB_NWK_BASE_HEADER_LENGTH + ZB_NWK_AUX_SECURITY_HEADER_LENGTH];
    uint8_t cipher[ZB_APS_TX_BUFFER_LENGTH + ZB_NWK_MIC_32_LENGTH];
    memcpy(nonce, eui, ZB_EUI64_LENGTH);
    memcpy(nonce + ZB_EUI64_LENGTH, aux + 1, ZB_FRAME_COUNTER_LENGTH);
    nonce[ZB_CCM_NONCE_LENGTH - 1U] = aux[0];
    memcpy(aad, nwk, ZB_NWK_BASE_HEADER_LENGTH);
    memcpy(aad + ZB_NWK_BASE_HEADER_LENGTH, aux,
           ZB_NWK_AUX_SECURITY_HEADER_LENGTH);
    if(psa_crypto_init() != PSA_SUCCESS)
        return ESP_FAIL;
    // Zigbee CCM* with MIC-32 is PSA CCM with a four-byte tag.
    const psa_algorithm_t alg = PSA_ALG_AEAD_WITH_SHORTENED_TAG(
        PSA_ALG_CCM, ZB_NWK_MIC_32_LENGTH);
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t key_id;
    size_t cipher_length = 0;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attributes, ZB_AES_KEY_BITS);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&attributes, alg);
    psa_status_t status = psa_import_key(&attributes, key.key,
                                          sizeof(key.key), &key_id);
    psa_reset_key_attributes(&attributes);
    if(status != PSA_SUCCESS)
        return ESP_FAIL;
    status = psa_aead_encrypt(key_id, alg, nonce, sizeof(nonce), aad,
                              sizeof(aad), aps, aps_length, cipher,
                              sizeof(cipher), &cipher_length);
    psa_status_t destroy_status = psa_destroy_key(key_id);
    if(status != PSA_SUCCESS || destroy_status != PSA_SUCCESS ||
       cipher_length != aps_length + ZB_NWK_MIC_32_LENGTH)
        return ESP_FAIL;

    const uint16_t mac_fcf =
        ZB_MAC_FRAME_DATA | ZB_MAC_FCF_ACK_REQUEST |
        ZB_MAC_FCF_PAN_ID_COMPRESSION |
        (ZB_MAC_ADDR_MODE_SHORT << ZB_MAC_FCF_DEST_ADDR_MODE_SHIFT) |
        (ZB_MAC_ADDR_MODE_SHORT << ZB_MAC_FCF_SRC_ADDR_MODE_SHIFT);
    uint8_t frame[64] = {0};
    size_t n          = 0;
    frame[n++]        = (uint8_t)mac_fcf;
    frame[n++]        = (uint8_t)(mac_fcf >> 8);
    frame[n++]        = s_mac_seq++;
    put16_(frame + n, pan);
    n += 2;
    put16_(frame + n, target);
    n += 2;
    put16_(frame + n, join.short_address);
    n += 2;
    memcpy(frame + n, nwk, sizeof(nwk));
    n += sizeof(nwk);
    memcpy(frame + n, aux, sizeof(aux));
    n += sizeof(aux);
    memcpy(frame + n, cipher, cipher_length);
    n += cipher_length;
    return poom_scanner_core_ieee802154_transmit(frame, n);
}

esp_err_t poom_zigbee_ping_start(uint16_t pan_id, uint16_t target)
{
    return poom_zigbee_discovery_start(pan_id, target,
                                       POOM_ZIGBEE_REQUEST_NODE_DESCRIPTOR, 0);
}

/**
 * Reserve the shared request slot and persistent counter before transmitting.
 * @param pan_id Destination PAN. @param target Destination short address.
 * @param request Request type. @param endpoint Destination endpoint.
 * @param profile_id Application profile for unlock.
 * @param pin Optional PIN bytes. @param pin_length PIN length.
 * @return Transmission or validation status.
 */
static esp_err_t start_request_(uint16_t pan_id,
                                uint16_t target,
                                poom_zigbee_request_t request,
                                uint8_t endpoint,
                                uint16_t profile_id,
                                const uint8_t* pin,
                                size_t pin_length,
                                bool on_off_value)
{
    if(!poom_zigbee_recon_is_running() || pan_id == ZB_PAN_ID_BROADCAST ||
       target >= ZB_SHORT_ADDRESS_RESERVED_FIRST ||
       (unsigned)request > POOM_ZIGBEE_REQUEST_SET_ON_OFF ||
       ((request == POOM_ZIGBEE_REQUEST_SIMPLE_DESCRIPTOR ||
         request == POOM_ZIGBEE_REQUEST_UNLOCK_DOOR ||
         request == POOM_ZIGBEE_REQUEST_READ_ON_OFF ||
         request == POOM_ZIGBEE_REQUEST_SET_ON_OFF) &&
        (endpoint == ZB_ZDO_ENDPOINT ||
         endpoint > ZB_APPLICATION_ENDPOINT_MAX)) ||
       ((request == POOM_ZIGBEE_REQUEST_UNLOCK_DOOR ||
         request == POOM_ZIGBEE_REQUEST_READ_ON_OFF ||
         request == POOM_ZIGBEE_REQUEST_SET_ON_OFF) &&
        profile_id == ZB_ZDO_PROFILE_ID) ||
       (!pin && pin_length) || pin_length > ZB_UNLOCK_MAX_PIN_LENGTH)
        return ESP_ERR_INVALID_ARG;
    uint32_t started = now_ms_();
    portENTER_CRITICAL(&s_ping_lock);
    if(s_ping.phase == POOM_ZIGBEE_PING_WAIT || s_sending)
    {
        portEXIT_CRITICAL(&s_ping_lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_ping    = (poom_zigbee_ping_status_t) {.phase    = POOM_ZIGBEE_PING_WAIT,
                                             .target   = target,
                                             .pan_id   = pan_id,
                                             .status   = UINT8_MAX,
                                             .request  = request,
                                             .endpoint = endpoint,
                                             .profile_id = profile_id};
    s_started = started;
    s_zdo_seq++;
    s_sending = true;
    portEXIT_CRITICAL(&s_ping_lock);
    uint32_t seed = esp_random();
    esp_err_t e   = reserve_frame_counter_(&s_counter);
    if(e != ESP_OK)
    {
        portENTER_CRITICAL(&s_ping_lock);
        if(s_ping.phase == POOM_ZIGBEE_PING_WAIT && s_started == started)
            s_ping.phase = POOM_ZIGBEE_PING_FAILED;
        s_sending = false;
        portEXIT_CRITICAL(&s_ping_lock);
        return e;
    }
    s_mac_seq = (uint8_t)(seed >> 8);
    s_nwk_seq = (uint8_t)(seed >> 16);
    s_aps_seq = (uint8_t)(seed >> 24);
    e         = send_request_(pan_id, target, request, endpoint, profile_id,
                              pin, pin_length, on_off_value);
    portENTER_CRITICAL(&s_ping_lock);
    if(e != ESP_OK && s_ping.phase == POOM_ZIGBEE_PING_WAIT && s_started == started)
        s_ping.phase = POOM_ZIGBEE_PING_FAILED;
    else if(e == ESP_OK && request == POOM_ZIGBEE_REQUEST_SET_ON_OFF &&
            s_ping.phase == POOM_ZIGBEE_PING_WAIT && s_started == started)
        s_ping.phase = POOM_ZIGBEE_PING_DONE;
    s_sending = false;
    portEXIT_CRITICAL(&s_ping_lock);
    return e;
}

esp_err_t poom_zigbee_discovery_start(uint16_t pan_id, uint16_t target,
                                      poom_zigbee_request_t request, uint8_t endpoint)
{
    if((unsigned)request > POOM_ZIGBEE_REQUEST_SIMPLE_DESCRIPTOR)
        return ESP_ERR_INVALID_ARG;
    return start_request_(pan_id, target, request, endpoint, 0U, NULL, 0U,
                          false);
}

esp_err_t poom_zigbee_unlock_start(uint16_t pan_id, uint16_t target,
                                    uint8_t endpoint, uint16_t profile_id,
                                    const uint8_t* pin, size_t pin_length)
{
    if(profile_id == ZB_ZDO_PROFILE_ID)
        return ESP_ERR_INVALID_ARG;
    return start_request_(pan_id, target, POOM_ZIGBEE_REQUEST_UNLOCK_DOOR,
                          endpoint, profile_id, pin, pin_length, false);
}

esp_err_t poom_zigbee_on_off_read_start(uint16_t pan_id, uint16_t target,
                                        uint8_t endpoint, uint16_t profile_id)
{
    return start_request_(pan_id, target, POOM_ZIGBEE_REQUEST_READ_ON_OFF,
                          endpoint, profile_id, NULL, 0U, false);
}

esp_err_t poom_zigbee_on_off_set_start(uint16_t pan_id, uint16_t target,
                                       uint8_t endpoint, uint16_t profile_id,
                                       bool on)
{
    return start_request_(pan_id, target, POOM_ZIGBEE_REQUEST_SET_ON_OFF,
                          endpoint, profile_id, NULL, 0U, on);
}

void poom_zigbee_ping_get_status(poom_zigbee_ping_status_t* status)
{
    if(!status)
        return;
    portENTER_CRITICAL(&s_ping_lock);
    *status = s_ping;
    portEXIT_CRITICAL(&s_ping_lock);
}

bool poom_zigbee_ping_is_busy(void)
{
    portENTER_CRITICAL(&s_ping_lock);
    bool busy = s_sending || s_ping.phase == POOM_ZIGBEE_PING_WAIT;
    portEXIT_CRITICAL(&s_ping_lock);
    return busy;
}

bool poom_zigbee_ping_cancel(uint16_t pan_id, uint16_t target)
{
    bool cancelled = false;
    portENTER_CRITICAL(&s_ping_lock);
    if(s_ping.phase == POOM_ZIGBEE_PING_WAIT && s_ping.pan_id == pan_id &&
       s_ping.target == target)
    {
        memset(&s_ping, 0, sizeof(s_ping));
        cancelled = true;
    }
    portEXIT_CRITICAL(&s_ping_lock);
    return cancelled;
}

void poom_zigbee_ping_observe(const uint8_t* f, size_t n)
{
    poom_zigbee_ping_status_t snapshot;
    uint32_t started;
    uint8_t zdo_sequence;
    portENTER_CRITICAL(&s_ping_lock);
    snapshot     = s_ping;
    started      = s_started;
    zdo_sequence = s_zdo_seq;
    portEXIT_CRITICAL(&s_ping_lock);
    if(!f || n < 30U || snapshot.phase != POOM_ZIGBEE_PING_WAIT)
        return;
    uint16_t fc = le16_(f);
    if((fc & ZB_MAC_FCF_FRAME_TYPE_MASK) != ZB_MAC_FRAME_DATA ||
       !(fc & ZB_MAC_FCF_PAN_ID_COMPRESSION))
        return;
    size_t o    = ZB_MAC_MIN_HEADER_LENGTH;
    unsigned dm = (fc >> ZB_MAC_FCF_DEST_ADDR_MODE_SHIFT) & 3U;
    unsigned sm = (fc >> ZB_MAC_FCF_SRC_ADDR_MODE_SHIFT) & 3U;
    if(dm != ZB_MAC_ADDR_MODE_SHORT || sm != ZB_MAC_ADDR_MODE_SHORT ||
       o + 6U + ZB_NWK_BASE_HEADER_LENGTH > n)
        return;
    uint16_t pan = le16_(f + o);
    o += 2;
    uint16_t mac_destination = le16_(f + o);
    o += 2;
    o += 2;
    poom_zigbee_join_status_t join;
    poom_zigbee_join_get_status(&join);
    if(pan != snapshot.pan_id || join.phase != POOM_ZIGBEE_JOIN_ASSOCIATED ||
       join.pan_id != pan || mac_destination != join.short_address)
        return;
    const uint8_t* nwk = f + o;
    size_t nn          = n - o;
    if(nn < ZB_NWK_BASE_HEADER_LENGTH ||
       !(le16_(nwk) & ZB_NWK_SECURITY_ENABLED) ||
       le16_(nwk + 2U) != join.short_address ||
       le16_(nwk + 4U) != snapshot.target)
        return;
    poom_zigbee_nwk_security_layout_t layout;
    if(!poom_zigbee_security_nwk_layout(nwk, nn, &layout))
        return;
    const uint8_t* aux = nwk + layout.aux_offset;
    uint8_t sec        = layout.control;
    if((sec & ZB_NWK_SECURITY_LEVEL_MASK) != ZB_NWK_SECURITY_LEVEL_ENC_MIC_32 ||
       nn - layout.aux_offset - layout.aux_length < ZB_NWK_MIC_32_LENGTH)
        return;
    size_t clen = nn - layout.aux_offset - layout.aux_length - ZB_NWK_MIC_32_LENGTH;
    if(clen > ZB_CCM_AAD_BUFFER_LENGTH)
        return;
    const uint8_t* cipher = aux + layout.aux_length;
    poom_zigbee_key_t key = {0};
    uint8_t nonce[ZB_CCM_NONCE_LENGTH], aad[ZB_CCM_AAD_BUFFER_LENGTH],
        plain[ZB_CCM_AAD_BUFFER_LENGTH];
    if(layout.extended_nonce)
        memcpy(nonce, aux + 1U + ZB_FRAME_COUNTER_LENGTH, ZB_EUI64_LENGTH);
    else
    {
        uint64_t source_eui;
        if(!poom_zigbee_recon_find_eui64(pan, snapshot.target, &source_eui))
            return;
        for(size_t i = 0; i < ZB_EUI64_LENGTH; i++)
            nonce[i] = (uint8_t)(source_eui >> (i * 8U));
    }
    memcpy(nonce + ZB_EUI64_LENGTH, aux + 1, ZB_FRAME_COUNTER_LENGTH);
    nonce[ZB_CCM_NONCE_LENGTH - 1U] = sec;
    size_t aad_len = layout.aux_offset + layout.aux_length;
    if(aad_len > sizeof(aad))
        return;
    memcpy(aad, nwk, aad_len);
    if(psa_crypto_init() != PSA_SUCCESS)
        return;
    const psa_algorithm_t alg = PSA_ALG_AEAD_WITH_SHORTENED_TAG(
        PSA_ALG_CCM, ZB_NWK_MIC_32_LENGTH);
    bool decrypted = false;
    for(size_t i = 0; poom_zigbee_keys_get_network_sequence(layout.key_sequence, i, &key); i++)
    {
        psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
        psa_key_id_t key_id;
        size_t plain_length = 0;
        psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
        psa_set_key_bits(&attributes, ZB_AES_KEY_BITS);
        psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_DECRYPT);
        psa_set_key_algorithm(&attributes, alg);
        psa_status_t status = psa_import_key(&attributes, key.key,
                                              sizeof(key.key), &key_id);
        psa_reset_key_attributes(&attributes);
        if(status != PSA_SUCCESS)
            continue;
        status = psa_aead_decrypt(key_id, alg, nonce, sizeof(nonce), aad,
                                  aad_len, cipher,
                                  clen + ZB_NWK_MIC_32_LENGTH, plain,
                                  sizeof(plain), &plain_length);
        psa_status_t destroy_status = psa_destroy_key(key_id);
        if(status == PSA_SUCCESS && destroy_status == PSA_SUCCESS &&
           plain_length == clen)
        {
            decrypted = true;
            break;
        }
    }
    if(snapshot.request == POOM_ZIGBEE_REQUEST_READ_ON_OFF)
    {
        const uint8_t* zcl = plain + ZB_APS_ZDO_HEADER_LENGTH;
        size_t zcl_length = clen >= ZB_APS_ZDO_HEADER_LENGTH
                                ? clen - ZB_APS_ZDO_HEADER_LENGTH : 0U;
        bool on_off = false;
        if(!decrypted || clen < ZB_APS_ZDO_HEADER_LENGTH ||
           (plain[0] & ZB_APS_UNICAST_ZDO_FCF_MASK) != ZB_APS_FRAME_DATA ||
           plain[1] != ZB_UNLOCK_SOURCE_ENDPOINT ||
           plain[6] != snapshot.endpoint ||
           le16_(plain + 2U) != ZB_ZCL_ON_OFF_CLUSTER ||
           le16_(plain + 4U) != snapshot.profile_id ||
           !poom_zigbee_zcl_parse_on_off_response(zcl, zcl_length,
                                                   zdo_sequence, &on_off))
            return;
        portENTER_CRITICAL(&s_ping_lock);
        if(s_ping.phase == POOM_ZIGBEE_PING_WAIT &&
           s_ping.target == snapshot.target && s_ping.pan_id == snapshot.pan_id &&
           s_ping.request == snapshot.request && s_ping.endpoint == snapshot.endpoint &&
           s_ping.profile_id == snapshot.profile_id &&
           s_zdo_seq == zdo_sequence && s_started == started)
        {
            s_ping.phase = POOM_ZIGBEE_PING_DONE;
            s_ping.status = ZB_ZDO_STATUS_SUCCESS;
            s_ping.on_off = on_off;
            s_ping.rtt_ms = now_ms_() - started;
        }
        portEXIT_CRITICAL(&s_ping_lock);
        return;
    }
    if(snapshot.request == POOM_ZIGBEE_REQUEST_UNLOCK_DOOR)
    {
        uint8_t zcl_status;
        if(!decrypted || clen < ZB_APS_ZDO_HEADER_LENGTH + ZB_ZCL_HEADER_LENGTH ||
           (plain[0] & ZB_APS_UNICAST_ZDO_FCF_MASK) != ZB_APS_FRAME_DATA ||
           plain[1] != ZB_UNLOCK_SOURCE_ENDPOINT || plain[6] != snapshot.endpoint ||
           le16_(plain + 2U) != ZB_ZCL_DOOR_LOCK_CLUSTER ||
           le16_(plain + 4U) != snapshot.profile_id ||
           !poom_zigbee_zcl_parse_unlock_response(plain + ZB_APS_ZDO_HEADER_LENGTH,
                clen - ZB_APS_ZDO_HEADER_LENGTH, zdo_sequence, &zcl_status))
            return;
        uint32_t elapsed = now_ms_() - started;
        portENTER_CRITICAL(&s_ping_lock);
        if(s_ping.phase == POOM_ZIGBEE_PING_WAIT && s_ping.target == snapshot.target &&
           s_ping.pan_id == snapshot.pan_id && s_ping.request == snapshot.request &&
           s_ping.endpoint == snapshot.endpoint && s_ping.profile_id == snapshot.profile_id &&
           s_zdo_seq == zdo_sequence && s_started == started)
        {
            s_ping.phase = POOM_ZIGBEE_PING_DONE;
            s_ping.status = zcl_status;
            s_ping.rtt_ms = elapsed;
        }
        portEXIT_CRITICAL(&s_ping_lock);
        return;
    }
    /* APS header (8), ZDO sequence/status/address (4), Node Descriptor (13). */
    const size_t response_prefix_length = 12U;
    if(!decrypted || clen < response_prefix_length)
        return;
    poom_zb_zdo_response_t response;
    uint16_t expected_cluster =
        snapshot.request == POOM_ZIGBEE_REQUEST_ACTIVE_ENDPOINTS
            ? ZB_ZDO_ACTIVE_ENDPOINT_RESPONSE
        : snapshot.request == POOM_ZIGBEE_REQUEST_SIMPLE_DESCRIPTOR
            ? ZB_ZDO_SIMPLE_DESCRIPTOR_RESPONSE
            : ZB_ZDO_NODE_DESCRIPTOR_RESPONSE;
    if((plain[0] & ZB_APS_UNICAST_ZDO_FCF_MASK) != ZB_APS_FRAME_DATA ||
       plain[1] != ZB_ZDO_ENDPOINT || plain[6] != ZB_ZDO_ENDPOINT ||
       le16_(plain + 4) != ZB_ZDO_PROFILE_ID ||
       le16_(plain + 2) != expected_cluster ||
       !poom_zb_zdo_parse_response(plain + 8U, clen - 8U, &response) ||
       !poom_zb_zdo_matches(&response, zdo_sequence, snapshot.target))
        return;
    poom_zigbee_simple_descriptor_t descriptor             = {0};
    poom_zigbee_node_descriptor_t node_descriptor = {0};
    uint8_t endpoints[POOM_ZIGBEE_DISCOVERY_MAX_ENDPOINTS] = {0};
    uint8_t endpoint_count = 0, endpoint_total = 0;
    if(response.status == ZB_ZDO_STATUS_SUCCESS)
    {
        const uint8_t* zdo = plain + ZB_APS_ZDO_HEADER_LENGTH;
        size_t zdo_length  = clen - ZB_APS_ZDO_HEADER_LENGTH;
        if(snapshot.request == POOM_ZIGBEE_REQUEST_NODE_DESCRIPTOR &&
           (clen < response_prefix_length + ZB_ZDO_NODE_DESCRIPTOR_LENGTH ||
            !poom_zigbee_lab_parse_node_descriptor(zdo, zdo_length,
                                                    &node_descriptor)))
            return;
        if(snapshot.request == POOM_ZIGBEE_REQUEST_ACTIVE_ENDPOINTS)
        {
            if(zdo_length < ZB_ZDO_RESPONSE_PREFIX_LENGTH + 1U ||
               zdo_length < ZB_ZDO_RESPONSE_PREFIX_LENGTH + 1U + zdo[4])
                return;
            endpoint_total = zdo[4];
            endpoint_count = (uint8_t)poom_zigbee_lab_parse_active_endpoints(
                zdo, zdo_length, endpoints, sizeof(endpoints));
        }
        if(snapshot.request == POOM_ZIGBEE_REQUEST_SIMPLE_DESCRIPTOR &&
           (!poom_zigbee_lab_parse_simple_descriptor(zdo, zdo_length,
                                                     &descriptor) ||
            descriptor.endpoint != snapshot.endpoint))
            return;
    }
    uint32_t elapsed_ms = now_ms_() - started;
    portENTER_CRITICAL(&s_ping_lock);
    if(s_ping.phase != POOM_ZIGBEE_PING_WAIT ||
       s_ping.target != snapshot.target || s_ping.pan_id != snapshot.pan_id ||
       s_ping.request != snapshot.request ||
       s_ping.endpoint != snapshot.endpoint || s_zdo_seq != zdo_sequence ||
       s_started != started)
    {
        portEXIT_CRITICAL(&s_ping_lock);
        return;
    }
    s_ping.phase  = POOM_ZIGBEE_PING_DONE;
    s_ping.status = response.status;
    if(s_ping.status == ZB_ZDO_STATUS_SUCCESS &&
       snapshot.request == POOM_ZIGBEE_REQUEST_NODE_DESCRIPTOR)
    {
        s_ping.logical_type   = plain[12] & 7U;
        s_ping.mac_capability = plain[14];
        s_ping.manufacturer   = le16_(plain + 15);
    }
    s_ping.endpoint_count = endpoint_count;
    s_ping.endpoint_total = endpoint_total;
    memcpy(s_ping.endpoints, endpoints, sizeof(endpoints));
    s_ping.descriptor = descriptor;
    s_ping.node_descriptor = node_descriptor;
    s_ping.rtt_ms     = elapsed_ms;
    portEXIT_CRITICAL(&s_ping_lock);
}

void poom_zigbee_ping_update(void)
{
    uint32_t now = now_ms_();
    portENTER_CRITICAL(&s_ping_lock);
    if(s_ping.phase == POOM_ZIGBEE_PING_WAIT &&
       now - s_started >= ZB_PING_TIMEOUT_MS)
        s_ping.phase = POOM_ZIGBEE_PING_TIMEOUT;
    portEXIT_CRITICAL(&s_ping_lock);
}
void poom_zigbee_ping_reset(void)
{
    portENTER_CRITICAL(&s_ping_lock);
    memset(&s_ping, 0, sizeof(s_ping));
    portEXIT_CRITICAL(&s_ping_lock);
}
