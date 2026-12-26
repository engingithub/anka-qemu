#ifndef ANKA_LINKED_H
#define ANKA_LINKED_H

/* Two-function hardware profile. Guest code cannot address the descriptors,
 * return stack or pointer provenance via the CPU's scalar registers. */
#define BANK 4096
#define LOCALS (BANK / 16)
#define SP 15
#define LR 14
#define FP 13

typedef struct {
    uint32_t start, end, size;
    bool scalar[LOCALS];
} Layout;

typedef struct {
    uint32_t layout, base, scope;
    uint64_t fp, lr;
} Activation;

typedef struct {
    uint32_t scope, slot, offset;
} Tag;

typedef struct {
    uint64_t id, grant[2], context;
    bool mapped[2], published;
} LaunchDomain;

#include "resources.h"

typedef struct {
    uint32_t id, len;
    uint8_t data[16];
} HeapCell;

typedef struct AnkaLinked {
    struct FpReplay *replay;
    HeapCell heap[2];
    uint32_t heap_serial;
    Resources *resources;
    struct AnkaLinked *sealed;
    LaunchDomain domain;
    uint64_t last_id;
    uint8_t code[BANK], stack[BANK], initialized[BANK];
    Layout layout[2];
    Activation active[2];
    Tag tags[6];
    Tag spill[2]; /* C02 local 1, private to each active frame. */
    uint32_t serial, pending, generation, bound_generation;
    uint64_t return_pc, inputs[2], inject_pc;
    bool entering, leaving, stale, drop;
    /* Optional supervisor bank and one outstanding hardware event. */
    uint8_t rom[BANK];
    uint64_t page[512], args[6], used, revoke, reads, size, vector;
    CPUAnkaState frozen;
    /* K4 scalar banks. No guest access to saved PCs or flags. */
    CPUAnkaState banks[3];
    uint64_t boundary[4], ticks, irqs, data;
    unsigned slot, selected;
    /* Each protected user has a private frame machine. Only the
     * controller can select it. Guests cannot address these pointers. */
    struct AnkaLinked *controller, *users[3];
    bool protected_jobs, timer_frame[3];
    uint64_t reply_op, event_serial, ticket[3], result[3][2];
    bool ready[3];
    unsigned park_fault;
    bool contexts, launched[3], pending_event[3];
    bool reset, event;
    struct AnkaLinked *snapshot;
    CPUAnkaState saved_cpu;
} AnkaLinked;

#endif
