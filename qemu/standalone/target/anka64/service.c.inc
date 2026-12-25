/* Included by translate.c. User provenance and activations stay inaccessible
 * to supervisor instructions. Only the event aperture can sample a span. */
static bool span_ok(AnkaLinked *m)
{
    CPUAnkaState *u = &m->frozen;
    Tag t = m->tags[1];
    uint64_t n = u->r[4];
    if (!m->event || !t.scope || t.slot >= LOCALS ||
        m->generation != m->bound_generation ||
        (m->revoke && m->reads >= m->revoke) ||
        u->r[2] != handle(t) || u->r[3] != t.offset ||
        n > 8 || t.offset > 16 - n) {
        return false;
    }
    for (unsigned i = 0; i < u->depth; ++i) {
        Activation *a = &m->active[i];
        if (scalar_local(m, a, t)) {
            return !memchr(m->initialized + t.slot * 16 + t.offset, 0, n);
        }
    }
    return false;
}

static uint64_t port_load(CPUAnkaState *e, unsigned i)
{
    AnkaLinked *m = e->linked;
    if (i >= 48 || (m->reset && i < 8) || (m->event && i < 10)) {
        return m->page[i];
    }
    if (m->event && (i == 10 || (i >= 32 && i <= 40))) {
        return span_ok(m);
    }
    if (i >= 11 && i <= 18 && span_ok(m) && i - 11 < m->frozen.r[4]) {
        Tag t = m->tags[1];
        m->reads++;
        return m->stack[t.slot * 16 + t.offset + i - 11];
    }
    fault(e, "port read");
}

static uint64_t event_return(CPUAnkaState *e)
{
    AnkaLinked *m = e->linked;
    uint64_t steps = e->steps, result = e->r[0], n = m->page[27];
    if (!m->event || n > 8 ||
        (n && (!span_ok(m) || n != m->frozen.r[4] || n != result))) {
        fault(e, "eret");
    }
    for (unsigned i = 0; i < n; i++) {
        if (m->page[19 + i] > 255) {
            fault(e, "byte");
        }
    }
    if (m->page[29]) {
        heap_reply(e);
        memcpy(e, &m->frozen, sizeof(*e));
        e->steps = steps;
        m->event = false;
        return e->pc + 4;
    }
    memcpy(e, &m->frozen, sizeof(*e));
    e->steps = steps;
    e->r[0] = result;
    clear_pair(e, 0);
    m->event = false;
    if (n) {
        printf("UART ");
        for (unsigned i = 0; i < n; i++) {
            printf("%02x", (unsigned)m->page[19 + i]);
        }
        printf("\n");
        fflush(stdout);
    }
    return e->pc + 4;
}

static uint64_t scalar_next(CPUAnkaState *e, uint32_t w)
{
    uint64_t pc = e->pc, next = pc + 4;
    unsigned op = w >> 26, d = (w >> 22) & 15, s = (w >> 18) & 15;
    uint64_t a = e->r[s], b = e->r[(w >> 14) & 15];
    int64_t imm = sextract32(w, 0, 18);
    if (op == 0x16 && !s) {
        e->r[d] = imm;
    } else if ((op == 2 || (op == 9 && !d)) && !(w & 0x3fff)) {
        HELPER(anka_cmp)(e, a, b);
        if (op == 2) {
            e->r[d] = a - b;
        }
    } else if (op == 0x15 && !d) {
        HELPER(anka_cmp)(e, a, imm);
    } else if (op == 0x30) {
        bool take;
        switch (d) {
        case 0: take = e->z; break;
        case 1: take = !e->z; break;
        case 6: take = !e->c; break;
        case 7: take = e->c; break;
        case 8: take = !e->c || e->z; break;
        case 9: take = e->c && !e->z; break;
        case 15: take = true; break;
        default: fault(e, "condition");
        }
        if (take) {
            next = pc + sextract32(w, 0, 22) * 4;
        }
    } else {
        fault(e, "supervisor opcode");
    }
    return next;
}

#include "contexts.c.inc"
#include "resources.c.inc"

void HELPER(anka_supervisor)(CPUAnkaState *e, uint32_t w)
{
    AnkaLinked *m = e->linked;
    uint64_t pc = e->pc, next = pc + 4;
    unsigned op = w >> 26, d = (w >> 22) & 15, s = (w >> 18) & 15;
    uint64_t a = e->r[s];
    int64_t imm = sextract32(w, 0, 18);
    bool halt = false;

    if (m->controller) {
        HELPER(anka_fetch)(e, w);
        if (w != 0xe4000000 || !e->depth || tagged(e, 0) ||
            next >= m->layout[m->active[e->depth - 1].layout].end) {
            fault(e, "protected trap");
        }
        if (m->controller->reply_op) {
            printf("CALL %u %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
                   m->controller->slot, e->r[0], e->r[1], e->r[12]);
        } else {
            printf("TRAP %u %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
                   m->controller->slot, e->r[1], e->r[6], e->r[10]);
        }
        e->steps++;
        e->pc = next;
        park_user(e, false);
        return;
    }
    if (m->resources) {
        resource_step(e);
        return;
    }
    if (m->contexts) {
        context_step(e, w);
        return;
    }
    if (!m->size) {
        fault(e, "no supervisor");
    }
    if (!e->supervisor) {
        HELPER(anka_fetch)(e, w);
        if (w != 0xe4000000 || !e->depth || m->event || m->reset ||
            next >= m->layout[m->active[e->depth - 1].layout].end) {
            fault(e, "trap");
        }
        memcpy(&m->frozen, e, sizeof(*e));
        m->event = true;
        m->reads = 0;
        memset(m->page, 0, sizeof(m->page));
        memcpy(m->page, e->r, 6 * sizeof(uint64_t));
        for (unsigned i = 0; i < 3; i++) {
            m->page[6 + i] = tagged(e, 2 * i);
        }
        m->page[9] = m->used;
        memset(e->r, 0, sizeof(e->r));
        e->z = e->n = e->c = e->v = e->enabled = 0;
        e->supervisor = 1;
        next = 0x4000 + m->vector;
    } else if (pc - 0x4000 >= m->size || pc % 4 || e->steps >= e->step_limit ||
               m->reset != (pc - 0x4000 < m->vector) ||
               ldl_le_p(m->rom + (pc - 0x4000)) != w) {
        fault(e, "supervisor fetch");
    } else if (w == 0xe8000000) {
        next = event_return(e);
    } else if (w == 0xf8000000) {
        halt = true;
        next = pc;
    } else if (op == 0x20 || op == 0x21) {
        uint64_t addr = a + imm;
        if (addr < 0x5000 || addr >= 0x6000 || addr % 8 ||
            (imm < 0 ? addr > a : addr < a)) {
            fault(e, "aperture");
        }
        unsigned i = (addr - 0x5000) / 8;
        if (op == 0x20) {
            e->r[d] = port_load(e, i);
        } else if (i >= 48 || (m->event && ((i >= 19 && i <= 27) || i == 29 || i == 30))) {
            m->page[i] = e->r[d];
        } else if (m->reset && i == 28 && e->r[d] == 1) {
            m->reset = false;
            e->supervisor = e->z = e->n = e->c = e->v = 0;
            memset(e->r, 0, sizeof(e->r));
            memcpy(e->r, m->args, sizeof(m->args));
            e->r[8] = m->inputs[0];
            e->r[9] = m->inputs[1];
            e->r[SP] = 2 * BANK;
            next = e->initial_pc;
        } else {
            fault(e, "port write");
        }
    } else {
        next = scalar_next(e, w);
    }
    printf("STEP %" PRIu64 " %08x %" PRIu64 " %u %u\n",
           pc, w, next, e->depth, e->returns);
    e->pc = next;
    e->steps++;
    if (halt) {
        printf("STOP %d\n", m->reset ? 2 : 3);
        fflush(stdout);
        anka_stop(env_cpu(e), 0);
    }
}
