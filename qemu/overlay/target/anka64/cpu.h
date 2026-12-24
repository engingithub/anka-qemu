#ifndef ANKA64_CPU_H
#define ANKA64_CPU_H
#include "cpu-qom.h"
#include "exec/cpu-common.h"
#include "exec/cpu-defs.h"
#include "exec/cpu-interrupt.h"
#define CPU_RESOLVING_TYPE TYPE_ANKA64_CPU
typedef struct CPUArchState {
    uint64_t pc, r[16];
    uint32_t z, n, c, v;
    uint64_t steps;
    uint64_t machine, context, text, revoke_after;
    uint64_t step_limit, console_limit;
    uint32_t length, resource_window;
    uint64_t data, data_revoke_after;
    bool trace, dump_data, frames, started;
    uint32_t mask, depth, returns, dest;
    uint64_t initial_sp, timer_after, device_after;
    uint32_t supervisor, enabled, events, cause, pending;
    uint64_t resume;
    uint64_t kernel, ticket, vector, native_steps;
    uint32_t issued_word;
    uint64_t initial_pc;
    uint8_t *mirror;
    bool console;
    struct AnkaLinked *linked;
} CPUAnkaState;
struct ArchCPU {
    CPUState parent_obj;
    CPUAnkaState env;
};
struct AnkaCPUClass {
    CPUClass parent_class;
    DeviceRealize parent_realize;
    ResettablePhases parent_phases;
};
void anka_translate(CPUState *, TranslationBlock *, int *, vaddr, void *);
G_NORETURN void anka_stop(CPUState *cs, int status);
#endif
