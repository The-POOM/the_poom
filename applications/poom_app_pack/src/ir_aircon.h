// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file ir_aircon.h
 * @brief Stateful air conditioner IR encoders for IR Discovery and Remote Suite.
 *
 * An aircon remote sends its whole state (power, mode, temperature and fan)
 * in every frame, so a saved aircon remote stores a protocol id instead of
 * captured buttons and builds each frame from the state on the screen.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "ir_raw.h"

#define IR_AIRCON_MIN_TEMP 16U
#define IR_AIRCON_MAX_TEMP 30U
#define IR_AIRCON_ID_SIZE 16U

typedef enum
{
    IR_AIRCON_MODE_COOL = 0,
    IR_AIRCON_MODE_HEAT,
    IR_AIRCON_MODE_DRY,
    IR_AIRCON_MODE_FAN,
    IR_AIRCON_MODE_COUNT,
} ir_aircon_mode_t;

/* Fan levels: 1 is the lowest speed, IR_AIRCON_FAN_AUTO lets the unit decide. */
typedef enum
{
    IR_AIRCON_FAN_AUTO = 0,
    IR_AIRCON_FAN_1,
    IR_AIRCON_FAN_2,
    IR_AIRCON_FAN_3,
    IR_AIRCON_FAN_COUNT,
} ir_aircon_fan_t;

typedef struct
{
    bool power;
    uint8_t mode; /* ir_aircon_mode_t */
    uint8_t temp; /* Celsius, IR_AIRCON_MIN_TEMP..IR_AIRCON_MAX_TEMP */
    uint8_t fan;  /* ir_aircon_fan_t */
} ir_aircon_state_t;

/** The state IR Discovery sends while it sweeps: on, cool, 24 C, fan 1. */
ir_aircon_state_t ir_aircon_safe_state(void);

unsigned ir_aircon_protocol_count(void);

/** Brand shown to the user, for example "Daikin". */
const char* ir_aircon_protocol_name(unsigned protocol);

/** Stable id written to saved remotes, for example "daikin". */
const char* ir_aircon_protocol_id(unsigned protocol);

/** Return the protocol index for a saved id, or -1 when it is unknown. */
int ir_aircon_protocol_find(const char* id);

/** Lowest temperature the protocol can encode (some brands start at 17 C). */
uint8_t ir_aircon_protocol_min_temp(unsigned protocol);

/**
 * Build the complete frame for a state as a RAW signal.
 * @param protocol Protocol index.
 * @param state State to encode; out-of-range values are clamped.
 * @param signal Caller-owned buffer with room for IR_RAW_MAX_TIMINGS timings.
 * @return ESP_OK, or ESP_ERR_INVALID_ARG / ESP_ERR_INVALID_SIZE.
 */
esp_err_t ir_aircon_build(unsigned protocol, const ir_aircon_state_t* state, ir_raw_signal_t* signal);
