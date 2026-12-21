#include "qemu/osdep.h"
#include "cpu.h"
#include "qemu/error-report.h"
#include "tcg/tcg.h"
#include "exec/translation-block.h"
#include "tcg/tcg-op.h"
#include "exec/helper-proto.h"
#include "exec/helper-gen.h"
#include "exec/translator.h"
#include "anka_fabric.h"
#define HELPER_H "helper.h"
#include "exec/helper-info.c.inc"
#undef HELPER_H

static G_NORETURN void scalar_fault(CPUAnkaState *e, const char *reason);
static const char *fault_name(unsigned reason);
static void check_budget(CPUAnkaState *e)
{
    /* Bound retained Fabric history in the single-program diagnostic VM. */
    if (e->steps >= e->step_limit) {
        error_report("Anka64 diagnostic step limit");
        anka_stop(env_cpu(e), 1);
    }
}

void HELPER(anka_fetch)(CPUAnkaState *e, uint32_t word)
{
    check_budget(e);
    if (e->frames) {
        AfResult r = af_frame_prepare(e->machine, e->context, e->pc, word);
        if (r.status == AF_DENIED) {
            scalar_fault(e, "ArithmeticOperandKind");
        }
        if (r.status == AF_FAULT) {
            scalar_fault(e, fault_name(r.fault.reason));
        }
        if (r.status != AF_OK || r.value > 16) {
            error_report("Invalid protected scalar dispatch");
            anka_stop(env_cpu(e), 1);
        }
        e->dest = r.value;
        return;
    }
    AfResult r = af_fetch(e->machine, e->context, e->pc);
    if (r.status != AF_OK || r.value != word || e->pc >= e->length) {
        error_report("Anka64 fetch rejected at 0x%" PRIx64 " (status %u, reason %u)",
                     e->pc, r.status, r.fault.reason);
        anka_stop(env_cpu(e), 1);
    }
}

void HELPER(anka_flags)(CPUAnkaState *e, uint64_t a, uint64_t b, uint32_t sub)
{
    uint64_t r = sub ? a - b : a + b;
    e->z = r == 0;
    e->n = r >> 63;
    e->c = sub ? a >= b : r < a;
    e->v = ((sub ? (a ^ b) : ~(a ^ b)) & (a ^ r)) >> 63;
}

uint64_t HELPER(anka_branch)(CPUAnkaState *e, uint32_t cond, uint64_t dest)
{
    /* Match Cond::from_u8 including its unconditional default. */
    bool lt = e->n != e->v;
    bool conditions[] = { e->z, !e->z, lt, !lt, e->z || lt, !e->z && !lt,
                          !e->c, e->c, !e->c || e->z, e->c && !e->z };
    return cond >= ARRAY_SIZE(conditions) || conditions[cond] ? dest : e->pc + 4;
}

static void trace_step(CPUAnkaState *e, uint64_t next, const char *outcome)
{
    if (e->trace) {
        printf("%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t[", e->steps + 1, e->pc, next);
        for (int i = 0; i < 16; i++) {
            printf("%s%" PRIu64, i ? ", " : "", e->r[i]);
        }
        printf("]\t%u%u%u%u", e->z, e->n, e->c, e->v);
        if (e->frames) {
            printf("\t%u\t%u\t%u", e->mask, e->depth, e->returns);
            printf("\t%u\t%u\t%u\t%u\t%" PRIu64 "\t%u",
                   e->supervisor, e->enabled, e->events, e->cause, e->resume, e->pending);
        }
        printf("\t%s\n", outcome);
    }
}

/* Read back only after the guest stops, using the same context and grants.
 * Never inspect backing memory or bypass revocation for a diagnostic. */
static void dump_data(CPUAnkaState *e)
{
    if (!e->dump_data) {
        return;
    }
    for (unsigned offset = 0; offset < 4096; offset += 8) {
        AfResult r = af_load(e->machine, e->context, e->pc, 0x8000 + offset, 8);
        if (r.status != AF_OK) {
            printf("DATA denied %u %u\n", r.status, r.fault.reason);
            return;
        }
        if (offset == 0) {
            printf("DATA ");
        }
        for (unsigned i = 0; i < 8; i++) {
            printf("%02x", (unsigned)(r.value >> (8 * i)) & 255);
        }
    }
    printf("\n");
}

static G_NORETURN void scalar_fault(CPUAnkaState *e, const char *reason)
{
    trace_step(e, e->pc, reason);
    dump_data(e);
    error_report("Anka64 fault %s at 0x%" PRIx64, reason, e->pc);
    anka_stop(env_cpu(e), 1);
}

static void observe(CPUAnkaState *e, const AfFrameStep *s)
{
    memcpy(e->r, s->regs, sizeof(e->r));
    e->mask = s->mask;
    e->depth = s->depth;
    e->returns = s->returns;
    e->z = (s->flags >> 3) & 1;
    e->n = (s->flags >> 2) & 1;
    e->c = (s->flags >> 1) & 1;
    e->v = s->flags & 1;
    e->supervisor = s->supervisor;
    e->enabled = s->enabled;
    e->events = s->events;
    e->cause = s->cause;
    e->resume = s->resume;
    e->pending = s->pending;
}

static void commit_step(CPUAnkaState *e, uint64_t next, uint32_t halt, bool finished)
{
    /* Sample IRQs after retirement. Masked requests stay latched in Anka. */
    uint32_t sources = (e->steps + 1 == e->timer_after) |
                       ((e->steps + 1 == e->device_after) << 1);
    if (!finished && (sources || (e->pending && e->enabled))) {
        AfFrameStep s = af_frame_irq(e->machine, e->context, next, sources);
        if (s.result.status != AF_OK) {
            error_report("Protected event delivery rejected");
            anka_stop(env_cpu(e), 1);
        }
        observe(e, &s);
        next = s.result.value;
    }
    trace_step(e, next, halt ? "Halted" : "Continue");
    e->steps++;
    e->pc = next;
    if (e->steps == e->revoke_after && af_revoke(e->machine, e->text).status != AF_OK) {
        error_report("Anka64 test revocation failed");
        anka_stop(env_cpu(e), 1);
    }
    if (e->steps == e->data_revoke_after && af_revoke(e->machine, e->data).status != AF_OK) {
        error_report("Anka64 data revocation failed");
        anka_stop(env_cpu(e), 1);
    }
    if (halt) {
        dump_data(e);
        printf("Anka64 HALT pc=%" PRIu64 " steps=%" PRIu64 " r0=%" PRIu64 "\n",
               e->pc, e->steps, e->r[0]);
        fflush(stdout);
        anka_stop(env_cpu(e), 0);
    }
}

void HELPER(anka_commit)(CPUAnkaState *e, uint64_t next, uint32_t halt)
{
    if (e->frames) {
        uint32_t flags = e->z * 8 + e->n * 4 + e->c * 2 + e->v;
        uint64_t value = e->dest < 16 ? e->r[e->dest] : 0;
        AfResult r = af_frame_commit(e->machine, e->context, next, value, flags);
        if (r.status != AF_OK) {
            error_report("Protected scalar commit rejected");
            anka_stop(env_cpu(e), 1);
        }
        e->mask = r.value;
    }
    commit_step(e, next, halt, false);
}

G_NORETURN void HELPER(anka_invalid)(CPUAnkaState *e, uint32_t word)
{
    if (af_is_illegal(word)) {
        scalar_fault(e, "IllegalInstruction");
    }
    /* Raw execution has neither pointer frames nor outstanding events. */
    if (af_requires_frame(word)) {
        scalar_fault(e, "ControlFlowViolation");
    }
    error_report("Unsupported Anka64 instruction %08x at 0x%" PRIx64, word, e->pc);
    anka_stop(env_cpu(e), 1);
}

typedef struct DisasContext {
    DisasContextBase base;
    TCGv_i64 next;
    bool halt;
} DisasContext;
#include "decode-insn.c.inc"
#include "unsupported.inc"

static TCGv_i64 reg_load(int r)
{
    TCGv_i64 t = tcg_temp_new_i64();
    tcg_gen_ld_i64(t, tcg_env, offsetof(CPUAnkaState, r[r]));
    return t;
}

static void reg_store(int r, TCGv_i64 t)
{
    tcg_gen_st_i64(t, tcg_env, offsetof(CPUAnkaState, r[r]));
}

#include "integer.c.inc"
#include "memory.c.inc"

void HELPER(anka_frame)(CPUAnkaState *e, uint32_t word)
{
    check_budget(e);
    AfFrameStep s = af_frame_step(e->machine, e->context, e->pc, word);
    if (s.result.status == AF_FAULT) {
        scalar_fault(e, fault_name(s.result.fault.reason));
    }
    if (s.result.status != AF_OK) {
        error_report("Protected instruction dispatch rejected");
        anka_stop(env_cpu(e), 1);
    }
    observe(e, &s);
    commit_step(e, s.result.value, 0, s.finished);
    if (s.finished) {
        printf("Anka64 FRAME EXIT pc=%" PRIu64 " steps=%" PRIu64 " r0=%" PRIu64 "\n",
               e->pc, e->steps, e->r[0]);
        fflush(stdout);
        anka_stop(env_cpu(e), 0);
    }
}

static bool trans_MOVI(DisasContext *ctx, arg_MOVI *a)
{
    reg_store(a->rd, tcg_constant_i64(a->imm));
    return true;
}

static bool add(int rd, int rs1, TCGv_i64 b)
{
    TCGv_i64 x = reg_load(rs1), result = tcg_temp_new_i64();
    tcg_gen_add_i64(result, x, b);
    gen_helper_anka_flags(tcg_env, x, b, tcg_constant_i32(0));
    reg_store(rd, result);
    return true;
}

static bool trans_ADD(DisasContext *ctx, arg_ADD *a)
{
    return add(a->rd, a->rs1, reg_load(a->rs2));
}

static bool trans_ADDI(DisasContext *ctx, arg_ADDI *a)
{
    return add(a->rd, a->rs1, tcg_constant_i64(a->imm));
}

static bool trans_CMP(DisasContext *ctx, arg_CMP *a)
{
    gen_helper_anka_flags(tcg_env, reg_load(a->rs1), reg_load(a->rs2), tcg_constant_i32(1));
    return true;
}

static bool trans_B(DisasContext *ctx, arg_B *a)
{
    ctx->next = tcg_temp_new_i64();
    gen_helper_anka_branch(ctx->next, tcg_env, tcg_constant_i32(a->cond),
                           tcg_constant_i64(ctx->base.pc_next + a->off * 4));
    return true;
}

static bool trans_HALT(DisasContext *ctx, arg_HALT *a)
{
    ctx->halt = true;
    ctx->next = tcg_constant_i64(ctx->base.pc_next);
    return true;
}

/* TCG produces only the selected scalar destination. All other operations
 * use the worker's already fetched word and its live process context. */
void HELPER(anka_kernel)(CPUAnkaState *e, uint32_t word, uint32_t rd, uint64_t value)
{
    if (e->issued_word != word || !e->ticket || e->steps >= e->step_limit) {
        af_kernel_close(e->kernel);
        if (e->steps >= e->step_limit) {
            error_report("Kernel step limit %" PRIu64, e->step_limit);
        } else {
            error_report("Kernel ticket mismatch");
        }
        anka_stop(env_cpu(e), 1);
    }
    if (e->trace) {
        fprintf(e->console ? stderr : stdout, "KERNEL step=%" PRIu64 " pc=%" PRIu64 " word=%08x backend=%s\n",
               e->steps + 1, e->pc, word, rd < 16 ? "tcg" : "rust");
    }
    AfDispatch d = af_kernel_next(e->kernel, e->ticket, e->pc, word, rd, value);
    e->steps++;
    e->native_steps += rd < 16;
    if (d.status == AF_ISSUE && d.ticket && d.vector == e->vector &&
        d.value == e->length && !(d.pc & 3) &&
        (d.supervisor ? d.pc == e->vector :
         (d.pc < e->length || (e->mirror && d.pc >= e->vector + 16 &&
                               d.pc < e->vector + 32)))) {
        /* Populate only fetched words from the sealed code or launcher.
         * No metadata or guest data ever enters this translation mirror. */
        if (e->mirror) {
            uint64_t off = d.pc < e->length ? d.pc :
                ROUND_UP(e->length, 4096) + (d.pc - e->vector);
            stl_le_p(e->mirror + off, d.word);
        }
        e->pc = d.pc;
        e->issued_word = d.word;
        e->ticket = d.ticket;
        return;
    }
    e->ticket = 0;
    /* Publish only a completed application's finite byte stream. */
    if (e->console && d.status == AF_EXIT) {
        for (uint32_t i = 0; ; i++) {
            AfResult r = af_application_output(e->kernel, i);
            if (r.status == AF_OK && r.value == AF_CONSOLE_END) {
                break;
            }
            if (i >= e->console_limit || r.status != AF_OK || r.value > 255 ||
                fputc(r.value, stdout) == EOF) {
                af_kernel_close(e->kernel);
                error_report("Anka64 console output failed");
                anka_stop(env_cpu(e), 1);
            }
        }
        if (fflush(stdout) == EOF) {
            af_kernel_close(e->kernel);
            error_report("Anka64 console flush failed");
            anka_stop(env_cpu(e), 1);
        }
    }
    if (af_kernel_close(e->kernel).status != AF_OK || d.status != AF_EXIT) {
        const char *reason = d.status == AF_PROTECTION_FAULT ? "ProtectionFault" :
                             d.status == AF_SUPERVISOR_FAULT ? "SupervisorFault" :
                             "dispatch rejected";
        error_report("Anka64 kernel %s", reason);
        anka_stop(env_cpu(e), 1);
    }
    fprintf(e->console ? stderr : stdout, "Anka64 KERNEL EXIT code=%" PRIu64 " steps=%" PRIu64 " tcg=%" PRIu64 "\n",
           d.value, e->steps, e->native_steps);
    fflush(stdout);
    anka_stop(env_cpu(e), 0);
}

static void nothing(DisasContextBase *db, CPUState *cs) {}
static void start(DisasContextBase *db, CPUState *cs)
{
    tcg_gen_insn_start(db->pc_next);
}

static void translate(DisasContextBase *db, CPUState *cs)
{
    DisasContext *ctx = container_of(db, DisasContext, base);
    uint32_t word = translator_ldl(cpu_env(cs), db, db->pc_next);
    /* Profile and sealed image are immutable for the machine lifetime. */
    if (cpu_env(cs)->kernel) {
        uint32_t rd = af_kernel_dest(word);
        TCGv_i64 value = tcg_constant_i64(0);
        if (rd < 16) {
            if (!decode(ctx, word)) {
                gen_helper_anka_invalid(tcg_env, tcg_constant_i32(word));
            }
            value = reg_load(rd);
        }
        gen_helper_anka_kernel(tcg_env, tcg_constant_i32(word), tcg_constant_i32(rd), value);
        tcg_gen_exit_tb(NULL, 0);
    } else if (cpu_env(cs)->frames && (db->pc_next >= 4096 || af_frame_special(word))) {
        gen_helper_anka_frame(tcg_env, tcg_constant_i32(word));
        tcg_gen_exit_tb(NULL, 0);
    } else {
        gen_helper_anka_fetch(tcg_env, tcg_constant_i32(word));
        ctx->next = tcg_constant_i64(db->pc_next + 4);
        if (decode(ctx, word)) {
            gen_helper_anka_commit(tcg_env, ctx->next, tcg_constant_i32(ctx->halt));
            tcg_gen_exit_tb(NULL, 0);
        } else {
            gen_helper_anka_invalid(tcg_env, tcg_constant_i32(word));
        }
    }
    db->pc_next += 4;
    db->is_jmp = DISAS_NORETURN;
}

static const TranslatorOps ops = {
    .init_disas_context = nothing,
    .tb_start = nothing,
    .insn_start = start,
    .translate_insn = translate,
    .tb_stop = nothing,
};

void anka_translate(CPUState *cs, TranslationBlock *tb, int *max_insns,
                    vaddr pc, void *host_pc)
{
    DisasContext ctx = { 0 };
    *max_insns = 1;
    translator_loop(cs, tb, max_insns, pc, host_pc, &ops, &ctx.base);
}
