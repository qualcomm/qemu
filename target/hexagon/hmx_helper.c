/*
 * Hexagon HMX (Matrix eXtensions) Helper Functions
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * TCG helper implementations for HMX coprocessor instructions.
 */

#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include "cpu.h"
#include "macros.h"
#include "exec/helper-proto.h"
#include "accel/tcg/probe.h"
#include "accel/tcg/cpu-ldst.h"
#include "fpu/softfloat.h"
#include "fpu/softfloat-parts.h"
#include "hmx_state.h"
#ifdef __SSE2__
#include <emmintrin.h>
#endif

#ifndef CONFIG_INT128
#error "HMX FXP convert requires 128-bit integer support (CONFIG_INT128)"
#endif

static inline const HmxConfig *hmx_cfg_from_env(CPUHexagonState *env)
{
    return &env_archcpu(env)->hmx_cfg;
}

static inline HexagonVersion hmx_cpu_version(CPUHexagonState *env)
{
    return env_archcpu(env)->cfg.hex_def->hex_version;
}

/*
 * Initialize one FP accumulator array to XFP true-zero.
 *
 * All-zero memory is not the reference XFP true-zero: a true zero has
 * sig=0, status.zero=1, exp=-(1<<(EXP-1)), and the shape fields filled.
 * Every FP accumulator reset site on the XFP path must use this rather
 * than memset(0). The SoftFloat path's accumulators are IEEE binary64
 * bit patterns, for which memset(0) already is zero, so it keeps using
 * plain memset. Only ever called when hmx_cfg->hmx_fp_uses_xfp (currently
 * v81 only, see every call site), so hmx_xfp_zero()'s v81-fixed
 * accumulator shape (int=8 frac=22 exp=9) is always the right one --
 * same reasoning as hmx_fp_mac_cache_zero() below.
 */
static void hmx_fp_acc_zero(const HmxConfig *hmx_cfg, HmxAccFp *acc)
{
    HmxXfp z = hmx_xfp_zero();
    for (int s = 0; s < HMX_SPATIAL_DIM_FP; s++) {
        for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
            acc->xfp_data[s][o] = z;
        }
    }
}

/*
 * Reset the FP MAC product scratch cache (hmx->fp_mac_cache) to
 * XFP true-zero. Called once per rate-8 channel batch. Builds a
 * static zero template once (thread-safe one-time init) and
 * memcpy's it, instead of recomputing hmx_xfp_zero() per cell.
 */
static void hmx_fp_mac_cache_zero(HmxState *hmx)
{
    static HmxXfp template_zero[HMX_NUM_ACC_SETS][HMX_SPATIAL_DIM_FP]
                                    [HMX_OUTPUT_CHANNELS][8];
    static gsize template_filled;

    if (g_once_init_enter(&template_filled)) {
        HmxXfp z = hmx_xfp_zero();
        for (int a = 0; a < HMX_NUM_ACC_SETS; a++) {
            for (int s = 0; s < HMX_SPATIAL_DIM_FP; s++) {
                for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
                    for (int g = 0; g < 8; g++) {
                        template_zero[a][s][o][g] = z;
                    }
                }
            }
        }
        g_once_init_leave(&template_filled, 1);
    }
    memcpy(hmx->fp_mac_cache, template_zero, sizeof(hmx->fp_mac_cache));
}

/*
 * Initialize all FP accumulators and the FP MAC scratch cache of a
 * zeroed HmxState to XFP true-zero. Called from CPU reset (cpu.c),
 * gated on hmx_cfg->hmx_fp_uses_xfp (the SoftFloat path's plain zeroed
 * memory is already correct for it).
 */
void hmx_init_fp_state(const HmxConfig *hmx_cfg, void *hmx_state)
{
    HmxState *hmx = hmx_state;
    for (int a = 0; a < HMX_NUM_ACC_SETS; a++) {
        hmx_fp_acc_zero(hmx_cfg, &hmx->acc[a].fp_primary);
        hmx_fp_acc_zero(hmx_cfg, &hmx->acc[a].fp_secondary);
    }
    hmx_fp_mac_cache_zero(hmx);
}

/*
 * Forward declaration: defined below, alongside the deferred-convert
 * flush helpers, but needed by the FP matmul path further up in the file.
 */
static void hmx_flush_acc_clear(CPUHexagonState *env, HmxState *hmx);

/*
 * Forward declarations: the legacy convert-and-store, HELPER(hmx_cvt_transfer),
 * is before these in the file.
 */
static void hmx_fp_convert_softfloat(CPUHexagonState *env, HmxState *hmx,
                                     int acc_set, int bias_sel, int maxnorm,
                                     int is_bf16_out, int fb_dst,
                                     int fb_limit);
static void hmx_fp_convert_xfp(CPUHexagonState *env, HmxState *hmx,
                               int acc_set, int is_f8,
                               int relu, int bias_sel, int maxnorm,
                               int fp8_odd_sel, int is_bf16_out,
                               int fb_dst, int fb_limit, int fp_rnd);
static inline uint32_t hmx_cvt_combine_feedback(uint16_t hi, uint16_t lo);

/*
 * M8_mxclracc - clear both FXP accumulator sets (primary and secondary).
 */
void HELPER(hmx_clracc)(CPUHexagonState *env)
{
    HmxState *hmx = env->hmx_state;

    memset(&hmx->acc[0].fxp_primary, 0, sizeof(HmxAccFxp));
    memset(&hmx->acc[0].fxp_secondary, 0, sizeof(HmxAccFxp));
    memset(&hmx->acc[1].fxp_primary, 0, sizeof(HmxAccFxp));
    memset(&hmx->acc[1].fxp_secondary, 0, sizeof(HmxAccFxp));
}

/* M8_mxclracc_hf - clear both FP accumulator sets. */
void HELPER(hmx_clracc_hf)(CPUHexagonState *env)
{
    HmxState *hmx = env->hmx_state;
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);

    if (hmx_cfg->hmx_fp_uses_xfp) {
        for (int a = 0; a < HMX_NUM_ACC_SETS; a++) {
            hmx_fp_acc_zero(hmx_cfg, &hmx->acc[a].fp_primary);
            hmx_fp_acc_zero(hmx_cfg, &hmx->acc[a].fp_secondary);
        }
        hmx_fp_mac_cache_zero(hmx);
    } else {
        memset(&hmx->acc[0].fp_primary, 0, sizeof(HmxAccFp));
        memset(&hmx->acc[0].fp_secondary, 0, sizeof(HmxAccFp));
        memset(&hmx->acc[1].fp_primary, 0, sizeof(HmxAccFp));
        memset(&hmx->acc[1].fp_secondary, 0, sizeof(HmxAccFp));
    }
}

/*
 * M8_mxaccshl - shift both FXP accumulator sets' primary and secondary
 * accumulators left by 16 bits. Removed in v79 (see tag_rev_info.c.inc).
 */
void HELPER(hmx_accshl)(CPUHexagonState *env)
{
    HmxState *hmx = env->hmx_state;

    for (int set = 0; set < HMX_NUM_ACC_SETS; set++) {
        HmxAccFxp *acc = &hmx->acc[set].fxp_primary;
        for (int s = 0; s < HMX_SPATIAL_DIM_FXP; s++) {
            for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
                acc->data[s][o] = (int32_t)((uint32_t)acc->data[s][o] << 16);
            }
        }
        acc = &hmx->acc[set].fxp_secondary;
        for (int s = 0; s < HMX_SPATIAL_DIM_FXP; s++) {
            for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
                acc->data[s][o] = (int32_t)((uint32_t)acc->data[s][o] << 16);
            }
        }
    }
}

/*
 * M8_mxmem_bias / M8_mxmem2_bias - load HMX bias registers from memory.
 *
 * Bias set is (rs & 0x3); pre-v75 CPUs only have one bias group, so the
 * set is forced to 0.
 *
 * mxmem (is_mxmem2 == false) transfers only the low 32 bits of each of
 * mx_cols channels, packed contiguously.  mxmem2 additionally transfers
 * the high 32 bits, at a memory offset of HMX_BIAS_HIGH_WORD_OFFSET
 * bytes past the low half -- the HVX vector-length stride between the
 * two halves in the real bias-vector layout, not a function of mx_cols.
 */
void HELPER(hmx_bias_load)(CPUHexagonState *env, uint32_t rs,
                           uint32_t is_mxmem2)
{
    HmxState *hmx = env->hmx_state;
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);
    uintptr_t ra = GETPC();
    uint32_t entry_bytes = is_mxmem2 ? HMX_BIAS_ENTRY_BYTES
                                     : HMX_OUTPUT_WORD_BYTES;
    uint32_t bias_bytes = hmx_cfg->mx_cols * entry_bytes;
    uint32_t align_mask = ~(bias_bytes - 1u);
    uint32_t addr = rs & align_mask;
    uint32_t set = rs & 0x3;

    if (hmx_cpu_version(env) < HEX_VER_V75) {
        set = 0;
    }

    if (is_mxmem2) {
        for (uint32_t i = 0; i < hmx_cfg->mx_cols; i++) {
            uint32_t lo = cpu_ldl_le_data_ra(
                env, addr + i * HMX_OUTPUT_WORD_BYTES, ra);
            uint32_t hi = cpu_ldl_le_data_ra(
                env, addr + HMX_BIAS_HIGH_WORD_OFFSET
                     + i * HMX_OUTPUT_WORD_BYTES, ra);
            hmx->bias_raw[set][i] = ((uint64_t)hi << 32) | lo;
        }
    } else {
        for (uint32_t i = 0; i < hmx_cfg->mx_cols; i++) {
            uint32_t lo = cpu_ldl_le_data_ra(
                env, addr + i * HMX_OUTPUT_WORD_BYTES, ra);
            hmx->bias_raw[set][i] = lo;
        }
    }
}

/*
 * M8_mxmem_st_bias / M8_mxmem2_st_bias - store HMX bias registers to
 * memory. See HELPER(hmx_bias_load) for the addressing/layout rationale.
 */
void HELPER(hmx_bias_store)(CPUHexagonState *env, uint32_t rs,
                            uint32_t is_mxmem2)
{
    HmxState *hmx = env->hmx_state;
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);
    uintptr_t ra = GETPC();
    uint32_t entry_bytes = is_mxmem2 ? HMX_BIAS_ENTRY_BYTES
                                     : HMX_OUTPUT_WORD_BYTES;
    uint32_t bias_bytes = hmx_cfg->mx_cols * entry_bytes;
    uint32_t align_mask = ~(bias_bytes - 1u);
    uint32_t addr = rs & align_mask;
    uint32_t set = rs & 0x3;

    if (hmx_cpu_version(env) < HEX_VER_V75) {
        set = 0;
    }

    if (is_mxmem2) {
        for (uint32_t i = 0; i < hmx_cfg->mx_cols; i++) {
            uint64_t raw = hmx->bias_raw[set][i];
            cpu_stl_le_data_ra(env, addr + i * HMX_OUTPUT_WORD_BYTES,
                               (uint32_t)raw, ra);
            cpu_stl_le_data_ra(env, addr + HMX_BIAS_HIGH_WORD_OFFSET
                                    + i * HMX_OUTPUT_WORD_BYTES,
                               (uint32_t)(raw >> 32), ra);
        }
    } else {
        for (uint32_t i = 0; i < hmx_cfg->mx_cols; i++) {
            uint64_t raw = hmx->bias_raw[set][i];
            cpu_stl_le_data_ra(env, addr + i * HMX_OUTPUT_WORD_BYTES,
                               (uint32_t)raw, ra);
        }
    }
}

/*
 * Compute multi-tap convolution parameters from activation Rs/Rt.
 *
 * Called from HELPER(hmx_act_load) to pre-compute tile masks, filter
 * positions, channel ranges, and tap counts that the subsequent weight
 * multiply instruction (HELPER(hmx_matmul_fxp)) reads back out of
 * HmxState.
 */
static void hmx_compute_act_params(const HmxConfig *hmx_cfg,
                                    HmxState *hmx,
                                    uint32_t rs, uint32_t rt,
                                    int act_fmt, int act_mod, int act_type)
{
    int format_offset = (act_fmt == HMX_ACT_FMT_SM) ? 2 : 0;
    uint32_t ch_mask = (hmx_cfg->mx_cols - 1) << format_offset;
    int is_flt = (act_type == HMX_ACT_HF) || (act_type == HMX_ACT_F8);

    hmx->format_offset = format_offset;
    hmx->dY = rt & ~2047;  /* offset to second activation crouton */

    /*
     * Channel range and group convolution detection.
     *
     * When ch_start > ch_stop (raw), the hardware enters group
     * convolution mode.  The leading-ones count of
     * ((ch_stop-ch_start)^ch_start^ch_stop) determines the group size
     * (32 >> cl1).  The channel indices are then masked to within the
     * group, and the matmul iterates over all groups.
     */
    int raw_start = (rs & ch_mask) >> format_offset;
    int raw_stop = (rt & ch_mask) >> format_offset;

    hmx->group_conv = (raw_start > raw_stop) &&
                      (act_mod != HMX_ACT_NOBLK);

    if (hmx->group_conv) {
        /* Count leading ones on an 8-bit value to determine group size. */
        uint8_t cl1_arg = (uint8_t)(((raw_stop - raw_start) ^
                                      raw_start ^ raw_stop) << 2);
        int cl1 = 0;
        while (cl1_arg & 0x80) {
            cl1++;
            cl1_arg <<= 1;
        }

        hmx->group_size = 32 >> cl1;
        hmx->group_count = 32 / hmx->group_size;

        int grp_mask = 0x1F >> cl1;
        int group_ch_start, group_ch_stop;

        if (hmx->group_count == 16) {
            group_ch_start = (raw_start & ~1) & grp_mask;
            group_ch_stop = (raw_stop | 1) & grp_mask;
        } else if (hmx->group_count <= 8) {
            group_ch_start = (raw_start & ~3) & grp_mask;
            group_ch_stop = (raw_stop | 3) & grp_mask;
        } else {
            group_ch_start = raw_start & grp_mask;
            group_ch_stop = raw_stop & grp_mask;
        }

        hmx->ch_start = group_ch_start;
        hmx->ch_stop = group_ch_stop + 1;  /* exclusive */
    } else {
        hmx->group_size = 32;
        hmx->group_count = 1;
        hmx->ch_start = raw_start & ~3;
        /* exclusive, rounded up to group of 4 */
        hmx->ch_stop = (raw_stop | 3) + 1;
    }

    /* Tile masks from Rt spatial bits */
    hmx->tile_x_mask = hmx_get_spatial_mask(~rt, format_offset);
    hmx->tile_y_mask = hmx_get_spatial_mask(rt, format_offset);

    /*
     * FP mode: clear LSB of tile masks so spatial iteration steps by 2.
     * Each FP16 value occupies 2 crouton bytes (adjacent spatial
     * positions), so the spatial loop must skip odd positions.
     */
    if (is_flt) {
        hmx->tile_x_mask &= ~1;
        hmx->tile_y_mask &= ~1;
    }

    /* Tile increments (lowest set bit of each mask) */
    hmx->tile_x_inc = hmx_get_masked_inc(hmx->tile_x_mask);
    hmx->tile_y_inc = hmx_get_masked_inc(hmx->tile_y_mask);

    /* Filter positions from Rs */
    hmx->fx = rs & hmx->tile_x_mask;
    hmx->fy = rs & hmx->tile_y_mask;

    /* Y-dimension tap parameters (determined by activation block type) */
    hmx->y_start = 0;
    hmx->y_stop = 0;
    hmx->y_dilate = 0;
    hmx->blocks = 1;

    switch (act_mod) {
    case HMX_ACT_BLK:   /* BLOCK: normal multi-tap */
        hmx->y_stop = hmx->fy;
        hmx->y_dilate = 0;
        break;
    case HMX_ACT_NOBLK:  /* DEEP: multi-block mode */
    {
        uint32_t dY = rt & ~2047;
        hmx->blocks = (dY >> 11) + 1;
        hmx->y_stop = 0;
        break;
    }
    case HMX_ACT_BLK_U:  /* ABOVE: taps from fy to end */
        hmx->y_start = hmx->fy;
        hmx->y_stop = hmx->tile_y_mask;
        break;
    case HMX_ACT_BLK_S:  /* SINGLE: one y tap at fy */
        hmx->y_start = hmx->fy;
        hmx->y_stop = hmx->fy;
        break;
    case HMX_ACT_BLK_D:  /* DILATE: with dilation */
        hmx->y_stop = hmx->fy;
        hmx->y_dilate = 1;
        break;
    }

    /*
     * Guard: if ch_start >= ch_stop after processing, no channels to
     * process.  blocks=0.
     */
    if (hmx->ch_start >= hmx->ch_stop && hmx->blocks == 1) {
        hmx->blocks = 0;
    }
}

/*
 * Read len bytes, a multiple of 4, from guest memory at the 4 byte aligned
 * addr in guest memory order.  This is what a loop of 32 bit loads gives,
 * with a page at a time copied when it is RAM, so that this is not the cost
 * of a TLB lookup per word.  The accesses are checked a page at a time and
 * a fault is reported at the first address of the page, as that of the
 * first word of it would be.
 */
static void hmx_ld_bytes(CPUHexagonState *env, uint32_t addr, uint8_t *dst,
                         uint32_t len, uintptr_t ra)
{
    int mmu_idx = cpu_mmu_index(env_cpu(env), false);

    while (len) {
        uint32_t page_left = (1u << TARGET_PAGE_BITS) -
                             (addr & ((1u << TARGET_PAGE_BITS) - 1));
        uint32_t chunk = MIN(len, page_left);
        void *host = probe_read(env, addr, chunk, mmu_idx, ra);

        if (host) {
            memcpy(dst, host, chunk);
        } else {
            for (uint32_t i = 0; i < chunk; i += 4) {
                stl_le_p(dst + i, cpu_ldl_le_data_ra(env, addr + i, ra));
            }
        }
        addr += chunk;
        dst += chunk;
        len -= chunk;
    }
}

/*
 * M8_mxmem*_act_* - load an activation crouton (or two, for multi-tap Y
 * convolution) into HmxState.act_buffer and latch the parameters the
 * subsequent weight-multiply instruction needs.
 *
 * F8 activations are expanded to FP16 in place after loading: a raw bit
 * shift with no exponent rebias (HMX F8 is designed so this is exact),
 * so the matmul's FP path can always read act_buffer as uint16_t[]
 * regardless of whether the source was HF or F8.
 */
void HELPER(hmx_act_load)(CPUHexagonState *env, uint32_t rs, uint32_t rt,
                          uint32_t params)
{
    HmxState *hmx = env->hmx_state;
    int act_type = HMX_UNPACK_ACT_TYPE(params);
    int act_fmt = HMX_UNPACK_ACT_FMT(params);
    uintptr_t ra = GETPC();

    /* 2KB-aligned base address */
    uint32_t base_addr = rs & 0xFFFFF800;

    /* Latch parameters for weight multiply */
    hmx->act_rs = rs;
    hmx->act_rt = rt;
    hmx->act_format = act_fmt;
    hmx->act_type = act_type;

    /* 256 MAC cycles for FP, 512 for FXP. */
    {
        int is_flt_act = (act_type == HMX_ACT_HF) || (act_type == HMX_ACT_F8);
        hmx->mac_cycle_limit = is_flt_act ? 256 : 512;
    }

    /*
     * FP8 odd-byte select: Rs[0] picks the even (0) or odd (1) byte of
     * each 16-bit activation word for F8 expansion.
     */
    hmx->is_f8_odd = (act_type == HMX_ACT_F8) ? (rs & 1) : 0;

    /* Compute multi-tap convolution parameters */
    int act_mod = HMX_UNPACK_ACT_MOD(params);
    hmx_compute_act_params(hmx_cfg_from_env(env), hmx, rs, rt, act_fmt,
                           act_mod, act_type);

    /*
     * Load second activation crouton for multi-tap Y convolution: when
     * (blocks == 1) and the y-tap range isn't degenerate.
     */
    int need_second = (hmx->blocks == 1) &&
        ((hmx->y_stop != hmx->y_start) || (hmx->y_start != 0));

    switch (act_type) {
    case HMX_ACT_UB:
    case HMX_ACT_HF:
        /* Load 2KB crouton using 32-bit word loads. */
        hmx_ld_bytes(env, base_addr, hmx->act_buffer,
                     HMX_ACT_CROUTON_SIZE, ra);
        if (need_second) {
            uint32_t addr2 = base_addr + hmx->dY;
            hmx_ld_bytes(env, addr2, hmx->act_buffer + HMX_ACT_CROUTON_SIZE,
                     HMX_ACT_CROUTON_SIZE, ra);
        }
        break;
    case HMX_ACT_F8:
        hmx_ld_bytes(env, base_addr, hmx->act_buffer,
                     HMX_ACT_CROUTON_SIZE, ra);
        /* Expand F8-to-FP16 in-place at even spatial positions */
        for (int s = HMX_SPATIAL_DIM_FP - 1; s >= 0; s--) {
            int crouton_s = s * 2;
            for (int c = HMX_INPUT_CHANNELS - 1; c >= 0; c--) {
                int off = hmx_act_offset_sm(crouton_s, c);
                uint16_t raw16 = hmx->act_buffer[off] |
                                 (hmx->act_buffer[off + 1] << 8);
                uint8_t f8 = (raw16 >> (hmx->is_f8_odd * 8)) & 0xff;
                uint16_t f16;
                if (f8 == 0x80) {
                    f16 = 0xFE00;
                } else {
                    f16 = ((f8 & 0x80) << 8) | ((f8 & 0x7F) << 7);
                }
                stw_le_p(&hmx->act_buffer[off], f16);
            }
        }
        if (need_second) {
            uint32_t addr2 = base_addr + hmx->dY;
            hmx_ld_bytes(env, addr2, hmx->act_buffer + HMX_ACT_CROUTON_SIZE,
                     HMX_ACT_CROUTON_SIZE, ra);
            for (int s = HMX_SPATIAL_DIM_FP - 1; s >= 0; s--) {
                int crouton_s = s * 2;
                for (int c = HMX_INPUT_CHANNELS - 1; c >= 0; c--) {
                    int off = hmx_act_offset_sm(crouton_s, c);
                    int buf_off = HMX_ACT_CROUTON_SIZE + off;
                    uint16_t raw16 = hmx->act_buffer[buf_off] |
                                     (hmx->act_buffer[buf_off + 1] << 8);
                    uint8_t f8 = (raw16 >> (hmx->is_f8_odd * 8)) & 0xff;
                    uint16_t f16;
                    if (f8 == 0x80) {
                        f16 = 0xFE00;
                    } else {
                        f16 = ((f8 & 0x80) << 8) | ((f8 & 0x7F) << 7);
                    }
                    stw_le_p(&hmx->act_buffer[buf_off], f16);
                }
            }
        }
        break;
    }
}

/*
 * Weight memory layout in VTCM (per 128B vector):
 *
 * Each 128B vector contains 32 output channels x 4 bytes.  Word at
 * offset (och * 4) contains weights for output channel 'och'.  Within
 * each 4-byte word, bytes map to input channels:
 *   byte[0] = input_ch_in_group 0
 *   byte[1] = input_ch_in_group 1
 *   byte[2] = input_ch_in_group 2
 *   byte[3] = input_ch_in_group 3
 *
 * For byte weights: 4 input channels per vector.
 * For nibble weights: 8 input channels per vector (lo/hi nibbles).
 * For crumb weights: 16 input channels per vector (4 crumbs/byte).
 * For bit weights: 32 input channels per vector (8 bits/byte).
 */

/*
 * Bulk-load one weight vector as little-endian int32 words.
 *
 * Zero-fill storage past mx_cols so fixed-size downstream loops consume
 * zero contributions for inactive output channels.
 */
static inline void hmx_preload_weight_vec(const HmxConfig *hmx_cfg,
                                           CPUHexagonState *env,
                                           uint32_t wei_base,
                                           int vec_idx,
                                           uint32_t *wei_words,
                                           uintptr_t ra)
{
    uint32_t base =
        wei_base + vec_idx * (hmx_cfg->mx_cols * HMX_OUTPUT_WORD_BYTES);
    uint8_t bytes[HMX_OUTPUT_CHANNELS * HMX_OUTPUT_WORD_BYTES];

    hmx_ld_bytes(env, base, bytes, hmx_cfg->mx_cols * HMX_OUTPUT_WORD_BYTES,
                 ra);
    for (int i = 0; i < hmx_cfg->mx_cols; i++) {
        wei_words[i] = ldl_le_p(bytes + i * HMX_OUTPUT_WORD_BYTES);
    }
    for (int i = hmx_cfg->mx_cols; i < HMX_OUTPUT_CHANNELS; i++) {
        wei_words[i] = 0;
    }
}

/* Byte: 4 stream indices per vector */
static inline void hmx_extract_weights_byte(
    const uint32_t *wei_words, int sub_idx, int8_t *weights)
{
    int shift = sub_idx * 8;
    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
        weights[o] = (int8_t)((wei_words[o] >> shift) & 0xFF);
    }
}

/*
 * Sign-magnitude: same packing as byte, different interpretation.
 * Positive (bit7=0): result = magnitude.  Negative (bit7=1):
 * result = 0x7F ^ in = ~magnitude = -(magnitude+1), mapping
 * [0x80..0xFF] to [-1..-128] with no negative zero.
 */
static inline void hmx_extract_weights_sm(
    const uint32_t *wei_words, int sub_idx, int8_t *weights)
{
    int shift = sub_idx * 8;
    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
        int8_t v = (int8_t)((wei_words[o] >> shift) & 0xFF);
        weights[o] = (((v >> 7) & 0x7F) ^ v);
    }
}

/*
 * Nibble: 8 stream indices per vector.  Extract 4-bit value and sign
 * extend: values 8-15 become -8..-1.
 */
static inline void hmx_extract_weights_nibble(
    const uint32_t *wei_words, int sub_idx, int8_t *weights)
{
    int byte_in_word = sub_idx % 4;
    int nibble_sel = sub_idx / 4;
    int shift = byte_in_word * 8 + nibble_sel * 4;
    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
        int32_t raw = (wei_words[o] >> shift) & 0xF;
        weights[o] = (int8_t)((int32_t)(raw << 28) >> 28);
    }
}

/*
 * Crumb: 16 stream indices per vector.  Extract 2-bit value and sign
 * extend: {0,1,2,3} -> {0,1,-2,-1}.
 */
static inline void hmx_extract_weights_crumb(
    const uint32_t *wei_words, int sub_idx, int8_t *weights)
{
    int byte_in_word = sub_idx % 4;
    int crumb_sel = sub_idx / 4;
    int shift = byte_in_word * 8 + crumb_sel * 2;
    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
        int32_t raw = (wei_words[o] >> shift) & 0x3;
        weights[o] = (int8_t)((int32_t)(raw << 30) >> 30);
    }
}

/* Signed crumb: lookup table {0,1,2,3} -> {2,1,-2,-1} */
static inline void hmx_extract_weights_signed_crumb(
    const uint32_t *wei_words, int sub_idx, int8_t *weights)
{
    static const int8_t sc_map[4] = { 2, 1, -2, -1 };
    int byte_in_word = sub_idx % 4;
    int crumb_sel = sub_idx / 4;
    int shift = byte_in_word * 8 + crumb_sel * 2;
    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
        weights[o] = sc_map[(wei_words[o] >> shift) & 0x3];
    }
}

/* Bit (unsigned 1-bit): 32 stream indices per vector */
static inline void hmx_extract_weights_bit(
    const uint32_t *wei_words, int sub_idx, int8_t *weights)
{
    int byte_in_word = sub_idx % 4;
    int bit_sel = sub_idx / 4;
    int shift = byte_in_word * 8 + bit_sel;
    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
        weights[o] = (wei_words[o] >> shift) & 0x1;
    }
}

/* Signed bit: {0,1} -> {+1,-1} */
static inline void hmx_extract_weights_signed_bit(
    const uint32_t *wei_words, int sub_idx, int8_t *weights)
{
    int byte_in_word = sub_idx % 4;
    int bit_sel = sub_idx / 4;
    int shift = byte_in_word * 8 + bit_sel;
    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
        weights[o] = ((wei_words[o] >> shift) & 0x1) ? -1 : 1;
    }
}

/*
 * Byte weights are always signed int8_t at every revision: the
 * reference has no v71+ unsigned override for HMX_WEI_B (an earlier
 * QEMU attempt to add one produced all-0xff output for filters with
 * bytes > 0x7f, per the reference's own history).
 */
static inline void hmx_mac32(int32_t *acc_row, const int8_t *weights,
                              int32_t act_x_negate)
{
#ifdef __SSE2__
    /*
     * Sign extend the weights to 16 bits, and take the full 32 bit product
     * of each with the activation from the low and high halves of the
     * 16 bit product.
     */
    const __m128i act = _mm_set1_epi16(act_x_negate);
    const __m128i zero = _mm_setzero_si128();

    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o += 16) {
        __m128i w = _mm_loadu_si128((const __m128i *)(weights + o));
        __m128i sign = _mm_cmpgt_epi8(zero, w);
        __m128i w_lo = _mm_unpacklo_epi8(w, sign);
        __m128i w_hi = _mm_unpackhi_epi8(w, sign);
        __m128i lo_lo = _mm_mullo_epi16(w_lo, act);
        __m128i lo_hi = _mm_mulhi_epi16(w_lo, act);
        __m128i hi_lo = _mm_mullo_epi16(w_hi, act);
        __m128i hi_hi = _mm_mulhi_epi16(w_hi, act);
        __m128i *acc = (__m128i *)(acc_row + o);

        _mm_storeu_si128(acc + 0, _mm_add_epi32(
            _mm_loadu_si128(acc + 0), _mm_unpacklo_epi16(lo_lo, lo_hi)));
        _mm_storeu_si128(acc + 1, _mm_add_epi32(
            _mm_loadu_si128(acc + 1), _mm_unpackhi_epi16(lo_lo, lo_hi)));
        _mm_storeu_si128(acc + 2, _mm_add_epi32(
            _mm_loadu_si128(acc + 2), _mm_unpacklo_epi16(hi_lo, hi_hi)));
        _mm_storeu_si128(acc + 3, _mm_add_epi32(
            _mm_loadu_si128(acc + 3), _mm_unpackhi_epi16(hi_lo, hi_hi)));
    }
#else
    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
        acc_row[o] += act_x_negate * (int32_t)weights[o];
    }
#endif
}

/* Range-limited MAC for group convolution. */
static inline void hmx_mac_group(int32_t *acc_row, const int8_t *weights,
                                  int32_t act_x_negate,
                                  int grp_start, int grp_end)
{
    for (int o = grp_start; o < grp_end; o++) {
        acc_row[o] += act_x_negate * (int32_t)weights[o];
    }
}

/* Weight extraction function pointer type */
typedef void (*hmx_extract_fn)(const uint32_t *, int, int8_t *);

/* Stream indices packed per 128-byte weight vector, indexed by wei_type */
static const int hmx_channels_per_vec[8] = {
    4, 4, 8, 16, 16, 32, 32, 8
};

/* Extraction function dispatch table, indexed by wei_type */
static const hmx_extract_fn hmx_extract_table[8] = {
    hmx_extract_weights_byte,          /* HMX_WEI_B    */
    hmx_extract_weights_sm,            /* HMX_WEI_SM   */
    hmx_extract_weights_nibble,        /* HMX_WEI_N    */
    hmx_extract_weights_crumb,         /* HMX_WEI_C    */
    hmx_extract_weights_signed_crumb,  /* HMX_WEI_SC   */
    hmx_extract_weights_bit,           /* HMX_WEI_B1   */
    hmx_extract_weights_signed_bit,    /* HMX_WEI_SB1  */
    hmx_extract_weights_nibble,        /* HMX_WEI_N_2X */
};

/*
 * Reload activation crouton for a given block index.  Only used when
 * blocks > 1 (deep activation mode with more than one 2KB crouton).
 */
static void hmx_reload_act_crouton(CPUHexagonState *env, HmxState *hmx,
                                   uint32_t base_addr, int crouton_idx,
                                   int act_type, uintptr_t ra)
{
    uint32_t addr = base_addr + crouton_idx * HMX_ACT_CROUTON_SIZE;

    hmx_ld_bytes(env, addr, hmx->act_buffer,
                     HMX_ACT_CROUTON_SIZE, ra);

    if (act_type == HMX_ACT_F8) {
        for (int s = HMX_SPATIAL_DIM_FP - 1; s >= 0; s--) {
            int crouton_s = s * 2;
            for (int c = HMX_INPUT_CHANNELS - 1; c >= 0; c--) {
                int off = hmx_act_offset_sm(crouton_s, c);
                uint16_t raw16 = hmx->act_buffer[off] |
                                 (hmx->act_buffer[off + 1] << 8);
                uint8_t f8 = (raw16 >> (hmx->is_f8_odd * 8)) & 0xff;
                uint16_t f16;

                if (f8 == 0x80) {
                    f16 = 0xFE00;
                } else {
                    f16 = ((f8 & 0x80) << 8) | ((f8 & 0x7F) << 7);
                }
                stw_le_p(&hmx->act_buffer[off], f16);
            }
        }
    }
}

/*
 * Compute per-crouton channel range for deep activation mode.
 *
 *   - First crouton (idx=0): [ch_start, 32)
 *   - Middle croutons:       [0, 32)
 *   - Last crouton (idx=blocks-1): [0, ch_stop)
 */
static void hmx_crouton_ch_range(int crouton_idx, int num_croutons,
                                 int orig_ch_start, int orig_ch_stop,
                                 int *out_start, int *out_stop)
{
    if (num_croutons <= 1) {
        *out_start = orig_ch_start;
        *out_stop = orig_ch_stop;
        return;
    }
    if (crouton_idx == 0) {
        *out_start = orig_ch_start;
        *out_stop = 32;
    } else if (crouton_idx == num_croutons - 1) {
        *out_start = 0;
        *out_stop = orig_ch_stop;
    } else {
        *out_start = 0;
        *out_stop = 32;
    }
}

/*
 * Where the activation for a position in the tile is read from, and which
 * accumulator row it adds to.  They depend on the taps, not on the input
 * channel, so they are worked out once for all of the channels.
 */
typedef struct HmxFxpPos {
    int32_t act_off;    /* Activation offset, before the channel is added. */
    uint8_t spatial;
    uint8_t acc_sel;
} HmxFxpPos;

static int hmx_fxp_positions(
    HmxFxpPos *pos, int y_count, int x_count,
    const int *intra_y_array, const int *intra_x_array,
    int y_tap, int x_tap, int32_t tile_x_mask, int32_t tile_y_mask,
    int drop, int deep, int current_acc, int format_mask)
{
    int n = 0;

    for (int iy = 0; iy < y_count; iy++) {
        int intra_y = intra_y_array[iy];
        int32_t y_ovf = 0;
        int32_t act_y = hmx_inc_with_spatial_mask_ovf(
            y_tap, intra_y, tile_y_mask, &y_ovf);
        act_y = (act_y & 0x7FFFFFFF) + y_ovf * 0x800;

        for (int ix = 0; ix < x_count; ix++) {
            int intra_x = intra_x_array[ix];
            int32_t x_ovf = 0;
            int32_t output_idx = hmx_inc_with_spatial_mask_ovf(
                x_tap, intra_x, tile_x_mask, &x_ovf);
            int acc_sel = x_ovf
                ? (current_acc ^ 1) & 1
                : current_acc & 1;

            output_idx |= intra_y;

            int spatial = ((output_idx >> 5) & ~format_mask)
                        | (output_idx & format_mask);

            if (x_ovf && (drop || deep)) {
                continue;
            }

            if (spatial < 0 || spatial >= HMX_SPATIAL_DIM_FXP) {
                continue;
            }

            pos[n].act_off = act_y + intra_x;
            pos[n].spatial = spatial;
            pos[n].acc_sel = acc_sel;
            n++;
        }
    }
    return n;
}

static void hmx_fxp_spatial_mac(
    HmxState *hmx, const int8_t *weights,
    const HmxFxpPos *pos, int npos, int ch_addr, int negate,
    int grp_count, int out_start, int out_end)
{
    for (int i = 0; i < npos; i++) {
        int32_t act_idx = (pos[i].act_off + ch_addr) & 0xFFF;
        uint8_t act_val = hmx->act_buffer[act_idx];
        HmxAccFxp *acc = &hmx->acc[pos[i].acc_sel].fxp_primary;
        int32_t act_x_neg = (int32_t)act_val * negate;

        if (grp_count > 1) {
            hmx_mac_group(acc->data[pos[i].spatial], weights, act_x_neg,
                          out_start, out_end);
        } else {
            hmx_mac32(acc->data[pos[i].spatial], weights, act_x_neg);
        }
    }
}

/*
 * A weight vector at wei_base + vec_idx * (mx_cols * 4) is valid only
 * while that byte offset stays within the Rt range and the MAC cycle
 * budget.  This baseline has no VTCM device to bound-check against yet
 * (see hw/hexagon/hexagon.h's cfgtable.vtcm_size_kb for where that
 * would come from), so unlike the reference this always treats VTCM as
 * unbounded; a future commit can wire that in if/when it matters.  The
 * N_2X type packs two output channels per word, so it needs one less
 * weight_count.
 */
static int hmx_fxp_max_valid_vec(CPUHexagonState *env, uint32_t rs,
                                 uint32_t rt, int wei_type)
{
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);
    const uint32_t mx_cols = hmx_cfg->mx_cols;
    const uint32_t mx_rows = hmx_cfg->mx_rows;
    const uint32_t last_wgt_mask = mx_cols * HMX_OUTPUT_WORD_BYTES - 1u;

    int cpv = hmx_channels_per_vec[wei_type];
    int output_ch_scale = (wei_type == HMX_WEI_N_2X) ? 2 : 1;
    int weight_count = ctz32((uint32_t)cpv) - 2; /* log2(cpv/4) */
    if (output_ch_scale == 2) {
        weight_count -= 1;
    }
    if (weight_count < 0) {
        weight_count = 0;
    }

    /* Weight decompression buffer limit, as a byte offset. */
    uint64_t limit = (uint64_t)mx_rows * mx_cols;
    limit = limit * mx_cols;
    limit = limit * 9 / 8;
    int wgtc_mode = (rs >> 4) & 1;
    if (wgtc_mode == 0) {
        limit >>= weight_count;
    }

    /* Rt range, rounded up to the end of the vector it lands in. */
    uint64_t max_wgt_off = (uint64_t)rt | last_wgt_mask;

    if (max_wgt_off >= limit) {
        max_wgt_off = limit - 1;
    }

    /* 512 FXP MAC cycles, not applied for compressed weights. */
    uint32_t mac_cycle_limit = 512;
    uint32_t fxp_max_wgt = HMX_FXP_WEIGHTS_PER_WORD * mx_cols;
    uint64_t mac_off =
        ((uint64_t)mac_cycle_limit * fxp_max_wgt) >> weight_count;
    if (mac_off >= 1) {
        mac_off -= 1;
    }
    if (wgtc_mode != 1 && mac_off < max_wgt_off) {
        max_wgt_off = mac_off;
    }

    return (int)(max_wgt_off / (mx_cols * HMX_OUTPUT_WORD_BYTES));
}

/*
 * M8_mxmem_wei_* - load one weight stream and run the FXP matrix
 * multiply against the activation crouton latched by the preceding
 * HELPER(hmx_act_load) call.
 *
 * Loop order: crouton -> y_tap -> deep_blk -> x_tap -> channel ->
 * (preload+extract) -> spatial_y -> spatial_x -> MAC32.  Weights are
 * preloaded once per 128B vector and extracted once per stream index;
 * the same extracted weights are then reused across all spatial
 * positions.
 */
void HELPER(hmx_matmul_fxp)(CPUHexagonState *env, uint32_t rs, uint32_t rt,
                            uint32_t params)
{
    HmxState *hmx = env->hmx_state;
    int wei_type = HMX_UNPACK_WEI_TYPE(params);
    int wei_mod = HMX_UNPACK_MOD(params);
    int current_acc = hmx->current_acc_set;
    uintptr_t ra = GETPC();
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);

    /* Align to one weight vector. */
    uint32_t wei_base = rs & ~(hmx_cfg->mx_cols * HMX_OUTPUT_WORD_BYTES - 1);
    int max_valid_vec = hmx_fxp_max_valid_vec(env, rs, rt, wei_type);
    /* Rs[5] (weight negate) only applies to the FP matmul, not FXP. */
    int negate = 1;

    /* X-dimension tap parameters (determined by the weight modifier). */
    uint32_t x_start = 0;
    uint32_t x_stop = 0;
    int x_dilate = 0;
    int deep = 0;
    int drop = 0;

    switch (wei_mod) {
    case HMX_MOD_NORMAL:
        x_stop = hmx->fx;
        break;
    case HMX_MOD_SINGLE:
        x_start = hmx->fx;
        x_stop = hmx->fx;
        break;
    case HMX_MOD_DR:
        x_stop = hmx->fx;
        drop = 1;
        break;
    case HMX_MOD_DP:
        deep = 1;
        x_stop = 0;
        break;
    case HMX_MOD_ABOVE:
        x_start = hmx->fx;
        x_stop = hmx->tile_x_mask;
        break;
    case HMX_MOD_DI:
        x_stop = hmx->fx;
        x_dilate = 1;
        break;
    }

    int format_offset = hmx->format_offset;
    int32_t tile_x_mask = hmx->tile_x_mask;
    int32_t tile_y_mask = hmx->tile_y_mask;
    int32_t tile_x_mask_msb = tile_x_mask | (1 << 31);
    int32_t tile_y_mask_msb = tile_y_mask | (1 << 31);
    int32_t tile_x_inc = hmx->tile_x_inc;
    int32_t tile_y_inc = hmx->tile_y_inc;
    int format_mask = (1 << format_offset) - 1;

    int x_tap_array[HMX_MAX_TAP_ARRAY];
    int y_tap_array[HMX_MAX_TAP_ARRAY];
    int intra_x_array[HMX_MAX_TAP_ARRAY];
    int intra_y_array[HMX_MAX_TAP_ARRAY];
    HmxFxpPos pos[HMX_MAX_TAP_ARRAY * HMX_MAX_TAP_ARRAY];

    int x_tap_count = hmx_compute_indices(
        x_start, x_stop, tile_x_inc, tile_x_mask_msb,
        x_dilate, x_tap_array, HMX_MAX_TAP_ARRAY);
    int y_tap_count = hmx_compute_indices(
        hmx->y_start, hmx->y_stop, tile_y_inc, tile_y_mask_msb,
        hmx->y_dilate, y_tap_array, HMX_MAX_TAP_ARRAY);
    int x_count = hmx_compute_indices(
        0, 0x7FFFFFFF, tile_x_inc, tile_x_mask_msb,
        0, intra_x_array, HMX_MAX_TAP_ARRAY);
    int y_count = hmx_compute_indices(
        0, 0x7FFFFFFF, tile_y_inc, tile_y_mask_msb,
        0, intra_y_array, HMX_MAX_TAP_ARRAY);

    int ch_start = hmx->ch_start;
    int ch_stop = hmx->ch_stop;

    /*
     * Sub-byte weight types iterate over all 32 input channels
     * regardless of the activation instruction's channel range.
     */
    int cpv = hmx_channels_per_vec[wei_type];
    if (cpv > 4) {
        ch_start = 0;
        ch_stop = 32;
    }

    int wgt_stream_idx = 0;
    hmx_extract_fn extract = hmx_extract_table[wei_type];
    uint32_t wei_words[HMX_OUTPUT_CHANNELS];
    int prev_vec_idx = -1;

    /*
     * Deep mode processes twice the weight kernels: the first set of
     * 32 channels accumulates to primary, the second to secondary.
     */
    int num_deep_blk = deep ? 2 : 1;

    int num_croutons = hmx->blocks;
    uint32_t act_base = hmx->act_rs & 0xFFFFF800;

    for (int crouton_idx = 0; crouton_idx < num_croutons; crouton_idx++) {
        if (num_croutons > 1) {
            hmx_reload_act_crouton(env, hmx, act_base, crouton_idx,
                                   hmx->act_type, ra);
        }

        int crouton_ch_start, crouton_ch_stop;
        hmx_crouton_ch_range(crouton_idx, num_croutons, ch_start, ch_stop,
                             &crouton_ch_start, &crouton_ch_stop);

        for (int ytd = 0; ytd < y_tap_count; ytd++) {
            int y_tap = y_tap_array[ytd];

            for (int deep_blk = 0; deep_blk < num_deep_blk; deep_blk++) {
                for (int xtd = 0; xtd < x_tap_count; xtd++) {
                    int x_tap = x_tap_array[xtd];
                    int npos = hmx_fxp_positions(
                        pos, y_count, x_count, intra_y_array, intra_x_array,
                        y_tap, x_tap, tile_x_mask, tile_y_mask,
                        drop, deep, current_acc, format_mask);

                    for (int ch = crouton_ch_start; ch < crouton_ch_stop;
                         ch++) {
                        /*
                         * One MAC cycle per cpv channels, i.e. per
                         * weight vector consumed.  An exhausted budget
                         * drops the rest of the multiply.
                         */
                        if (((ch - crouton_ch_start) % cpv) == 0) {
                            if (hmx->mac_cycle_limit <= 0) {
                                hmx->mac_cycle_limit = 0;
                                goto mac_budget_exhausted;
                            }
                            hmx->mac_cycle_limit--;
                        }

                        int saved_wgt = wgt_stream_idx;
                        int grp_count = hmx->group_count;
                        int grp_size = hmx->group_size;

                        for (int grp = 0; grp < grp_count; grp++) {
                            wgt_stream_idx = saved_wgt;

                            int ch_in = ch + grp * grp_size;
                            int ch_addr = ch_in << format_offset;
                            int out_start = grp * grp_size;
                            int out_end = out_start + grp_size;

                            int vec_idx = wgt_stream_idx / cpv;
                            if (vec_idx > max_valid_vec) {
                                wgt_stream_idx++;
                                continue;
                            }

                            if (vec_idx != prev_vec_idx) {
                                hmx_preload_weight_vec(
                                    hmx_cfg, env, wei_base, vec_idx,
                                    wei_words, ra);
                                prev_vec_idx = vec_idx;
                            }

                            int8_t weights[HMX_OUTPUT_CHANNELS];
                            int sub_idx = wgt_stream_idx % cpv;
                            extract(wei_words, sub_idx, weights);

                            hmx_fxp_spatial_mac(
                                hmx, weights, pos, npos, ch_addr, negate,
                                grp_count, out_start, out_end);

                            wgt_stream_idx++;
                        }
                    }
                }
                if (deep) {
                    current_acc = (current_acc ^ 1) & 1;
                }
            }
        }
    }
mac_budget_exhausted:
    return;
}

/*
 * HMX's pre-v81 FP path uses QEMU SoftFloat binary64 for its intermediate
 * arithmetic.  This keeps it independent of host floating-point behavior.
 */
static inline float_status hmx_softfloat_status(void)
{
    float_status status = { };

    set_float_rounding_mode(float_round_nearest_even, &status);
    /*
     * With the inexact flag already set, and round to nearest even, SoftFloat
     * does binary64 arithmetic with the host floating point where that
     * gives the same result, which is about ten times faster than its own
     * arithmetic. The flags of this status are not looked at.
     */
    float_raise(float_flag_inexact, &status);
    /*
     * A NaN operand reaches the arithmetic, and SoftFloat has no default
     * rule for how it propagates: it aborts.  Propagate NaNs as the host
     * floating point of the earlier implementation of this path did.
     */
    set_float_2nan_prop_rule(float_2nan_prop_x87, &status);
    set_float_3nan_prop_rule(float_3nan_prop_abc, &status);
    set_float_infzeronan_rule(float_infzeronan_dnan_never, &status);
    set_float_default_nan_pattern(0b11000000, &status);
    return status;
}

/*
 * Convert an FP16 or BF16 value whose significand is extended by
 * extra_width low bits (the HMX bias-register and convert-feedback fields)
 * to SoftFloat binary64.  The extra bits extend the significand, so this
 * cannot be expressed by first converting a plain float16/bfloat16.  Every
 * such value is exactly representable in binary64.
 */
static float64 hmx_ext_fp_to_float64(uint16_t val, uint32_t extra,
                                     unsigned int extra_width, bool is_bf16)
{
    const unsigned int exp_bits = is_bf16 ? 8 : 5;
    const unsigned int frac_bits = (is_bf16 ? 7 : 10) + extra_width;
    const int bias = (1 << (exp_bits - 1)) - 1;
    uint32_t combined = ((uint32_t)val << extra_width) | extra;
    bool sign = extract32(combined, exp_bits + frac_bits, 1);
    uint32_t exp = extract32(combined, frac_bits, exp_bits);
    uint64_t frac = extract32(combined, 0, frac_bits);
    float_status status = { };
    FloatParts64 parts;

    if (exp == MAKE_64BIT_MASK(0, exp_bits)) {
        return make_float64((uint64_t)sign << 63 |
                            UINT64_C(0x7ff0000000000000) |
                            frac << (52 - frac_bits));
    }
    if (exp == 0 && frac == 0) {
        return make_float64((uint64_t)sign << 63);
    }
    if (exp != 0) {
        frac |= UINT64_C(1) << frac_bits;
    } else {
        exp = 1;
    }

    parts = (FloatParts64) {
        .cls = float_class_normal,
        .sign = sign,
        .exp = (int)exp - bias - (int)frac_bits + 63 - clz64(frac),
        .frac = frac << clz64(frac),
    };
    return float64_round_pack_canonical(&parts, &status);
}

/*
 * Extract one weight column set for the SoftFloat FP path: HF (FP16 or
 * BF16, 2 weights per 32-bit word) or F8 (4 per word, expanded to FP16
 * via the same raw-bit-shift F8->FP16 mapping HELPER(hmx_act_load) uses
 * for F8 activations).
 */
static void hmx_fp_extract_weights_softfloat(
    const uint32_t *wei_words, int sub_idx, int wei_type,
    int wei_negate, int is_bf16, float64 *wei_dbl, float_status *status)
{
    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
        uint16_t f16;

        if (wei_type == HMX_WEI_HF) {
            f16 = (wei_words[o] >> (sub_idx * 16)) & 0xFFFF;
        } else {
            static const int f8_byte_order[4] = { 0, 2, 1, 3 };
            int byte_pos = f8_byte_order[sub_idx];
            uint8_t f8 = (wei_words[o] >> (byte_pos * 8)) & 0xFF;

            if (f8 == 0x80) {
                f16 = 0xFE00;
            } else {
                f16 = ((f8 & 0x80) << 8) | ((f8 & 0x7F) << 7);
            }
        }

        if (wei_negate) {
            f16 ^= 0x8000;
        }
        if (is_bf16) {
            wei_dbl[o] = bfloat16_to_float64(f16, status);
        } else {
            wei_dbl[o] = float16_to_float64(make_float16(f16), true, status);
        }
    }
}

/*
 * FP spatial MAC, SoftFloat-accumulator path. Same tap/spatial-mask
 * addressing as hmx_fxp_spatial_mac(), but FP16 activations pack 2
 * bytes per spatial slot (half the density of FXP's 1 byte/slot), so
 * only even raw spatial positions map to a valid fp_spatial cell.
 *
 * chan_insert_zero/parallel_group_size/group_idx implement HMX's
 * rate-8 grouped-convolution column gating: not exercised by anything
 * tested so far (every test uses group_count=1), but ported in full
 * rather than only handling the ungrouped case -- same
 * fidelity-over-simplification reasoning as the FXP MAC path.
 */
static void hmx_fp_spatial_mac_softfloat(
    const HmxConfig *hmx_cfg, HmxState *hmx, const float64 *wei_f64,
    const uint16_t *act_fp,
    int y_count, int x_count,
    const int *intra_y_array, const int *intra_x_array,
    int y_tap, int x_tap,
    int32_t tile_x_mask, int32_t tile_y_mask,
    int ch_addr, int drop, int deep,
    int current_acc, int format_mask,
    int group_idx, int group_size, int out_start, int out_end,
    int input_channel_raw, float_status *status)
{
    /* QDSP6_MX_FP_RATE: fixed at 8 for v75/v79/v81. */
    const int rate = 8;
    int parallel_group_size = hmx_cfg->mx_fp_cols / hmx_cfg->mx_parallel_grps;

    int chan_insert_zero =
        (rate == 8) && (group_size <= 4) &&
        ((input_channel_raw / group_size) != group_idx);

    for (int iy = 0; iy < y_count; iy++) {
        int intra_y = intra_y_array[iy];
        int32_t y_ovf = 0;
        int32_t act_y = hmx_inc_with_spatial_mask_ovf(
            y_tap, intra_y, tile_y_mask, &y_ovf);
        act_y = (act_y & 0x7FFFFFFF) + y_ovf * 0x800;

        for (int ix = 0; ix < x_count; ix++) {
            int intra_x = intra_x_array[ix];
            int32_t x_ovf = 0;
            int32_t output_idx = hmx_inc_with_spatial_mask_ovf(
                x_tap, intra_x, tile_x_mask, &x_ovf);
            int acc_sel = x_ovf
                ? (current_acc ^ 1) & 1
                : current_acc & 1;

            output_idx |= intra_y;

            int spatial = ((output_idx >> 5) & ~format_mask)
                        | (output_idx & format_mask);

            if (x_ovf && (drop || deep)) {
                continue;
            }

            if (spatial & 1) {
                continue;
            }
            int fp_spatial = spatial >> 1;
            if (fp_spatial < 0 || fp_spatial >= HMX_SPATIAL_DIM_FP) {
                continue;
            }

            int32_t act_idx = (act_y + intra_x + ch_addr) & 0xFFF;
            float64 d_act = hmx->is_bf16
                ? bfloat16_to_float64(act_fp[act_idx >> 1], status)
                : float16_to_float64(make_float16(act_fp[act_idx >> 1]),
                                      true, status);

            HmxAccFp *acc = &hmx->acc[acc_sel].fp_primary;

            for (int o = out_start; o < out_end; o++) {
                int mod_col = o & (parallel_group_size - 1);
                float64 w = wei_f64[o];
                if (chan_insert_zero) {
                    w = float64_zero;
                }
                if (parallel_group_size > 8) {
                    if (group_size <= 8 &&
                        mod_col / group_size !=
                            group_idx % (parallel_group_size / group_size)) {
                        w = float64_zero;
                    }
                } else {
                    if (group_size <= 4 &&
                        mod_col / group_size !=
                            group_idx % (parallel_group_size / group_size)) {
                        w = float64_zero;
                    }
                }

                float64 d_prod = float64_mul(d_act, w, status);
                float64 prev = make_float64(acc->data[fp_spatial][o]);

                acc->data[fp_spatial][o] = float64_val(
                    float64_add(prev, d_prod, status));
            }
        }
    }
}

/*
 * M8_mxmem_wei_hf - FP weight load + matrix multiply against the
 * activation latched by the preceding act-load instruction, SoftFloat-
 * accumulator path (hmx_cfg->hmx_fp_uses_xfp is always false for now,
 * see hmx_config.c, so this is the only FP matmul path reachable).
 *
 * Unlike the FXP path, weight-vector validity is a plain Rt-derived
 * bound (no MAC-cycle-budget/decompression-buffer clamp -- the
 * reference doesn't apply hmx_fxp_max_valid_vec()-style limits here).
 */
static void hmx_matmul_fp_softfloat(CPUHexagonState *env, uint32_t rs,
                                    uint32_t rt,
                              uint32_t params)
{
    HmxState *hmx = env->hmx_state;
    float_status status = hmx_softfloat_status();

    hmx_flush_acc_clear(env, hmx);

    int wei_mod = HMX_UNPACK_MOD(params);
    int current_acc = hmx->current_acc_set;
    uintptr_t ra = GETPC();
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);

    int wei_type = HMX_UNPACK_WEI_TYPE(params);

    /* Weight negate: Rs[5] flips sign of all weights. */
    int wei_negate = (rs >> 5) & 1;
    /* FXP and FP use the same mx_cols-sized VTCM weight mapping. */
    uint32_t wei_base = rs & ~(hmx_cfg->mx_cols * HMX_OUTPUT_WORD_BYTES - 1);
    int max_valid_vec = rt / (hmx_cfg->mx_cols * HMX_OUTPUT_WORD_BYTES);

    /* Rs[6] selects BF16 for HF matmul on supported CPUs. */
    hmx->is_bf16 = ((rs >> HMX_MATMUL_RS_BF16_BIT) & 1)
                && (wei_type == HMX_WEI_HF)
                && (hmx_cfg->mx_fp_acc_exp >= HMX_BF16_MIN_ACC_EXP);

    uint32_t x_start = 0;
    uint32_t x_stop = 0;
    int x_dilate = 0;
    int deep = 0;
    int drop = 0;

    switch (wei_mod) {
    case HMX_MOD_NORMAL:
        x_stop = hmx->fx;
        break;
    case HMX_MOD_SINGLE:
        x_start = hmx->fx;
        x_stop = hmx->fx;
        break;
    case HMX_MOD_DR:
        x_stop = hmx->fx;
        drop = 1;
        break;
    case HMX_MOD_DP:
        deep = 1;
        x_stop = 0;
        break;
    case HMX_MOD_ABOVE:
        x_start = hmx->fx;
        x_stop = hmx->tile_x_mask;
        break;
    case HMX_MOD_DI:
        x_stop = hmx->fx;
        x_dilate = 1;
        break;
    }

    int format_offset = hmx->format_offset;
    int32_t tile_x_mask = hmx->tile_x_mask;
    int32_t tile_y_mask = hmx->tile_y_mask;
    int32_t tile_x_mask_msb = tile_x_mask | (1 << 31);
    int32_t tile_y_mask_msb = tile_y_mask | (1 << 31);
    int32_t tile_x_inc = hmx->tile_x_inc;
    int32_t tile_y_inc = hmx->tile_y_inc;
    int format_mask = (1 << format_offset) - 1;

    int x_tap_array[HMX_MAX_TAP_ARRAY];
    int y_tap_array[HMX_MAX_TAP_ARRAY];
    int intra_x_array[HMX_MAX_TAP_ARRAY];
    int intra_y_array[HMX_MAX_TAP_ARRAY];

    int x_tap_count = hmx_compute_indices(
        x_start, x_stop, tile_x_inc, tile_x_mask_msb,
        x_dilate, x_tap_array, HMX_MAX_TAP_ARRAY);
    int y_tap_count = hmx_compute_indices(
        hmx->y_start, hmx->y_stop, tile_y_inc, tile_y_mask_msb,
        hmx->y_dilate, y_tap_array, HMX_MAX_TAP_ARRAY);
    int x_count = hmx_compute_indices(
        0, 0x7FFFFFFF, tile_x_inc, tile_x_mask_msb,
        0, intra_x_array, HMX_MAX_TAP_ARRAY);
    int y_count = hmx_compute_indices(
        0, 0x7FFFFFFF, tile_y_inc, tile_y_mask_msb,
        0, intra_y_array, HMX_MAX_TAP_ARRAY);

    int ch_start = hmx->ch_start;
    int ch_stop = hmx->ch_stop;

    /*
     * FP activations are loaded into act_buffer in raw crouton layout;
     * access as uint16_t via byte_offset >> 1.
     */
    uint16_t *act_fp = (uint16_t *)hmx->act_buffer;

    int wgt_stream_idx = 0;
    /* HF: 2 input channels per 128B vector; F8: 4. */
    const int cpv = (wei_type == HMX_WEI_HF) ? 2 : 4;
    uint32_t wei_words[HMX_OUTPUT_CHANNELS];
    int prev_vec_idx = -1;

    int num_deep_blk = deep ? 2 : 1;
    int num_croutons = hmx->blocks;
    uint32_t act_base = hmx->act_rs & 0xFFFFF800;

    /*
     * QDSP6_MX_FP_RATE is fixed at 8 for v75/v79/v81. A grouped FP
     * matmul instruction's weight vector still spans all mx_fp_cols
     * output columns in VTCM, so every group_idx below reads from the
     * same wei_base/vec_idx sequence; hmx_fp_spatial_mac_softfloat()'s
     * column gating is what makes each group only keep its own
     * contribution.
     */
    const int rate = 8;
    int group_count = hmx->group_count;
    int group_size = hmx->group_size;
    int parallel_group_size = hmx_cfg->mx_fp_cols / hmx_cfg->mx_parallel_grps;
    int input_ch_stride = 1 << format_offset;
    int input_channels = (hmx_cfg->mx_fp_cols << format_offset) / group_count;
    int input_ch_fp_rate_stride = rate * input_ch_stride;

    for (int crouton_idx = 0; crouton_idx < num_croutons; crouton_idx++) {
        if (num_croutons > 1) {
            hmx_reload_act_crouton(env, hmx, act_base, crouton_idx,
                                   hmx->act_type, ra);
        }

        int crouton_ch_start, crouton_ch_stop;
        hmx_crouton_ch_range(crouton_idx, num_croutons, ch_start, ch_stop,
                             &crouton_ch_start, &crouton_ch_stop);

        int input_ch_start = crouton_ch_start << format_offset;
        int input_ch_end = crouton_ch_stop << format_offset;
        if (num_croutons > 1 && crouton_idx != num_croutons - 1) {
            input_ch_end = input_channels;
        }

        int align_mask = 0xfff8 << format_offset;
        input_ch_start &= align_mask;
        input_ch_end = (input_ch_end & 0x1f)
            ? ((input_ch_end + 32) & align_mask)
            : (input_ch_end & align_mask);

        for (int ytd = 0; ytd < y_tap_count; ytd++) {
            int y_tap = y_tap_array[ytd];

            for (int deep_blk = 0; deep_blk < num_deep_blk; deep_blk++) {
                for (int xtd = 0; xtd < x_tap_count; xtd++) {
                    int x_tap = x_tap_array[xtd];

                    for (int input_ch_idx = input_ch_start;
                         input_ch_idx < input_ch_end;
                         input_ch_idx += input_ch_fp_rate_stride) {
                        int saved_wgt_stream_idx = wgt_stream_idx;

                        for (int group_idx = 0; group_idx < group_count;
                             group_idx++) {
                            wgt_stream_idx = saved_wgt_stream_idx;

                            int input_ch_start_group = input_ch_idx +
                                (group_idx << format_offset) * group_size;
                            int input_ch_stop_group;
                            if (group_size > 4) {
                                input_ch_stop_group = input_ch_start_group +
                                    rate * input_ch_stride;
                            } else {
                                input_ch_stop_group =
                                    (group_idx << format_offset) * group_size +
                                    MIN(group_size << format_offset,
                                        input_ch_end);
                            }

                            int out_start = group_idx * group_size;
                            int out_end = out_start + group_size;
                            if (group_size <= parallel_group_size / 2) {
                                out_start =
                                    (group_idx /
                                     (parallel_group_size / group_size)) *
                                    parallel_group_size;
                                out_end = out_start + parallel_group_size;
                            }
                            out_start = MAX(out_start, 0);
                            out_end = MIN(out_end, (int)hmx_cfg->mx_fp_cols);

                            for (int input_ch_idx2 = input_ch_start_group;
                                 input_ch_idx2 < input_ch_stop_group;
                                 input_ch_idx2 += input_ch_stride) {
                                int input_channel_raw =
                                    input_ch_idx2 >> format_offset;
                                int vec_idx = wgt_stream_idx / cpv;

                                if (vec_idx > max_valid_vec) {
                                    goto fp_wgt_advance;
                                }

                                int ch_addr = input_ch_idx2;

                                if (vec_idx != prev_vec_idx) {
                                    hmx_preload_weight_vec(
                                        hmx_cfg, env, wei_base, vec_idx,
                                        wei_words, ra);
                                    prev_vec_idx = vec_idx;
                                }

                                float64 wei_f64[HMX_OUTPUT_CHANNELS];
                                int sub_idx = wgt_stream_idx % cpv;
                                hmx_fp_extract_weights_softfloat(
                                    wei_words, sub_idx, wei_type, wei_negate,
                                    hmx->is_bf16, wei_f64, &status);

                                hmx_fp_spatial_mac_softfloat(
                                    hmx_cfg, hmx, wei_f64, act_fp,
                                    y_count, x_count,
                                    intra_y_array, intra_x_array,
                                    y_tap, x_tap,
                                    tile_x_mask, tile_y_mask,
                                    ch_addr, drop, deep,
                                    current_acc, format_mask,
                                    group_idx, group_size,
                                    out_start, out_end,
                                    input_channel_raw, &status);

fp_wgt_advance:
                                if (group_size > 4 &&
                                    (input_channel_raw -
                                     group_idx * group_size) >=
                                        (input_ch_end >> format_offset)) {
                                    /* no increment */
                                } else {
                                    wgt_stream_idx++;
                                }
                            }
                        }
                    }
                }
                if (deep) {
                    current_acc = (current_acc ^ 1) & 1;
                }
            }
        }
    }
}

/*
 * Extract one weight column set for the XFP path (v81,
 * hmx_cfg->hmx_fp_uses_xfp): HF (2 weights per 32-bit word) or F8 (4 per
 * word, expanded to FP16 via the same raw-bit-shift F8->FP16 mapping
 * HELPER(hmx_act_load) uses for F8 activations). Leaves each result as a
 * raw FP16/BF16 uint16_t (without conversion to SoftFloat binary64)
 * since hmx_fp_spatial_mac_xfp() decodes through hmx_xfp_decode_fp16()/
 * hmx_xfp_decode_bf16() instead -- the bit-exact flat XFP decode, not
 * a host floating-point approximation.
 */
static void hmx_fp_extract_weights_xfp(
    const uint32_t *wei_words, int sub_idx, int wei_type,
    int wei_negate, uint16_t *wei_raw)
{
    for (int o = 0; o < HMX_OUTPUT_CHANNELS; o++) {
        uint16_t f16;
        if (wei_type == HMX_WEI_HF) {
            f16 = (wei_words[o] >> (sub_idx * 16)) & 0xFFFF;
        } else {
            static const int f8_byte_order[4] = { 0, 2, 1, 3 };
            int byte_pos = f8_byte_order[sub_idx];
            uint8_t f8 = (wei_words[o] >> (byte_pos * 8)) & 0xFF;
            if (f8 == 0x80) {
                f16 = 0xFE00;
            } else {
                f16 = ((f8 & 0x80) << 8) | ((f8 & 0x7F) << 7);
            }
        }
        if (wei_negate) {
            f16 ^= 0x8000;
        }
        wei_raw[o] = f16;
    }
}

/*
 * v81 flat XFP MAC. Decodes each gated weight once per call and each
 * activation once per cell (both invariant across the inner loops);
 * the decode is a pure function of its args so this is bit-identical
 * regardless of how many times a given raw value is decoded.
 * is_bf16 selects the decode per site.
 */
static void hmx_fp_spatial_mac_xfp(
    const HmxConfig *hmx_cfg,
    HmxState *hmx, const uint16_t *wei_raw,
    const uint16_t *act_fp,
    int y_count, int x_count,
    const int *intra_y_array, const int *intra_x_array,
    int y_tap, int x_tap,
    int32_t tile_x_mask, int32_t tile_y_mask,
    int ch_addr, int drop, int deep,
    int current_acc, int format_mask,
    int group_idx, int group_size, int out_start, int out_end,
    HexagonXfpUsr mac_usr, int input_channel_raw, int force_zero_wgt,
    int is_bf16)
{
    int rate = hmx_cfg->mx_fp_rate;
    int group_pos = input_channel_raw & (rate - 1);
    int parallel_group_size = hmx_cfg->mx_fp_cols / hmx_cfg->mx_parallel_grps;

    int chan_insert_zero =
        (rate == 8) && (group_size <= 4) &&
        ((input_channel_raw / group_size) != group_idx);

    /*
     * MAC decode/mult forces nan_propagate=1 locally; batch8 uses the
     * caller's mac_usr.
     */
    HexagonXfpUsr mac_usr_mult = mac_usr;
    mac_usr_mult.nan_propagate = 1;

    HmxXfp wei_decoded[HMX_OUTPUT_CHANNELS];
    for (int o = out_start; o < out_end; o++) {
        int mod_col = o & (parallel_group_size - 1);
        uint16_t wgt = wei_raw[o];
        if (chan_insert_zero || force_zero_wgt) {
            wgt = 0;
        }
        if (parallel_group_size > 8) {
            if (group_size <= 8 &&
                mod_col / group_size !=
                    group_idx % (parallel_group_size / group_size)) {
                wgt = 0;
            }
        } else {
            if (group_size <= 4 &&
                mod_col / group_size !=
                    group_idx % (parallel_group_size / group_size)) {
                wgt = 0;
            }
        }
        wei_decoded[o] = is_bf16
            ? hmx_xfp_decode_bf16(mac_usr_mult, wgt)
            : hmx_xfp_decode_fp16(mac_usr_mult, wgt);
    }

    for (int iy = 0; iy < y_count; iy++) {
        int intra_y = intra_y_array[iy];
        int32_t y_ovf = 0;
        int32_t act_y = hmx_inc_with_spatial_mask_ovf(
            y_tap, intra_y, tile_y_mask, &y_ovf);
        act_y = (act_y & 0x7FFFFFFF) + y_ovf * 0x800;

        for (int ix = 0; ix < x_count; ix++) {
            int intra_x = intra_x_array[ix];
            int32_t x_ovf = 0;
            int32_t output_idx = hmx_inc_with_spatial_mask_ovf(
                x_tap, intra_x, tile_x_mask, &x_ovf);
            int acc_sel = x_ovf
                ? (current_acc ^ 1) & 1
                : current_acc & 1;

            output_idx |= intra_y;

            int spatial = ((output_idx >> 5) & ~format_mask)
                        | (output_idx & format_mask);

            if (x_ovf && (drop || deep)) {
                continue;
            }

            if (spatial & 1) {
                continue;
            }
            int fp_spatial = spatial >> 1;
            if (fp_spatial < 0 || fp_spatial >= HMX_SPATIAL_DIM_FP) {
                continue;
            }

            int32_t act_idx = (act_y + intra_x + ch_addr) & 0xFFF;
            uint16_t act = act_fp[act_idx >> 1];
            HmxXfp act_decoded = is_bf16
                ? hmx_xfp_decode_bf16(mac_usr_mult, act)
                : hmx_xfp_decode_fp16(mac_usr_mult, act);

            HmxAccFp *acc = &hmx->acc[acc_sel].fp_primary;

            for (int o = out_start; o < out_end; o++) {
                /*
                 * Grouped/depthwise gates most columns to zero but
                 * still needs a product per rate-8 slot; take the
                 * finite-activation shortcut. Must recheck
                 * act.status.inf: the shortcut is invalid for
                 * Inf/NaN.
                 */
                HmxXfp prod =
                    (wei_decoded[o].status.zero && !act_decoded.status.inf)
                    ? hmx_xfp_mult_zero_weight(act_decoded)
                    : hmx_xfp_mult(mac_usr_mult, act_decoded, wei_decoded[o]);
                /*
                 * Product cache and accumulator are flat-typed: write
                 * directly, no per-product HexagonXfp conversion.
                 */
                hmx->fp_mac_cache[acc_sel][fp_spatial][o][group_pos] = prod;

                if (group_pos == rate - 1) {
                    acc->xfp_data[fp_spatial][o] = hmx_xfp_batch8(
                        hmx_cfg, mac_usr,
                        hmx->fp_mac_cache[acc_sel][fp_spatial][o],
                        acc->xfp_data[fp_spatial][o]);
                }
            }
        }
    }
}

/*
 * M8_mxmem_wei_{hf,f8} - v81 FP weight load + matrix multiply, bit-exact
 * XFP MAC path (hmx_cfg->hmx_fp_uses_xfp). Structurally the same tap/
 * channel/group loop nest as hmx_matmul_fp_softfloat(), but the innermost MAC
 * goes through hmx_fp_spatial_mac_xfp()'s rate-8 product cache +
 * hmx_xfp_batch8() reduce instead of a running SoftFloat sum.
 *
 * The "valid_fp8_batch" handling below is a real hardware quirk, not
 * an approximation: a rate-8 batch that started with a weight vector
 * still in range must keep running (with the out-of-range channels'
 * weight forced to zero) so hmx_xfp_batch8()'s reduction still fires
 * at group_pos==rate-1 -- skipping those channels entirely (as a
 * naive port following hmx_matmul_fp_softfloat()'s simple `goto` pattern
 * would) drops the final reduction for grouped/F8 convolutions whose
 * channel count isn't a multiple of the weight range, leaving that
 * accumulator cell stuck without its rate-8 reduce ever running.
 */
static void hmx_matmul_fp_xfp(CPUHexagonState *env, uint32_t rs, uint32_t rt,
                              uint32_t params)
{
    HmxState *hmx = env->hmx_state;
    int wei_type = HMX_UNPACK_WEI_TYPE(params);
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);

    hmx_flush_acc_clear(env, hmx);

    int wei_mod = HMX_UNPACK_MOD(params);
    int current_acc = hmx->current_acc_set;
    uintptr_t ra = GETPC();

    HexagonXfpUsr mac_usr = {
        .inf_nan_enable = GET_USR_FIELD(USR_FPCOPROC_INFNAN),
        .nan_propagate = GET_USR_FIELD(USR_FPCOPROC_NANPROP),
    };

    int wei_negate = (rs >> 5) & 1;
    uint32_t wei_base = rs & ~(hmx_cfg->mx_cols * HMX_OUTPUT_WORD_BYTES - 1);
    int max_valid_vec = rt / (hmx_cfg->mx_cols * HMX_OUTPUT_WORD_BYTES);

    hmx->is_bf16 = ((rs >> HMX_MATMUL_RS_BF16_BIT) & 1)
                && (wei_type == HMX_WEI_HF)
                && (hmx_cfg->mx_fp_acc_exp >= HMX_BF16_MIN_ACC_EXP);

    uint32_t x_start = 0;
    uint32_t x_stop = 0;
    int x_dilate = 0;
    int deep = 0;
    int drop = 0;

    switch (wei_mod) {
    case HMX_MOD_NORMAL:
        x_stop = hmx->fx;
        break;
    case HMX_MOD_SINGLE:
        x_start = hmx->fx;
        x_stop = hmx->fx;
        break;
    case HMX_MOD_DR:
        x_stop = hmx->fx;
        drop = 1;
        break;
    case HMX_MOD_DP:
        deep = 1;
        x_stop = 0;
        break;
    case HMX_MOD_ABOVE:
        x_start = hmx->fx;
        x_stop = hmx->tile_x_mask;
        break;
    case HMX_MOD_DI:
        x_stop = hmx->fx;
        x_dilate = 1;
        break;
    }

    int format_offset = hmx->format_offset;
    int32_t tile_x_mask = hmx->tile_x_mask;
    int32_t tile_y_mask = hmx->tile_y_mask;
    int32_t tile_x_mask_msb = tile_x_mask | (1 << 31);
    int32_t tile_y_mask_msb = tile_y_mask | (1 << 31);
    int32_t tile_x_inc = hmx->tile_x_inc;
    int32_t tile_y_inc = hmx->tile_y_inc;
    int format_mask = (1 << format_offset) - 1;

    int x_tap_array[HMX_MAX_TAP_ARRAY];
    int y_tap_array[HMX_MAX_TAP_ARRAY];
    int intra_x_array[HMX_MAX_TAP_ARRAY];
    int intra_y_array[HMX_MAX_TAP_ARRAY];

    int x_tap_count = hmx_compute_indices(
        x_start, x_stop, tile_x_inc, tile_x_mask_msb,
        x_dilate, x_tap_array, HMX_MAX_TAP_ARRAY);
    int y_tap_count = hmx_compute_indices(
        hmx->y_start, hmx->y_stop, tile_y_inc, tile_y_mask_msb,
        hmx->y_dilate, y_tap_array, HMX_MAX_TAP_ARRAY);
    int x_count = hmx_compute_indices(
        0, 0x7FFFFFFF, tile_x_inc, tile_x_mask_msb,
        0, intra_x_array, HMX_MAX_TAP_ARRAY);
    int y_count = hmx_compute_indices(
        0, 0x7FFFFFFF, tile_y_inc, tile_y_mask_msb,
        0, intra_y_array, HMX_MAX_TAP_ARRAY);

    int ch_start = hmx->ch_start;
    int ch_stop = hmx->ch_stop;

    uint16_t *act_fp = (uint16_t *)hmx->act_buffer;

    int wgt_stream_idx = 0;
    /*
     * Rate-8 batch-start weight-vector index. Latched at the first
     * channel of each rate-8 batch; used to decide whether
     * out-of-range channels within a started batch still emit a
     * zero-weight MAC -- see this function's doc comment.
     */
    int fp8_batch_start_vec = 0;
    int cpv = (wei_type == HMX_WEI_HF) ? 2 : 4;
    uint32_t wei_words[HMX_OUTPUT_CHANNELS];
    int prev_vec_idx = -1;

    int num_deep_blk = deep ? 2 : 1;
    int num_croutons = hmx->blocks;
    uint32_t act_base = hmx->act_rs & 0xFFFFF800;

    int group_count = hmx->group_count;
    int group_size = hmx->group_size;
    int parallel_group_size = hmx_cfg->mx_fp_cols / hmx_cfg->mx_parallel_grps;
    int input_ch_stride = 1 << format_offset;
    int input_channels = (hmx_cfg->mx_fp_cols << format_offset) / group_count;

    /*
     * FP rate-8 input-channel batch stride. For mx_fp_rate==8 (every
     * v75/v79/v81 config -- see hmx_config.c) the outer channel loop
     * advances a whole rate-8 batch at a time.
     */
    int input_ch_fp_rate_stride = 4 * input_ch_stride;
    if (hmx_cfg->mx_fp_rate == 2 && group_size <= parallel_group_size / 2) {
        input_ch_fp_rate_stride = hmx_cfg->mx_fp_rate * input_ch_stride;
    } else if (hmx_cfg->mx_fp_rate == 8) {
        input_ch_fp_rate_stride = hmx_cfg->mx_fp_rate * input_ch_stride;
    }

    for (int crouton_idx = 0; crouton_idx < num_croutons; crouton_idx++) {
        if (num_croutons > 1) {
            hmx_reload_act_crouton(env, hmx, act_base, crouton_idx,
                                   hmx->act_type, ra);
        }

        int crouton_ch_start, crouton_ch_stop;
        hmx_crouton_ch_range(crouton_idx, num_croutons, ch_start, ch_stop,
                             &crouton_ch_start, &crouton_ch_stop);

        int input_ch_start = crouton_ch_start << format_offset;
        int input_ch_end = crouton_ch_stop << format_offset;
        if (num_croutons > 1 && crouton_idx != num_croutons - 1) {
            input_ch_end = input_channels;
        }

        if (hmx_cfg->mx_fp_rate == 8) {
            int align_mask = 0xfff8 << format_offset;
            input_ch_start &= align_mask;
            input_ch_end = (input_ch_end & 0x1f)
                ? ((input_ch_end + 32) & align_mask)
                : (input_ch_end & align_mask);
        }

        for (int ytd = 0; ytd < y_tap_count; ytd++) {
            int y_tap = y_tap_array[ytd];

            for (int deep_blk = 0; deep_blk < num_deep_blk; deep_blk++) {
                for (int xtd = 0; xtd < x_tap_count; xtd++) {
                    int x_tap = x_tap_array[xtd];

                    for (int input_ch_idx = input_ch_start;
                         input_ch_idx < input_ch_end;
                         input_ch_idx += input_ch_fp_rate_stride) {
                        int saved_wgt_stream_idx = wgt_stream_idx;

                        /*
                         * Start of a new raw rate-8 channel batch:
                         * re-zero the FP MAC product scratch to XFP
                         * true-zero so channels skipped (e.g.
                         * weight-vector out of range) contribute a
                         * true-zero product to the reduction.
                         */
                        hmx_fp_mac_cache_zero(hmx);

                        for (int group_idx = 0; group_idx < group_count;
                             group_idx++) {
                            wgt_stream_idx = saved_wgt_stream_idx;

                            int input_ch_start_group = input_ch_idx +
                                (group_idx << format_offset) * group_size;
                            int input_ch_stop_group =
                                input_ch_start_group + 4 * input_ch_stride;
                            if (hmx_cfg->mx_fp_rate == 2 &&
                                group_size <= parallel_group_size / 2) {
                                input_ch_stop_group = input_ch_start_group +
                                    hmx_cfg->mx_fp_rate * input_ch_stride;
                            } else if (hmx_cfg->mx_fp_rate == 8 &&
                                       group_size > 4) {
                                input_ch_stop_group = input_ch_start_group +
                                    hmx_cfg->mx_fp_rate * input_ch_stride;
                            } else if (hmx_cfg->mx_fp_rate == 8 &&
                                       group_size <= 4) {
                                input_ch_stop_group =
                                    (group_idx << format_offset) * group_size +
                                    MIN(group_size << format_offset,
                                        input_ch_end);
                            }
                            if (group_size < 4) {
                                input_ch_stop_group =
                                    (group_idx << format_offset) * group_size +
                                    MIN(group_size << format_offset,
                                        input_ch_end);
                            }

                            int out_start = group_idx * group_size;
                            int out_end = out_start + group_size;
                            if (group_size <= parallel_group_size / 2) {
                                out_start =
                                    (group_idx /
                                     (parallel_group_size / group_size)) *
                                    parallel_group_size;
                                out_end = out_start + parallel_group_size;
                            }
                            out_start = MAX(out_start, 0);
                            out_end = MIN(out_end, (int)hmx_cfg->mx_fp_cols);

                            uint32_t fp8_ch_stop =
                                input_ch_end >> format_offset;

                            for (int input_ch_idx2 = input_ch_start_group;
                                 input_ch_idx2 < input_ch_stop_group;
                                 input_ch_idx2 += input_ch_stride) {
                                int input_channel_raw =
                                    input_ch_idx2 >> format_offset;
                                int vec_idx = wgt_stream_idx / cpv;

                                /*
                                 * See this function's doc comment:
                                 * valid = this weight vector is within
                                 * the loaded range; valid_fp8_batch =
                                 * the vector at the START of this
                                 * rate-8 batch was in range.
                                 */
                                if ((input_channel_raw &
                                     (hmx_cfg->mx_fp_rate - 1)) == 0) {
                                    fp8_batch_start_vec = vec_idx;
                                }
                                int valid = (vec_idx <= max_valid_vec);
                                int valid_fp8_batch =
                                    (fp8_batch_start_vec <= max_valid_vec);
                                int force_zero_wgt = 0;
                                if (!valid) {
                                    if (!valid_fp8_batch) {
                                        goto fp_wgt_advance;
                                    }
                                    force_zero_wgt = 1;
                                }

                                int ch_addr = input_ch_idx2;

                                if (!force_zero_wgt &&
                                    vec_idx != prev_vec_idx) {
                                    hmx_preload_weight_vec(
                                        hmx_cfg, env, wei_base, vec_idx,
                                        wei_words, ra);
                                    prev_vec_idx = vec_idx;
                                }

                                uint16_t wei_raw[HMX_OUTPUT_CHANNELS];
                                if (force_zero_wgt) {
                                    memset(wei_raw, 0, sizeof(wei_raw));
                                } else {
                                    int sub_idx = wgt_stream_idx % cpv;
                                    hmx_fp_extract_weights_xfp(
                                        wei_words, sub_idx, wei_type,
                                        wei_negate, wei_raw);
                                }

                                hmx_fp_spatial_mac_xfp(
                                    hmx_cfg, hmx, wei_raw, act_fp,
                                    y_count, x_count,
                                    intra_y_array, intra_x_array,
                                    y_tap, x_tap,
                                    tile_x_mask, tile_y_mask,
                                    ch_addr, drop, deep,
                                    current_acc, format_mask,
                                    group_idx, group_size,
                                    out_start, out_end,
                                    mac_usr, input_channel_raw,
                                    force_zero_wgt, hmx->is_bf16);

fp_wgt_advance:
                                if (hmx_cfg->mx_fp_rate == 8 &&
                                    group_size > 4 &&
                                    (input_channel_raw -
                                     group_idx * group_size) >=
                                        (int)fp8_ch_stop) {
                                    /* no increment */
                                } else {
                                    wgt_stream_idx++;
                                }
                            }
                        }
                    }
                }
                if (deep) {
                    current_acc = (current_acc ^ 1) & 1;
                }
            }
        }
    }
}

/*
 * M8_mxmem_wei_{hf,f8} dispatcher: dispatch by CPU revision
 * (hmx_config.c's hmx_fp_uses_xfp). v75/v79 use hmx_matmul_fp_softfloat()
 * (SoftFloat); v81 uses the bit-exact XFP path,
 * hmx_matmul_fp_xfp().
 */
void HELPER(hmx_matmul_fp)(CPUHexagonState *env, uint32_t rs, uint32_t rt,
                           uint32_t params)
{
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);

    if (hmx_cfg->hmx_fp_uses_xfp) {
        hmx_matmul_fp_xfp(env, rs, rt, params);
    } else {
        hmx_matmul_fp_softfloat(env, rs, rt, params);
    }
}

/*
 * FXP accumulator convert math (hmx_acc_shift/rectify/scale/bias,
 * hmx_sat_to_max, hmx_u8_cvt): bit-exact rounding/rectify/saturation
 * pipeline reverse-engineered from real hardware, not derivable from
 * first principles -- ported as literally as possible rather than
 * simplified, since there is no independent way to re-derive it.
 */
static inline int64_t hmx_acc_shift(int64_t acc_biased, int32_t exp,
                                    int32_t sat, int32_t frac_bits,
                                    int32_t int_bits)
{
    int32_t shift_acc = 32 - frac_bits;
    int64_t acc_shifted = acc_biased << exp;
    int64_t mask = ((int64_t)((1ULL << (frac_bits + int_bits)) - 1))
                   << shift_acc;
    if (sat) {
        mask |= ((int64_t)((1ULL << 32) - 1)) << 32;
    }
    acc_shifted &= mask;
    return acc_shifted;
}

static inline int64_t hmx_acc_rectify(int64_t acc_shifted, int16_t zeroing,
                                      int16_t legacy, int64_t acc_biased,
                                      uint16_t element_size,
                                      int16_t disable_jam)
{
    int64_t acc_rectified = 0;
    int64_t summarize_output = 0;
    int64_t sign_bit = 0;
    uint16_t frac_bits = element_size * 12;
    int64_t summarization_bits = acc_shifted & 0xFFFFFFFE00000000LL;

    if (acc_biased < 0) {
        sign_bit = 0x400000000LL;
    }
    if (sign_bit) {
        if (summarization_bits == (int64_t)0xFFFFFFFE00000000LL) {
            summarize_output = 0x200000000LL;
        }
    } else {
        if (summarization_bits) {
            summarize_output = 0x200000000LL;
        }
    }

    int64_t maskbits = ((1LL << (frac_bits + 1)) - 1) << (32 - frac_bits);
    acc_shifted &= maskbits;
    acc_shifted |= summarize_output;
    acc_shifted |= sign_bit;

    if (!legacy && !disable_jam && acc_shifted) {
        acc_shifted |= 1LL << (31 - frac_bits);
    }

    if (((zeroing >= 4) || ((zeroing == 3) && sign_bit))
        && !((zeroing == 7) && sign_bit)) {
        acc_shifted &= (0x000000FFFFF00000LL | maskbits);
    }

    acc_shifted = (acc_shifted << 29) >> 29 >> (31 - frac_bits);

    switch (zeroing) {
    case 1:
        acc_rectified = (acc_shifted > 0) ? 0 : acc_shifted;
        break;
    case 2:
        acc_rectified = (acc_shifted < 0) ? 0 : acc_shifted;
        break;
    case 3:
        if (acc_shifted != 0) {
            acc_rectified = (acc_shifted >= 0) ? acc_shifted
                                               : -acc_shifted - 1;
        }
        break;
    case 4:
        if (acc_biased != 0) {
            acc_rectified = -acc_shifted - 1;
        }
        break;
    case 5:
        acc_rectified = (acc_biased >= 0) ? 0 : -acc_shifted - 1;
        break;
    case 6:
        acc_rectified = (acc_biased <= 0) ? 0 : -acc_shifted - 1;
        break;
    case 7:
        if (acc_biased != 0) {
            acc_rectified = (acc_shifted >= 0) ? -acc_shifted - 1
                                               : acc_shifted;
        }
        break;
    default:
        acc_rectified = acc_shifted;
        break;
    }

    acc_rectified = acc_rectified << (31 - frac_bits);
    return acc_rectified;
}

static inline __int128_t hmx_acc_scale(int64_t acc_rectified,
                                       int64_t scale_cvt)
{
    return (__int128_t)scale_cvt * acc_rectified;
}

static inline int64_t hmx_acc_bias(__int128_t acc_scaled,
                                   int32_t element_size,
                                   uint32_t rnd_bit, int32_t frac_bits)
{
    int64_t ulp_bit = 64 - 8 * element_size - 3 - 1;
    /* Zero-extend the ULP (original code cleared .hi after sign-extend) */
    __int128_t ulp = (__int128_t)(uint64_t)((int64_t)rnd_bit << ulp_bit);
    acc_scaled = acc_scaled + acc_scaled;
    __int128_t acc_rnd = acc_scaled + ulp;
    ulp_bit += 3;
    int convert_width = 12;
    return (int64_t)(acc_rnd >>
        (ulp_bit + 1 - ((convert_width - 8) * element_size)));
}

static inline uint32_t hmx_sat_to_max(int64_t in, int32_t element_size,
                                      int32_t sat)
{
    int convert_width = 12;
    int64_t max_element = (1LL << (element_size * convert_width)) - 1;
    uint32_t out;
    if (sat) {
        if (in < 0) {
            out = 0;
        } else if (in > max_element) {
            out = (uint32_t)max_element;
        } else {
            out = (uint32_t)(in & max_element);
        }
    } else {
        out = (uint32_t)(in & max_element);
    }
    return out;
}

/*
 * hmx_u8_cvt: byte convert.
 *
 *   acc      - 32-bit accumulator value (sign-extended to 64-bit)
 *   bias32   - input bias (signed 32-bit, from bias register [63:32])
 *   exp      - exponent/shift amount (5-bit, [14:10])
 *   zeroing  - shape function selector (3-bit)
 *   sig      - scale value (unsigned 12-bit)
 *   out_bias - output bias (unsigned 12-bit)
 *   sat      - saturation enable (1=clamp to [0,max], 0=mask)
 *   legacy   - 1 for the legacy combined convert+store instructions
 */
static uint32_t hmx_u8_cvt(int64_t acc, int32_t bias32, int16_t exp,
                           int16_t zeroing, int16_t sig, uint16_t out_bias,
                           int32_t sat, int16_t legacy)
{
    const int32_t element_size = 1;
    const int32_t frac_bits = 12;
    int64_t acc_biased = acc + (int64_t)bias32;

    int32_t int_bits = 32;
    int64_t acc_shifted = hmx_acc_shift(acc_biased, exp, sat,
                                        frac_bits, int_bits);

    int64_t acc_rectified = hmx_acc_rectify(acc_shifted, zeroing, legacy,
                                            acc_biased, element_size, 0);

    int64_t scale_cvt = ((int64_t)sig) << 20;
    __int128_t acc_scaled = hmx_acc_scale(acc_rectified, scale_cvt);
    int64_t acc_final = hmx_acc_bias(acc_scaled, element_size,
                                     out_bias, frac_bits);

    return hmx_sat_to_max(acc_final, element_size, sat);
}

/*
 * hmx_acc_rnd: rounding-only variant of hmx_acc_bias(), used where the
 * convert has no output-bias field to add (e.g. UH 2x1's feedback-off
 * path, which uses rnd_bit instead).
 */
static inline int64_t hmx_acc_rnd(__int128_t acc_scaled,
                                  int32_t element_size,
                                  int32_t rnd_bit, int32_t frac_bits)
{
    int convert_width = 12;
    int64_t ulp_bit = 64 - 8 * element_size - 1;
    __int128_t ulp = (__int128_t)((int64_t)rnd_bit << ulp_bit);

    (void)frac_bits;
    acc_scaled = acc_scaled + acc_scaled;
    __int128_t acc_rnd = acc_scaled + ulp;
    return (int64_t)(acc_rnd >>
        ((ulp_bit + 1) - ((convert_width - 8) * element_size)));
}

/*
 * Split a 20-bit UH result into lo/hi 16-bit CVT buffer entries.
 * lo = result[11:0] (12 bits); hi = result[19:8] aligned to bits
 * [11:4] (12 bits, lower 4 zeroed).
 */
static inline uint16_t hmx_cvt_out_lo(uint32_t result)
{
    return (uint16_t)(result & 0xFFF);
}

static inline uint16_t hmx_cvt_out_hi(uint32_t result)
{
    return (uint16_t)((result >> 8) & 0xFF0);
}

/*
 * hmx_u16_cvt: unsigned halfword 16x8 (2x1) convert. Combines two
 * adjacent spatial accumulators into a wider-precision value. Uses
 * rounding (not output bias) per the reference.
 */
static uint32_t hmx_u16_cvt(int64_t acc_hl, int64_t acc_ll,
                            int32_t bias32, int16_t exp,
                            int16_t zeroing, uint32_t sig,
                            uint16_t rnd_bit, int32_t sat,
                            int16_t legacy, int16_t has_feedback,
                            int16_t has_extra_acc_bits)
{
    const int32_t element_size = 2;
    const int32_t frac_bits = 24;

    int64_t acc_combined = acc_hl + (acc_ll >> 8);
    int64_t acc_biased = acc_combined + (int64_t)bias32;

    /*
     * extra_8bit_acc (Rs[5]): the 8 LSBs dropped by (acc_ll >> 8) are
     * reintroduced as extra precision below the binary point; the
     * conversion only takes effect for exp > 8, otherwise the extra
     * bits are truncated by the shift, so acc_biased_for_shift stays
     * at the un-extended value. acc_biased (extended) still feeds
     * rectify's sign/zero detection.
     */
    int64_t acc_biased_for_shift = acc_biased;
    if (has_extra_acc_bits) {
        uint32_t extra_8bits = (uint32_t)(acc_ll & 0xFF);
        acc_biased = (acc_biased << 8) | extra_8bits;
        if (exp > 8) {
            acc_biased_for_shift = acc_biased;
            exp -= 8;
        }
    }

    int64_t acc_shifted = hmx_acc_shift(acc_biased_for_shift, exp, sat,
                                        frac_bits, 32);
    int64_t acc_rectified = hmx_acc_rectify(acc_shifted, zeroing, legacy,
                                            acc_biased, element_size, 0);

    int64_t scale_cvt = ((int64_t)sig) << 12;
    __int128_t acc_scaled = hmx_acc_scale(acc_rectified, scale_cvt);
    int64_t acc_final;
    if (has_feedback) {
        acc_final = hmx_acc_bias(acc_scaled, element_size,
                                 rnd_bit, frac_bits);
    } else {
        acc_final = hmx_acc_rnd(acc_scaled, element_size,
                                rnd_bit, frac_bits);
    }

    return hmx_sat_to_max(acc_final, element_size, sat);
}

/*
 * hmx_u16x16_cvt: unsigned halfword 16x16 (2x2) convert. Combines four
 * accumulator positions (2 spatial x 2 output channels) into a single
 * wider-precision value. Uses output bias (unlike 2x1's rounding-only
 * path), concatenated from two adjacent bias registers.
 */
static uint32_t hmx_u16x16_cvt(int64_t acc_hh, int64_t acc_hl,
                               int64_t acc_lh, int64_t acc_ll,
                               int64_t bias48, int16_t exp,
                               int16_t zeroing, int32_t sig,
                               uint32_t out_bias, int32_t sat,
                               int16_t legacy)
{
    const int32_t element_size = 2;
    const int32_t frac_bits = 24;

    int64_t acc_combined = acc_ll +
        ((acc_lh + acc_hl + (acc_hh << 8)) << 8);
    /* Sign-extend bias48 from 48 bits */
    bias48 = (bias48 << 16) >> 16;
    int64_t acc_biased = (acc_combined + bias48) >> 16;

    int64_t acc_shifted = hmx_acc_shift(acc_biased, exp, sat,
                                        frac_bits, 32);
    int64_t acc_rectified = hmx_acc_rectify(acc_shifted, zeroing, legacy,
                                            acc_biased, element_size, 0);

    /* 2x2 uses scale shifted by 10 (not 20 like 8x8 and 2x1) */
    int64_t scale_cvt = (int64_t)sig << 10;
    __int128_t acc_scaled = hmx_acc_scale(acc_rectified, scale_cvt);
    int64_t acc_final = hmx_acc_bias(acc_scaled, element_size,
                                     out_bias, frac_bits);

    return hmx_sat_to_max(acc_final, element_size, sat);
}

/*
 * Apply any deferred accumulator clear+flip from a previous packet.
 * Deferred pipeline aging (cvt_fxp_pending*): both the legacy
 * HELPER(hmx_cvt_transfer) convert+store path and the non-legacy
 * cvt_rs + mxmem(...)=cvt pair flush through here; see
 * HELPER(hmx_commit_packet) for the packet-boundary flush.
 */
static void hmx_flush_cvt_fxp(HmxState *hmx)
{
    if (!hmx->cvt_fxp_pending) {
        return;
    }
    if (hmx->cvt_fxp_pending_age) {
        hmx->cvt_fxp[2] = hmx->cvt_fxp[1];
        hmx->cvt_fxp[1] = hmx->cvt_fxp[0];
    }
    hmx->cvt_fxp[0] = hmx->cvt_future_fxp;
    hmx->cvt_fxp_pending = 0;
    hmx->cvt_fxp_pending_age = 0;
}

static void hmx_flush_acc_clear(CPUHexagonState *env, HmxState *hmx)
{
    HmxAccFxp *acc;

    if (!hmx->cvt_acc_clear_pending) {
        return;
    }
    acc = &hmx->acc[hmx->cvt_acc_clear_set].fxp_primary;
    memset(acc, 0, sizeof(HmxAccFxp));
    /*
     * Also clear the FP accumulator here, not just FXP -- clearing
     * only the FXP set would leave stale FP sums to accumulate across
     * layers. Dispatch by CPU revision (hmx_config.c's
     * hmx_fp_uses_xfp): the SoftFloat path's true-zero is a
     * plain memset (all-zero bits *is* IEEE +0.0); the XFP path needs
     * hmx_fp_acc_zero()'s non-trivial canonical-zero builder, since
     * all-zero bits are not XFP's true-zero encoding. This branch was
     * unreachable (and untested) until hmx_fp_uses_xfp went live for
     * v81; a leftover g_assert(!...hmx_fp_uses_xfp) here (dating from
     * before any XFP code existed) caught that immediately as an
     * abort the moment it did.
     */
    if (hmx_cfg_from_env(env)->hmx_fp_uses_xfp) {
        hmx_fp_acc_zero(hmx_cfg_from_env(env),
                        &hmx->acc[hmx->cvt_acc_clear_set].fp_primary);
    } else {
        memset(&hmx->acc[hmx->cvt_acc_clear_set].fp_primary, 0,
               sizeof(HmxAccFp));
    }
    hmx->current_acc_set = hmx->cvt_acc_clear_set ^ 1;
    hmx->cvt_acc_clear_pending = 0;
}

/*
 * M8_mxcvt{l,r}[_dm]_[sat_]ub[_r] / M8_mxcvt{b,a}[_sat]_uh[_r] - legacy
 * convert-and-store: convert the current FXP accumulator to bytes (UB)
 * or halfwords (UH, combining adjacent spatial pairs) and store them
 * to VTCM in one instruction (as opposed to the newer cvt_rs +
 * mxmem(...)=cvt pair, which defers the store -- see
 * hmx_flush_cvt_fxp()). UH2X2 combines 2x2
 * spatial+channel blocks via hmx_u16x16_cvt(), with scale/output-bias
 * concatenated from two adjacent bias registers rather than UH's
 * single one.
 *
 * HF lands with its own override later.
 */
void HELPER(hmx_cvt_transfer)(CPUHexagonState *env, uint32_t rs, uint32_t rt,
                              uint32_t params)
{
    HmxState *hmx = env->hmx_state;
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);
    int dir = HMX_UNPACK_CVT_DIR(params);
    int fmt = HMX_UNPACK_CVT_FMT(params);
    int relu = HMX_UNPACK_CVT_RELU(params);
    int retain = HMX_UNPACK_CVT_RETAIN(params);
    uintptr_t ra = GETPC();

    g_assert(fmt == HMX_CVT_FMT_UB_SM || fmt == HMX_CVT_FMT_UB_DM ||
             fmt == HMX_CVT_FMT_UH || fmt == HMX_CVT_FMT_UH2X2 ||
             fmt == HMX_CVT_FMT_HF);

    hmx_flush_cvt_fxp(hmx);
    hmx_flush_acc_clear(env, hmx);

    /* Legacy: always use bias set 0, no control bits from Rs. */
    uint32_t bias_set = 0;
    uint32_t store_base = rs & 0xFFFFF800;

    if (fmt == HMX_CVT_FMT_HF) {
        /*
         * FP16: always convert every column of every spatial position, and
         * store the results in the SM crouton layout, whatever the
         * direction. The convert leaves its results where the new-style
         * convert has them, as the 20 bit value that hmx_fp_split_to_fxp()
         * splits: the FP16 value is that value without its low 4 bits.
         */
        if (hmx_cfg->hmx_fp_uses_xfp) {
            hmx_fp_convert_xfp(env, hmx, hmx->current_acc_set,
                               /* is_f8 */ 0, relu, bias_set, /* maxnorm */ 0,
                               /* fp8_odd_sel */ 0, /* is_bf16_out */ 0,
                               /* fb_dst */ 0, /* fb_limit */ 0,
                               /* fp_rnd */ 0);
        } else {
            hmx_fp_convert_softfloat(env, hmx, hmx->current_acc_set,
                                     bias_set, /* maxnorm */ 0,
                                     /* is_bf16_out */ 0, /* fb_dst */ 0,
                                     /* fb_limit */ 0);
        }

        for (int s = 0; s < HMX_SPATIAL_DIM_FP; s++) {
            for (int o = 0; o < (int)hmx_cfg->mx_fp_cols; o++) {
                uint32_t result20 = hmx_cvt_combine_feedback(
                    hmx->cvt_future_fxp.data[s * 2 + 1][o],
                    hmx->cvt_future_fxp.data[s * 2][o]);

                cpu_stw_le_data_ra(env,
                                   store_base + hmx_act_offset_sm(s * 2, o),
                                   result20 >> 4, ra);
            }
        }
        if (!retain) {
            HmxAccFp *acc_fp = &hmx->acc[hmx->current_acc_set & 1].fp_primary;

            if (hmx_cfg->hmx_fp_uses_xfp) {
                hmx_fp_acc_zero(hmx_cfg, acc_fp);
            } else {
                memset(acc_fp, 0, sizeof(*acc_fp));
            }
            hmx->current_acc_set ^= 1;
        }
        return;
    }

    HmxAccFxp *acc = &hmx->acc[hmx->current_acc_set].fxp_primary;
    HmxCvtStateFxp *cvt = &hmx->cvt_fxp[0];

    int s_start = 0, s_end = HMX_SPATIAL_DIM_FXP;

    int is_sm_fmt = (fmt != HMX_CVT_FMT_UB_DM);
    uint32_t spatial_mask = is_sm_fmt ? 0x783 : 0x7E0;
    uint32_t tile_x_mask = (~rt) & spatial_mask;
    uint32_t tile_y_mask = rt & spatial_mask;
    uint32_t x_offset = rs & tile_x_mask;
    uint32_t tile_x_inc = tile_x_mask & (~tile_x_mask + 1);
    uint32_t x_count = tile_x_inc ? (tile_x_mask / tile_x_inc + 1) : 1;
    uint32_t x_off_pos = tile_x_inc ? (x_offset / tile_x_inc) : 0;
    uint32_t y_offset = rs & tile_y_mask;
    uint32_t tile_y_inc = tile_y_mask & (~tile_y_mask + 1);
    uint32_t y_count = tile_y_inc ? (tile_y_mask / tile_y_inc + 1) : 1;
    uint32_t y_off_pos = tile_y_inc ? (y_offset / tile_y_inc) : 0;

    /* Age pipeline: shift ages 2 <- 1, 1 <- 0 */
    hmx->cvt_fxp[2] = hmx->cvt_fxp[1];
    hmx->cvt_fxp[1] = hmx->cvt_fxp[0];

    int32_t  bias_input[HMX_OUTPUT_CHANNELS];
    int16_t  bias_exp[HMX_OUTPUT_CHANNELS];
    int16_t  bias_shape[HMX_OUTPUT_CHANNELS];
    int16_t  bias_scale[HMX_OUTPUT_CHANNELS];
    uint16_t bias_out[HMX_OUTPUT_CHANNELS];

    for (int o = 0; o < hmx_cfg->mx_cols; o++) {
        uint64_t raw = hmx->bias_raw[bias_set][o];
        bias_input[o] = hmx_bias_input_bias(raw);
        bias_exp[o]   = (int16_t)hmx_bias_exponent(raw);
        bias_shape[o] = (int16_t)hmx_bias_shape(raw);
        bias_scale[o] = (int16_t)hmx_bias_scale(raw);
        bias_out[o]   = hmx_bias_output_bias_unsigned(raw);
    }

    if (fmt == HMX_CVT_FMT_UH) {
        /*
         * UH 2x1: combine adjacent spatial pairs. Uses rnd_bit
         * (BIAS[22]) instead of the full output bias.
         */
        for (int s = s_start; s < s_end; s += 2) {
            for (int o = 0; o < hmx_cfg->mx_cols; o++) {
                int64_t acc_ll = (int64_t)acc->data[s][o];
                int64_t acc_hl = (int64_t)acc->data[s + 1][o];
                uint64_t raw = hmx->bias_raw[bias_set][o];
                uint16_t rnd = (raw >> 22) & 1;
                uint32_t bias1 = (raw >> 23) & 0xFF;
                uint32_t poly_scale = ((uint32_t)bias_scale[o] << 8) | bias1;

                uint32_t result = hmx_u16_cvt(
                    acc_hl, acc_ll, bias_input[o], bias_exp[o],
                    bias_shape[o], poly_scale, rnd,
                    /* sat */ !relu, /* legacy */ 1,
                    /* has_feedback */ 0, /* has_extra_acc_bits */ 0);

                result >>= 4;
                cvt->data[s][o] = hmx_cvt_out_lo(result);
                cvt->data[s + 1][o] = hmx_cvt_out_hi(result);
            }
        }
    } else if (fmt == HMX_CVT_FMT_UH2X2) {
        /*
         * UH 2x2: combine 2x2 spatial+channel blocks. Scale and
         * output bias are concatenated from adjacent bias registers.
         */
        for (int s = s_start; s < s_end; s += 2) {
            for (int o = 0; o < hmx_cfg->mx_cols; o += 2) {
                uint64_t raw_lo = hmx->bias_raw[bias_set][o];
                uint64_t raw_hi = hmx->bias_raw[bias_set][o + 1];

                int32_t ibias = hmx_bias_input_bias(raw_lo);
                int16_t exp2 = (int16_t)hmx_bias_exponent(raw_lo);
                int16_t shp = (int16_t)hmx_bias_shape(raw_lo);

                uint32_t sig_lo = hmx_bias_scale(raw_lo);
                uint32_t sigmsb_hi = !((raw_hi >> 16) & 1);
                uint32_t sig_hi = raw_hi & 0x3FF;
                uint32_t scale2 =
                    (((sigmsb_hi << 10) | sig_hi) << 11) |
                    (sig_lo & 0x7FF);

                uint32_t bhi = (raw_hi >> 23) & 0xFF;
                int32_t blo = hmx_bias_output_bias(raw_lo);
                uint32_t obias2 = (uint32_t)(((bhi << 12) +
                    (blo & 0xFFF)) << 2);

                int64_t bias48 = (int64_t)ibias << 16;

                int64_t acc_ll = (int64_t)acc->data[s][o];
                int64_t acc_hl = (int64_t)acc->data[s + 1][o];
                int64_t acc_lh = (int64_t)acc->data[s][o + 1];
                int64_t acc_hh = (int64_t)acc->data[s + 1][o + 1];

                uint32_t result = hmx_u16x16_cvt(
                    acc_hh, acc_hl, acc_lh, acc_ll,
                    bias48, exp2, shp, scale2, obias2,
                    /* sat */ !relu, /* legacy */ 1);

                result >>= 4;
                cvt->data[s][o] = hmx_cvt_out_lo(result);
                cvt->data[s + 1][o] = hmx_cvt_out_hi(result);
                cvt->data[s][o + 1] = 0;
                cvt->data[s + 1][o + 1] = 0;
            }
        }
    } else {
        /* UB convert (8x8 byte) */
        for (int s = s_start; s < s_end; s++) {
            for (int o = 0; o < hmx_cfg->mx_cols; o++) {
                int64_t acc_combined = (int64_t)acc->data[s][o];

                /*
                 * Legacy mode: sat = !relu (relu=0 -> saturate,
                 * relu=1 -> mask/wrap), legacy=1 (disables jamming).
                 */
                uint32_t result = hmx_u8_cvt(
                    acc_combined, bias_input[o], bias_exp[o],
                    bias_shape[o], bias_scale[o], bias_out[o],
                    /* sat */ !relu, /* legacy */ 1);

                cvt->data[s][o] = (uint16_t)result;
            }
        }
    }

    /*
     * Store convert state to VTCM (respecting direction/split).  See
     * the reference's HELPER(hmx_cvt_transfer) for the before/after
     * split-point rationale; unchanged here.
     */
    int is_cm = (fmt == HMX_CVT_FMT_UB_DM);
    int is_y_dir = (dir >= HMX_CVT_BOTTOM);
    uint32_t split_mask = is_y_dir ? tile_y_mask : tile_x_mask;
    uint32_t split_offset = is_y_dir ? y_offset : x_offset;
    uint32_t split_inc = is_y_dir ? tile_y_inc : tile_x_inc;
    uint32_t split_count = is_y_dir ? y_count : x_count;
    uint32_t split_off_pos = is_y_dir ? y_off_pos : x_off_pos;
    int split_before = (dir == HMX_CVT_LEFT || dir == HMX_CVT_BOTTOM);

    for (int s = s_start; s < s_end; s++) {
        uint32_t sp_addr = is_cm ? hmx_act_offset_cm(s, 0)
                                 : hmx_act_offset_sm(s, 0);
        uint32_t split_bits = sp_addr & split_mask;
        if (split_before && split_bits >= split_offset) {
            continue;
        }
        if (!split_before && split_bits < split_offset) {
            continue;
        }

        int acc_s = s;
        if (split_offset != 0 && split_inc != 0) {
            uint32_t sa = is_cm ? (uint32_t)(s << 5) :
                          (uint32_t)(((s >> 2) << 7) | (s & 3));
            uint32_t sa_split = sa & split_mask;
            uint32_t o_addr = sa & ~split_mask & spatial_mask;
            uint32_t s_pos = sa_split / split_inc;
            uint32_t acc_s_pos = (s_pos + split_count -
                                  split_off_pos) % split_count;
            uint32_t acc_addr = (acc_s_pos * split_inc) | o_addr;
            if (is_cm) {
                acc_s = acc_addr >> 5;
            } else {
                acc_s = ((acc_addr >> 7) << 2) | (acc_addr & 3);
            }
        }

        for (int o = 0; o < hmx_cfg->mx_cols; o++) {
            int offset = is_cm ? hmx_act_offset_cm(s, o)
                               : hmx_act_offset_sm(s, o);
            uint8_t val = (cvt->data[acc_s][o] >> 4) & 0xFF;
            uint32_t addr = store_base + offset;
            cpu_stb_data_ra(env, addr, val, ra);
        }
    }

    /* Clear accumulator and flip acc set, unless retaining. */
    if (!retain) {
        for (int s = s_start; s < s_end; s++) {
            memset(&acc->data[s], 0, sizeof(acc->data[s]));
        }
        hmx->current_acc_set ^= 1;
    }
}


/*
 * Fix up an FP16 result whose exponent field is all-ones (Inf or NaN)
 * per the USR overflow/NaN-propagation mode bits.
 */
static uint16_t hmx_fp16_fixup(uint16_t fp16, int inf_prop,
                                int nan_prop, int maxnorm)
{
    uint16_t sign = fp16 & 0x8000;
    int is_nan = ((fp16 & 0x7C00) == 0x7C00) && (fp16 & 0x03FF);

    if ((fp16 & 0x7C00) != 0x7C00) {
        return fp16;            /* Finite: no fixup */
    }

    if (is_nan) {
        if (!inf_prop) {
            return 0xFBFF;      /* Mode 0: -max_finite */
        }
        if (!maxnorm) {
            return 0xFFFF;      /* Mode 1: canonical NaN */
        }
        if (nan_prop) {
            return 0xFBFF;      /* Mode 3: -max_finite */
        }
        return 0xF7FF;          /* Mode 2: -max(emax-1) */
    }

    /* Inf (or overflow that became Inf) */
    if (!inf_prop) {
        return sign | 0x7BFF;   /* Mode 0: +/-max_finite */
    }
    if (!maxnorm) {
        return fp16;            /* Mode 1: +/-Inf */
    }
    return sign | 0x77FF;       /* Mode 2/3: +/-max(emax-1) */
}

/*
 * Fix up a BF16 result whose exponent field is all-ones (Inf or NaN)
 * per the USR overflow/NaN-propagation mode bits -- same structure as
 * hmx_fp16_fixup(), BF16 encoding widths.
 */
static uint16_t hmx_bf16_fixup(uint16_t bf16, int inf_prop,
                                int nan_prop, int maxnorm)
{
    uint16_t sign = bf16 & HMX_BF16_SIGN_MASK;
    int is_nan = ((bf16 & HMX_BF16_EXP_MASK) == HMX_BF16_EXP_MASK) &&
        (bf16 & HMX_BF16_FRAC_MASK);

    if ((bf16 & HMX_BF16_EXP_MASK) != HMX_BF16_EXP_MASK) {
        return bf16;            /* Finite: no fixup */
    }

    if (is_nan) {
        if (!inf_prop) {
            return HMX_BF16_NEG_MAX_FINITE;
        }
        if (!maxnorm) {
            return HMX_BF16_CANONICAL_NAN;
        }
        if (nan_prop) {
            return HMX_BF16_NEG_MAX_FINITE;
        }
        return HMX_BF16_NEG_MAX_EMAX_MINUS_1;
    }

    /* Inf (or overflow that became Inf) */
    if (!inf_prop) {
        return sign | HMX_BF16_MAX_FINITE;
    }
    if (!maxnorm) {
        return bf16;            /* Mode 1: +/-Inf */
    }
    return sign | HMX_BF16_MAX_EMAX_MINUS_1;
}

/*
 * Split a 20-bit FP convert result (fp16 << 4) into the same lo/hi
 * cvt_future_fxp cells the FXP UH 2x1 convert uses (hmx_cvt_out_lo()/
 * hmx_cvt_out_hi()): byte at fp_s*2 = FP16 low byte, byte at
 * fp_s*2+1 = FP16 high byte. This lets the existing, unmodified
 * HELPER(hmx_cvt_store) serve as the FP convert's store path too --
 * see hmx_fp_convert_softfloat() below.
 */
static inline void hmx_fp_split_to_fxp(HmxState *hmx, int fp_s, int o,
                                       uint32_t result20)
{
    hmx->cvt_future_fxp.data[fp_s * 2][o] = hmx_cvt_out_lo(result20);
    hmx->cvt_future_fxp.data[fp_s * 2 + 1][o] = hmx_cvt_out_hi(result20);
}

/*
 * Recombine the split lo/hi cvt_future_fxp halves a prior convert pass
 * wrote (hmx_fp_split_to_fxp()) back into one 20-bit value, inverting
 * hmx_cvt_out_lo()/hmx_cvt_out_hi()'s split.
 */
static inline uint32_t hmx_cvt_combine_feedback(uint16_t hi, uint16_t lo)
{
    return ((uint32_t)(hi & 0xFF0) << 8) | ((uint32_t)lo & 0xFFF);
}

/*
 * Decode a 20-bit convert-feedback value to SoftFloat binary64; same shape
 * as the scale/out_bias bias-register fields.
 */
static float64 hmx_fp_feedback_to_float64(uint32_t fb20, int is_bf16)
{
    return hmx_ext_fp_to_float64((uint16_t)(fb20 >> 4), fb20 & 0xF, 4,
                                 is_bf16);
}

/*
 * Set up the deferred cvt_fxp pipeline aging for a convert that fills
 * the shared buffer (FP16/BF16 output, aliased in via
 * hmx_fp_split_to_fxp()). fb_dst==0 starts a new cycle that ages on
 * commit; a feedback pass (fb_dst!=0) at the same PC in the same
 * packet suppresses that aging instead of starting a new one --
 * mirrors hmx_fxp_convert()'s identical inline logic, factored out
 * here since both the HF and F8 convert dispatch need it.
 */
static void hmx_cvt_pipeline_begin(HmxState *hmx, int fb_dst, uint32_t cur_pc)
{
    if (fb_dst == 0) {
        hmx_flush_cvt_fxp(hmx);
        hmx->cvt_fxp_pending = 1;
        hmx->cvt_fxp_pending_age = 1;
        hmx->cvt_fxp_pending_pc = cur_pc;
    } else if (hmx->cvt_fxp_pending && cur_pc == hmx->cvt_fxp_pending_pc) {
        hmx->cvt_fxp_pending_age = 0;
    } else {
        hmx_flush_cvt_fxp(hmx);
        hmx->cvt_fxp_pending = 1;
        hmx->cvt_fxp_pending_age = 0;
        hmx->cvt_fxp_pending_pc = cur_pc;
    }
}

/*
 * M8_cvt_rs_hf - FP accumulator convert to FP16 or BF16,
 * SoftFloat-accumulator path, used when !hmx_cfg->hmx_fp_uses_xfp
 * (v75/v79; see hmx_fp_convert_xfp() for v81, including F8). relu is
 * accepted by HELPER(hmx_cvt_rs)'s caller for parity with the FXP
 * convert dispatch, but -- as in the reference -- it is not actually
 * consumed by the FP convert math; the bias register's "shape" field
 * is what gates min/max clamping for FP.
 *
 * fb_dst/fb_limit implement the relaxed-precision convert feedback: a
 * first convert at some PC with fb_dst==0 writes its result into
 * cvt_future_fxp as usual; a second convert at the *same* PC (a
 * hardware-loop idiom) with fb_dst!=0 recombines those split cells
 * (hmx_cvt_combine_feedback()) and clamps either the scale or the
 * out_bias field against the recovered value (fb_limit selects
 * max-clamp vs min-clamp) before applying it. cvt_future_fxp is a
 * persistent scratch buffer -- hmx_flush_cvt_fxp() only ever copies
 * out of it, never clears it -- so the first pass's cells are still
 * there for the second pass to read even though a packet-boundary
 * HELPER(hmx_commit_packet) flush runs in between on real compiled
 * code.
 *
 * FP16/BF16 output is written into the shared cvt_future_fxp pipeline
 * via hmx_fp_split_to_fxp(), so HELPER(hmx_cvt_store) needs no changes
 * to read it back.
 */
static void hmx_fp_convert_softfloat(CPUHexagonState *env, HmxState *hmx,
                                int acc_set, int bias_sel, int maxnorm,
                                int is_bf16_out, int fb_dst, int fb_limit)
{
    int inf_prop = GET_USR_FIELD(USR_FPCOPROC_INFNAN);
    int nan_prop = GET_USR_FIELD(USR_FPCOPROC_NANPROP);
    float_status status = hmx_softfloat_status();

    HmxAccFp *acc_fp = &hmx->acc[acc_set & 1].fp_primary;
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);

    for (int o = 0; o < (int)hmx_cfg->mx_fp_cols; o++) {
        uint64_t raw = hmx->bias_raw[bias_sel][o];

        uint16_t scale_fp16 = raw & 0xFFFF;
        uint16_t out_bias_fp16 = (raw >> 16) & 0xFFFF;
        uint32_t scale_extra = (raw >> 32) & 0xF;
        uint32_t out_bias_extra = (raw >> 36) & 0xF;
        uint32_t shape = (raw >> 40) & 0x3;
        uint32_t negate = (raw >> 42) & 0x1;
        uint32_t acc_bias_extra = (raw >> 43) & 0x1F;
        uint16_t acc_bias_fp16 = (raw >> 48) & 0xFFFF;

        float64 d_acc_bias = hmx_ext_fp_to_float64(acc_bias_fp16,
                                                   acc_bias_extra, 5, false);
        float64 d_scale = hmx_ext_fp_to_float64(scale_fp16, scale_extra, 4,
                                                false);
        float64 d_out_bias = hmx_ext_fp_to_float64(out_bias_fp16,
                                                   out_bias_extra, 4, false);

        for (int s = 0; s < HMX_SPATIAL_DIM_FP; s++) {
            float64 d_acc = make_float64(acc_fp->data[s][o]);
            float64 d_biased = float64_add(d_acc, d_acc_bias, &status);

            int abs_negate = shape == 3 &&
                float64_lt_quiet(d_biased, float64_zero, &status);
            int scale_neg = negate ^ abs_negate;

            /*
             * Recombine the 20-bit convert feedback from the split
             * low/high cells a previous convert pass wrote (see this
             * function's doc comment above).
             */
            float64 d_feedback = float64_zero;
            if (fb_dst != 0) {
                uint16_t fb_lo = hmx->cvt_future_fxp.data[s * 2][o];
                uint16_t fb_hi = hmx->cvt_future_fxp.data[s * 2 + 1][o];
                d_feedback = hmx_fp_feedback_to_float64(
                    hmx_cvt_combine_feedback(fb_hi, fb_lo), is_bf16_out);
            }

            /* Scale, with per-element negate and optional feedback clamp */
            float64 d_scale_eff = scale_neg ? float64_chs(d_scale) : d_scale;
            if (fb_dst == HEXAGON_XFP_FB_SCALE) {
                float64 d_fb = scale_neg ? float64_chs(d_feedback) : d_feedback;
                d_scale_eff = (fb_limit ^ scale_neg)
                    ? float64_max(d_scale_eff, d_fb, &status)
                    : float64_min(d_scale_eff, d_fb, &status);
            }

            switch (shape) {
            case 1:
                d_biased = float64_min(d_biased, float64_zero, &status);
                break;
            case 2:
                d_biased = float64_max(d_biased, float64_zero, &status);
                break;
            }

            float64 d_scaled = float64_mul(d_biased, d_scale_eff, &status);

            /* Output bias, with optional feedback clamp */
            float64 d_out_bias_eff = d_out_bias;
            if (fb_dst == HEXAGON_XFP_FB_OUTBIAS) {
                d_out_bias_eff = fb_limit
                    ? float64_max(d_out_bias, d_feedback, &status)
                    : float64_min(d_out_bias, d_feedback, &status);
            }

            float64 d_result = float64_add(d_scaled, d_out_bias_eff, &status);

            if (is_bf16_out) {
                uint16_t bf16 = float64_to_bfloat16(d_result, &status);
                if ((bf16 & HMX_BF16_EXP_MASK) == HMX_BF16_EXP_MASK) {
                    bf16 = hmx_bf16_fixup(bf16, inf_prop, nan_prop, maxnorm);
                }
                hmx_fp_split_to_fxp(hmx, s, o, (uint32_t)bf16 << 4);
            } else {
                uint16_t fp16 = float16_val(float64_to_float16(d_result, true,
                                                                &status));
                if ((fp16 & 0x7C00) == 0x7C00) {
                    fp16 = hmx_fp16_fixup(fp16, inf_prop, nan_prop, maxnorm);
                }
                hmx_fp_split_to_fxp(hmx, s, o, (uint32_t)fp16 << 4);
            }
        }
    }
}

/*
 * XFP FP convert path (v81, hmx_cfg->hmx_fp_uses_xfp). Convert is
 * unconditional on hmx_fp_uses_xfp, unlike the MAC path selection --
 * v75/v79 never reach here, only ever calling hmx_fp_convert_softfloat().
 */

/*
 * Per-(bias_sel, o) state hoisted out of hmx_fp_convert_xfp()'s per-`s`
 * loop below -- the acc_bias/scale/out_bias decode depends on bias_reg
 * alone, with no dependency on the per-spatial-row accumulator or
 * convert feedback. hmx_fp_convert_xfp() calls hmx_cvt_col_apply()
 * once per (o, s) with the same bias_reg for all 32 values of s (bias_reg
 * comes from hmx->bias_raw[bias_sel][o], indexed by o only), so decoding
 * acc_bias/scale/out_bias from their raw bit patterns is redundantly
 * repeated up to 32x per o for no reason.
 *
 * Split at exactly the acc/cvt_feedback dependency boundary:
 *
 *   - acc_bias's decode never depends on acc/cvt_feedback/shape --
 *     always hoistable.
 *   - out_bias's pre-feedback-clamp decode never depends on
 *     acc/shape/negate either -- always hoistable; only the optional
 *     feedback clamp (rs.fb_dst == FB_OUTBIAS) stays per-s
 *     (cvt_feedback varies by s).
 *   - scale's decode XORs in scale_negate = (bias.negate ^ abs_negate)
 *     << 19, and abs_negate is 0 UNLESS bias.shape == 3 (the "abs"
 *     shape), in which case it is the per-s acc_normalized.status.
 *     negative. Hoistable iff bias.shape != 3; when it is 3, scale is
 *     fully recomputed every s in hmx_cvt_col_apply() below.
 *   - The bits_frac--/sig>>=1/bits_exp++ postprocessing on scale is left
 *     per-s uniformly (three cheap ops) rather than special-cased on
 *     fb_dst, to keep the split simple -- only the decode itself (a real
 *     hexagon_xfp_from_fp() call) is hoisted.
 *   - The accumulator shape/clip step is reproduced here via the
 *     public hexagon_xfp_cmp()/hexagon_xfp_zero() -- always
 *     acc-dependent (shape 1/2 clip the per-s accumulator), no hoist
 *     attempted.
 */
typedef struct HmxCvtColState {
    HexagonXfp acc_bias;
    HexagonXfp out_bias_base;
    HexagonXfp scale_pre;      /* valid only if scale_ready */
    uint32_t scale_negate;     /* valid only if scale_ready */
    int scale_ready;           /* false iff bias.shape == 3 */
    HexagonXfpBias bias;
    HexagonXfpUsr usr, usr_internal;
    HexagonXfpCvtRs rs;
    uint32_t fp_frac, fp_exp, int_out, frac_out, exp_out;
    int is_f8;
} HmxCvtColState;

static void hmx_cvt_col_setup(const HmxConfig *hmx_cfg, int is_f8,
                               HexagonXfpUsr usr, HexagonXfpBias bias,
                               HexagonXfpCvtRs rs, uint32_t fp_frac,
                               uint32_t fp_exp, HmxCvtColState *st)
{
    const uint32_t exp_out = hmx_cfg->xfp_cvt_exp;
    const uint32_t frac_out = hmx_cfg->xfp_cvt_frac;
    const uint32_t int_out = hmx_cfg->xfp_cvt_int;
    const uint32_t input_norm = 0;

    st->bias = bias;
    st->usr = usr;
    st->usr_internal = usr;
    st->usr_internal.inf_nan_enable = 1;
    st->usr_internal.nan_propagate = 1;
    st->rs = rs;
    st->fp_frac = fp_frac;
    st->fp_exp = fp_exp;
    st->int_out = int_out;
    st->frac_out = frac_out;
    st->exp_out = exp_out;
    st->is_f8 = is_f8;

    uint32_t val_ab = ((uint32_t)bias.acc_bias << 5) |
                       (uint32_t)bias.acc_bias_extra;
    st->acc_bias = hexagon_xfp_from_fp(hmx_cfg, usr, val_ab, fp_frac + 5,
                                        fp_exp, int_out,
                                        hmx_cfg->mx_fp_acc_frac,
                                        hmx_cfg->mx_fp_acc_exp, input_norm);

    uint32_t val_ob = ((uint32_t)bias.out_bias << 4) |
                        (uint32_t)bias.out_bias_extra;
    st->out_bias_base = hexagon_xfp_from_fp(hmx_cfg, usr, val_ob, fp_frac + 4,
                                             fp_exp, int_out, frac_out,
                                             exp_out, input_norm);

    st->scale_ready = (bias.shape != 3);
    if (st->scale_ready) {
        st->scale_negate = ((uint32_t)bias.negate) << 19;
        uint32_t val_sc = (((uint32_t)bias.scale << 4) |
                           (uint32_t)bias.scale_extra) ^ st->scale_negate;
        st->scale_pre = hexagon_xfp_from_fp(hmx_cfg, usr, val_sc, fp_frac + 4,
                                            fp_exp, int_out, frac_out + 1,
                                            exp_out, input_norm);
    }
}

static uint32_t hmx_cvt_col_apply(const HmxConfig *hmx_cfg,
                                   const HmxCvtColState *st,
                                   HexagonXfp acc, uint32_t cvt_feedback)
{
    HexagonXfpBias bias = st->bias;
    HexagonXfpUsr usr = st->usr;
    HexagonXfpUsr usr_internal = st->usr_internal;
    HexagonXfpCvtRs rs = st->rs;
    uint32_t fp_frac = st->fp_frac, fp_exp = st->fp_exp;
    uint32_t int_out = st->int_out, frac_out = st->frac_out,
             exp_out = st->exp_out;
    const uint32_t input_norm = 0;

    HexagonXfp acc_biased = hexagon_xfp_add(hmx_cfg, usr_internal, acc,
                                             st->acc_bias);
    HexagonXfp acc_normalized = hexagon_xfp_cvt_normalize(
        hmx_cfg, usr_internal, acc_biased, int_out, frac_out, exp_out);

    HexagonXfp scale;
    uint32_t abs_negate, scale_negate;
    if (st->scale_ready) {
        abs_negate = 0;
        scale_negate = st->scale_negate;
        scale = st->scale_pre;
    } else {
        abs_negate = acc_normalized.status.negative;
        scale_negate = (bias.negate ^ abs_negate) << 19;
        uint32_t val_sc = (((uint32_t)bias.scale << 4) |
                           (uint32_t)bias.scale_extra) ^ scale_negate;
        scale = hexagon_xfp_from_fp(hmx_cfg, usr, val_sc, fp_frac + 4, fp_exp,
                                    int_out, frac_out + 1, exp_out,
                                    input_norm);
    }

    if (rs.fb_dst == HEXAGON_XFP_FB_SCALE) {
        uint32_t fb = cvt_feedback ^ scale_negate;
        HexagonXfp feedback = hexagon_xfp_from_fp(
            hmx_cfg, usr, fb, fp_frac + 4, fp_exp, int_out, frac_out + 1,
            exp_out, input_norm);
        scale = hexagon_xfp_cmp(hmx_cfg, usr, scale, feedback,
                                 rs.fb_limit ^ (bias.negate ^ abs_negate));
    }

    scale.bits_frac--;
    scale.sig >>= 1;

    HexagonXfp acc_shaped = acc_normalized;
    if (bias.shape == 1 || bias.shape == 2) {
        HexagonXfp zero;
        hexagon_xfp_zero(hmx_cfg, &zero);
        acc_shaped = hexagon_xfp_cmp(hmx_cfg, usr, acc_normalized, zero,
                                      bias.shape == 1 ? HEXAGON_XFP_MIN
                                                       : HEXAGON_XFP_MAX);
    }

    scale.bits_exp++;
    HexagonXfp acc_scaled = hexagon_xfp_mult(hmx_cfg, usr_internal, acc_shaped,
                                              scale, scale.bits_exp);
    acc_scaled.bits_exp = scale.bits_exp;

    HexagonXfp out_bias = st->out_bias_base;
    if (rs.fb_dst == HEXAGON_XFP_FB_OUTBIAS) {
        HexagonXfp feedback = hexagon_xfp_from_fp(
            hmx_cfg, usr, cvt_feedback, fp_frac + 4, fp_exp, int_out, frac_out,
            exp_out, input_norm);
        out_bias = hexagon_xfp_cmp(hmx_cfg, usr, out_bias, feedback,
                                   rs.fb_limit);
    }
    out_bias.sig <<= (acc_scaled.bits_frac - out_bias.bits_frac);

    HexagonXfp acc_final = hexagon_xfp_add(hmx_cfg, usr_internal, acc_scaled,
                                            out_bias);

    if (st->is_f8) {
        return hexagon_xfp_to_fp(hmx_cfg, 1, usr, acc_final, 3, 4, rs);
    } else {
        return hexagon_xfp_to_fp(hmx_cfg, 0, usr, acc_final,
                                  fp_frac + rs.fp_rnd * 4, fp_exp, rs);
    }
}

/*
 * M8_cvt_rs_{hf,f8}, v81 XFP path -- the bit-exact counterpart of
 * hmx_fp_convert_softfloat() above, dispatched instead of it when
 * hmx_cfg->hmx_fp_uses_xfp (see HELPER(hmx_cvt_rs)'s HF/F8 cases).
 * Reads the flat XFP accumulator (HmxAccFp.xfp_data, populated by
 * hmx_matmul_fp_xfp()) rather than the SoftFloat `data` field.
 */
static void hmx_fp_convert_xfp(CPUHexagonState *env, HmxState *hmx,
                            int acc_set, int is_f8,
                            int relu, int bias_sel, int maxnorm,
                            int fp8_odd_sel, int is_bf16_out,
                            int fb_dst, int fb_limit, int fp_rnd)
{
    HmxAccFp *acc_fp = &hmx->acc[acc_set].fp_primary;
    HmxCvtStateFp *cvt = &hmx->cvt_fp[0];
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);

    /*
     * Final-output USR (the convert internally overrides inf/nan for the
     * bias/scale/add arithmetic; hmx_cvt_col_setup/apply() handle that).
     */
    HexagonXfpUsr usr = {
        .inf_nan_enable = GET_USR_FIELD(USR_FPCOPROC_INFNAN),
        .nan_propagate = GET_USR_FIELD(USR_FPCOPROC_NANPROP),
    };

    /*
     * Map QEMU instruction semantics to the reference rs fields.  QEMU's
     * local `relu` means "clip negatives" (1=clip); the reference clips
     * when !rs.relu, so rs.relu = !relu.  maxnorm is rs.fp_maxnorm; the
     * convert output rounding bit (rs.fp_rnd) follows the reference
     * default of rounded 16-bit output (fp_rnd=1) -- QEMU stores a 16-bit
     * value, matching hmx_xfp_fp's rs.fp_rnd path.
     */
    HexagonXfpCvtRs rs = {
        .relu = !relu,
        .fp_rnd = fp_rnd,
        .fp_maxnorm = maxnorm,
        .fb_dst = fb_dst,
        .fb_limit = fb_limit,
        .is_bf16 = is_bf16_out,
    };

    /* Mirrors hmx_cvt_col_setup()'s mantissa_bits/exp_bits mapping. */
    const uint32_t fp_frac = is_bf16_out ? 7 : 10;
    const uint32_t fp_exp = is_bf16_out ? 8 : 5;

    for (int o = 0; o < (int)hmx_cfg->mx_fp_cols; o++) {
        uint64_t raw = hmx->bias_raw[bias_sel][o];

        HexagonXfpBias bias = {
            .scale = raw & 0xFFFF,
            .out_bias = (raw >> 16) & 0xFFFF,
            .scale_extra = (raw >> 32) & 0xF,
            .out_bias_extra = (raw >> 36) & 0xF,
            .shape = (raw >> 40) & 0x3,
            .negate = (raw >> 42) & 0x1,
            .acc_bias_extra = (raw >> 43) & 0x1F,
            .acc_bias = (raw >> 48) & 0xFFFF,
        };

        HmxCvtColState cvt_st;
        hmx_cvt_col_setup(hmx_cfg, is_f8, usr, bias, rs, fp_frac, fp_exp,
                          &cvt_st);

        for (int s = 0; s < HMX_SPATIAL_DIM_FP; s++) {
            /*
             * acc->xfp_data is flat-typed (HmxXfp, hmx_state.h) for
             * the MAC path's benefit; widen to generic here, once
             * per cell -- see hmx_state.h's HmxAccFp comment for why
             * this is the cheaper side of the trade to pay it on.
             */
            HexagonXfp acc = hmx_xfp_to_xfp(acc_fp->xfp_data[s][o],
                                             8, 22, 9);

            /*
             * Recombine the 20-bit convert feedback from the split low/high
             * cells written by a previous convert pass (reference
             * convert feedback combine).
             */
            uint32_t cvt_feedback = 0;
            if (fb_dst != 0) {
                uint16_t lo = hmx->cvt_future_fxp.data[s * 2][o];
                uint16_t hi = hmx->cvt_future_fxp.data[s * 2 + 1][o];
                cvt_feedback = hmx_cvt_combine_feedback(hi, lo);
            }

            uint32_t result = hmx_cvt_col_apply(hmx_cfg, &cvt_st, acc,
                                                cvt_feedback);

            if (is_f8) {
                /*
                 * The store (HELPER(hmx_cvt_store) fmt==F8) reads
                 * cvt_fp as packed raw F8 bytes: low byte = even spatial,
                 * high byte = odd spatial.  Store the raw 8-bit result in
                 * the selected half, preserving the other.
                 */
                uint8_t f8 = (uint8_t)(result & 0xFF);
                uint16_t prev = cvt->data[s][o];
                if (fp8_odd_sel) {
                    cvt->data[s][o] = (prev & 0x00FF) | ((uint16_t)f8 << 8);
                } else {
                    cvt->data[s][o] = (prev & 0xFF00) | (uint16_t)f8;
                }
                /*
                 * The convert-future half (feedback source) holds the
                 * result <<4 so the store/feedback >>4 recovers the byte;
                 * the un-selected half is preserved.
                 */
                uint16_t result16 = (uint16_t)((result & 0xFF) << 4);
                if (fp8_odd_sel) {
                    hmx->cvt_future_fxp.data[s * 2 + 1][o] = result16;
                } else {
                    hmx->cvt_future_fxp.data[s * 2][o] = result16;
                }
            } else {
                /* Top 16-bit FP value for the legacy HF store path. */
                uint16_t fp = (uint16_t)((result >> 4) & 0xFFFF);
                fp = is_bf16_out
                    ? hmx_bf16_fixup(fp, usr.inf_nan_enable,
                                     usr.nan_propagate, maxnorm)
                    : hmx_fp16_fixup(fp, usr.inf_nan_enable,
                                     usr.nan_propagate, maxnorm);
                cvt->data[s][o] = fp;
                hmx_fp_split_to_fxp(hmx, s, o, result);
            }
        }
    }
}

/*
 * Non-legacy FXP convert: acc -> cvt_future_fxp (deferred; not stored to
 * memory here -- see HELPER(hmx_cvt_rs) and HELPER(hmx_cvt_store)).
 *
 * Rs bitfield (convert control, read by HELPER(hmx_cvt_rs)):
 *   [0]   acc_clear: 0=clear acc, 1=retain
 *   [1]   relu: 0=apply ReLU (clip negatives), 1=no ReLU (active-low)
 *   [3:2] fb_dst: feedback destination (0=none, 1=out_bias, 2=scale)
 *   [4]   fb_limit: feedback limit mode
 *   [13:12] bias_sel
 */
static void hmx_fxp_convert(const HmxConfig *hmx_cfg, HmxState *hmx,
                            int acc_set, int relu,
                            int bias_set, int fb_dst, int fb_limit,
                            uint32_t cur_pc)
{
    HmxAccFxp *acc = &hmx->acc[acc_set & 1].fxp_primary;

    /*
     * Deferred pipeline aging (matching the reference's commit_regs):
     *
     * fb=0 sets cvt_advance=0 (age), fb!=0 sets cvt_advance=1 (don't
     * age). When fb=0 and fb!=0 both occur for the same PC (the same
     * packet), the fb!=0 pass suppresses the aging fb=0 requested.
     *
     * The age+copy itself is deferred until the next consumer (store
     * or the next fb=0 convert) needs the committed data -- see
     * hmx_flush_cvt_fxp().
     */
    if (fb_dst == 0) {
        hmx_flush_cvt_fxp(hmx);
        hmx->cvt_fxp_pending = 1;
        hmx->cvt_fxp_pending_age = 1;
        hmx->cvt_fxp_pending_pc = cur_pc;
    } else {
        if (hmx->cvt_fxp_pending && cur_pc == hmx->cvt_fxp_pending_pc) {
            hmx->cvt_fxp_pending_age = 0;
        } else {
            hmx_flush_cvt_fxp(hmx);
            hmx->cvt_fxp_pending = 1;
            hmx->cvt_fxp_pending_age = 0;
            hmx->cvt_fxp_pending_pc = cur_pc;
        }
    }

    /* Feedback reads from the working buffer (cvt_future_fxp). */
    HmxCvtStateFxp *feedback_buf = &hmx->cvt_future_fxp;

    int32_t  bias_input[HMX_OUTPUT_CHANNELS];
    int16_t  bias_exp[HMX_OUTPUT_CHANNELS];
    int16_t  bias_shape[HMX_OUTPUT_CHANNELS];
    int16_t  bias_scale[HMX_OUTPUT_CHANNELS];
    uint16_t bias_out[HMX_OUTPUT_CHANNELS];

    for (int o = 0; o < hmx_cfg->mx_cols; o++) {
        uint64_t raw = hmx->bias_raw[bias_set][o];
        bias_input[o] = hmx_bias_input_bias(raw);
        bias_exp[o]   = (int16_t)hmx_bias_exponent(raw);
        bias_shape[o] = (int16_t)hmx_bias_shape(raw);
        bias_scale[o] = (int16_t)hmx_bias_scale(raw);
        bias_out[o]   = hmx_bias_output_bias_unsigned(raw);
    }

    HmxCvtStateFxp *cvt_out = &hmx->cvt_future_fxp;

    for (int s = 0; s < (int)hmx_cfg->mx_rows; s++) {
        for (int o = 0; o < hmx_cfg->mx_cols; o++) {
            int64_t acc_combined = (int64_t)acc->data[s][o];
            int16_t scale = bias_scale[o];
            uint16_t out_bias = bias_out[o];

            if (fb_dst != 0) {
                uint16_t fb = feedback_buf->data[s][o];
                if (fb_dst == 1) {
                    out_bias = fb_limit ? (out_bias > fb ? out_bias : fb)
                                        : (out_bias > fb ? fb : out_bias);
                } else if (fb_dst == 2) {
                    int16_t fb16 = (int16_t)fb;
                    scale = fb_limit ? (scale > fb16 ? scale : fb16)
                                     : (scale > fb16 ? fb16 : scale);
                }
            }

            uint32_t result = hmx_u8_cvt(
                acc_combined, bias_input[o], bias_exp[o],
                bias_shape[o], scale, out_bias,
                /* sat */ relu, /* legacy */ 0);

            cvt_out->data[s][o] = (uint16_t)result;
        }
    }
}

/*
 * Non-legacy UH (2x1) convert: acc -> cvt_future_fxp, combining
 * adjacent spatial pairs via hmx_u16_cvt(). Same deferred-pipeline
 * aging as hmx_fxp_convert(); see that function's comment.
 */
static void hmx_fxp_convert_2x1(const HmxConfig *hmx_cfg, HmxState *hmx,
                                int acc_set, int relu,
                                int bias_set, int fb_dst, int extra_8bit,
                                uint32_t cur_pc)
{
    HmxAccFxp *acc = &hmx->acc[acc_set & 1].fxp_primary;

    if (fb_dst == 0) {
        hmx_flush_cvt_fxp(hmx);
        hmx->cvt_fxp_pending = 1;
        hmx->cvt_fxp_pending_age = 1;
        hmx->cvt_fxp_pending_pc = cur_pc;
    } else {
        if (hmx->cvt_fxp_pending && cur_pc == hmx->cvt_fxp_pending_pc) {
            hmx->cvt_fxp_pending_age = 0;
        } else {
            hmx_flush_cvt_fxp(hmx);
            hmx->cvt_fxp_pending = 1;
            hmx->cvt_fxp_pending_age = 0;
            hmx->cvt_fxp_pending_pc = cur_pc;
        }
    }

    int32_t  bias_input[HMX_OUTPUT_CHANNELS];
    int16_t  bias_exp[HMX_OUTPUT_CHANNELS];
    int16_t  bias_shape[HMX_OUTPUT_CHANNELS];
    int16_t  bias_scale[HMX_OUTPUT_CHANNELS];
    uint32_t bias1[HMX_OUTPUT_CHANNELS];
    uint16_t bias_rnd[HMX_OUTPUT_CHANNELS];

    for (int o = 0; o < hmx_cfg->mx_cols; o++) {
        uint64_t raw = hmx->bias_raw[bias_set][o];
        bias_input[o] = hmx_bias_input_bias(raw);
        bias_exp[o]   = (int16_t)hmx_bias_exponent(raw);
        bias_shape[o] = (int16_t)hmx_bias_shape(raw);
        bias_scale[o] = (int16_t)hmx_bias_scale(raw);
        bias1[o]      = (raw >> 23) & 0xFF;
        /* UH 2x1 uses rnd_bit (BIAS[22]) instead of the full out_bias. */
        bias_rnd[o] = (raw >> 22) & 1;
    }

    HmxCvtStateFxp *cvt_out = &hmx->cvt_future_fxp;

    for (int s = 0; s < (int)hmx_cfg->mx_rows; s += 2) {
        for (int o = 0; o < hmx_cfg->mx_cols; o++) {
            int64_t acc_ll = (int64_t)acc->data[s][o];
            int64_t acc_hl = (int64_t)acc->data[s + 1][o];
            uint32_t poly_scale = ((uint32_t)bias_scale[o] << 8) | bias1[o];

            uint32_t result = hmx_u16_cvt(
                acc_hl, acc_ll, bias_input[o], bias_exp[o],
                bias_shape[o], poly_scale, bias_rnd[o],
                /* sat */ relu, /* legacy */ 0,
                /* has_feedback */ 0, /* has_extra_acc_bits */ extra_8bit);

            result >>= 4;
            cvt_out->data[s][o] = hmx_cvt_out_lo(result);
            cvt_out->data[s + 1][o] = hmx_cvt_out_hi(result);
        }
    }
}

/*
 * Non-legacy UH2X2 convert: acc -> cvt_future_fxp, combining 2x2
 * spatial+channel blocks via hmx_u16x16_cvt(). Same deferred-pipeline
 * aging as hmx_fxp_convert().
 *
 * ch_sel (cvt Rs[10:9]) selects which output channel of each 2x2
 * block the 16-bit result lands in, and which accumulators feed the
 * convert: ch_sel==2 shifts the "low" pair's accumulators into the
 * "high" (odd-channel) slot instead of using the real odd-channel
 * accumulators; any ch_sel != 3 zeroes the low-channel accumulators
 * before combining. See the reference for the hardware rationale;
 * ported as specified rather than only handling the one case an
 * earlier QEMU attempt hardcoded (which produced all-zero odd output
 * channels for ch_sel 0/1).
 */
static void hmx_fxp_convert_2x2(const HmxConfig *hmx_cfg, HmxState *hmx,
                                int acc_set, int relu,
                                int bias_set, int fb_dst, int ch_sel,
                                uint32_t cur_pc)
{
    HmxAccFxp *acc = &hmx->acc[acc_set & 1].fxp_primary;
    int output_adjust = (ch_sel == 2) ? 0 : 1;

    if (fb_dst == 0) {
        hmx_flush_cvt_fxp(hmx);
        hmx->cvt_fxp_pending = 1;
        hmx->cvt_fxp_pending_age = 1;
        hmx->cvt_fxp_pending_pc = cur_pc;
    } else {
        if (hmx->cvt_fxp_pending && cur_pc == hmx->cvt_fxp_pending_pc) {
            hmx->cvt_fxp_pending_age = 0;
        } else {
            hmx_flush_cvt_fxp(hmx);
            hmx->cvt_fxp_pending = 1;
            hmx->cvt_fxp_pending_age = 0;
            hmx->cvt_fxp_pending_pc = cur_pc;
        }
    }

    HmxCvtStateFxp *cvt_out = &hmx->cvt_future_fxp;

    for (int s = 0; s < (int)hmx_cfg->mx_rows; s += 2) {
        for (int o = 0; o < hmx_cfg->mx_cols; o += 2) {
            uint64_t raw_lo = hmx->bias_raw[bias_set][o];
            uint64_t raw_hi = hmx->bias_raw[bias_set][o + 1];

            int32_t input_bias = hmx_bias_input_bias(raw_lo);
            int16_t exp = (int16_t)hmx_bias_exponent(raw_lo);
            int16_t shape = (int16_t)hmx_bias_shape(raw_lo);

            uint32_t sig_lo = hmx_bias_scale(raw_lo);
            uint32_t sigmsb_hi = !((raw_hi >> 16) & 1);
            uint32_t sig_hi = raw_hi & 0x3FF;
            uint32_t scale = (((sigmsb_hi << 10) | sig_hi) << 11) |
                             (sig_lo & 0x7FF);

            uint32_t bias1_hi = (raw_hi >> 23) & 0xFF;
            int32_t bias_lo_val = hmx_bias_output_bias(raw_lo);
            uint32_t out_bias = (uint32_t)((bias1_hi << 12) +
                                (bias_lo_val & 0xFFF));

            int64_t bias48 = (int64_t)input_bias << 16;

            int64_t acc_ll = (int64_t)acc->data[s][o];
            int64_t acc_hl = (int64_t)acc->data[s + 1][o];
            int64_t acc_lh = (int64_t)acc->data[s][o + 1];
            int64_t acc_hh = (int64_t)acc->data[s + 1][o + 1];

            if (ch_sel != 3) {
                if (ch_sel == 2) {
                    acc_lh = acc_ll;
                    acc_hh = acc_hl;
                }
                acc_ll = 0;
                acc_hl = 0;
            }

            uint32_t result = hmx_u16x16_cvt(
                acc_hh, acc_hl, acc_lh, acc_ll,
                bias48, exp, shape, scale, out_bias,
                /* sat */ relu, /* legacy */ 0);

            result >>= 4;
            cvt_out->data[s][o + output_adjust] = hmx_cvt_out_lo(result);
            cvt_out->data[s + 1][o + output_adjust] = hmx_cvt_out_hi(result);
            if (!fb_dst) {
                cvt_out->data[s][o + !output_adjust] = 0;
                cvt_out->data[s + 1][o + !output_adjust] = 0;
            }
        }
    }
}

/*
 * M8_cvt_rs_{ub,ub_sc0,ub_sc1,uh_2x1,uh_2x2} - trigger the deferred FXP
 * convert (acc -> cvt_future_fxp, see hmx_fxp_convert()/
 * hmx_fxp_convert_2x1()/hmx_fxp_convert_2x2()). Always returns 0 (the
 * destination register, per the reference); the converted data isn't
 * read back through a GPR, it's read back from memory by a later
 * HELPER(hmx_cvt_store) (M8_mxmem/M8_mxmem_deep/M8_mxmem_2x2).
 *
 * HF and F8 trigger the FP convert (see hmx_fp_convert_softfloat() and
 * hmx_fp_convert_xfp()).
 */
uint32_t HELPER(hmx_cvt_rs)(CPUHexagonState *env, uint32_t rs, uint32_t type)
{
    HmxState *hmx = env->hmx_state;
    int relu = !((rs >> 1) & 1);
    int bias_sel = (rs >> 12) & 0x3;
    int fb_dst = (rs >> 2) & 0x3;
    int fb_limit = (rs >> 4) & 0x1;
    int acc_clear = !(rs & 1);
    uint32_t cur_pc = env->gpr[HEX_REG_PC];
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);

    if (hmx_cpu_version(env) < HEX_VER_V75) {
        bias_sel = 0;
    }

    switch (type) {
    case HMX_CVT_RS_UB:
    case HMX_CVT_RS_UB_SC0:
    case HMX_CVT_RS_UB_SC1:
        hmx_fxp_convert(hmx_cfg, hmx, hmx->current_acc_set, relu, bias_sel,
                        fb_dst, fb_limit, cur_pc);
        if (acc_clear) {
            hmx->cvt_acc_clear_pending = 1;
            hmx->cvt_acc_clear_set = hmx->current_acc_set;
            hmx->cvt_acc_clear_pc = cur_pc;
        }
        return 0;
    case HMX_CVT_RS_UH_2X1:
        /* Rs[5]: extra_8bit_acc, see hmx_u16_cvt(). */
        hmx_fxp_convert_2x1(hmx_cfg, hmx, hmx->current_acc_set, relu,
                            bias_sel, fb_dst, (rs >> 5) & 1, cur_pc);
        if (acc_clear) {
            hmx->cvt_acc_clear_pending = 1;
            hmx->cvt_acc_clear_set = hmx->current_acc_set;
            hmx->cvt_acc_clear_pc = cur_pc;
        }
        return 0;
    case HMX_CVT_RS_UH_2X2:
    {
        /* Rs[10:9]: ch_sel, see hmx_fxp_convert_2x2(). */
        int ch_sel = (rs >> 9) & 0x3;
        hmx_fxp_convert_2x2(hmx_cfg, hmx, hmx->current_acc_set, relu,
                            bias_sel, fb_dst, ch_sel, cur_pc);
        if (acc_clear) {
            hmx->cvt_acc_clear_pending = 1;
            hmx->cvt_acc_clear_set = hmx->current_acc_set;
            hmx->cvt_acc_clear_pc = cur_pc;
        }
        return 0;
    }
    case HMX_CVT_RS_HF:
    {
        /*
         * Rs[6]: maxnorm, see hmx_fp16_fixup()/hmx_bf16_fixup(). Rs[7]:
         * is_bf16_out (BF16 output instead of FP16), gated the same
         * way as the matmul's BF16 select. Rs[8]: fp_rnd, the XFP
         * convert's output rounding bit (only meaningful on the XFP
         * path -- see hmx_fp_convert_xfp()'s doc comment). fb_dst/
         * fb_limit: relaxed-precision convert feedback, see
         * hmx_fp_convert_softfloat()'s doc comment.
         */
        int maxnorm = (rs >> 6) & 1;
        int is_bf16_out = ((rs >> HMX_CVT_RS_BF16_BIT) & 1) &&
            (hmx_cfg->mx_fp_acc_exp >= HMX_BF16_MIN_ACC_EXP);
        hmx_cvt_pipeline_begin(hmx, fb_dst, cur_pc);
        if (hmx_cfg->hmx_fp_uses_xfp) {
            int fp_rnd = (rs >> 8) & 1;
            hmx_fp_convert_xfp(env, hmx, hmx->current_acc_set,
                               /* is_f8 */ 0, relu, bias_sel, maxnorm,
                               /* fp8_odd_sel */ 0, is_bf16_out,
                               fb_dst, fb_limit, fp_rnd);
        } else {
            hmx_fp_convert_softfloat(env, hmx, hmx->current_acc_set,
                                     bias_sel, maxnorm, is_bf16_out,
                                     fb_dst, fb_limit);
        }
        if (acc_clear) {
            hmx->cvt_acc_clear_pending = 1;
            hmx->cvt_acc_clear_set = hmx->current_acc_set;
            hmx->cvt_acc_clear_pc = cur_pc;
        }
        return 0;
    }
    case HMX_CVT_RS_F8:
    {
        /*
         * Rs[6]: maxnorm. Rs[8]: fp_rnd. Rs[11]: fp8_odd_sel (which
         * half of the packed cvt_fp slot this call writes).
         * fb_dst/fb_limit: relaxed-precision convert feedback.
         *
         * F8 is v81-only (tag_rev_info.c.inc) and v81 always uses the
         * XFP path, so there is no SoftFloat F8 convert (hmx_config.c
         * checks both against mx_fp8_en).
         *
         * F8's age-pipeline shift happens unconditionally on every
         * F8 convert (unlike FP16/BF16's deferred cvt_fxp_pending
         * scheme), matching the reference's own call-site placement.
         */
        int maxnorm = (rs >> 6) & 1;
        int fp8_odd_sel = (rs >> 11) & 1;
        int fp_rnd = (rs >> 8) & 1;
        g_assert(hmx_cfg->mx_fp8_en);
        hmx->cvt_fp[2] = hmx->cvt_fp[1];
        hmx->cvt_fp[1] = hmx->cvt_fp[0];
        hmx_fp_convert_xfp(env, hmx, hmx->current_acc_set,
                           /* is_f8 */ 1, relu, bias_sel, maxnorm,
                           fp8_odd_sel, /* is_bf16_out */ 0,
                           fb_dst, fb_limit, fp_rnd);
        if (acc_clear) {
            hmx->cvt_acc_clear_pending = 1;
            hmx->cvt_acc_clear_set = hmx->current_acc_set;
            hmx->cvt_acc_clear_pc = cur_pc;
        }
        return 0;
    }
    default:
        return 0;
    }
}

/*
 * M8_commit_packet's HMX half: flush the deferred convert pipeline and
 * any deferred accumulator clear at the end of every packet that has
 * an HMX instruction (see translate.c's gen_commit_packet()). Mirrors
 * the reference's commit_regs + commit_mem.
 */
void HELPER(hmx_commit_packet)(CPUHexagonState *env)
{
    HmxState *hmx = env->hmx_state;

    hmx_flush_cvt_fxp(hmx);
    hmx_flush_acc_clear(env, hmx);
}

/*
 * Convert raw spatial address to linear CVT buffer index (0-63).
 * CM: 6 spatial bits at [10:5]; SM: 6 spatial bits at [10:7] and [1:0].
 */
static inline int hmx_raw_to_linear(int32_t raw, int is_cm)
{
    if (is_cm) {
        return (raw >> 5) & 0x3F;
    }
    return ((((uint32_t)raw >> 7) << 2) | (raw & 3)) & 0x3F;
}

/*
 * Write one FXP spatial "peg" (mx_cols output channels) to memory.
 * CM: channels at byte stride (mx_cols bytes per peg).
 * SM/2x2: channels at 4-byte stride (interleaved with spatial).
 */
static void hmx_store_fxp_peg(CPUHexagonState *env,
                              const HmxConfig *hmx_cfg,
                              HmxCvtStateFxp *cvt,
                              int linear_s, uint32_t base_addr,
                              int32_t mem_spatial, int fmt, uintptr_t ra)
{
    uint32_t pa = base_addr + (mem_spatial & 0x7FF);

    if (fmt == HMX_CVTST_CM) {
        g_assert((hmx_cfg->mx_cols & 3) == 0);
        for (int o = 0; o < (int)hmx_cfg->mx_cols; o += 4) {
            uint32_t w =
                (((cvt->data[linear_s][o + 0] >> 4) & 0xFF)) |
                (((cvt->data[linear_s][o + 1] >> 4) & 0xFF) << 8) |
                (((cvt->data[linear_s][o + 2] >> 4) & 0xFF) << 16) |
                (((cvt->data[linear_s][o + 3] >> 4) & 0xFF) << 24);
            cpu_stl_le_data_ra(env, pa + o, w, ra);
        }
    } else {
        for (int o = 0; o < (int)hmx_cfg->mx_cols; o++) {
            uint8_t val = (cvt->data[linear_s][o] >> 4) & 0xFF;
            cpu_stb_data_ra(env, pa + (o << 2), val, ra);
        }
    }
}

/*
 * Write one x-row of the store.
 *
 * The CVT buffer index uses a rotated accumulator index (x_acc_idx,
 * y_acc_idx) rather than the memory position (x_idx, y_idx); this
 * rotation accounts for the spatial split at x_offset.
 *
 * Age selection is based on X position relative to x_offset:
 *   x < x_offset  -> cvt_ages[before_state] (previous convert)
 *   x >= x_offset -> cvt_ages[0] (current convert)
 */
static void hmx_store_x_row(CPUHexagonState *env,
                            const HmxConfig *hmx_cfg,
                            HmxCvtStateFxp *cvt_ages,
                            uint32_t base_addr, int32_t y_idx,
                            int32_t y_acc_idx, uint32_t x_offset,
                            uint32_t tile_x_inc, int32_t xm,
                            int is_cm, int fmt, int before_state,
                            int32_t x_acc_offset, uintptr_t ra)
{
    int32_t x_idx, x_acc_idx;
    int s;

    /* BEFORE: x < x_offset, reads from the previous CVT age. */
    x_idx = 0;
    x_acc_idx = x_acc_offset;
    for (; x_idx < (int32_t)x_offset; ) {
        s = hmx_raw_to_linear(x_acc_idx | y_acc_idx, is_cm);
        hmx_store_fxp_peg(env, hmx_cfg, &cvt_ages[before_state],
                          s, base_addr, x_idx | y_idx, fmt, ra);
        x_idx = hmx_inc_with_spatial_mask(x_idx, tile_x_inc, xm);
        x_acc_idx = hmx_inc_with_spatial_mask(x_acc_idx, tile_x_inc, xm);
        if (!tile_x_inc) {
            break;
        }
    }

    /* AFTER: x >= x_offset, reads from the current CVT age. */
    x_acc_idx = 0;
    while (x_idx >= 0) {
        s = hmx_raw_to_linear(x_acc_idx | y_acc_idx, is_cm);
        hmx_store_fxp_peg(env, hmx_cfg, &cvt_ages[0],
                          s, base_addr, x_idx | y_idx, fmt, ra);
        x_idx = hmx_inc_with_spatial_mask(x_idx, tile_x_inc, xm);
        x_acc_idx = hmx_inc_with_spatial_mask(x_acc_idx, tile_x_inc, xm);
        if (!tile_x_inc) {
            break;
        }
    }
}

/*
 * M8_mxmem / M8_mxmem_deep / M8_mxmem_cm / M8_mxmem_cm_deep / M8_mxmem_2x2
 * - store the deferred convert pipeline's output to memory, with a
 * before/after spatial split at (y_offset, x_offset) derived from Rs/Rt
 * (see the reference's HELPER(hmx_cvt_store) for the full row-rotation
 * rationale, ported unchanged here). Only the FXP (CM/SM/2x2) formats
 * use that row-rotation logic; F8 is a separate, unconditional
 * full-buffer store (see the reference: F8 has no store-time spatial
 * select, only the convert-time fp8_odd_sel half-select), handled
 * before it.
 */
void HELPER(hmx_cvt_store)(CPUHexagonState *env, uint32_t rs, uint32_t rt,
                           uint32_t params)
{
    HmxState *hmx = env->hmx_state;
    const HmxConfig *hmx_cfg = hmx_cfg_from_env(env);
    int fmt = HMX_UNPACK_CVTST_FMT(params);
    int age = HMX_UNPACK_CVTST_AGE(params);
    uintptr_t ra = GETPC();

    g_assert(age < HMX_NUM_CVT_AGES);

    uint32_t base_addr = rs & 0xFFFFF800;

    /* Flush the pending conversion before reading the aged pipeline. */
    hmx_flush_cvt_fxp(hmx);
    hmx_flush_acc_clear(env, hmx);

    if (fmt == HMX_CVTST_F8) {
        g_assert(hmx_cfg->mx_fp8_en);
        /*
         * FP8 store: each cvt_fp slot packs two FP8 results (see
         * HmxCvtStateFp's comment in hmx_state.h): low byte = even
         * spatial (crouton 2s), high byte = odd spatial (crouton
         * 2s+1). The even/odd half selection happens at convert time
         * via fp8_odd_sel (Rs[11] on cvt.f8); the store unconditionally
         * emits both halves to the two adjacent crouton positions, no
         * store-time spatial select or row-rotation split.
         */
        HmxCvtStateFp *cvt = &hmx->cvt_fp[age];

        for (int s = 0; s < HMX_SPATIAL_DIM_FP; s++) {
            for (int o = 0; o < (int)hmx_cfg->mx_fp_cols; o++) {
                uint16_t packed = cvt->data[s][o];
                uint8_t f8_even = packed & 0xFF;
                uint8_t f8_odd = (packed >> 8) & 0xFF;
                int offset_even = hmx_act_offset_sm(s * 2, o);
                int offset_odd = hmx_act_offset_sm(s * 2 + 1, o);
                cpu_stb_data_ra(env, base_addr + offset_even, f8_even, ra);
                cpu_stb_data_ra(env, base_addr + offset_odd, f8_odd, ra);
            }
        }
        return;
    }

    int is_cm = (fmt == HMX_CVTST_CM);
    uint32_t sp_mask = is_cm ? HMX_SPATIAL_MASK_BITS_CM
                             : HMX_SPATIAL_MASK_BITS_SM;
    uint32_t tile_y_mask = rt & sp_mask;
    uint32_t tile_x_mask = (~rt) & sp_mask;
    uint32_t tile_x_inc =
        tile_x_mask ? (tile_x_mask & (-(int32_t)tile_x_mask)) : 0;
    uint32_t tile_y_inc =
        tile_y_mask ? (tile_y_mask & (-(int32_t)tile_y_mask)) : 0;
    uint32_t x_offset = rs & tile_x_mask;
    uint32_t y_offset = rs & tile_y_mask;
    int32_t xm = (int32_t)(tile_x_mask | (1u << 31));
    int32_t ym = (int32_t)(tile_y_mask | (1u << 31));

    /* BEFORE reads from previous CVT state: age=0->[1], age=1->[2]. */
    int before_state = 1 + age;

    int32_t x_acc_offset = 0;
    if (x_offset && tile_x_inc) {
        int32_t x_count = (int32_t)x_offset;
        while (x_count >= 0) {
            x_acc_offset =
                hmx_inc_with_spatial_mask(x_acc_offset, tile_x_inc, xm);
            x_count = hmx_inc_with_spatial_mask(x_count, tile_x_inc, xm);
        }
    }

    /* First y pass: y from y_offset onward. */
    int32_t y_idx = (int32_t)y_offset;
    int32_t y_acc_idx = 0;

    while (y_idx >= 0) {
        hmx_store_x_row(env, hmx_cfg, hmx->cvt_fxp, base_addr, y_idx,
                        y_acc_idx, x_offset, tile_x_inc, xm,
                        is_cm, fmt, before_state, x_acc_offset, ra);
        y_idx = hmx_inc_with_spatial_mask(y_idx, tile_y_inc, ym);
        y_acc_idx = hmx_inc_with_spatial_mask(y_acc_idx, tile_y_inc, ym);
        if (!tile_y_inc) {
            break;
        }
    }

    /* Second y pass: y from 0 to y_offset, address adjusted by dY. */
    if ((int32_t)y_offset > 0) {
        uint32_t dY = rt & 0xFFFFF800;
        if (dY) {
            base_addr += dY;
        }
        for (y_idx = 0; y_idx < (int32_t)y_offset; ) {
            hmx_store_x_row(env, hmx_cfg, hmx->cvt_fxp, base_addr,
                            y_idx, y_acc_idx, x_offset, tile_x_inc, xm,
                            is_cm, fmt, before_state, x_acc_offset, ra);
            y_idx = hmx_inc_with_spatial_mask(y_idx, tile_y_inc, ym);
            y_acc_idx = hmx_inc_with_spatial_mask(y_acc_idx, tile_y_inc, ym);
            if (!tile_y_inc) {
                break;
            }
        }
    }
}
