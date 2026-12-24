#include "qemu/osdep.h"
#include "cpu.h"
#include "qapi/error.h"
#include "qemu/qemu-print.h"
#include "qemu/error-report.h"
#include "exec/translation-block.h"
#include "exec/cputlb.h"
#include "exec/page-protection.h"
#include "exec/target_page.h"
#include "hw/core/sysemu-cpu-ops.h"
#include "accel/tcg/cpu-ops.h"
#include "system/runstate.h"

static void set_pc(CPUState *cs, vaddr pc) { cpu_env(cs)->pc = pc; }
static vaddr get_pc(CPUState *cs) { return cpu_env(cs)->pc; }
static bool has_work(CPUState *cs) { return false; }
static bool irq(CPUState *cs, int requests) { return false; }
static int mmu(CPUState *cs, bool fetch) { return 0; }
static void init_tcg(void) {}

static void reset_hold(Object *obj, ResetType type)
{
    AnkaCPUClass *ac = ANKA64_CPU_GET_CLASS(obj);
    CPUAnkaState *env = cpu_env(CPU(obj));
    if (ac->parent_phases.hold) {
        ac->parent_phases.hold(obj, type);
    }
    /* Preserve the board-owned Fabric binding across resets. */
    memset(env, 0, offsetof(CPUAnkaState, machine));
}

static void realize(DeviceState *dev, Error **errp)
{
    CPUState *cs = CPU(dev);
    if (!cpu_exec_realizefn(cs, errp)) {
        return;
    }
    qemu_init_vcpu(cs);
    cpu_reset(cs);
    ANKA64_CPU_GET_CLASS(dev)->parent_realize(dev, errp);
}

static ObjectClass *by_name(const char *name)
{
    return !strcmp(name, "anka64") ? object_class_by_name("anka64-anka64-cpu") : NULL;
}

static void dump(CPUState *cs, FILE *out, int flags)
{
    CPUAnkaState *e = cpu_env(cs);
    qemu_fprintf(out, "PC=%016" PRIx64 " ZNCV=%u%u%u%u\n",
                 e->pc, e->z, e->n, e->c, e->v);
    for (int i = 0; i < 16; i++) {
        qemu_fprintf(out, "R%02d=%016" PRIx64 "%c", i, e->r[i], i % 4 == 3 ? '\n' : ' ');
    }
}

void anka_stop(CPUState *cs, int status)
{
    qemu_system_shutdown_request_with_code(SHUTDOWN_CAUSE_GUEST_SHUTDOWN, status);
    cs->halted = true;
    cs->exception_index = EXCP_HLT;
    cpu_loop_exit(cs);
}

static TCGTBCPUState state(CPUState *cs)
{
    return (TCGTBCPUState){ .pc = get_pc(cs) };
}

static void sync_tb(CPUState *cs, const TranslationBlock *tb)
{
    set_pc(cs, tb->pc);
}

static void restore(CPUState *cs, const TranslationBlock *tb, const uint64_t *data)
{
    set_pc(cs, data[0]);
}

/* A single immutable translation mirror. Guest data never uses this TLB. */
static bool fill(CPUState *cs, vaddr va, int size, MMUAccessType access,
                 int idx, bool probe, uintptr_t ra)
{
    CPUAnkaState *e = cpu_env(cs);
    /* The scalar resource helper checks execute authority on every TB
     * invocation. This range is only the backing for TCG lookup. */
    if (e->linked && access == MMU_INST_FETCH && va < e->resource_window) {
        vaddr page = va & TARGET_PAGE_MASK;
        tlb_set_page(cs, page, page, PAGE_EXEC, idx, TARGET_PAGE_SIZE);
        return true;
    }
    if (e->linked && (e->supervisor || e->vector == 0x4000) &&
        access == MMU_INST_FETCH &&
        (va & TARGET_PAGE_MASK) == 0x4000) {
        tlb_set_page(cs, 0x4000, 0x4000, PAGE_EXEC, idx, TARGET_PAGE_SIZE);
        return true;
    }
    if (e->kernel && access == MMU_INST_FETCH &&
        (va & TARGET_PAGE_MASK) == e->vector) {
        tlb_set_page(cs, e->vector, ROUND_UP(e->length, TARGET_PAGE_SIZE), PAGE_EXEC, idx, TARGET_PAGE_SIZE);
        return true;
    }
    if (access == MMU_INST_FETCH &&
        va < (e->kernel ? e->length : (e->frames ? 2 : 1) * TARGET_PAGE_SIZE)) {
        vaddr page = va & TARGET_PAGE_MASK;
        tlb_set_page(cs, page, page, PAGE_EXEC, idx, TARGET_PAGE_SIZE);
        return true;
    }
    if (probe) {
        return false;
    }
    error_report("Anka64 outside translation mirror at 0x%" PRIx64, (uint64_t)va);
    anka_stop(cs, 1);
}

static hwaddr debug_page(CPUState *cs, vaddr addr)
{
    return (hwaddr)-1;
}

static const SysemuCPUOps system_ops = {
    .has_work = has_work,
    .get_phys_page_debug = debug_page,
};
static const TCGCPUOps tcg_ops = {
    .initialize = init_tcg,
    .translate_code = anka_translate,
    .get_tb_cpu_state = state,
    .synchronize_from_tb = sync_tb,
    .restore_state_to_opc = restore,
    .mmu_index = mmu,
    .tlb_fill = fill,
    .cpu_exec_interrupt = irq,
    .cpu_exec_reset = cpu_reset,
    .cpu_exec_halt = has_work,
    .pointer_wrap = cpu_pointer_wrap_notreached,
};

static void class_init(ObjectClass *oc, const void *data)
{
    CPUClass *cc = CPU_CLASS(oc);
    AnkaCPUClass *ac = ANKA64_CPU_CLASS(oc);
    device_class_set_parent_realize(DEVICE_CLASS(oc), realize, &ac->parent_realize);
    resettable_class_set_parent_phases(RESETTABLE_CLASS(oc), NULL, reset_hold,
                                      NULL, &ac->parent_phases);
    cc->class_by_name = by_name;
    cc->set_pc = set_pc;
    cc->get_pc = get_pc;
    cc->dump_state = dump;
    cc->sysemu_ops = &system_ops;
    cc->tcg_ops = &tcg_ops;
}
static const TypeInfo types[] = {
    { .name = TYPE_ANKA64_CPU, .parent = TYPE_CPU, .abstract = true,
      .instance_size = sizeof(AnkaCPU), .instance_align = __alignof__(AnkaCPU),
      .class_size = sizeof(AnkaCPUClass), .class_init = class_init },
    { .name = "anka64-anka64-cpu", .parent = TYPE_ANKA64_CPU },
};
DEFINE_TYPES(types)
