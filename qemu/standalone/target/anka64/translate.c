#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "cpu.h"
#include "linked.h"
#include "qemu/error-report.h"
#include "exec/translation-block.h"
#include "tcg/tcg.h"
#include "tcg/tcg-op.h"
#include "exec/helper-proto.h"
#include "exec/helper-gen.h"
#include "exec/translator.h"
#define HELPER_H "helper.h"
#include "exec/helper-info.c.inc"
#undef HELPER_H

static G_NORETURN void fault(CPUAnkaState *e, const char *reason)
{
    AnkaLinked *m = e->linked;
    if (m->snapshot &&
        !memcmp(&m->saved_cpu, e, sizeof(*e)) &&
        !memcmp(m->snapshot, m, offsetof(AnkaLinked, snapshot))) {
        error_report("ATOMIC");
    }
    error_report("FAULT pc=%" PRIu64 " steps=%" PRIu64 " %s",
                 e->pc, e->steps, reason);
    anka_stop(env_cpu(e), 1);
}

void HELPER(anka_invalid)(CPUAnkaState *e)
{
    fault(e, "unsupported");
}

static bool tagged(CPUAnkaState *e, unsigned r)
{
    return r < 12 && e->linked->tags[r / 2].scope;
}

static void clear_pair(CPUAnkaState *e, unsigned r)
{
    if (r < 12) {
        e->linked->tags[r / 2].scope = 0;
    }
}

static uint64_t handle(Tag t)
{
    return ((uint64_t)t.scope << 32) | (t.slot + 1);
}

static void install_pair(CPUAnkaState *e, unsigned r, Tag t)
{
    if ((r & 1) || r > 10) {
        fault(e, "pair");
    }
    e->linked->tags[r / 2] = t;
    e->r[r] = handle(t);
    e->r[r + 1] = t.offset;
}

static HeapCell *heap_cell(CPUAnkaState *e, Tag t);

/* Address words alone never convey authority. The scope must still
 * belong to a live activation, including for references into the caller. */
static Tag pointer(CPUAnkaState *e, unsigned r)
{
    AnkaLinked *m = e->linked;
    if ((r & 1) || !tagged(e, r)) {
        fault(e, "tag");
    }
    Tag t = m->tags[r / 2];
    if (e->r[r] != handle(t) || e->r[r + 1] != t.offset) {
        fault(e, "bits");
    }
    if (t.slot >= LOCALS) {
        heap_cell(e, t);
        return t;
    }
    for (unsigned i = 0; i < e->depth; ++i) {
        if (m->active[i].scope == t.scope) {
            return t;
        }
    }
    fault(e, "retired");
}

static bool scalar_local(AnkaLinked *m, Activation *a, Tag t)
{
    Layout *l = &m->layout[a->layout];
    return t.slot < LOCALS && t.scope == a->scope && t.slot * 16 >= a->base &&
           t.slot * 16 < a->base + l->size &&
           l->scalar[t.slot - a->base / 16];
}

#include "heap.c.inc"
#include "service.c.inc"

void HELPER(anka_fetch)(CPUAnkaState *e, uint32_t w)
{
    AnkaLinked *m = e->linked;
    unsigned op = w >> 26;
    if (m->contexts || e->supervisor || e->steps >= e->step_limit || e->pc % 4 || e->pc >= e->length ||
        ldl_le_p(m->code + e->pc) != w) {
        fault(e, "fetch");
    }
    if (m->entering) {
        if (e->pc != m->layout[m->pending].start || w != (0xb0000000 | m->pending)) {
            fault(e, "entry");
        }
    } else if (m->leaving) {
        if (w != 0xe0000000) {
            fault(e, "return");
        }
    } else {
        Layout *l = &m->layout[m->active[e->depth - 1].layout];
        if (e->pc < l->start || e->pc >= l->end || op == 0x2c || op == 0x38) {
            fault(e, "control");
        }
    }
    if (op == 0x15 && tagged(e, (w >> 18) & 15)) {
        fault(e, "operand");
    }
    if (m->controller) {
        unsigned mask = 0;
        for (unsigned i = 0; i < 6; ++i) {
            mask |= !!m->tags[i].scope << i;
        }
        printf("USER %u:%" PRIu64 ":%u:%u:%" PRIu64 " %08x\n",
               m->controller->slot, e->pc, mask, e->depth,
               e->returns ? m->return_pc : 0, w);
    }
    e->issued_word = w;
    /* Diagnostic injection only removes authority. Snapshot after the
     * injection so a failed access must preserve all guest-visible state. */
    if (e->pc == m->inject_pc && (m->drop || m->stale)) {
        unsigned rs = (w >> 18) & 15;
        if ((op != 0x2a && op != 0x2b) || !tagged(e, rs)) {
            fault(e, "injection");
        }
        if (m->drop) {
            clear_pair(e, rs);
        } else {
            m->generation++;
        }
        m->snapshot = g_memdup2(m, sizeof(*m));
        memcpy(&m->saved_cpu, e, sizeof(*e));
    }
    if (m->generation != m->bound_generation) {
        fault(e, "generation");
    }
}

void HELPER(anka_commit)(CPUAnkaState *e, uint64_t next)
{
    AnkaLinked *m = e->linked;
    if ((e->issued_word >> 26) == 0x16) {
        clear_pair(e, (e->issued_word >> 22) & 15);
    }
    if (m->controller) {
        if (m->leaving && !e->depth) {
            fault(e, "missing exit");
        }
        e->steps++;
        e->pc = next;
        if (m->controller->page[6] &&
            ++m->controller->ticks >= m->controller->page[6]) {
            park_user(e, true);
        }
        return;
    }
    printf("STEP %" PRIu64 " %08x %" PRIu64 " %u %u\n",
           e->pc, e->issued_word, next, e->depth, e->returns);
    e->steps++;
    e->pc = next;
    if (m->leaving && !e->depth) {
        if ((m->size && e->r[10] != m->inputs[0]) ||
            e->returns || e->r[SP] != 2 * BANK || e->r[FP] || e->r[LR] ||
            !buffer_is_zero(m->stack, BANK)) {
            fault(e, "retirement");
        }
        for (int i = 0; i < 6; ++i) {
            if (m->tags[i].scope) {
                fault(e, "alias");
            }
        }
        if (!buffer_is_zero((uint8_t *)m->heap, sizeof(m->heap))) {
            fault(e, "heap leak");
        }
        printf("EXIT %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
               next, e->steps, e->r[0], e->r[5]);
        fflush(stdout);
        anka_stop(env_cpu(e), 0);
    }
}

void HELPER(anka_cmp)(CPUAnkaState *e, uint64_t a, uint64_t b)
{
    uint64_t r = a - b;
    e->z = r == 0;
    e->n = r >> 63;
    e->c = a >= b;
    e->v = ((a ^ b) & (a ^ r)) >> 63;
}

uint64_t HELPER(anka_branch)(CPUAnkaState *e, uint32_t cond, uint64_t dest)
{
    AnkaLinked *m = e->linked;
    Layout *l = &m->layout[m->active[e->depth - 1].layout];
    uint64_t next = (cond == 15 || (cond == 0 ? e->z : !e->z)) ? dest : e->pc + 4;
    if (next < l->start || next >= l->end) {
        fault(e, "branch");
    }
    return next;
}

static void access_local(CPUAnkaState *e, unsigned rd, unsigned rs,
                         unsigned width, bool write)
{
    AnkaLinked *m = e->linked;
    Tag t = pointer(e, rs);
    if (t.slot >= LOCALS) {
        HeapCell *h = heap_cell(e, t);
        if (width > h->len || t.offset > h->len - width || t.offset % width ||
            (write && tagged(e, rd))) {
            fault(e, "heap bounds");
        }
        if (write) {
            stn_le_p(h->data + t.offset, width, e->r[rd]);
        } else {
            uint64_t v = ldn_le_p(h->data + t.offset, width);
            clear_pair(e, rd);
            e->r[rd] = v;
        }
        return;
    }
    unsigned addr = t.slot * 16 + t.offset;

    bool scalar = false;
    for (unsigned i = 0; i < e->depth; ++i) {
        scalar |= scalar_local(m, &m->active[i], t);
    }
    if (!scalar || t.offset > 16 - width || addr % width || addr > BANK - width ||
        (write && tagged(e, rd))) {
        fault(e, "bounds");
    }
    /* Complete all checks before updating a byte or a destination register. */
    if (write) {
        stn_le_p(m->stack + addr, width, e->r[rd]);
        memset(m->initialized + addr, 1, width);
    } else {
        if (memchr(m->initialized + addr, 0, width)) {
            fault(e, "uninitialized");
        }
        clear_pair(e, rd);
        e->r[rd] = ldn_le_p(m->stack + addr, width);
    }
}

#include "replay.h"
#include "fp-step.c.inc"

void HELPER(anka_protected)(CPUAnkaState *e, uint32_t w)
{
    AnkaLinked *m = e->linked;
    unsigned rd = (w >> 22) & 15, rs = (w >> 18) & 15, rt = (w >> 14) & 15;
    unsigned op = w >> 26;
    uint64_t next = e->pc + 4;
    if (m->replay) {
        fp_step(e, w);
        return;
    }
    Activation *a = e->depth ? &m->active[e->depth - 1] : NULL;
    Layout *l = a ? &m->layout[a->layout] : NULL;

    switch (op) {
    case 0x2c: { /* PFRAME */
        unsigned i = m->pending;
        uint32_t size = m->layout[i].size;
        if (e->depth >= 2 || e->depth != e->returns || e->r[SP] < BANK + size) {
            fault(e, "frame");
        }
        uint32_t base = e->r[SP] - BANK - size;
        m->active[e->depth++] = (Activation){i, base, ++m->serial, e->r[FP], e->r[LR]};
        e->r[FP] = e->r[SP] = BANK + base;
        m->entering = false;
        break;
    }
    case 0x2d: { /* PLOCAL */
        unsigned i = w & 0x3ffff;
        if (rs || i >= l->size / 16 ||
            (!l->scalar[i] && (i != 1 || rd != 10))) {
            fault(e, "local");
        }
        install_pair(e, rd, (Tag){a->scope, a->base / 16 + i, 0});
        break;
    }
    case 0x26: /* PMOV */
        if (w & 0x3ffff) {
            fault(e, "encoding");
        }
        install_pair(e, rd, pointer(e, rs));
        break;
    case 0x28: /* PLOAD */
    case 0x29: { /* PSTORE */
        Tag cell = pointer(e, rs);
        Tag *saved = &m->spill[e->depth - 1];
        unsigned addr = a->base + 16;
        if ((w & 0x3ffff) || cell.offset || cell.scope != a->scope ||
            l->size < 32 || l->scalar[1] || cell.slot * 16 != addr) {
            fault(e, "spill cell");
        }
        if (op == 0x29) {
            Tag t = pointer(e, rd);
            if (!scalar_local(m, a, t)) {
                fault(e, "spill source");
            }
            stq_le_p(m->stack + addr, handle(t));
            stq_le_p(m->stack + addr + 8, t.offset);
            memset(m->initialized + addr, 1, 16);
            *saved = t;
        } else {
            if (!scalar_local(m, a, *saved) ||
                memchr(m->initialized + addr, 0, 16) ||
                ldq_le_p(m->stack + addr) != handle(*saved) ||
                ldq_le_p(m->stack + addr + 8) != saved->offset) {
                fault(e, "spill tag");
            }
            install_pair(e, rd, *saved);
        }
        break;
    }
    case 0x27: { /* PADD allows one-past but a subsequent access does not. */
        Tag t = pointer(e, rs);
        int64_t delta = e->r[rt];
        int64_t length = t.slot >= LOCALS ? heap_cell(e, t)->len : 16;
        if ((w & 0x3fff) || rt > 12 || tagged(e, rt) ||
            delta < -(int64_t)t.offset || delta > length - t.offset) {
            fault(e, "offset");
        }
        t.offset += delta;
        install_pair(e, rd, t);
        break;
    }
    case 0x2a:
    case 0x2b:
        if (rd > 12 || (w & 0x3fffc)) {
            fault(e, "encoding");
        }
        access_local(e, rd, rs, 1u << (w & 3), op == 0x2b);
        break;
    case 0x32: { /* CALL */
        unsigned i = 1 - a->layout;
        uint64_t target = e->pc + sextract32(w, 0, 22) * 4;
        if (rd || e->depth != 1 || e->returns || next >= l->end ||
            target != m->layout[i].start) {
            fault(e, "call");
        }
        m->return_pc = e->r[LR] = next;
        e->returns = 1;
        m->pending = i;
        m->entering = true;
        next = target;
        break;
    }
    case 0x2e: /* PUNFRAME */
        if (w != 0xb8000000 || next >= l->end ||
            ldl_le_p(m->code + next) != 0xe0000000) {
            fault(e, "unframe");
        }
        m->spill[e->depth - 1] = (Tag){0};
        memset(m->stack + a->base, 0, l->size);
        memset(m->initialized + a->base, 0, l->size);
        for (int i = 0; i < 6; ++i) {
            if (m->tags[i].slot < LOCALS && m->tags[i].scope == a->scope) {
                m->tags[i].scope = 0;
            }
        }
        e->r[SP] += l->size;
        e->r[FP] = a->fp;
        e->r[LR] = a->lr;
        e->depth--;
        m->leaving = true;
        break;
    case 0x38: /* RET */
        if (e->returns != 1 || e->r[LR] != m->return_pc || !l ||
            m->return_pc < l->start || m->return_pc >= l->end) {
            fault(e, "return");
        }
        next = m->return_pc;
        e->returns = 0;
        m->leaving = false;
        break;
    default:
        fault(e, "unsupported");
    }
    HELPER(anka_commit)(e, next);
}

typedef struct {
    DisasContextBase base;
    uint32_t word;
} DisasContext;
#include "decode-insn.c.inc"

static void advance(DisasContext *ctx)
{
    gen_helper_anka_commit(tcg_env, tcg_constant_i64(ctx->base.pc_next + 4));
}

static bool trans_MOVI(DisasContext *ctx, arg_MOVI *a)
{
    if (a->rd > 12 || a->rs1) {
        return false;
    }
    tcg_gen_st_i64(tcg_constant_i64(a->imm), tcg_env,
                   offsetof(CPUAnkaState, r[a->rd]));
    advance(ctx);
    return true;
}

static bool trans_CMPI(DisasContext *ctx, arg_CMPI *a)
{
    if (a->rd) {
        return false;
    }
    TCGv_i64 value = tcg_temp_new_i64();
    tcg_gen_ld_i64(value, tcg_env, offsetof(CPUAnkaState, r[a->rs1]));
    gen_helper_anka_cmp(tcg_env, value, tcg_constant_i64(a->imm));
    advance(ctx);
    return true;
}

static bool trans_B(DisasContext *ctx, arg_B *a)
{
    if (a->cond > 1 && a->cond != 15) {
        return false;
    }
    TCGv_i64 next = tcg_temp_new_i64();
    gen_helper_anka_branch(next, tcg_env, tcg_constant_i32(a->cond),
                           tcg_constant_i64(ctx->base.pc_next + a->off * 4));
    gen_helper_anka_commit(tcg_env, next);
    return true;
}

#define PROTECTED(name)                                                 \
    static bool trans_##name(DisasContext *ctx, arg_##name *a)           \
    {                                                                   \
        gen_helper_anka_protected(tcg_env, tcg_constant_i32(ctx->word)); \
        return true;                                                    \
    }

PROTECTED(PFRAME)
PROTECTED(PLOCAL)
PROTECTED(PMOV)
PROTECTED(PLOAD)
PROTECTED(PSTORE)
PROTECTED(PADD)
PROTECTED(PREAD)
PROTECTED(PWRITE)
PROTECTED(PUNFRAME)
PROTECTED(CALL)
PROTECTED(RET)

static void translate(DisasContextBase *db, CPUState *cs)
{
    DisasContext *ctx = container_of(db, DisasContext, base);
    if (cpu_env(cs)->linked->resources) {
        /* Fetch through the active mapping in the helper, even on a TB hit. */
        gen_helper_anka_supervisor(tcg_env, tcg_constant_i32(0));
        tcg_gen_exit_tb(NULL, 0);
        db->pc_next += 4;
        db->is_jmp = DISAS_NORETURN;
        return;
    }
    ctx->word = translator_ldl(cpu_env(cs), db, db->pc_next);
    if (cpu_env(cs)->linked->replay) {
        gen_helper_anka_protected(tcg_env, tcg_constant_i32(ctx->word));
    } else if (db->pc_next >= 0x4000 || ctx->word == 0xe4000000) {
        gen_helper_anka_supervisor(tcg_env, tcg_constant_i32(ctx->word));
    } else {
        gen_helper_anka_fetch(tcg_env, tcg_constant_i32(ctx->word));
        if (!decode(ctx, ctx->word)) {
            gen_helper_anka_invalid(tcg_env);
        }
    }
    tcg_gen_exit_tb(NULL, 0);
    db->pc_next += 4;
    db->is_jmp = DISAS_NORETURN;
}

static void nothing(DisasContextBase *db, CPUState *cs) {}
static void start(DisasContextBase *db, CPUState *cs)
{
    tcg_gen_insn_start(db->pc_next);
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
