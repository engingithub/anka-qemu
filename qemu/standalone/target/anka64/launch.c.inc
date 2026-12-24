/* The sealed template belongs to the root. Only the supervisor port can
 * create a private machine. A rejected command leaves its domain intact. */
static uint64_t launch_id(CPUAnkaState *e)
{
    AnkaLinked *m = e->linked;
    if (m->last_id == UINT64_MAX) {
        fault(e, "launch handle exhaustion");
    }
    return ++m->last_id;
}

static uint64_t launch_command(CPUAnkaState *e, uint64_t op, uint64_t *next)
{
    AnkaLinked *m = e->linked;
    LaunchDomain *d = &m->domain;
    uint64_t *p = m->page;
    uint64_t start = ROUND_UP(p[79], 8);
    unsigned i;

    if (memcmp(p + 65, p + 76, 3 * sizeof(*p)) ||
        p[68] != d->id || (op != 1 && !d->id)) {
        return 0;
    }
    switch (op) {
    case 1: /* Allocate */
        if (d->id) {
            return 0;
        }
        d->id = launch_id(e);
        return d->id;
    case 2: /* Derive */
    case 3: /* Map one exact grant, never the alignment gap */
        if (d->context) {
            return 0;
        }
        if (!p[69] && p[70] == p[79] && p[71] == 5) {
            i = 0;
        } else if (p[69] == start && p[70] == p[80] - start && p[71] == 1) {
            i = 1;
        } else {
            return 0;
        }
        if (op == 2 && !d->grant[i]) {
            d->grant[i] = launch_id(e);
            return d->grant[i];
        }
        if (op == 3 && !d->mapped[i] && p[72] &&
            p[72] == d->grant[i] && p[73] == p[69]) {
            d->mapped[i] = true;
            return 1;
        }
        return 0;
    case 4: /* Stage */
        if (!d->mapped[0] || !d->mapped[1] || d->context || p[74]) {
            return 0;
        }
        d->context = launch_id(e);
        m->users[1] = g_memdup2(m->sealed, sizeof(*m));
        return d->context;
    case 5: /* Publish */
        if (!d->context || p[72] != d->context || d->published) {
            return 0;
        }
        d->published = true;
        return 1;
    case 6: /* First dispatch */
        if (!d->published || p[72] != d->context || m->launched[1]) {
            return 0;
        }
        m->launched[1] = true;
        m->slot = 1;
        e->supervisor = e->z = e->n = e->c = e->v = 0;
        memset(e->r, 0, sizeof(e->r));
        e->linked = m->users[1];
        e->r[SP] = 2 * BANK;
        *next = 0; /* Fixed entry, never re-read mutable arguments. */
        return 1;
    case 7: /* Consume a captured trap */
        if (!d->published || p[72] != d->context || !m->pending_event[1]) {
            return 0;
        }
        check_parked(e, 1, false);
        m->pending_event[1] = m->launched[1] = false;
        memset(&m->banks[1], 0, sizeof(m->banks[1]));
        p[0] = p[1] = p[8] = p[9] = p[10] = 0;
        break;
    case 8: /* Abort private construction */
        if (d->published) {
            return 0;
        }
        break;
    default:
        return 0;
    }
    if (m->users[1]) {
        memset(m->users[1], 0, sizeof(*m));
        g_clear_pointer(&m->users[1], g_free);
    }
    memset(d, 0, sizeof(*d));
    return 1;
}
