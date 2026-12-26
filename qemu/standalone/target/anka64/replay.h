#ifndef ANKA_FP_REPLAY_H
#define ANKA_FP_REPLAY_H
/* Test-only, immutable linked images admitted by the FP reference suite.
 * No privileged instructions, device mapping or guest-visible loader. */
#define FP_FRAMES 16
typedef struct {
    unsigned off, len, flags;
} FpLocal;

typedef struct {
    unsigned start, end, size, count, nargs;
    FpLocal locals[LOCALS];
    unsigned lane[8], width[8];
    uint64_t max[8];
    bool ptr[8];
} FpLayout;

typedef struct {
    Activation frame;
    uint64_t args[8];
    Tag refs[4];
} FpCall;

typedef struct FpReplay {
    uint8_t code[32768];
    unsigned count;
    FpLayout layout[FP_FRAMES];
    FpCall calls[FP_FRAMES];
    Tag saved[LOCALS];
    uint64_t path;
} FpReplay;

static inline bool fp_input(CPUAnkaState *e)
{
    AnkaLinked *m = e->linked;
    memset(e->r, 0, sizeof(e->r));
    for (int i = 0; i < 10; i++) {
        int rc = scanf("%16" SCNx64, &e->r[i]);
        if (!i && rc == EOF && !ferror(stdin)) {
            return false;
        }
        if (rc != 1) {
            exit(1);
        }
    }
    e->z = e->n = e->c = e->v = 0;
    e->pc = e->steps = m->replay->path = 0;
    e->r[SP] = 2 * BANK;
    m->entering = true;
    m->leaving = false;
    m->serial = m->pending = 0;
    memset(m->tags, 0, sizeof(m->tags));
    return true;
}
#endif
