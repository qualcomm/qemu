/*
 * Self-checking Xqccmi ILUT test.
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#if __riscv_xlen != 32
# error "This test targets RV32 only."
#endif

#define QC_CM_ILUT(index) .short (0x2000 | ((index) << 2))

    .section .text
    .global _start
_start:
    lla t0, ilut
    ori t0, t0, 63
    csrw 0x800, t0
    csrr t1, 0x800
    lla t2, ilut
    bne t1, t2, fail

    li t0, -1
    csrw 0x801, t0
    csrr t1, 0x801
    li t2, 0x3ff8
    bne t1, t2, fail

    li t0, 64
    csrw 0x801, t0

    /* Entry 0 reads a CSR, forcing a TB exit before its second instruction. */
    QC_CM_ILUT(0)
    li t0, 42
    bne s0, t0, fail

    /* Entry 2 contains a 16-bit instruction and a 48-bit instruction. */
    QC_CM_ILUT(2)
    li t0, 7
    bne s1, t0, fail

    /* Entry 3 is a 16-bit instruction followed by qc.e.orai. */
    QC_CM_ILUT(3)

    /* Entry 4 follows the double-entry region and is 32 bits wide. */
    QC_CM_ILUT(4)
    li t0, 7
    bne s2, t0, fail

    /* A first-slot ECALL must continue with the second payload. */
    li a1, 0
    li a7, 172                 /* getpid */
    QC_CM_ILUT(5)
    li t0, 1
    bne a1, t0, fail
    blez a0, fail

    /* A second-slot ECALL must continue after qc.cm.ilut. */
    li a2, 0
    li a7, 172                 /* getpid */
    QC_CM_ILUT(6)
    li t0, 1
    bne a2, t0, fail
    blez a0, fail

    /* Quadrant-2 compressed stores are not PC-relative branches. */
    li t0, 0x1234
    mv a0, t0
    QC_CM_ILUT(7)
    lw t1, 0(sp)
    bne t1, t0, fail

    li a0, 0
    li a7, 93
    ecall

fail:
    li a0, 1
    li a7, 93
    ecall

    .balign 64
/* Payloads are encoded little-endian: the low halfword runs first, and
 * paired 16-bit payloads occupy adjacent halves of a word. */
ilut:
    /* csrrs x0, qc.itba, x0; addi s0, zero, 42 */
    .4byte 0x80002073
    .4byte 0x02a00413
    /* c.nop; c.nop; c.nop; c.nop */
    .4byte 0x00010001
    .4byte 0x00010001
    /* c.nop; qc.e.li s1, 7 */
    .4byte 0x049f0001
    .4byte 0x00000007
    /* c.nop; qc.e.orai a1, 0 */
    .4byte 0x959f0001
    .4byte 0x00000000
    /* addi s2, zero, 7; c.nop sentinel */
    .4byte 0x00700913
    .4byte 0x00010001
    /* ecall; addi a1, zero, 1 */
    .4byte 0x00000073
    .4byte 0x00100593
    /* addi a2, zero, 1; ecall */
    .4byte 0x00100613
    .4byte 0x00000073
    /* c.swsp a0, 0(sp); c.nop sentinel */
    .4byte 0x0001c02a
    .4byte 0x00010001
