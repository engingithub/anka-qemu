/* Protected operands pass af_frame_prepare before scalar arithmetic. */
enum CheckedOp {
    OP_DIV, OP_REM, OP_UDIV, OP_UREM, OP_ADDV, OP_SUBV, OP_MULV,
    OP_SHLV, OP_LSLV, OP_ASRV, OP_LSRV
};

uint64_t HELPER(anka_checked)(CPUAnkaState *e, uint64_t a, uint64_t b, uint32_t op)
{
    int64_t x = a, y = b, result;

    switch (op) {
    case OP_DIV:
    case OP_REM:
    case OP_UDIV:
    case OP_UREM:
        if (b == 0) {
            scalar_fault(e, "DivideByZero");
        }
        if (op == OP_UDIV) {
            return a / b;
        }
        if (op == OP_UREM) {
            return a % b;
        }
        /* INT64_MIN % -1 also faults in Anka and is undefined in C. */
        if (x == INT64_MIN && y == -1) {
            scalar_fault(e, "ArithmeticOverflow");
        }
        return op == OP_DIV ? x / y : x % y;
    case OP_ADDV:
        if (__builtin_add_overflow(x, y, &result)) {
            scalar_fault(e, "ArithmeticOverflow");
        }
        return result;
    case OP_SUBV:
        if (__builtin_sub_overflow(x, y, &result)) {
            scalar_fault(e, "ArithmeticOverflow");
        }
        return result;
    case OP_MULV:
        if (__builtin_mul_overflow(x, y, &result)) {
            scalar_fault(e, "ArithmeticOverflow");
        }
        return result;
    case OP_SHLV:
    case OP_LSLV:
    case OP_ASRV:
    case OP_LSRV:
        if (b >= 64) {
            scalar_fault(e, "ArithmeticShift");
        }
        if (op == OP_SHLV && a > ((uint64_t)INT64_MAX >> b)) {
            scalar_fault(e, "ArithmeticOverflow");
        }
        if (op == OP_ASRV) {
            return x >> b;
        }
        return op == OP_LSRV ? a >> b : a << b;
    default:
        g_assert_not_reached();
    }
}

#define CHECKED(name)                                                        \
    static bool trans_##name(DisasContext *ctx, arg_##name *a)               \
    {                                                                        \
        TCGv_i64 result = tcg_temp_new_i64();                                \
        if (a->func != 0) {                                                  \
            return false;                                                    \
        }                                                                    \
        gen_helper_anka_checked(result, tcg_env, reg_load(a->rs1),            \
                                reg_load(a->rs2), tcg_constant_i32(OP_##name)); \
        reg_store(a->rd, result);                                            \
        return true;                                                         \
    }
CHECKED(DIV)
CHECKED(REM)
CHECKED(UDIV)
CHECKED(UREM)
CHECKED(ADDV)
CHECKED(SUBV)
CHECKED(MULV)
CHECKED(SHLV)
CHECKED(LSLV)
CHECKED(ASRV)
CHECKED(LSRV)
#undef CHECKED

static bool trans_MOV(DisasContext *ctx, arg_MOV *a)
{
    reg_store(a->rd, reg_load(a->rs1));
    return true;
}

static bool trans_LEA(DisasContext *ctx, arg_LEA *a)
{
    TCGv_i64 r = reg_load(a->rs1);
    tcg_gen_addi_i64(r, r, a->imm);
    reg_store(a->rd, r);
    return true;
}

static bool trans_NOP(DisasContext *ctx, arg_NOP *a)
{
    return true;
}

static bool subtract(int rd, int rs1, TCGv_i64 b)
{
    TCGv_i64 x = reg_load(rs1), result = tcg_temp_new_i64();
    tcg_gen_sub_i64(result, x, b);
    gen_helper_anka_flags(tcg_env, x, b, tcg_constant_i32(1));
    reg_store(rd, result);
    return true;
}

static bool trans_SUB(DisasContext *ctx, arg_SUB *a)
{
    return subtract(a->rd, a->rs1, reg_load(a->rs2));
}

static bool trans_SUBI(DisasContext *ctx, arg_SUBI *a)
{
    return subtract(a->rd, a->rs1, tcg_constant_i64(a->imm));
}

static bool trans_CMPI(DisasContext *ctx, arg_CMPI *a)
{
    gen_helper_anka_flags(tcg_env, reg_load(a->rs1), tcg_constant_i64(a->imm),
                          tcg_constant_i32(1));
    return true;
}

/* Logical operations, wrapping multiply and masked shifts share Z/N flags. */
static bool logical(int rd, int rs1, TCGv_i64 b,
                    void (*gen)(TCGv_i64, TCGv_i64, TCGv_i64))
{
    TCGv_i64 result = tcg_temp_new_i64();
    TCGv_i32 bit = tcg_temp_new_i32();
    TCGv_i64 tmp = tcg_temp_new_i64();
    gen(result, reg_load(rs1), b);
    reg_store(rd, result);
    tcg_gen_setcondi_i64(TCG_COND_EQ, tmp, result, 0);
    tcg_gen_extrl_i64_i32(bit, tmp);
    tcg_gen_st_i32(bit, tcg_env, offsetof(CPUAnkaState, z));
    tcg_gen_shri_i64(tmp, result, 63);
    tcg_gen_extrl_i64_i32(bit, tmp);
    tcg_gen_st_i32(bit, tcg_env, offsetof(CPUAnkaState, n));
    tcg_gen_st_i32(tcg_constant_i32(0), tcg_env, offsetof(CPUAnkaState, c));
    tcg_gen_st_i32(tcg_constant_i32(0), tcg_env, offsetof(CPUAnkaState, v));
    return true;
}

static TCGv_i64 shift_count(int reg)
{
    TCGv_i64 count = reg_load(reg);
    tcg_gen_andi_i64(count, count, 63);
    return count;
}

#define LOGICAL(name, operand, gen)                                         \
    static bool trans_##name(DisasContext *ctx, arg_##name *a)              \
    {                                                                       \
        return logical(a->rd, a->rs1, operand, gen);                        \
    }
LOGICAL(AND, reg_load(a->rs2), tcg_gen_and_i64)
LOGICAL(OR, reg_load(a->rs2), tcg_gen_or_i64)
LOGICAL(XOR, reg_load(a->rs2), tcg_gen_xor_i64)
LOGICAL(MUL, reg_load(a->rs2), tcg_gen_mul_i64)
LOGICAL(SHL, shift_count(a->rs2), tcg_gen_shl_i64)
LOGICAL(SHR, shift_count(a->rs2), tcg_gen_shr_i64)
LOGICAL(ASR, shift_count(a->rs2), tcg_gen_sar_i64)
LOGICAL(ANDI, tcg_constant_i64(a->imm), tcg_gen_and_i64)
LOGICAL(ORI, tcg_constant_i64(a->imm), tcg_gen_or_i64)
LOGICAL(XORI, tcg_constant_i64(a->imm), tcg_gen_xor_i64)
#undef LOGICAL
