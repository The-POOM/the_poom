// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file ir_aircon.h
 * @brief Stateful air conditioner IR encoders for IR Discovery and Remote Suite.
 *
 * An aircon remote sends its whole state (power, mode, temperature, fan and
 * airflow) in every frame, so a saved aircon remote stores a protocol id
 * instead of captured buttons and builds each frame from the state on the screen.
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

/* Fan: 0 lets the unit decide, 1 is the lowest speed. The highest speed
 * depends on the protocol; see ir_aircon_protocol_fan_levels(). */
#define IR_AIRCON_FAN_AUTO 0U
#define IR_AIRCON_FAN_1 1U
#define IR_AIRCON_FAN_MAX_LEVELS 5U

/* Up/down airflow. Each protocol supports a subset; see ir_aircon_vane_supported(). */
typedef enum
{
    IR_AIRCON_VANE_AUTO = 0, /**< The unit chooses. */
    IR_AIRCON_VANE_SWING,    /**< Vanes sweep up and down. */
    IR_AIRCON_VANE_FIXED,    /**< Vanes stop where they are. */
    IR_AIRCON_VANE_TOP,
    IR_AIRCON_VANE_HIGH,
    IR_AIRCON_VANE_MIDDLE,
    IR_AIRCON_VANE_LOW,
    IR_AIRCON_VANE_BOTTOM,
    IR_AIRCON_VANE_COUNT,
} ir_aircon_vane_t;

/* Left/right airflow. Each protocol supports a subset; see ir_aircon_side_supported(). */
typedef enum
{
    IR_AIRCON_SIDE_AUTO = 0, /**< The unit chooses. */
    IR_AIRCON_SIDE_SWING,    /**< Louvres sweep left and right. */
    IR_AIRCON_SIDE_FIXED,    /**< Louvres stop where they are. */
    IR_AIRCON_SIDE_FAR_LEFT,
    IR_AIRCON_SIDE_LEFT,
    IR_AIRCON_SIDE_MIDDLE,
    IR_AIRCON_SIDE_RIGHT,
    IR_AIRCON_SIDE_FAR_RIGHT,
    IR_AIRCON_SIDE_WIDE,     /**< Spread to both sides. */
    IR_AIRCON_SIDE_3D,       /**< Mitsubishi Heavy 3D AUTO. */
    IR_AIRCON_SIDE_COUNT,
} ir_aircon_side_t;

typedef struct
{
    bool power;
    uint8_t mode; /* ir_aircon_mode_t */
    uint8_t temp; /* Celsius, IR_AIRCON_MIN_TEMP..IR_AIRCON_MAX_TEMP */
    uint8_t fan;  /* IR_AIRCON_FAN_AUTO, or 1..ir_aircon_protocol_fan_levels() */
    uint8_t vane; /* ir_aircon_vane_t; an unsupported value sends the protocol default */
    uint8_t side; /* ir_aircon_side_t; an unsupported value sends the protocol default */
} ir_aircon_state_t;

/** The safe state: on, cool, 24 C, fan 1, airflow left to each protocol's default. */
ir_aircon_state_t ir_aircon_safe_state(void);

/** The safe state with the protocol's default airflow filled in. IR Discovery
 * sends it while sweeping and the remote screen opens with it. */
ir_aircon_state_t ir_aircon_protocol_start_state(unsigned protocol);

/** Number of fixed fan speeds the protocol can send (3 to 5). */
unsigned ir_aircon_protocol_fan_levels(unsigned protocol);

/** True when the protocol can send this up/down airflow setting. */
bool ir_aircon_vane_supported(unsigned protocol, uint8_t vane);

/** True when the protocol can send this left/right airflow setting. */
bool ir_aircon_side_supported(unsigned protocol, uint8_t side);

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
