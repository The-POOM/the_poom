/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 THE POOM
 *
 * LP-core exit watcher loop. Position-independent: main() copies it to
 * POOM_LPW_LOOP_ADDR and jumps there. Uses registers only (no stack and no
 * data besides the status block), so the rest of LP RAM may be overwritten by
 * the game while it runs.
 */

#include "../poom_lp_exit_watcher_layout.h"

    .section .text.poom_lpw_loop, "ax"
    .global poom_lpw_loop_start
    .global poom_lpw_loop_end

poom_lpw_loop_start:
    li      s0, POOM_LPW_STATUS_ADDR
    li      t0, POOM_LPW_GPIO_IN_REG
    lw      t1, 24(s0)              /* combo_mask   */
    lw      s3, 28(s0)              /* hold_iters   */
    lw      s4, 32(s0)              /* delay_cycles */
    lw      s2, 4(s0)               /* heartbeat    */
    li      s1, 0                   /* held         */
    li      a4, POOM_LPW_STATE_LOOPING
    sw      a4, 16(s0)

1:  lw      a0, 0(t0)               /* read HP GPIO input register */
    sw      a0, 8(s0)
    addi    s2, s2, 1
    sw      s2, 4(s0)
    and     a1, a0, t1              /* buttons are active-low: all pressed => 0 */
    bnez    a1, 2f
    addi    s1, s1, 1
    j       3f
2:  li      s1, 0
3:  sw      s1, 12(s0)
    bgeu    s1, s3, 5f

    csrr    a2, mcycle              /* busy-wait delay_cycles */
4:  csrr    a3, mcycle
    sub     a3, a3, a2
    bltu    a3, s4, 4b
    j       1b

5:  li      a4, POOM_LPW_STATE_FIRED
    sw      a4, 16(s0)
    li      a5, POOM_LPW_LP_WDT_BASE
    li      a6, POOM_LPW_WDT_WKEY
    sw      a6, 0x18(a5)            /* LP_WDT_WPROTECT: unlock      */
    li      a6, POOM_LPW_WDT_STG0_TICKS
    sw      a6, 0x04(a5)            /* LP_WDT_CONFIG1: stage-0 hold */
    li      a6, POOM_LPW_WDT_CONFIG0
    sw      a6, 0x00(a5)            /* LP_WDT_CONFIG0: enable, stage 0 = full chip reset */
6:  j       6b
poom_lpw_loop_end:
