/* Read v7 frames and the TC144 entry signatures needed by PARG.
 * This fixture reader relies on the reference linker for type checking. */
typedef struct {
    const uint8_t *p;
    size_t left;
} FpReader;

static const uint8_t *take_bytes(FpReader *r, uint64_t n)
{
    if (n > r->left) {
        bad();
    }
    r->left -= n;
    r->p += n;
    return r->p - n;
}

static uint64_t fp_field(FpReader *r, uint64_t limit)
{
    uint64_t x = ldq_le_p(take_bytes(r, 8));
    if (x > limit) {
        bad();
    }
    return x;
}

static void fp_types(FpReader *r, FpReplay *p, unsigned len)
{
    unsigned total = r->left, idx = 0, pc = 0;
    if (fp_field(r, 144) != 144 || fp_field(r, 1) != 1 || fp_field(r, total) != total) {
        bad();
    }
    unsigned modules = fp_field(r, FP_FRAMES);
    for (unsigned i = 0; i < modules; ++i) {
        if (fp_field(r, len) != pc) {
            bad();
        }
        unsigned size = fp_field(r, len - pc);
        unsigned n = fp_field(r, p->count - idx);
        unsigned sites = fp_field(r, FP_FRAMES);
        unsigned bytes = fp_field(r, r->left);
        const uint8_t *entries = take_bytes(r, n * 16);
        for (unsigned j = 0; j < sites; ++j) {
            take_bytes(r, 14 * 8);
            unsigned argc = fp_field(r, 8);
            take_bytes(r, 8 + argc * 96);
        }
        const uint8_t *ty = take_bytes(r, bytes);
        if (bytes < 40 || memcmp(ty, "ANKATY1", 8) || ldq_le_p(ty + 8) != 6 ||
            ldq_le_p(ty + 16) != bytes || ldq_le_p(ty + 32) > (bytes - 40) / 944) {
            bad();
        }
        unsigned funcs = ldq_le_p(ty + 32);
        for (unsigned j = 0; j < n; j++, entries += 16) {
            FpLayout *l = &p->layout[idx++];
            uint64_t id = ldq_le_p(entries + 8);
            if (id >= funcs || l->start < pc || ldq_le_p(entries) != l->start - pc ||
                l->end > pc + size) {
                bad();
            }
            const uint8_t *fn = ty + bytes - (funcs - id) * 944;
            if (ldq_le_p(fn + 72) > 8) {
                bad();
            }
            l->nargs = ldq_le_p(fn + 72);
            unsigned lane = 0;
            for (unsigned k = 0; k < l->nargs; ++k) {
                const uint8_t *arg = fn + 176 + 96 * k;
                uint64_t kind = ldq_le_p(arg);
                l->max[k] = kind == 16 ? UINT16_MAX :
                            kind == 17 ? UINT32_MAX : UINT64_MAX;
                l->ptr[k] = ldq_le_p(arg + 8) != 0;
                if (l->ptr[k]) {
                    lane = ROUND_UP(lane, 2);
                }
                l->lane[k] = lane;
                l->width[k] = l->ptr[k] || kind == 19 ? 2 : 1;
                lane += l->width[k];
                if (lane > 8) {
                    bad();
                }
            }
        }
        pc += size;
    }
    if (r->left || (modules && (idx != p->count || pc != len))) {
        bad();
    }
}

static void fp_image(CPUAnkaState *e, const uint8_t *file, size_t len)
{
    FpReplay *p = e->linked->replay = g_new0(FpReplay, 1);
    FpReader r = {file, len};
    uint64_t size = setting("ANKA_CODE_SIZE");
    if (!size || size % 4 || size > sizeof(p->code) ||
        g_getenv("ANKA_SUPERVISOR") || g_getenv("ANKA_RESOURCES") ||
        g_getenv("ANKA_CONTEXTS")) {
        bad();
    }
    e->length = size;
    e->resource_window = ROUND_UP(size, BANK);
    memcpy(p->code, take_bytes(&r, ROUND_UP(size, 8)), size);
    if (fp_field(&r, UINT32_MAX) != 1345400887 || fp_field(&r, 7) != 7 ||
        fp_field(&r, size) != size) {
        bad();
    }
    p->count = fp_field(&r, FP_FRAMES);
    unsigned pc = 0;
    for (unsigned i = 0; i < p->count; ++i) {
        FpLayout *l = &p->layout[i];
        l->start = fp_field(&r, size);
        l->end = fp_field(&r, size);
        l->size = fp_field(&r, BANK);
        l->count = fp_field(&r, LOCALS);
        if (l->start != pc || l->end < pc + 8 || l->end % 4 || l->size % 16 ||
            ldl_le_p(p->code + pc) != (0xb0000000 | i)) {
            bad();
        }
        pc = l->end;
        bool used[BANK] = {0};
        for (unsigned j = 0; j < l->count; ++j) {
            FpLocal *x = &l->locals[j];
            x->off = fp_field(&r, l->size);
            x->len = fp_field(&r, 32);
            unsigned align = fp_field(&r, 16);
            x->flags = fp_field(&r, 3);
            if (!align || !is_power_of_2(align) || !x->len || x->off % align ||
                /* Rust indirect results use a 32-byte scalar local. */
                (x->len > 16 && !(x->len == 32 && align == 16 && x->flags == 1)) ||
                x->off + x->len > l->size ||
                (x->flags != 1 && !(x->flags == 3 && x->len == 16 && align == 16))) {
                bad();
            }
            for (unsigned k = x->off; k < x->off + x->len; ++k) {
                if (used[k]) {
                    bad();
                }
                used[k] = true;
            }
        }
    }
    if (pc != size || fp_field(&r, 0) || fp_field(&r, 0) || fp_field(&r, 0)) {
        bad();
    }
    fp_types(&r, p, size);
}
