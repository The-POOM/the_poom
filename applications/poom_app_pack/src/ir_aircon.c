// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/** @file ir_aircon.c
 * @brief Stateful air conditioner IR encoders.
 *
 * Each encoder turns one ir_aircon_state_t into the full frame the brand's
 * own remote sends. Frame layouts and timings follow the publicly documented
 * protocol descriptions; only the fields this UI controls are set, and every
 * other field keeps the value the original remote sends by default.
 */
#include "ir_aircon.h"

#include <string.h>

#define AC_CARRIER_HZ 38000U
#define AC_PANASONIC_CARRIER_HZ 36700U
#define AC_DUTY_PERMILLE 330U

typedef struct
{
    uint16_t hdr_mark;
    uint16_t hdr_space;
    uint16_t bit_mark;
    uint16_t one_space;
    uint16_t zero_space;
} ac_timing_t;

typedef struct
{
    ir_raw_signal_t* signal;
    bool overflow;
} ac_wave_t;

typedef esp_err_t (*ac_encoder_t)(const ir_aircon_state_t* state, ac_wave_t* wave);

typedef struct
{
    const char* id;
    const char* name;
    uint8_t min_temp;
    uint32_t carrier_hz;
    ac_encoder_t encode;
} ac_protocol_t;

/* ---- waveform helpers ---------------------------------------------------- */

/** Append one mark or space, merging it with a previous period of the same level. */
static void wave_add_(ac_wave_t* wave, bool mark, uint32_t us)
{
    ir_raw_signal_t* signal = wave->signal;
    if(us == 0U || (signal->count == 0U && !mark)) return;
    const bool last_is_mark = (signal->count % 2U) == 1U;
    if(signal->count && last_is_mark == mark)
    {
        signal->timings_us[signal->count - 1U] += us;
        return;
    }
    if(signal->count >= IR_RAW_MAX_TIMINGS)
    {
        wave->overflow = true;
        return;
    }
    signal->timings_us[signal->count++] = us;
}

static void wave_mark_(ac_wave_t* wave, uint32_t us)
{
    wave_add_(wave, true, us);
}

static void wave_space_(ac_wave_t* wave, uint32_t us)
{
    wave_add_(wave, false, us);
}

static void wave_header_(ac_wave_t* wave, const ac_timing_t* timing)
{
    wave_mark_(wave, timing->hdr_mark);
    wave_space_(wave, timing->hdr_space);
}

static void wave_bit_(ac_wave_t* wave, const ac_timing_t* timing, bool one)
{
    wave_mark_(wave, timing->bit_mark);
    wave_space_(wave, one ? timing->one_space : timing->zero_space);
}

/** Send whole bytes, least significant bit first. */
static void wave_bytes_lsb_(ac_wave_t* wave, const ac_timing_t* timing, const uint8_t* data, size_t count)
{
    for(size_t i = 0; i < count; ++i)
        for(unsigned bit = 0; bit < 8U; ++bit) wave_bit_(wave, timing, (data[i] >> bit) & 1U);
}

/** Send whole bytes, most significant bit first. */
static void wave_bytes_msb_(ac_wave_t* wave, const ac_timing_t* timing, const uint8_t* data, size_t count)
{
    for(size_t i = 0; i < count; ++i)
        for(unsigned bit = 0; bit < 8U; ++bit) wave_bit_(wave, timing, (data[i] >> (7U - bit)) & 1U);
}

/** Send the low `bits` bits of a value, most significant bit first. */
static void wave_value_msb_(ac_wave_t* wave, const ac_timing_t* timing, uint32_t value, unsigned bits)
{
    for(unsigned bit = bits; bit-- > 0U;) wave_bit_(wave, timing, (value >> bit) & 1U);
}

/** Send the low `bits` bits of a value, least significant bit first. */
static void wave_value_lsb_(ac_wave_t* wave, const ac_timing_t* timing, uint32_t value, unsigned bits)
{
    for(unsigned bit = 0; bit < bits; ++bit) wave_bit_(wave, timing, (value >> bit) & 1U);
}

static uint8_t sum_bytes_(const uint8_t* data, size_t count)
{
    uint8_t sum = 0U;
    for(size_t i = 0; i < count; ++i) sum = (uint8_t)(sum + data[i]);
    return sum;
}

static uint8_t clamp_temp_(const ir_aircon_state_t* state, uint8_t min_temp)
{
    if(state->temp < min_temp) return min_temp;
    if(state->temp > IR_AIRCON_MAX_TEMP) return IR_AIRCON_MAX_TEMP;
    return state->temp;
}

/** Pick a per-level code from a table indexed by ir_aircon_fan_t. */
static uint8_t fan_code_(const ir_aircon_state_t* state, const uint8_t codes[IR_AIRCON_FAN_COUNT])
{
    return codes[state->fan < IR_AIRCON_FAN_COUNT ? state->fan : IR_AIRCON_FAN_AUTO];
}

static uint8_t mode_code_(const ir_aircon_state_t* state, const uint8_t codes[IR_AIRCON_MODE_COUNT])
{
    return codes[state->mode < IR_AIRCON_MODE_COUNT ? state->mode : IR_AIRCON_MODE_COOL];
}

/* ---- Daikin (ARC4xx, 3 sections, 280 bits) ------------------------------- */

static esp_err_t encode_daikin_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {3650U, 1623U, 428U, 1280U, 428U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {3U, 4U, 2U, 6U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {0xAU, 3U, 5U, 7U};
    const uint32_t gap = 29000U;
    uint8_t frame[35] = {
        0x11, 0xDA, 0x27, 0x00, 0xC5, 0x00, 0x00, 0x00,
        0x11, 0xDA, 0x27, 0x00, 0x42, 0x00, 0x00, 0x00,
        0x11, 0xDA, 0x27, 0x00, 0x00,
    };
    frame[21] = (uint8_t)((mode_code_(state, modes) << 4) | 0x08U | (state->power ? 1U : 0U));
    frame[22] = (uint8_t)(clamp_temp_(state, IR_AIRCON_MIN_TEMP) * 2U);
    frame[24] = (uint8_t)(fan_code_(state, fans) << 4); /* Vertical swing off. */
    frame[27] = 0x06; /* Timers disabled. */
    frame[28] = 0x60;
    frame[31] = 0xC0;
    frame[7] = sum_bytes_(frame, 7);
    frame[15] = sum_bytes_(frame + 8, 7);
    frame[34] = sum_bytes_(frame + 16, 18);

    /* Wake-up preamble: five zero bits, then the inter-section gap. */
    for(unsigned i = 0; i < 5U; ++i) wave_bit_(wave, &timing, false);
    wave_mark_(wave, timing.bit_mark);
    wave_space_(wave, gap);
    static const uint8_t sections[][2] = {{0, 8}, {8, 8}, {16, 19}};
    for(unsigned i = 0; i < 3U; ++i)
    {
        wave_header_(wave, &timing);
        wave_bytes_lsb_(wave, &timing, frame + sections[i][0], sections[i][1]);
        wave_mark_(wave, timing.bit_mark);
        if(i < 2U) wave_space_(wave, gap);
    }
    return ESP_OK;
}

/* ---- Mitsubishi Electric (144 bits, sent twice) -------------------------- */

static esp_err_t encode_mitsubishi_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {3400U, 1750U, 450U, 1300U, 420U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {0x18U, 0x08U, 0x10U, 0x38U};
    static const uint8_t mode_extra[IR_AIRCON_MODE_COUNT] = {0x06U, 0x00U, 0x02U, 0x00U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {0x80U, 1U, 2U, 4U};
    uint8_t frame[18] = {0x23, 0xCB, 0x26, 0x01, 0x00};
    frame[5] = state->power ? 0x20U : 0x00U;
    frame[6] = mode_code_(state, modes);
    frame[7] = (uint8_t)(clamp_temp_(state, IR_AIRCON_MIN_TEMP) - IR_AIRCON_MIN_TEMP);
    frame[8] = (uint8_t)(0x30U | mode_code_(state, mode_extra)); /* Wide vane centred. */
    frame[9] = (uint8_t)(0x40U | fan_code_(state, fans));        /* Vane automatic. */
    frame[17] = sum_bytes_(frame, 17);

    for(unsigned copy = 0; copy < 2U; ++copy)
    {
        wave_header_(wave, &timing);
        wave_bytes_lsb_(wave, &timing, frame, sizeof(frame));
        wave_mark_(wave, timing.bit_mark);
        if(copy == 0U) wave_space_(wave, 17100U);
    }
    return ESP_OK;
}

/* ---- Fujitsu (ARRAH2E family, 128 bits; 56-bit off command) -------------- */

static esp_err_t encode_fujitsu_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {3324U, 1574U, 448U, 1182U, 390U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {1U, 4U, 2U, 3U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {0U, 3U, 2U, 1U};
    uint8_t frame[16] = {0x14, 0x63, 0x00, 0x10, 0x10};
    size_t length;
    if(!state->power)
    {
        frame[5] = 0x02;
        frame[6] = 0xFD;
        length = 7U;
    }
    else
    {
        frame[5] = 0xFE;
        frame[6] = 0x09;
        frame[7] = 0x30;
        /* Bit 0 asks the unit to switch on with this state. */
        frame[8] = (uint8_t)(((clamp_temp_(state, IR_AIRCON_MIN_TEMP) - IR_AIRCON_MIN_TEMP) << 4) | 0x01U);
        frame[9] = mode_code_(state, modes);
        frame[10] = fan_code_(state, fans);
        frame[14] = 0x20;
        frame[15] = (uint8_t)(0U - sum_bytes_(frame + 7, 8));
        length = 16U;
    }
    wave_header_(wave, &timing);
    wave_bytes_lsb_(wave, &timing, frame, length);
    wave_mark_(wave, timing.bit_mark);
    return ESP_OK;
}

/* ---- Panasonic (216 bits in two sections) -------------------------------- */

static esp_err_t encode_panasonic_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {3456U, 1728U, 432U, 1296U, 432U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {3U, 4U, 2U, 6U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {0xAU, 3U, 5U, 7U};
    uint8_t frame[27] = {
        0x02, 0x20, 0xE0, 0x04, 0x00, 0x00, 0x00, 0x06,
        0x02, 0x20, 0xE0, 0x04, 0x00,
    };
    frame[13] = (uint8_t)((mode_code_(state, modes) << 4) | 0x08U | (state->power ? 1U : 0U));
    frame[14] = (uint8_t)(clamp_temp_(state, IR_AIRCON_MIN_TEMP) * 2U);
    frame[15] = 0x80;
    frame[16] = (uint8_t)((fan_code_(state, fans) << 4) | 0x0FU); /* Vertical vane automatic. */
    frame[19] = 0x0E; /* Timers disabled. */
    frame[20] = 0xE0;
    frame[23] = 0x89;
    frame[26] = sum_bytes_(frame + 8, 18);

    wave_header_(wave, &timing);
    wave_bytes_lsb_(wave, &timing, frame, 8);
    wave_mark_(wave, timing.bit_mark);
    wave_space_(wave, 10000U);
    wave_header_(wave, &timing);
    wave_bytes_lsb_(wave, &timing, frame + 8, 19);
    wave_mark_(wave, timing.bit_mark);
    return ESP_OK;
}

/* ---- LG (28 bits) --------------------------------------------------------- */

static esp_err_t encode_lg_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {8500U, 4250U, 550U, 1600U, 550U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {0U, 4U, 1U, 2U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {5U, 0U, 2U, 4U};
    uint32_t value = 0x88C0051U; /* Off. */
    if(state->power)
    {
        value = 0x88U << 20;
        value |= (uint32_t)mode_code_(state, modes) << 12;
        value |= (uint32_t)(clamp_temp_(state, IR_AIRCON_MIN_TEMP) - 15U) << 8;
        value |= (uint32_t)fan_code_(state, fans) << 4;
        uint32_t sum = 0U;
        for(unsigned nibble = 1; nibble < 7U; ++nibble) sum += (value >> (nibble * 4U)) & 0xFU;
        value |= sum & 0xFU;
    }
    wave_header_(wave, &timing);
    wave_value_msb_(wave, &timing, value, 28);
    wave_mark_(wave, timing.bit_mark);
    return ESP_OK;
}

/* ---- Toshiba (72 bits, MSB first, sent twice) ----------------------------- */

static esp_err_t encode_toshiba_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {4400U, 4300U, 580U, 1600U, 490U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {1U, 3U, 2U, 4U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {0U, 2U, 4U, 6U};
    uint8_t frame[9] = {0xF2, 0x0D, 0x03, 0xFC, 0x01};
    frame[5] = (uint8_t)((clamp_temp_(state, 17U) - 17U) << 4);
    frame[6] = (uint8_t)((fan_code_(state, fans) << 5) | (state->power ? mode_code_(state, modes) : 0x07U));
    uint8_t check = 0U;
    for(unsigned i = 0; i < 8U; ++i) check ^= frame[i];
    frame[8] = check;

    for(unsigned copy = 0; copy < 2U; ++copy)
    {
        wave_header_(wave, &timing);
        wave_bytes_msb_(wave, &timing, frame, sizeof(frame));
        wave_mark_(wave, timing.bit_mark);
        if(copy == 0U) wave_space_(wave, 7400U);
    }
    return ESP_OK;
}

/* ---- Gree and rebrands (64 bits in two halves) ---------------------------- */

static esp_err_t encode_gree_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {9000U, 4500U, 620U, 1600U, 540U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {1U, 4U, 2U, 3U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {0U, 1U, 2U, 3U};
    uint8_t frame[8] = {0};
    frame[0] = (uint8_t)(mode_code_(state, modes) | (state->power ? 0x08U : 0U) | (fan_code_(state, fans) << 4));
    frame[1] = (uint8_t)(clamp_temp_(state, IR_AIRCON_MIN_TEMP) - IR_AIRCON_MIN_TEMP);
    frame[2] = 0x20; /* Display light on. */
    frame[3] = 0x50;
    frame[5] = 0x20;
    unsigned sum = 10U;
    for(unsigned i = 0; i < 4U; ++i) sum += frame[i] & 0x0FU;
    for(unsigned i = 4; i < 7U; ++i) sum += frame[i] >> 4;
    frame[7] = (uint8_t)((sum & 0x0FU) << 4);

    wave_header_(wave, &timing);
    wave_bytes_lsb_(wave, &timing, frame, 4);
    wave_value_lsb_(wave, &timing, 0x2U, 3); /* Fixed block footer 0b010. */
    wave_mark_(wave, timing.bit_mark);
    wave_space_(wave, 19980U);
    wave_bytes_lsb_(wave, &timing, frame + 4, 4);
    wave_mark_(wave, timing.bit_mark);
    return ESP_OK;
}

/* ---- Midea / Coolix family (24 bits + inverse, sent twice) --------------- */

static esp_err_t encode_coolix_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {4692U, 4416U, 552U, 1656U, 552U};
    /* Temperature codes for 17..30 C. */
    static const uint8_t temps[14] = {0x0, 0x1, 0x3, 0x2, 0x6, 0x7, 0x5, 0x4, 0xC, 0xD, 0x9, 0x8, 0xA, 0xB};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {0x5U, 0x4U, 0x2U, 0x1U};
    uint8_t code[3] = {0xB2, 0x7B, 0xE0}; /* Off. */
    if(state->power)
    {
        uint8_t fan = fan_code_(state, fans);
        uint8_t mode;
        uint8_t temp = temps[clamp_temp_(state, 17U) - 17U];
        switch(state->mode)
        {
            case IR_AIRCON_MODE_HEAT: mode = 0x3U; break;
            case IR_AIRCON_MODE_DRY: mode = 0x1U; fan = 0x0U; break;
            case IR_AIRCON_MODE_FAN: mode = 0x1U; temp = 0xEU; break;
            default: mode = 0x0U; break;
        }
        code[1] = (uint8_t)((fan << 5) | 0x1FU);
        code[2] = (uint8_t)((temp << 4) | (mode << 2));
    }
    for(unsigned copy = 0; copy < 2U; ++copy)
    {
        wave_header_(wave, &timing);
        for(unsigned i = 0; i < 3U; ++i)
        {
            const uint8_t pair[2] = {code[i], (uint8_t)~code[i]};
            wave_bytes_msb_(wave, &timing, pair, 2);
        }
        wave_mark_(wave, timing.bit_mark);
        if(copy == 0U) wave_space_(wave, 5244U);
    }
    return ESP_OK;
}

/* ---- Mitsubishi Heavy Industries (152 bits, SRK..ZS/ZSX remotes) -------- */
/*
 * Untested on a unit. Layout and timings checked against public CC0 captures
 * of an RKX502A001-type remote (SRK35ZS-W) in Flipper-IRDB: five fixed bytes,
 * then seven (inverse, value) byte pairs, least significant bit first.
 */

static void mhi_pair_(uint8_t* frame, size_t index, uint8_t value)
{
    frame[index] = (uint8_t)~value;
    frame[index + 1U] = value;
}

static esp_err_t encode_mhi152_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {3200U, 1600U, 400U, 1200U, 400U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {1U, 4U, 2U, 3U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {0U, 1U, 2U, 3U};
    uint8_t frame[19] = {0x52, 0xAE, 0xC3, 0x1A, 0xE5};
    mhi_pair_(frame, 5, (uint8_t)((state->power ? 0x08U : 0U) | mode_code_(state, modes)));
    mhi_pair_(frame, 7, (uint8_t)(clamp_temp_(state, 17U) - 17U));
    mhi_pair_(frame, 9, fan_code_(state, fans));
    mhi_pair_(frame, 11, 0x20); /* Vertical vane: remote default. */
    mhi_pair_(frame, 13, 0x24); /* Horizontal vane: remote default. */
    mhi_pair_(frame, 15, 0x00);
    mhi_pair_(frame, 17, 0x81);

    wave_header_(wave, &timing);
    wave_bytes_lsb_(wave, &timing, frame, sizeof(frame));
    wave_mark_(wave, timing.bit_mark);
    return ESP_OK;
}

/* ---- Mitsubishi Heavy Industries (88 bits, SRK..ZJ remotes) ------------- */
/* Untested on a unit. Checked against the CC0 SRK20ZJ-S captures in Flipper-IRDB. */

static esp_err_t encode_mhi88_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {3200U, 1550U, 440U, 1140U, 360U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {1U, 4U, 2U, 3U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {0U, 2U, 3U, 4U};
    uint8_t frame[11] = {0x52, 0xAE, 0xC3, 0x26, 0xD9};
    mhi_pair_(frame, 5, 0x84); /* Vanes: remote default. */
    mhi_pair_(frame, 7, (uint8_t)((fan_code_(state, fans) << 5) | 0x18U));
    mhi_pair_(frame, 9,
              (uint8_t)(((clamp_temp_(state, 17U) - 17U) << 4) | (state->power ? 0x08U : 0U) |
                        mode_code_(state, modes)));

    wave_header_(wave, &timing);
    wave_bytes_lsb_(wave, &timing, frame, sizeof(frame));
    wave_mark_(wave, timing.bit_mark);
    return ESP_OK;
}

/* ---- Samsung (power on/off message, three 56-bit sections) -------------- */
/* Untested on a unit. Checked against the CC0 AR13TYHZCWKN and AR12K captures. */

static unsigned popcount8_(uint8_t value)
{
    unsigned count = 0U;
    for(; value; value &= (uint8_t)(value - 1U)) ++count;
    return count;
}

static void samsung_checksum_(uint8_t* section)
{
    unsigned ones = popcount8_(section[0]) + popcount8_(section[1] & 0x0FU) + popcount8_(section[2] >> 4);
    for(unsigned i = 3; i < 7U; ++i) ones += popcount8_(section[i]);
    const uint8_t check = (uint8_t)~ones;
    section[1] = (uint8_t)((section[1] & 0x0FU) | (check << 4));
    section[2] = (uint8_t)((section[2] & 0xF0U) | (check >> 4));
}

static esp_err_t encode_samsung_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {3000U, 8900U, 530U, 1460U, 460U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {1U, 4U, 2U, 3U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {0U, 2U, 4U, 5U};
    uint8_t frame[21] = {
        0x02, 0x02, 0x0F, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x02, 0x0F, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x02, 0xF0, 0x71,
    };
    uint8_t fan = fan_code_(state, fans);
    if(state->mode == IR_AIRCON_MODE_FAN && fan == 0U) fan = 2U; /* Fan mode has no auto speed. */
    frame[6] = state->power ? 0xF0U : 0xC0U;
    frame[18] = (uint8_t)((clamp_temp_(state, IR_AIRCON_MIN_TEMP) - IR_AIRCON_MIN_TEMP) << 4);
    frame[19] = (uint8_t)((mode_code_(state, modes) << 4) | (fan << 1) | 1U);
    frame[20] = state->power ? 0xF0U : 0xC0U;
    /* Swing off (high nibble of byte 16 is 0xF). */
    for(unsigned i = 0; i < 3U; ++i) samsung_checksum_(frame + i * 7U);

    wave_mark_(wave, 620U);
    wave_space_(wave, 17800U);
    for(unsigned i = 0; i < 3U; ++i)
    {
        wave_header_(wave, &timing);
        wave_bytes_lsb_(wave, &timing, frame + i * 7U, 7);
        wave_mark_(wave, timing.bit_mark);
        if(i < 2U) wave_space_(wave, 2980U);
    }
    return ESP_OK;
}

/* ---- Haier (YR-W02 style remotes, 112 bits, MSB first) ------------------ */
/* Untested on a unit. Checked against the CC0 AS18GD3HRA captures in Flipper-IRDB. */

static esp_err_t encode_haier_(const ir_aircon_state_t* state, ac_wave_t* wave)
{
    static const ac_timing_t timing = {3030U, 4470U, 550U, 1667U, 550U};
    static const uint8_t modes[IR_AIRCON_MODE_COUNT] = {1U, 4U, 2U, 6U};
    static const uint8_t fans[IR_AIRCON_FAN_COUNT] = {5U, 3U, 2U, 1U};
    uint8_t frame[14] = {0xA6};
    frame[1] = (uint8_t)(((clamp_temp_(state, IR_AIRCON_MIN_TEMP) - IR_AIRCON_MIN_TEMP) << 4) | 0x02U);
    frame[4] = state->power ? 0x40U : 0x00U;
    frame[5] = (uint8_t)((state->mode == IR_AIRCON_MODE_DRY ? 5U : fan_code_(state, fans)) << 5);
    frame[7] = (uint8_t)(mode_code_(state, modes) << 5);
    frame[12] = 0x05; /* Power button: the frame carries the full state. */
    frame[13] = sum_bytes_(frame, 13);

    wave_mark_(wave, 3030U);
    wave_space_(wave, 3090U);
    wave_header_(wave, &timing);
    wave_bytes_msb_(wave, &timing, frame, sizeof(frame));
    wave_mark_(wave, timing.bit_mark);
    return ESP_OK;
}

/* Sweep order: the brands most often found in Australian homes first. */
static const ac_protocol_t s_protocols[] = {
    {"daikin", "Daikin", IR_AIRCON_MIN_TEMP, AC_CARRIER_HZ, encode_daikin_},
    {"mitsubishi", "Mitsubishi Elec", IR_AIRCON_MIN_TEMP, AC_CARRIER_HZ, encode_mitsubishi_},
    {"mhi152", "Mitsu Heavy", 17U, AC_CARRIER_HZ, encode_mhi152_},
    {"mhi88", "Mitsu Heavy 2", 17U, AC_CARRIER_HZ, encode_mhi88_},
    {"fujitsu", "Fujitsu", IR_AIRCON_MIN_TEMP, AC_CARRIER_HZ, encode_fujitsu_},
    {"panasonic", "Panasonic", IR_AIRCON_MIN_TEMP, AC_PANASONIC_CARRIER_HZ, encode_panasonic_},
    {"lg", "LG", IR_AIRCON_MIN_TEMP, AC_CARRIER_HZ, encode_lg_},
    {"toshiba", "Toshiba", 17U, AC_CARRIER_HZ, encode_toshiba_},
    {"midea", "Midea/Coolix", 17U, AC_CARRIER_HZ, encode_coolix_},
    {"gree", "Gree", IR_AIRCON_MIN_TEMP, AC_CARRIER_HZ, encode_gree_},
    {"samsung", "Samsung", IR_AIRCON_MIN_TEMP, AC_CARRIER_HZ, encode_samsung_},
    {"haier", "Haier", IR_AIRCON_MIN_TEMP, AC_CARRIER_HZ, encode_haier_},
};

#define AC_PROTOCOL_COUNT (sizeof(s_protocols) / sizeof(s_protocols[0]))

ir_aircon_state_t ir_aircon_safe_state(void)
{
    return (ir_aircon_state_t){
        .power = true, .mode = IR_AIRCON_MODE_COOL, .temp = 24U, .fan = IR_AIRCON_FAN_1};
}

unsigned ir_aircon_protocol_count(void)
{
    return (unsigned)AC_PROTOCOL_COUNT;
}

const char* ir_aircon_protocol_name(unsigned protocol)
{
    return protocol < AC_PROTOCOL_COUNT ? s_protocols[protocol].name : "?";
}

const char* ir_aircon_protocol_id(unsigned protocol)
{
    return protocol < AC_PROTOCOL_COUNT ? s_protocols[protocol].id : "";
}

int ir_aircon_protocol_find(const char* id)
{
    for(unsigned i = 0; id && i < AC_PROTOCOL_COUNT; ++i)
        if(strcmp(id, s_protocols[i].id) == 0) return (int)i;
    return -1;
}

uint8_t ir_aircon_protocol_min_temp(unsigned protocol)
{
    return protocol < AC_PROTOCOL_COUNT ? s_protocols[protocol].min_temp : IR_AIRCON_MIN_TEMP;
}

esp_err_t ir_aircon_build(unsigned protocol, const ir_aircon_state_t* state, ir_raw_signal_t* signal)
{
    if(protocol >= AC_PROTOCOL_COUNT || !state || !signal) return ESP_ERR_INVALID_ARG;
    signal->magic = IR_RAW_MAGIC;
    signal->version = 1U;
    signal->count = 0U;
    signal->carrier_hz = s_protocols[protocol].carrier_hz;
    signal->duty_permille = AC_DUTY_PERMILLE;
    ac_wave_t wave = {.signal = signal};
    const esp_err_t err = s_protocols[protocol].encode(state, &wave);
    if(err != ESP_OK) return err;
    if(wave.overflow || (signal->count % 2U) == 0U) return ESP_ERR_INVALID_SIZE;
    return ir_raw_signal_valid(signal, ir_raw_signal_size(signal)) ? ESP_OK : ESP_ERR_INVALID_SIZE;
}
