/* Diagnostic board: no direct QEMU data mapping, even for aligned accesses. */
static const char *fault_name(unsigned reason)
{
    switch (reason) {
    case AF_NO_CAPABILITY: return "NoCapability";
    case AF_STALE_GENERATION: return "StaleGeneration";
    case AF_WRONG_PERMISSION: return "WrongPermission";
    case AF_INVALID_OBJECT: return "InvalidObject";
    case AF_TRANSLATION: return "TranslationFault";
    case AF_CONTROL_FLOW: return "ControlFlowViolation";
    case AF_ILLEGAL_INSTRUCTION: return "IllegalInstruction";
    case AF_ALIGNMENT: return "AlignmentFault";
    case AF_INVALID_SPAN: return "InvalidSpan";
    case AF_LENGTH_MISMATCH: return "LengthMismatch";
    default: return "UnexpectedFabricFault";
    }
}

void HELPER(anka_mem)(CPUAnkaState *e, uint32_t rd, uint32_t rs1,
                      uint32_t displacement, uint32_t mode)
{
    unsigned width = mode & 0xff, kind = mode >> 8;
    int64_t delta = (int32_t)displacement;
    uint64_t base = e->r[rs1], value = e->r[rd], addr = base + delta;
    AfResult r;

    /* Detect unsigned wrap in either direction before calling Fabric. */
    if (delta < 0 ? addr > base : addr < base) {
        scalar_fault(e, "TranslationFault");
    }
    switch (kind) {
    case AF_READ:
        r = af_load(e->machine, e->context, e->pc, addr, width);
        break;
    case AF_WRITE:
        r = af_store(e->machine, e->context, e->pc, addr, width, value);
        break;
    case AF_ATOMIC:
        r = af_exchange(e->machine, e->context, e->pc, addr, value);
        break;
    default:
        g_assert_not_reached();
    }
    if (r.status == AF_FAULT) {
        scalar_fault(e, fault_name(r.fault.reason));
    }
    if (r.status != AF_OK) {
        error_report("Fabric memory API error %u", r.status);
        anka_stop(env_cpu(e), 1);
    }
    if (kind != AF_WRITE) {
        e->r[rd] = r.value;
    }
}

#define MEMORY(name, kind, width)                                          \
    static bool trans_##name(DisasContext *ctx, arg_##name *a)             \
    {                                                                      \
        gen_helper_anka_mem(tcg_env, tcg_constant_i32(a->rd),              \
                            tcg_constant_i32(a->rs1),                      \
                            tcg_constant_i32(a->imm),                      \
                            tcg_constant_i32(((kind) << 8) | (width)));    \
        return true;                                                       \
    }
MEMORY(LDB, AF_READ, 1)
MEMORY(LDH, AF_READ, 2)
MEMORY(LD, AF_READ, 8)
MEMORY(STB, AF_WRITE, 1)
MEMORY(STH, AF_WRITE, 2)
MEMORY(ST, AF_WRITE, 8)
MEMORY(XCHG, AF_ATOMIC, 8)
#undef MEMORY

uint64_t HELPER(anka_link)(CPUAnkaState *e, uint32_t is_ret)
{
    AfResult r = is_ret ? af_ret(e->machine, e->context, e->r[14])
                        : af_call(e->machine, e->context, e->pc);
    if (r.status == AF_DENIED) {
        scalar_fault(e, "ControlFlowViolation");
    }
    if (r.status != AF_OK) {
        error_report("Fabric control API error %u", r.status);
        anka_stop(env_cpu(e), 1);
    }
    return r.value;
}

static bool trans_CALL(DisasContext *ctx, arg_CALL *a)
{
    TCGv_i64 link = tcg_temp_new_i64();
    gen_helper_anka_link(link, tcg_env, tcg_constant_i32(0));
    reg_store(14, link);
    ctx->next = tcg_constant_i64(ctx->base.pc_next + a->off * 4);
    return true;
}

static bool trans_RET(DisasContext *ctx, arg_RET *a)
{
    ctx->next = tcg_temp_new_i64();
    gen_helper_anka_link(ctx->next, tcg_env, tcg_constant_i32(1));
    return true;
}
