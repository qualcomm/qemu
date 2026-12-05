/*
 * HMX FP16 matrix multiply and convert, on the SoftFloat path that CPUs
 * before v81 use (v81 has its own, bit-exact one: see hmx_fp.c).
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

int err;

#include "hex_test.h"

#define FP16_ONE    0x3c00
#define FP16_QNAN   0x7e00
#define FP16_INF    0x7c00
#define FP16_NINF   0xfc00

/* 32 one-valued products, a scale of 1.0 */
#define FP16_SUM    0x5000
/* What an Inf or a NaN becomes: see hmx_fp16_fixup() in hmx_helper.c */
#define FP16_MAX    0x7bff
#define FP16_NMAX   0xfbff

#define ACT_SIZE    1024    /* one crouton, as uint16_t */
#define WEI_SIZE    1024    /* 16 vectors of 128 bytes, as uint16_t */
#define OUT_SIZE    1024    /* as uint16_t */

static uint16_t act[ACT_SIZE] __attribute__((aligned(2048)));
static uint16_t wei[WEI_SIZE] __attribute__((aligned(128)));
static uint32_t bias[32] __attribute__((aligned(128)));
static uint16_t out[OUT_SIZE] __attribute__((aligned(2048)));

static void fill(uint16_t act_val, uint16_t wei_val, uint32_t bias_val)
{
    for (int i = 0; i < ACT_SIZE; i++) {
        act[i] = act_val;
    }
    for (int i = 0; i < WEI_SIZE; i++) {
        wei[i] = wei_val;
    }
    for (int i = 0; i < 32; i++) {
        bias[i] = bias_val;
    }
    memset(out, 0xff, sizeof(out));
}

/* Multiply act by wei, into the cleared accumulator */
static void matmul(void)
{
    asm volatile(".word 0xa6e0c013    /* mxclracc.hf */" : : : "memory");
    asm volatile("r8 = %0\n"
                 ".word 0x9208c3ff    /* bias=mxmem(r8) */\n"
                 : : "r"(bias) : "r8", "memory");
    asm volatile("r2 = %0\n"
                 "r3 = #0x7c\n"
                 ".word 0x9202c3e4    /* activation.hf=mxmem(r2,r3) */\n"
                 : : "r"(act) : "r2", "r3", "memory");
    asm volatile("r4 = %0\n"
                 "r5 = #0xffff\n"
                 ".word 0x9204e5ef    /* weight.hf=mxmem(r4,r5) */\n"
                 : : "r"(wei) : "r4", "r5", "memory");
}

/* cvt.hf=acc, and then store the result of the convert */
static void convert_and_store(void)
{
    asm volatile("r9 = #0\n"
                 ".word 0xa6e9da10    /* cvt.hf=acc(r9) */\n"
                 : : : "r9", "memory");
    asm volatile("r6 = %0\n"
                 "r7 = #0\n"
                 ".word 0xa6e6c718    /* mxmem(r6,r7)=cvt */\n"
                 : : "r"(out) : "r6", "r7", "memory");
}

/* All of the results are the same */
static void check_all(uint16_t expect)
{
    for (int i = 0; i < OUT_SIZE; i++) {
        check16(out[i], expect);
    }
}

/*
 * The results of the first spatial position are the even halfwords of the
 * first 64: the rest are those of the other positions, the sum of ones.
 */
static void check_first_position(uint16_t expect)
{
    for (int i = 0; i < OUT_SIZE; i++) {
        check16(out[i], i < 64 && !(i & 1) ? expect : FP16_SUM);
    }
}

static void test_sum_of_ones(void)
{
    fill(FP16_ONE, FP16_ONE, FP16_ONE);
    matmul();
    convert_and_store();
    check_all(FP16_SUM);
}

/*
 * A NaN in an accumulator or in a bias has no rule in SoftFloat for how it
 * propagates: it aborted QEMU.
 */
static void test_nan_activation(void)
{
    fill(FP16_ONE, FP16_ONE, FP16_ONE);
    act[0] = FP16_QNAN;
    matmul();
    convert_and_store();
    check_first_position(FP16_NMAX);
}

static void test_nan_bias(void)
{
    fill(FP16_ONE, FP16_ONE, FP16_QNAN);
    matmul();
    convert_and_store();
    check_all(FP16_NMAX);
}

static void test_inf_times_zero(void)
{
    fill(FP16_INF, 0, FP16_ONE);
    matmul();
    convert_and_store();
    check_all(FP16_NMAX);
}

static void test_inf_minus_inf(void)
{
    fill(FP16_ONE, FP16_ONE, FP16_ONE);
    act[0] = FP16_INF;
    act[2] = FP16_NINF;
    matmul();
    convert_and_store();
    check_first_position(FP16_NMAX);
}

static void test_inf(void)
{
    fill(FP16_INF, FP16_ONE, FP16_ONE);
    matmul();
    convert_and_store();
    check_all(FP16_MAX);
}

/*
 * The legacy instructions that convert the accumulator and store the result
 * at once, as "cvt.hf=acc" followed by "mxmem(Rs,Rt)=cvt" do: they stored
 * nothing.
 */
#define LEGACY_STORE(ENC) \
    asm volatile("r6 = %0\n" \
                 "r7 = #0\n" \
                 ".word " #ENC "\n" \
                 : : "r"(out) : "r6", "r7", "memory")

static void store_after(void)
{
    LEGACY_STORE(0xa6e6e704);   /* mxmem(r6,r7):after.hf=acc */
}

static void store_before(void)
{
    LEGACY_STORE(0xa6e6e700);   /* mxmem(r6,r7):before.hf=acc */
}

static void store_after_retain(void)
{
    LEGACY_STORE(0xa6e6e70c);   /* mxmem(r6,r7):after:retain.hf=acc */
}

static void test_legacy_store(void (*store)(void))
{
    fill(FP16_ONE, FP16_ONE, FP16_ONE);
    matmul();
    store();
    check_all(FP16_SUM);
}

static void test_legacy_store_clears(void)
{
    fill(FP16_ONE, FP16_ONE, FP16_ONE);
    matmul();
    store_after();
    check_all(FP16_SUM);

    /* The accumulator was cleared by the first store */
    memset(out, 0xff, sizeof(out));
    store_after();
    check_all(0);
}

static void test_legacy_store_retain(void)
{
    fill(FP16_ONE, FP16_ONE, FP16_ONE);
    matmul();
    store_after_retain();
    check_all(FP16_SUM);

    /* The accumulator is still there */
    memset(out, 0xff, sizeof(out));
    store_after();
    check_all(FP16_SUM);
}

static void test_legacy_store_nan(void)
{
    fill(FP16_ONE, FP16_ONE, FP16_ONE);
    act[0] = FP16_QNAN;
    matmul();
    store_after();
    check_first_position(FP16_NMAX);
}

int main(void)
{
    test_sum_of_ones();
    test_nan_activation();
    test_nan_bias();
    test_inf_times_zero();
    test_inf_minus_inf();
    test_inf();
    test_legacy_store(store_after);
    test_legacy_store(store_before);
    test_legacy_store_clears();
    test_legacy_store_retain();
    test_legacy_store_nan();
    puts(err ? "FAIL" : "PASS");
    return err ? 1 : 0;
}
