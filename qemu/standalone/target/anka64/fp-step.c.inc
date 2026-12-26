/* One instruction per TCG block. The board supplies only the initial
 * registers, never an expected result, branch decision or return address. */
static FpLocal *fp_local(CPUAnkaState *e, Tag t, unsigned *base)
{
    FpReplay *p = e->linked->replay;
    for (unsigned i = 0; i < e->depth; ++i) {
        Activation *a = &p->calls[i].frame;
        FpLayout *l = &p->layout[a->layout];
        if (a->scope == t.scope && t.slot < l->count) {
            FpLocal *x = &l->locals[t.slot];
            if (t.offset <= x->len) {
                *base = a->base + x->off + t.offset;
                return x;
            }
        }
    }
    fault(e, "expired local");
}

static Tag fp_tag(CPUAnkaState *e, unsigned reg)
{
    if ((reg & 1) || !tagged(e, reg)) {
        fault(e, "missing tag");
    }
    Tag t = e->linked->tags[reg / 2];
    unsigned base;
    fp_local(e, t, &base);
    if (handle(t) != e->r[reg] || t.offset != e->r[reg + 1]) {
        fault(e, "pair bits");
    }
    return t;
}

static void fp_memory(CPUAnkaState *e, unsigned op, unsigned d,
                      unsigned s, unsigned t, uint32_t w)
{
    AnkaLinked *m = e->linked;
    Tag ptr = fp_tag(e, s);
    unsigned addr;
    FpLocal *x = fp_local(e, ptr, &addr);
    if (op == 39) {
        int64_t delta = e->r[t];
        if ((w & 0x3fff) || tagged(e, t) || delta < -(int64_t)ptr.offset ||
            delta > x->len - ptr.offset) {
            fault(e, "offset");
        }
        ptr.offset += delta;
        install_pair(e, d, ptr);
    } else if (op <= 41) {
        if (x->flags != 3 || ptr.offset || (w & 0x3ffff)) {
            fault(e, "spill");
        }
        Tag *spill = &m->replay->saved[addr / 16];
        if (op == 41) {
            *spill = fp_tag(e, d);
            stq_le_p(m->stack + addr, handle(*spill));
            stq_le_p(m->stack + addr + 8, spill->offset);
        } else {
            unsigned ignored;
            fp_local(e, *spill, &ignored);
            if (ldq_le_p(m->stack + addr) != handle(*spill) ||
                ldq_le_p(m->stack + addr + 8) != spill->offset) {
                fault(e, "spill bits");
            }
            install_pair(e, d, *spill);
        }
    } else {
        unsigned width = 1u << (w & 3);
        if (x->flags != 1 || (w & 0x3fffc) || addr % width ||
            ptr.offset + width > x->len || (op == 43 && tagged(e, d))) {
            fault(e, "bounds");
        }
        if (op == 43) {
            stn_le_p(m->stack + addr, width, e->r[d]);
            memset(m->initialized + addr, 1, width);
        } else {
            if (memchr(m->initialized + addr, 0, width)) {
                fault(e, "uninitialized");
            }
            clear_pair(e, d);
            e->r[d] = ldn_le_p(m->stack + addr, width);
        }
    }
}

static bool fp_taken(CPUAnkaState *e, unsigned cond)
{
    bool lt = e->n != e->v;
    switch (cond) {
    case 0: return e->z;
    case 1: return !e->z;
    case 2: return lt;
    case 3: return !lt;
    case 4: return e->z || lt;
    case 5: return !e->z && !lt;
    case 6: return !e->c;
    case 7: return e->c;
    case 8: return !e->c || e->z;
    case 9: return e->c && !e->z;
    case 15: return true;
    default: fault(e, "condition");
    }
}

static void fp_step(CPUAnkaState *e, uint32_t w)
{
    AnkaLinked *m = e->linked;
    FpReplay *p = m->replay;
    unsigned op = w >> 26, d = (w >> 22) & 15, s = (w >> 18) & 15;
    unsigned t = (w >> 14) & 15, k = w & 0x3ffff;
    uint64_t x = e->r[s], y = e->r[t], v, next = e->pc + 4;
    bool call = op == 50;
    FpCall *f = &p->calls[m->entering ? e->depth : e->depth - 1];
    Activation *a = &f->frame;
    FpLayout *l = &p->layout[m->entering ? m->pending : a->layout];

    if (e->steps >= 1000000 || e->pc >= e->length || e->pc % 4 ||
        ldl_le_p(p->code + e->pc) != w ||
        (m->entering && (e->pc != l->start || w != (0xb0000000 | m->pending))) ||
        (m->leaving && w != 0xe0000000) ||
        (!m->entering && !m->leaving && (e->pc < l->start || e->pc >= l->end ||
                                        op == 44 || op == 56)) ||
        (op < 48 && op != 44 && d > 12) || (op == 51 && d > 10)) {
        fault(e, "FP fetch");
    }
    p->path = rol64(p->path, 7) ^ e->pc;
    switch (op) {
    case 44:
        if (e->r[SP] < BANK + l->size) {
            fault(e, "stack");
        }
        /* Validate all incoming typed lanes, even when the callee uses
         * registers directly instead of materializing them with PARG. */
        for (unsigned i = 0; i < l->nargs; ++i) {
            unsigned lane = l->lane[i];
            if (l->ptr[i]) {
                fp_tag(e, lane);
            } else if (tagged(e, lane) || e->r[lane] > l->max[i] ||
                       (l->width[i] == 2 && tagged(e, lane + 1))) {
                fault(e, "argument lane");
            }
        }
        e->r[SP] -= l->size;
        *a = (Activation){m->pending, e->r[SP] - BANK, ++m->serial,
                          e->r[FP], e->r[LR]};
        e->r[FP] = e->r[SP];
        memcpy(f->args, e->r, sizeof(f->args));
        memcpy(f->refs, m->tags, sizeof(f->refs));
        e->depth++;
        m->entering = false;
        break;
    case 45:
        if (s || k >= l->count) {
            fault(e, "local");
        }
        install_pair(e, d, (Tag){a->scope, k, 0});
        break;
    case 51: {
        if (s || k >= l->nargs) {
            fault(e, "argument");
        }
        unsigned r = l->lane[k];
        if (l->ptr[k]) {
            Tag ref = f->refs[r / 2];
            unsigned ignored;
            fp_local(e, ref, &ignored);
            install_pair(e, d, ref);
        } else {
            for (unsigned j = 0; j < l->width[k]; ++j) {
                clear_pair(e, d + j);
                e->r[d + j] = f->args[r + j];
            }
        }
        break;
    }
    case 39: case 40: case 41: case 42: case 43:
        fp_memory(e, op, d, s, t, w);
        break;
    case 46:
        if (w != 0xb8000000 || next >= l->end ||
            ldl_le_p(p->code + next) != 0xe0000000) {
            fault(e, "unframe");
        }
        memset(m->stack + a->base, 0, l->size);
        memset(m->initialized + a->base, 0, l->size);
        memset(p->saved + a->base / 16, 0, l->size / 16 * sizeof(Tag));
        for (unsigned i = 0; i < 6; ++i) {
            if (m->tags[i].scope == a->scope) {
                m->tags[i].scope = 0;
            }
        }
        e->r[SP] += l->size;
        e->r[FP] = a->fp;
        e->r[LR] = a->lr;
        e->depth--;
        m->leaving = true;
        break;
    case 48: case 50:
        if (call || fp_taken(e, d)) {
            uint64_t target = e->pc + 4 * sextract32(w, 0, 22);
            if (call) {
                unsigned i = 0;
                while (i < p->count && p->layout[i].start != target) {
                    i++;
                }
                if (i == p->count || d || e->depth == FP_FRAMES || next >= l->end) {
                    fault(e, "call");
                }
                m->pending = i;
                m->entering = true;
                e->r[LR] = next;
            } else if (target < l->start || target >= l->end) {
                fault(e, "branch");
            }
            next = target;
        }
        break;
    case 56:
        next = e->r[LR];
        if (next != p->calls[e->depth].frame.lr ||
            next < l->start || next >= l->end) {
            fault(e, "return");
        }
        m->leaving = false;
        break;
    default:
        if ((op != 22 && tagged(e, s)) ||
            (op < 16 && ((w & 0x3fff) || (op != 10 && tagged(e, t))))) {
            fault(e, "scalar operand");
        }
        if (op >= 16) {
            y = (int64_t)sextract32(w, 0, 18);
        }
        switch (op) {
        case 1: case 16: v = x + y; break;
        case 2: case 17: v = x - y; break;
        case 3: v = x & y; break;
        case 4: v = x | y; break;
        case 5: v = x ^ y; break;
        case 6: v = x << (y & 63); break;
        case 7: v = x >> (y & 63); break;
        case 8: v = (int64_t)x >> (y & 63); break;
        case 9: case 21: HELPER(anka_cmp)(e, x, y); goto done;
        case 10: v = x; break;
        case 11: v = x * y; break;
        case 14:
            if (!y) {
                fault(e, "division by zero");
            }
            v = x / y;
            break;
        case 22: v = y; break;
        default: fault(e, "unsupported FP fixture instruction");
        }
        if (op == 2 || op == 17) {
            HELPER(anka_cmp)(e, x, y);
        } else if (op != 10 && op != 14 && op != 22) {
            bool add = op == 1 || op == 16;
            e->z = !v;
            e->n = v >> 63;
            e->c = add && v < x;
            e->v = add && ((~(x ^ y) & (x ^ v)) >> 63);
        }
        clear_pair(e, d);
        e->r[d] = v;
    }
done:
    e->steps++;
    e->pc = next;
    if (!e->depth) {
        if (!m->leaving || e->r[SP] != 2 * BANK || e->r[FP] || e->r[LR]) {
            fault(e, "retire");
        }
        printf("%" PRIx64 " %" PRIx64 " %" PRIx64 " %" PRIx64 " %" PRIx64
               " %" PRIx64 "\n", next, e->steps, p->path, e->r[0], e->r[1], e->r[2]);
        if (!fp_input(e)) {
            fflush(stdout);
            anka_stop(env_cpu(e), 0);
        }
    }
}
