/*
 * Ticker for riscv64 cpu of heterogeneous machine
 *
 * Prints a message on shared UART every second, forever. It doesn't
 * synchronize with aarch64 cpu, so it can run next to any aarch64 image,
 * e.g. a Linux kernel (its output is interleaved with the kernel one).
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "heterogeneous.h"

/* must match hw/arm/heterogeneous.c (this cpu is first hart of ACLINT) */
#define ACLINT_MTIMECMP         0x02004000UL
#define ACLINT_MTIME            0x0200bff8UL
#define ACLINT_TIMEBASE         10000000

#define MIE_MTIE                (1 << 7)

int main(void)
{
    uint64_t next = mmio_read64(ACLINT_MTIME);

    /*
     * Enable timer interrupt in mie only: wfi wakes up on it, but as global
     * interrupts (mstatus.MIE) are disabled, no trap is taken.
     */
    asm volatile("csrs mie, %0" : : "r"((unsigned long)MIE_MTIE));

    for (;;) {
        next += ACLINT_TIMEBASE;
        mmio_write64(ACLINT_MTIMECMP, next);
        while (mmio_read64(ACLINT_MTIME) < next) {
            asm volatile("wfi");
        }
        uart_puts("*** RISCV64 ***\n");
    }
    return 0;
}
