// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file poom_lp_exit_watcher.c
 * @brief HP-side loader for the LP-core exit watcher.
 */

#include "poom_lp_exit_watcher.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bsp_pong.h"
#include "esp_clk_tree.h"
#include "esp_rom_sys.h"
#include "hal/lpwdt_ll.h"
#include "heap_memory_layout.h"
#include "poom_lp_exit_watcher_layout.h"
#include "soc/gpio_reg.h"
#include "soc/lp_wdt_reg.h"
#include "ulp_lp_core.h"

#define POOM_LPW_TAG "poom_lp_exit_watcher"
#define POOM_LPW_PRINTF_W(fmt, ...)                                       \
    printf("[W] [%s] %s:%d: " fmt "\n", POOM_LPW_TAG, __func__, __LINE__, \
           ##__VA_ARGS__)

/** Loop period of the watcher. */
#define POOM_LPW_PERIOD_MS (10U)
/** RC_FAST nominal frequency, used if calibration is unavailable. */
#define POOM_LPW_RC_FAST_HZ (17500000U)
/** How long to wait for the watcher loop to report in. */
#define POOM_LPW_START_WAIT_US (100000U)

/* The assembly loop hard-codes these; fail the build if the SoC headers
 * disagree. */
_Static_assert(POOM_LPW_GPIO_IN_REG == GPIO_IN_REG, "GPIO_IN_REG changed");
_Static_assert(POOM_LPW_LP_WDT_BASE == LP_WDT_CONFIG0_REG,
               "LP_WDT base changed");
_Static_assert(POOM_LPW_WDT_WKEY == LP_WDT_WKEY_VALUE, "LP_WDT key changed");
_Static_assert(POOM_LPW_WDT_CONFIG0 ==
                   (LP_WDT_WDT_EN |
                    (LP_WDT_STG_SEL_RESET_RTC << LP_WDT_WDT_STG0_S) |
                    (7U << LP_WDT_WDT_SYS_RESET_LENGTH_S) |
                    (7U << LP_WDT_WDT_CPU_RESET_LENGTH_S)),
               "LP_WDT config layout changed");
_Static_assert(POOM_LPW_LOOP_ADDR + POOM_LPW_LOOP_MAX <= POOM_LPW_STATUS_ADDR,
               "loop overlaps status");
_Static_assert(POOM_LPW_STATUS_ADDR + sizeof(poom_lpw_status_t) <=
                   POOM_LPW_WINDOW_END,
               "status outside window");
_Static_assert(CONFIG_ULP_COPROC_RESERVE_MEM <=
                   (POOM_LPW_WINDOW_START - 0x50000000u),
               "ULP image overlaps window");

/* Keep the base app's own heap out of the watcher window. */
SOC_RESERVE_MEMORY_REGION(POOM_LPW_WINDOW_START,
                          POOM_LPW_WINDOW_END,
                          poom_lpw_window);

extern const uint8_t poom_lpw_bin_start[] asm(
    "_binary_poom_lp_exit_watcher_bin_start");
extern const uint8_t poom_lpw_bin_end[] asm(
    "_binary_poom_lp_exit_watcher_bin_end");
extern int _rtc_reserved_start;

static const uint32_t s_combo_pins[] = {POOM_LP_EXIT_WATCHER_COMBO_PINS};

/**
 * @brief Builds the GPIO_IN_REG mask of the combo pins.
 *
 * @return Mask, or 0 if a pin is outside GPIO 0-31.
 */
static uint32_t poom_lpw_combo_mask_(void)
{
    uint32_t mask = 0U;

    for(size_t i = 0; i < (sizeof(s_combo_pins) / sizeof(s_combo_pins[0])); i++)
    {
        if(s_combo_pins[i] >= 32U)
        {
            return 0U;
        }
        mask |= (1UL << s_combo_pins[i]);
    }
    return mask;
}

/**
 * @brief LP-core cycles per loop period, from the calibrated RC_FAST frequency.
 */
static uint32_t poom_lpw_delay_cycles_(void)
{
    uint32_t hz = 0U;

    if((esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_RC_FAST,
                                     ESP_CLK_TREE_SRC_FREQ_PRECISION_EXACT,
                                     &hz) != ESP_OK) ||
       (hz == 0U))
    {
        hz = POOM_LPW_RC_FAST_HZ;
    }
    return (hz / 1000U) * POOM_LPW_PERIOD_MS;
}

bool poom_lp_exit_watcher_fired(void)
{
    return (POOM_LPW_STATUS->magic == POOM_LPW_MAGIC) &&
           (POOM_LPW_STATUS->state == POOM_LPW_STATE_FIRED);
}

void poom_lp_exit_watcher_stop(void)
{
    ulp_lp_core_stop();
    POOM_LPW_STATUS->magic = 0U;
    POOM_LPW_STATUS->state = POOM_LPW_STATE_IDLE;
}

esp_err_t poom_lp_exit_watcher_start(void)
{
    const size_t len      = (size_t)(poom_lpw_bin_end - poom_lpw_bin_start);
    const uint32_t mask   = poom_lpw_combo_mask_();
    ulp_lp_core_cfg_t cfg = {
        .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU,
    };
    esp_err_t err;

    if(((uintptr_t)&_rtc_reserved_start < POOM_LPW_WINDOW_END) || (mask == 0U))
    {
        return ESP_ERR_INVALID_STATE;
    }

    poom_lp_exit_watcher_stop();

    memset((void*)POOM_LPW_STATUS, 0, sizeof(poom_lpw_status_t));
    POOM_LPW_STATUS->combo_mask = mask;
    POOM_LPW_STATUS->hold_iters =
        POOM_LP_EXIT_WATCHER_HOLD_MS / POOM_LPW_PERIOD_MS;
    POOM_LPW_STATUS->delay_cycles = poom_lpw_delay_cycles_();

    err = ulp_lp_core_load_binary(poom_lpw_bin_start, len);
    if(err == ESP_OK)
    {
        err = ulp_lp_core_run(&cfg);
    }
    if(err != ESP_OK)
    {
        POOM_LPW_PRINTF_W("LP core start failed: %s", esp_err_to_name(err));
        return err;
    }

    for(uint32_t waited = 0U; waited < POOM_LPW_START_WAIT_US; waited += 1000U)
    {
        if((POOM_LPW_STATUS->state == POOM_LPW_STATE_LOOPING) &&
           (POOM_LPW_STATUS->heartbeat > 0U))
        {
            return ESP_OK;
        }
        esp_rom_delay_us(1000U);
    }

    POOM_LPW_PRINTF_W("watcher did not start (state %lu)",
                      (unsigned long)POOM_LPW_STATUS->state);
    poom_lp_exit_watcher_stop();
    return ESP_ERR_TIMEOUT;
}
