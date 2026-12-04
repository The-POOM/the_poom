// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file poom_lp_exit_watcher_layout.h
 * @brief LP RAM layout shared by the LP-core watcher and the HP-side starter.
 *
 * The watcher must keep running while a game started from `ota_1` owns the HP
 * core. A game built with default settings uses LP RAM as heap: its heap
 * bookkeeping sits at the start of LP RAM and ESP-IDF reserves the last
 * 0x18 bytes. Heap allocations are carved from the low end of a free block,
 * so the top of LP RAM is the last part a game would ever write. The watcher
 * loop and its status block live there, below the IDF-reserved bytes.
 *
 * The base app reserves this window from its own heap (see
 * poom_lp_exit_watcher.c).
 */

#pragma once

#include "sdkconfig.h"

#ifndef __ASSEMBLER__
#include <stdint.h>
#endif

/** Start of the window reserved for the watcher (loop + status). */
#define POOM_LPW_WINDOW_START 0x50003E00u
/** End of the window (exclusive). Must stay below `_rtc_reserved_start`
 * (0x50003FE8 by default). */
#define POOM_LPW_WINDOW_END 0x50003FC0u

/** Where the watcher loop is copied to and runs from. */
#define POOM_LPW_LOOP_ADDR 0x50003E00u
/** Maximum size of the watcher loop. */
#define POOM_LPW_LOOP_MAX 0x00000180u
/** Status/config block shared with the HP side. */
#define POOM_LPW_STATUS_ADDR 0x50003F80u

#define POOM_LPW_MAGIC 0x4C505721u /* "LPW!" */

/* Registers used by the assembly loop (checked against the SoC headers in
 * poom_lp_exit_watcher.c). */
#if defined(CONFIG_IDF_TARGET_ESP32C6)
#define POOM_LPW_GPIO_IN_REG 0x6009103Cu /* GPIO_IN_REG, GPIO 0-31 */
#else
#define POOM_LPW_GPIO_IN_REG 0x60091064u /* GPIO_IN_REG, GPIO 0-31 */
#endif
#define POOM_LPW_LP_WDT_BASE 0x600B1C00u /* LP_WDT_CONFIG0_REG */
#define POOM_LPW_WDT_WKEY    0x50D83AA1u /* LP_WDT_WKEY_VALUE */
/* EN | stage 0 = reset main system and RTC | sys/cpu reset length 3.2 us. */
#define POOM_LPW_WDT_CONFIG0    0xC007E000u
#define POOM_LPW_WDT_STG0_TICKS 200u

/* Watcher states: idle; LP main() ran; loop running from POOM_LPW_LOOP_ADDR;
 * combo held long enough and chip reset requested. */
#define POOM_LPW_STATE_IDLE    0u
#define POOM_LPW_STATE_STARTED 1u
#define POOM_LPW_STATE_LOOPING 2u
#define POOM_LPW_STATE_FIRED   3u

#ifndef __ASSEMBLER__
/** Block at POOM_LPW_STATUS_ADDR. Field offsets are used by
 * poom_lp_exit_watcher_loop.S. */
typedef struct
{
    volatile uint32_t magic;      /* +0  POOM_LPW_MAGIC once LP main() ran   */
    volatile uint32_t heartbeat;  /* +4  incremented every loop iteration    */
    volatile uint32_t gpio_in;    /* +8  last GPIO_IN_REG value seen         */
    volatile uint32_t held;       /* +12 consecutive iterations combo held   */
    volatile uint32_t state;      /* +16 POOM_LPW_STATE_*                    */
    volatile uint32_t reserved;   /* +20                                     */
    volatile uint32_t combo_mask; /* +24 GPIO bits that must all read low    */
    volatile uint32_t hold_iters; /* +28 iterations needed to fire           */
    volatile uint32_t delay_cycles; /* +32 LP cycles between iterations   */
} poom_lpw_status_t;

#define POOM_LPW_STATUS ((poom_lpw_status_t*)POOM_LPW_STATUS_ADDR)
#endif /* __ASSEMBLER__ */
