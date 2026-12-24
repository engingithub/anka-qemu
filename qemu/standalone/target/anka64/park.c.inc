/* The register image includes flags, SP, FP, LR and both control depths.
 * The private linked machine retains active scopes, return authority,
 * initialization, memory and the pending CALL/return phase. */
static void park_user(CPUAnkaState *e, bool timer)
{
    AnkaLinked *u = e->linked, *m = u->controller;
    unsigned i = m->slot;
    if (!i || m->users[i] != u || m->pending_event[i] || u->snapshot) {
        fault(e, "park");
    }
    m->page[0] = i;
    m->page[1] = timer;
    memcpy(m->page + 4 + 4*i, e->r, 3 * sizeof(uint64_t));
    if (m->reply_op) {
        if (!timer && e->r[0] == m->reply_op) {
            if (m->event_serial == UINT64_MAX) {
                fault(e, "event exhaustion");
            }
            m->ticket[i] = ++m->event_serial;
        }
        m->page[34] = tagged(e, 0) || tagged(e, 2) || tagged(e, 4);
        memcpy(m->page + 35, e->r, 6 * sizeof(uint64_t));
        m->page[41] = m->ticket[i];
    }
    m->irqs += timer;
    m->pending_event[i] = true;
    m->timer_frame[i] = timer;
    memcpy(&m->banks[i], e, sizeof(*e));
    memcpy(&u->saved_cpu, e, sizeof(*e));
    u->snapshot = g_memdup2(u, sizeof(*u));

    /* Diagnostic controls only, after capture and before validation. */
    if (timer && i == 1 && e->depth == 2 && tagged(e, 4)) {
        switch (m->park_fault) {
        case 1: u->tags[1].scope = 0; break;
        case 2: u->generation++; break;
        case 3: u->return_pc += 4; break;
        case 4: u->active[1].base += 16; break;
        case 5: m->banks[i].r[SP] += 16; break;
        case 6: m->banks[i].linked = m->users[2]; break;
        }
    }
    m->slot = 0;
    e->linked = m;
    e->supervisor = 1;
    e->pc = 0x4000;
    e->depth = e->returns = 0;
    e->z = e->n = e->c = e->v = 0;
    memset(e->r, 0, sizeof(e->r));
}

static void validate_parked(CPUAnkaState *e, unsigned i, bool timer)
{
    AnkaLinked *m = e->linked, *u = m->users[i];
    if (!u || !u->snapshot || m->timer_frame[i] != timer ||
        m->banks[i].linked != u || u->controller != m ||
        u->generation != u->bound_generation ||
        memcmp(&m->banks[i], &u->saved_cpu, sizeof(*e)) ||
        memcmp(u->snapshot, u, offsetof(AnkaLinked, rom))) {
        fault(e, "suspended authority");
    }
}

static void check_parked(CPUAnkaState *e, unsigned i, bool timer)
{
    AnkaLinked *u = e->linked->users[i];
    validate_parked(e, i, timer);
    memset(u->snapshot, 0, sizeof(*u->snapshot));
    g_clear_pointer(&u->snapshot, g_free);
    memset(&u->saved_cpu, 0, sizeof(*e));
}
