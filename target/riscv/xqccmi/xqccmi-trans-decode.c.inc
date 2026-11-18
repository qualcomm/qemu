/*
 * RISC-V translation routines for the Xqccmi Extension.
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define REQUIRE_XQCCMI(ctx) do {        \
    if (!ctx->cfg_ptr->ext_xqccmi) {    \
        return false;                   \
    }                                   \
} while (0)

static bool trans_qc_cm_ilut(DisasContext *ctx, arg_qc_cm_ilut *a)
{
    CPURISCVState *env = cpu_env(ctx->cs);
    uint64_t entry;
    uint64_t second;
    target_ulong addr;
    uint32_t dec;
    int first_len;
    int second_len;
    bool is_double;
    bool has_second = false;
    bool resume;

    REQUIRE_XQCCMI(ctx);

    resume = ctx->ilut_resume;
    ctx->ilut_resume = false;

    dec = extract32(env->qc_itdec, 3, 11);
    is_double = a->index < dec;
    addr = env->qc_itba + (is_double ? a->index * 8 :
                           dec * 8 + (a->index - dec) * 4);
    entry = opcode_at(&ctx->base, addr);
    if (is_double) {
        entry |= (uint64_t)opcode_at(&ctx->base, addr + 4) << 32;
    }

    first_len = insn_len(entry);
    if (first_len > (is_double ? 6 : 4) ||
        ilut_is_pc_referencing(entry, first_len)) {
        gen_exception_illegal(ctx);
        return true;
    }

    if (first_len == 2 && extract16(entry >> 16, 0, 16) != 1) {
        second = entry >> 16;
        has_second = true;
    } else if (first_len == 4 && is_double &&
               extract16(entry >> 32, 0, 16) != 1) {
        second = entry >> 32;
        has_second = true;
    }

    if (has_second) {
        second_len = insn_len(second);
        if (first_len + second_len > (is_double ? 8 : 4) ||
            ilut_is_pc_referencing(second, second_len)) {
            gen_exception_illegal(ctx);
            return true;
        }
    } else if (first_len == 6 &&
               (!is_double || extract16(entry >> 48, 0, 16) != 1)) {
        gen_exception_illegal(ctx);
        return true;
    }

    ctx->ilut = true;
    ctx->ilut_has_second = has_second;
    ctx->ilut_second = false;
    if (!resume && !decode_ilut_insn(ctx, entry)) {
        gen_exception_illegal(ctx);
        ctx->ilut = false;
        return true;
    }
    if (ctx->base.is_jmp != DISAS_NEXT) {
        ctx->cur_insn_len = 2;
        ctx->ilut = false;
        return true;
    }
    if (has_second) {
        /*
         * A trap in the second payload must restore the qc.cm.ilut PC
         * with bit 0 set.
         */
        tcg_set_insn_start_param(ctx->base.insn_start, 0,
                                 ctx->base.pc_next | 1);
        ctx->ilut_second = true;
        gen_pc_plus_diff(cpu_pc, ctx, 1);
        ctx->insn_start_updated = false;
    }
    if (has_second && !decode_ilut_insn(ctx, second)) {
        gen_exception_illegal(ctx);
        ctx->ilut = false;
        return true;
    }

    /*
     * Payload execution changes the exception PC state.  End the TB here so
     * later PC-relative instructions do not use the ILUT PC as their base.
     */
    gen_ilut_exit(ctx);

    ctx->cur_insn_len = 2;
    ctx->ilut = false;
    return true;
}
