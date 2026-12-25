/* Private to one linked user bank. Only a supervisor command for the
 * current frozen event can publish a pair. IDs never identify stack slots
 * and are not recycled when a physical cell becomes available again. */
static HeapCell *heap_cell(CPUAnkaState *e, Tag t)
{
    AnkaLinked *m = e->linked;
    for (unsigned i = 0; i < ARRAY_SIZE(m->heap); ++i) {
        HeapCell *h = &m->heap[i];
        if (h->id && h->id == t.slot && t.scope == m->bound_generation) {
            return h;
        }
    }
    fault(e, "retired heap");
}

static void heap_reply(CPUAnkaState *e)
{
    AnkaLinked *m = e->linked;
    CPUAnkaState *u = &m->frozen;
    uint64_t command = m->page[29], limit = m->page[30], n = u->r[1];
    if (limit > ARRAY_SIZE(m->heap) || m->generation != m->bound_generation ||
        m->page[27] || tagged(u, 0) || tagged(u, 4) || u->r[4] || u->r[5]) {
        fault(e, "heap event");
    }
    if (command == 1 && u->r[0] == 21 && !tagged(u, 2) && !u->r[2] && !u->r[3]) {
        unsigned i = 0;
        while (i < limit && m->heap[i].id) {
            ++i;
        }
        u->r[0] = u->r[1] = 0;
        if (n && n <= 16 && i < limit && m->heap_serial < UINT32_MAX - LOCALS - 1) {
            HeapCell *h = &m->heap[i];
            if (!buffer_is_zero(h->data, sizeof(h->data))) {
                fault(e, "dirty heap");
            }
            h->id = LOCALS + ++m->heap_serial;
            h->len = n;
            install_pair(u, 0, (Tag){m->bound_generation, h->id, 0});
            printf("HEAP alloc %u %u\n", h->id, i);
        } else {
            u->r[2] = n > INT64_MAX ? 2 : !!n;
            printf("HEAP null %" PRIu64 "\n", u->r[2]);
        }
    } else if (command == 2 && u->r[0] == 22 && !n) {
        if (tagged(u, 2)) {
            Tag t = m->tags[1];
            if (t.slot < LOCALS || t.offset || u->r[2] != handle(t) || u->r[3]) {
                fault(e, "heap base");
            }
            HeapCell *h = heap_cell(e, t);
            unsigned id = h->id;
            memset(h, 0, sizeof(*h));
            printf("HEAP free %u %u\n", id, (unsigned)(h - m->heap));
        } else if (u->r[2] || u->r[3]) {
            fault(e, "heap tag");
        }
        u->r[0] = 0;
    } else {
        fault(e, "heap command");
    }
}
