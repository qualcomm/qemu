#define REQUIRE_ZIBI(ctx) do {                  \
    if (!ctx->cfg_ptr->ext_zibi) {              \
        return false;                           \
    }                                           \
} while (0)

static bool gen_immediate_branch(DisasContext *ctx, arg_bi *a, TCGCond cond)
{
    TCGLabel *label = gen_new_label();
    TCGv src1 = get_gpr(ctx, a->rs1, EXT_SIGN);
    TCGv imm2 = tcg_constant_tl(a->imm2);
    target_ulong orig_pc_save = ctx->pc_save;

    if (get_xl(ctx) == MXL_RV128) {
        TCGv src1h = get_gprh(ctx, a->rs1);
        TCGv imm2h = tcg_constant_tl(a->imm2 >= 0 ? 0 : -1);
        TCGv tmp = tcg_temp_new();

        cond = gen_compare_i128(false, tmp, src1, src1h, imm2, imm2h, cond);
        tcg_gen_brcondi_tl(cond, tmp, 0, label);
    } else {
        tcg_gen_brcond_tl(cond, src1, imm2, label);
    }

#ifndef CONFIG_USER_ONLY
    if (ctx->cfg_ptr->ext_smctr || ctx->cfg_ptr->ext_ssctr) {
        TCGv type = tcg_constant_tl(CTRDATA_TYPE_NONTAKEN_BRANCH);
        TCGv dest = tcg_temp_new();
        TCGv src = tcg_temp_new();

        gen_pc_plus_diff(src, ctx, 0);
        gen_pc_plus_diff(dest, ctx, ctx->cur_insn_len);
        gen_helper_ctr_add_entry(tcg_env, src, dest, type);
    }
#endif

    gen_goto_tb(ctx, 1, ctx->cur_insn_len);
    ctx->pc_save = orig_pc_save;

    gen_set_label(label);

    if (!riscv_cpu_allow_16bit_insn(ctx->cfg_ptr,
                                    ctx->priv_ver,
                                    ctx->misa_ext) &&
        (a->imm & 0x3)) {
        TCGv target_pc = tcg_temp_new();
        gen_pc_plus_diff(target_pc, ctx, a->imm);
        gen_exception_inst_addr_mis(ctx, target_pc);
    } else {
#ifndef CONFIG_USER_ONLY
        if (ctx->cfg_ptr->ext_smctr || ctx->cfg_ptr->ext_ssctr) {
            TCGv type = tcg_constant_tl(CTRDATA_TYPE_TAKEN_BRANCH);
            TCGv dest = tcg_temp_new();
            TCGv src = tcg_temp_new();

            gen_pc_plus_diff(src, ctx, 0);
            gen_pc_plus_diff(dest, ctx, a->imm);
            gen_helper_ctr_add_entry(tcg_env, src, dest, type);
        }
#endif
        gen_goto_tb(ctx, 0, a->imm);
    }
    ctx->pc_save = -1;
    ctx->base.is_jmp = DISAS_NORETURN;

    return true;
}

static bool trans_beqi(DisasContext *ctx, arg_beqi *a)
{
    REQUIRE_ZIBI(ctx);
    return gen_immediate_branch(ctx, a, TCG_COND_EQ);
}

static bool trans_bnei(DisasContext *ctx, arg_bnei *a)
{
    REQUIRE_ZIBI(ctx);
    return gen_immediate_branch(ctx, a, TCG_COND_NE);
}
