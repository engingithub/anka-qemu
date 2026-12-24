/* The translation block calls this profile's helper at execution time.
 * The same virtual PC may resolve to different instructions after a switch.
 * Never cache a word or a host address under a virtual PC alone. */
static ResourceObject *resolve_resource(AnkaLinked *m, uint64_t d, uint64_t va,
                                        unsigned n, unsigned rights, uint8_t **addr)
{
    for (unsigned i = 0; i < m->page[19]; ++i) {
        ResourceMap *a = &m->resources->maps[i];
        if (a->domain == d && va >= a->va && n <= a->len &&
            va - a->va <= a->len - n && (a->rights & rights) == rights) {
            *addr = a->object->data + a->off + (va - a->va);
            return a->object;
        }
    }
    return NULL;
}

static uint64_t resource_id(Resources *r)
{
    return r->serial == UINT64_MAX ? 0 : ++r->serial;
}

static void restore_resource(CPUAnkaState *e, ResourceBank *b)
{
    Resources *r = e->linked->resources;
    uint64_t steps = e->steps;
    *e = b->cpu;
    e->steps = steps;
    r->active = b;
    r->selected = NULL;
    b->phase = ACTIVE_BANK;
    r->ticks = e->linked->page[10];
}

static void park_resource(CPUAnkaState *e, unsigned cause)
{
    AnkaLinked *m = e->linked;
    Resources *r = m->resources;
    ResourceBank *b = r->active;
    b->event = resource_id(r);
    if (!b->event) {
        fault(e, "event exhaustion");
    }
    b->phase = PARKED_BANK;
    b->cause = cause;
    b->cpu = *e;
    m->page[12] = cause;
    m->page[13] = b->event;
    m->page[14] = b->id;
    m->page[15] = e->r[1];
    printf("EVENT %u %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
           cause, b->event, b->id, e->r[1]);
    r->active = NULL;
    e->pc = 0x4000;
    e->supervisor = 1;
    e->z = e->n = e->c = e->v = 0;
    memset(e->r, 0, sizeof(e->r));
}

static uint64_t resource_command(CPUAnkaState *e, uint64_t op)
{
    AnkaLinked *m = e->linked;
    Resources *r = m->resources;
    uint64_t *p = m->page;
    uint64_t d = p[2], off = p[4], n = p[5], va = p[6], rights = p[7];
    uint64_t *domain = NULL, *free_d = NULL, id;
    ResourceBank *b = NULL, *free_b = NULL;
    ResourceObject *o = NULL, *free_o = NULL;
    ResourceMap *map = NULL;
    uint8_t *addr;

    if (p[1] != 1) {
        return 0;
    }
    for (unsigned i = 0; i < p[18]; i++) {
        if (!r->domains[i]) {
            free_d = &r->domains[i];
        } else if (r->domains[i] == d) {
            domain = &r->domains[i];
        }
    }
    for (unsigned i = 0; i < p[20]; i++) {
        if (!r->banks[i].id) {
            free_b = &r->banks[i];
        } else if (r->banks[i].domain == d) {
            b = &r->banks[i];
        }
    }
    for (unsigned i = 0; i < p[17]; i++) {
        if (!r->objects[i].id) {
            free_o = &r->objects[i];
        } else if (r->objects[i].id == p[3]) {
            o = &r->objects[i];
        }
    }
    switch (op) {
    case 1:
        if (!free_d) {
            return 0;
        }
        *free_d = resource_id(r);
        return *free_d;
    case 2:
        if (!free_o || !n || n > BANK ||
            !((rights == 3 && !off) ||
              (rights == 5 && n <= m->size && off <= m->size - n))) {
            return 0;
        }
        id = resource_id(r);
        if (!id) {
            return 0;
        }
        free_o->id = id;
        free_o->len = n;
        free_o->rights = rights;
        free_o->data = rights == 3 ? g_malloc0(n) : g_memdup2(m->rom + off, n);
        return id;
    case 3:
        if (!domain || b || !o || !n || n > o->len || off > o->len - n ||
            va > RESOURCE_VA_LIMIT - n ||
            (rights != 1 && rights != 3 && rights != 5) ||
            (rights & o->rights) != rights) {
            return 0;
        }
        for (unsigned i = 0; i < p[19]; i++) {
            ResourceMap *a = &r->maps[i];
            if (!a->domain) {
                map = a;
            } else if (a->domain == d && va < a->va + a->len && a->va < va + n) {
                return 0;
            }
        }
        if (!map) {
            return 0;
        }
        *map = (ResourceMap){d, va, off, n, rights, o};
        return 1;
    case 4:
        if (!domain || b || !free_b || va % 4 || off < 8 || off % 8 ||
            !resolve_resource(m, d, va, 4, 5, &addr) ||
            !resolve_resource(m, d, off - 8, 8, 3, &addr)) {
            return 0;
        }
        id = resource_id(r);
        if (!id) {
            return 0;
        }
        free_b->id = id;
        free_b->domain = d;
        free_b->phase = STAGED_BANK;
        free_b->cpu.linked = m;
        free_b->cpu.pc = va;
        free_b->cpu.r[SP] = off;
        free_b->cpu.step_limit = e->step_limit;
        free_b->cpu.resource_window = e->resource_window;
        free_b->cpu.started = true;
        return id;
    case 10:
        if (!o || o->pinned) {
            return 0;
        }
        for (unsigned i = 0; i < p[19]; i++) {
            if (r->maps[i].object == o) {
                return 0;
            }
        }
        memset(o->data, 0, o->len);
        g_free(o->data);
        *o = (ResourceObject){0};
        return 1;
    }
    if (!domain || (b && b->id != p[8])) {
        return 0;
    }
    if (op == 9 && (!b || b->phase == STAGED_BANK)) {
        goto release;
    }
    if (!b) {
        return 0;
    }
    if (op == 5 && b->phase == STAGED_BANK) {
        b->phase = READY_BANK;
        return 1;
    }
    if (op == 6 && b->phase == READY_BANK) {
        restore_resource(e, b);
        return 1;
    }
    if (op == 12 && b->read_id && b->read_id == p[9]) {
        p[16] = ldq_le_p(b->read_addr);
        b->pinned->pinned = false;
        b->pinned = NULL;
        b->read_addr = NULL;
        b->read_id = 0;
        return 1;
    }
    if (b->phase != PARKED_BANK || b->event != p[9] || b->read_id) {
        return 0;
    }
    if (op == 7 && b->cause != 3) {
        r->selected = b;
        return 1;
    }
    if (op == 11 && !(va % 8)) {
        o = resolve_resource(m, d, va, 8, 1, &addr);
        if (!o || o->pinned || !(id = resource_id(r))) {
            return 0;
        }
        o->pinned = true;
        b->pinned = o;
        b->read_addr = addr;
        b->read_id = id;
        return id;
    }
    if (op != 8) {
        return 0;
    }
release:
    for (unsigned i = 0; i < p[19]; i++) {
        if (r->maps[i].domain == d) {
            r->maps[i] = (ResourceMap){0};
        }
    }
    if (b) {
        *b = (ResourceBank){0};
    }
    *domain = 0;
    return 1;
}

static void resource_step(CPUAnkaState *e)
{
    AnkaLinked *m = e->linked;
    Resources *r = m->resources;
    ResourceBank *b = r->active;
    uint64_t pc = e->pc, *p = m->page;
    uint8_t *addr;
    uint32_t w;
    unsigned op, d;
    if (++e->steps > e->step_limit) {
        fault(e, "resource budget");
    }
    if (b) {
        if (!resolve_resource(m, b->domain, pc, 4, 5, &addr)) {
            park_resource(e, 3);
            return;
        }
    } else {
        if (pc < 0x4000 || pc - 0x4000 >= m->size) {
            fault(e, "resource ROM");
        }
        addr = m->rom + (pc - 0x4000);
    }
    w = ldl_le_p(addr);
    op = w >> 26;
    d = (w >> 22) & 15;
    if (r->selected) {
        if (w != 0xe8000000) {
            fault(e, "expected ERET");
        }
        restore_resource(e, r->selected);
        return;
    }
    if (!b && w == 0xf8000000) {
        for (unsigned i = 0; i < p[17]; i++) {
            if (r->objects[i].id) {
                fault(e, "live object");
            }
        }
        for (unsigned i = 0; i < p[18]; i++) {
            if (r->domains[i]) {
                fault(e, "live domain");
            }
        }
        printf("RESOURCES %" PRIu64 " %" PRIu64 "\n", e->steps, r->serial);
        fflush(stdout);
        anka_stop(env_cpu(e), 0);
    }
    if (b && w == 0xe4000000) {
        e->pc += 4;
        park_resource(e, 2);
        return;
    }
    if (op == 32 || op == 33) {
        uint64_t base = e->r[(w >> 18) & 15];
        int64_t imm = sextract32(w, 0, 18);
        uint64_t a = base + imm;
        bool valid = !(a % 8) && (imm < 0 ? a <= base : a >= base);
        if (b) {
            if (!valid || !resolve_resource(m, b->domain, a, 8, op == 32 ? 1 : 2, &addr)) {
                park_resource(e, 3);
                return;
            }
            if (op == 32) {
                e->r[d] = ldq_le_p(addr);
            } else {
                stq_le_p(addr, e->r[d]);
            }
        } else {
            if (!valid || a < 0x5000 || a >= 0x6000) {
                fault(e, "resource port");
            }
            unsigned i = (a - 0x5000) / 8;
            if (op == 32) {
                e->r[d] = p[i];
            } else if (!i) {
                p[11] = resource_command(e, e->r[d]);
                if (r->active) {
                    return;
                }
            } else if (i >= 11 && i <= 20) {
                fault(e, "read only");
            } else {
                p[i] = e->r[d];
            }
        }
        e->pc += 4;
    } else if ((op == 0x16 && !((w >> 18) & 15)) ||
               (op == 9 && !d && !(w & 0x3fff)) || (op == 0x15 && !d) ||
               (!b && op == 0x30)) {
        e->pc = scalar_next(e, w);
    } else if (b) {
        park_resource(e, 3);
        return;
    } else {
        fault(e, "resource instruction");
    }
    if (b && r->ticks && !--r->ticks) {
        park_resource(e, 1);
    }
}
