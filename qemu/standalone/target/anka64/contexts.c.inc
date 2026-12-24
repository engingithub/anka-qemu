#include "park.c.inc"
#include "launch.c.inc"

/* Scalar context switch hardware. Only guest code decides which saved
 * bank to resume. The instruction budget belongs to the whole machine. */
static void context_step(CPUAnkaState *e, uint32_t w)
{
    AnkaLinked *m = e->linked;
    unsigned i = m->slot, d = (w >> 22) & 15, op = w >> 26;
    uint64_t pc = e->pc, off = pc - 0x4000, next = pc + 4;
    bool trap = w == 0xe4000000;

    if (off < m->boundary[i] || off >= m->boundary[i+1] || off % 4 ||
        e->steps >= e->step_limit || ldl_le_p(m->rom + off) != w ||
        (m->selected && w != 0xe8000000)) {
        fault(e, "context fetch");
    }
    printf("K4 %" PRIu64 " %08x\n", off, w);
    if (!i && w == 0xf8000000) {
        if (m->pending_event[1] || m->pending_event[2] || m->page[4]) {
            fault(e, "live resources");
        }
        if (m->protected_jobs) {
            if (m->domain.id || m->users[1] || m->users[2]) {
                fault(e, "live protected bank");
            }
            printf("EXITP %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
                   m->irqs, m->page[3], m->page[32]);
            fflush(stdout);
            anka_stop(env_cpu(e), 0);
        }
        printf("DONE %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64
               " %" PRIu64 " %" PRIu64 "\n", m->irqs, m->page[3], m->page[4],
               m->page[16], m->page[24], m->page[33]);
        fflush(stdout);
        anka_stop(env_cpu(e), 0);
    } else if (!i && w == 0xe8000000) {
        unsigned j = m->selected;
        if (!j || !m->pending_event[j]) {
            fault(e, "no event");
        }
        if (m->protected_jobs) {
            if (m->ticket[j] && !m->ready[j]) {
                fault(e, "missing reply");
            }
            check_parked(e, j, !m->ticket[j]);
        }
        uint64_t steps = e->steps;
        memcpy(e, &m->banks[j], sizeof(*e));
        e->steps = steps;
        if (!m->protected_jobs) {
            memcpy(e->r, m->page + 4 + 4*j, 3 * sizeof(uint64_t));
        } else {
            if (m->ticket[j]) {
                for (int r = 0; r < 6; r++) {
                    clear_pair(e, r);
                    e->r[r] = r < 2 ? m->result[j][r] : 0;
                }
                printf("RESULT %u", j);
                for (int r = 0; r < 6; r++) {
                    printf(" %" PRIu64, e->r[r]);
                }
                printf("\n");
                m->ticket[j] = 0;
                m->ready[j] = false;
                memset(m->result[j], 0, sizeof(m->result[j]));
            }
            memset(&m->banks[j], 0, sizeof(m->banks[j]));
        }
        m->slot = j;
        m->pending_event[j] = false;
        m->selected = m->ticks = 0;
        next = e->pc;
    } else if (op == 0x20 || op == 0x21) {
        uint64_t a = e->r[(w >> 18) & 15], v = e->r[d];
        int64_t imm = sextract32(w, 0, 18);
        uint64_t addr = a + imm;
        if ((imm < 0 ? addr > a : addr < a) || addr % 8) {
            fault(e, "address");
        }
        if (i) {
            if (addr != 0x6000 || m->page[4] != i) {
                printf("DENIED %" PRIu64 " %" PRIu64 " %u\n",
                       m->irqs, m->page[4], i);
                fflush(stdout);
                fault(e, "grant");
            }
            if (op == 0x20) {
                e->r[d] = m->data;
            } else {
                m->data = v;
            }
        } else if (addr >= 0x5000 && addr < 0x6000) {
            unsigned index = (addr - 0x5000) / 8;
            if (op == 0x20) {
                e->r[d] = m->page[index];
            } else {
                if (m->sealed && (index == 4 || index == 6 || index == 7 ||
                    index == 15 || (index >= 75 && index <= 80))) {
                    fault(e, "launch port");
                }
                if (m->sealed && index == 64) {
                    m->page[75] = launch_command(e, v, &next);
                    v = 0;
                } else if (m->reply_op && index == 42) {
                    uint64_t j = m->page[45];
                    if (j < 1 || j > 2 || !v || m->ticket[j] != v ||
                        !m->pending_event[j] || m->ready[j]) {
                        fault(e, "reply identity");
                    }
                    validate_parked(e, j, false);
                    memcpy(m->result[j], m->page + 43, sizeof(m->result[j]));
                    m->ready[j] = true;
                } else if (index < 3 || (m->reply_op && ((index >= 34 && index <= 41) ||
                           index == 46 || index == 47))) {
                    fault(e, "read only");
                } else if (index == 4) {
                    if (v > 2 || (!!v == !!m->page[4])) {
                        fault(e, "grant transition");
                    }
                    m->data = 0;
                } else if (index == 15) {
                    if (v < 1 || v > 2 || !m->pending_event[v] || m->page[4] == v) {
                        fault(e, "retire");
                    }
                    if (m->protected_jobs) {
                        if (m->ticket[v]) {
                            fault(e, "outstanding reply");
                        }
                        check_parked(e, v, false);
                        memset(m->users[v], 0, sizeof(AnkaLinked));
                        g_clear_pointer(&m->users[v], g_free);
                    }
                    m->pending_event[v] = false;
                    memset(&m->banks[v], 0, sizeof(m->banks[v]));
                    memset(m->page + 4 + 4*v, 0, 3 * sizeof(uint64_t));
                } else if (index == 7) {
                    if (v < 1 || v > 2) {
                        fault(e, "selection");
                    }
                    if (!m->launched[v]) {
                        m->launched[v] = true;
                        m->slot = v;
                        m->ticks = 0;
                        e->supervisor = e->z = e->n = e->c = e->v = 0;
                        memset(e->r, 0, sizeof(e->r));
                        e->r[8] = m->inputs[0];
                        if (m->protected_jobs) {
                            e->linked = m->users[v];
                            if (m->reply_op) {
                                memcpy(e->r, e->linked->args, sizeof(e->linked->args));
                            }
                            e->r[8] = e->linked->inputs[0];
                            e->r[9] = e->linked->inputs[1];
                            e->r[SP] = 2 * BANK;
                            next = e->initial_pc;
                        } else {
                            next = 0x4000 + m->boundary[v];
                        }
                    } else if (m->pending_event[v]) {
                        m->selected = v;
                    } else {
                        fault(e, "busy");
                    }
                }
                m->page[index] = v;
            }
        } else {
            fault(e, "port");
        }
    } else if (!i || !trap) {
        next = scalar_next(e, w);
    }
    e->pc = next;
    e->steps++;
    if (i && (trap || (m->page[6] && ++m->ticks >= m->page[6]))) {
        m->page[0] = i;
        m->page[1] = !trap;
        m->irqs += !trap;
        m->pending_event[i] = true;
        memcpy(m->page + 4 + 4*i, e->r, 3 * sizeof(uint64_t));
        memcpy(&m->banks[i], e, sizeof(*e));
        m->slot = 0;
        e->supervisor = 1;
        e->pc = 0x4000;
        e->z = e->n = e->c = e->v = 0;
        memset(e->r, 0, sizeof(e->r));
    }
}
