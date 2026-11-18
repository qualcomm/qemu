/*
 * Self-checking Xqccmi ILUT non-trapping load/store test.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define QC_CM_ILUT(index) .short (0x2000 | ((index) << 2))

    .section .text
    .global _start
_start:
    lla t0, ilut
    csrw 0x800, t0

    /* One double entry occupies 8 bytes; DEC is the number of doubles. */
    li t0, 8
    csrw 0x801, t0

    lla a0, input
    lla a1, output
    QC_CM_ILUT(0)

    lw t0, 0(a1)
    lla t1, expected
    lw t1, 0(t1)
    bne t0, t1, fail

    li a0, 0
    li a7, 93
    ecall

fail:
    li a0, 1
    li a7, 93
    ecall

    .balign 64
ilut:
    /* lw t1, 0(a0); sw t1, 0(a1) */
    lw t1, 0(a0)
    sw t1, 0(a1)

    .section .data
    .balign 4
input:
    .word 0x12345678
output:
    .word 0
expected:
    .word 0x12345678
