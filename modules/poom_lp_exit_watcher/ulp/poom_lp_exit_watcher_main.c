// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file poom_lp_exit_watcher_main.c
 * @brief LP-core entry: move the watcher loop to the top of LP RAM and run it
 * there.
 */

#include <stdint.h>

#include "../poom_lp_exit_watcher_layout.h"

extern const uint32_t poom_lpw_loop_start[];
extern const uint32_t poom_lpw_loop_end[];

int main(void)
{
    const uint32_t* src    = poom_lpw_loop_start;
    volatile uint32_t* dst = (volatile uint32_t*)POOM_LPW_LOOP_ADDR;

    POOM_LPW_STATUS->magic = POOM_LPW_MAGIC;
    POOM_LPW_STATUS->state = POOM_LPW_STATE_STARTED;

    while(src < poom_lpw_loop_end)
    {
        *dst++ = *src++;
    }
    __asm__ volatile("fence.i" ::: "memory");

    ((void (*)(void))POOM_LPW_LOOP_ADDR)(); /* never returns */
    return 0;
}
