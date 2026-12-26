#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/cutils.h"
#include "cpu.h"
#include "linked.h"
#include "hw/boards.h"
#include "system/address-spaces.h"
#include "system/reset.h"

static G_NORETURN void bad(void)
{
    error_report("Invalid standalone image or launch descriptor");
    exit(1);
}

static uint64_t setting(const char *name)
{
    const char *s = g_getenv(name);
    uint64_t v;
    if (!s || *s == '-' || qemu_strtou64(s, NULL, 0, &v)) {
        bad();
    }
    return v;
}

static uint64_t field(const uint8_t **p, const uint8_t *end)
{
    if (end - *p < 8) {
        bad();
    }
    uint64_t v = ldq_le_p(*p);
    *p += 8;
    return v;
}

/* Accept the v7 subset with two contiguous code ranges, 16-byte locals
 * and empty auxiliary tables. Do not expose metadata as executable bytes. */
static void admit(CPUAnkaState *e, uint8_t *file, size_t len)
{
    AnkaLinked *m = e->linked;
    uint64_t n = setting("ANKA_CODE_SIZE");
    uint64_t cursor = 0;
    const uint8_t *end = file + len;

    if (!n || n > BANK || n % 4 || ROUND_UP(n, 8) > len ||
        memcmp(file + n, "\0\0\0\0", ROUND_UP(n, 8) - n)) {
        bad();
    }
    const uint8_t *p = file + ROUND_UP(n, 8);
    if (field(&p, end) != 1345400887 || field(&p, end) != 7 ||
        field(&p, end) != n || field(&p, end) != 2) {
        bad();
    }
    e->initial_pc = setting("ANKA_ENTRY");
    m->pending = 2;
    for (int i = 0; i < 2; ++i) {
        Layout *l = &m->layout[i];
        uint64_t start = field(&p, end);
        uint64_t stop = field(&p, end);
        uint64_t size = field(&p, end);
        uint64_t count = field(&p, end);
        if (start != cursor || stop > n || stop <= start || stop % 4 ||
            count == 0 || count > LOCALS || size != 16 * count ||
            ldl_le_p(file + start) != (0xb0000000u | i)) {
            bad();
        }
        l->start = start;
        l->end = cursor = stop;
        l->size = size;
        if (start == e->initial_pc) {
            m->pending = i;
        }
        for (unsigned j = 0; j < count; ++j) {
            if (field(&p, end) != j * 16 || field(&p, end) != 16 ||
                field(&p, end) != 16) {
                bad();
            }
            uint64_t flags = field(&p, end);
            if (flags != 1 && flags != 3) {
                bad();
            }
            l->scalar[j] = flags == 1;
        }
    }
    const uint64_t trailer[] = {0, 0, 0, 144, 1, 32, 0};
    for (unsigned i = 0; i < ARRAY_SIZE(trailer); ++i) {
        if (field(&p, end) != trailer[i]) {
            bad();
        }
    }
    if (cursor != n || p != end || m->pending == 2 ||
        m->layout[0].size + m->layout[1].size > BANK) {
        bad();
    }
    memcpy(m->code, file, n);
    e->length = n;
    e->step_limit = g_getenv("ANKA_STEP_LIMIT") ? setting("ANKA_STEP_LIMIT") : 4096;
    if (!e->step_limit) {
        bad();
    }
    if (!g_getenv("ANKA_LAUNCH")) {
        m->inputs[0] = setting("ANKA_R8");
        m->inputs[1] = setting("ANKA_R9");
    }
    m->generation = m->bound_generation = 1;
    m->entering = true;
    if (g_getenv("ANKA_INJECT")) {
        m->inject_pc = setting("ANKA_INJECT_PC");
        m->drop = !strcmp(g_getenv("ANKA_INJECT"), "drop");
        m->stale = !strcmp(g_getenv("ANKA_INJECT"), "stale");
        if (!m->drop && !m->stale) {
            bad();
        }
    }
}

#include "replay.h"
#include "fp-image.c.inc"

static void board_reset(void *opaque)
{
    CPUState *cs = CPU(opaque);
    CPUAnkaState *e = cpu_env(cs);
    if (e->started) {
        bad();
    }
    cpu_reset(cs);
    e->started = true;
    if (e->linked->replay) {
        if (!fp_input(e)) {
            bad();
        }
        return;
    }
    if (e->linked->size) {
        e->linked->reset = true;
        e->supervisor = 1;
        e->pc = 0x4000;
        return;
    }
    e->pc = e->initial_pc;
    e->r[SP] = 2 * BANK;
    e->r[8] = e->linked->inputs[0];
    e->r[9] = e->linked->inputs[1];
}

static void board_init(MachineState *ms)
{
    static MemoryRegion mirror;
    bool replay = g_getenv("ANKA_FP07") != NULL;
    size_t cap = (replay ? 65536 : BANK * 2) + 1;
    g_autofree uint8_t *file = g_malloc(cap);
    FILE *fp = ms->kernel_filename ? fopen(ms->kernel_filename, "rb") : NULL;
    if (!fp || g_getenv("ANKA_KERNEL") || g_getenv("ANKA_FRAMES")) {
        bad();
    }
    size_t len = fread(file, 1, cap, fp);
    if (ferror(fp) || len == cap) {
        bad();
    }
    fclose(fp);
    CPUState *cpu = cpu_create(ms->cpu_type);
    CPUAnkaState *e = cpu_env(cpu);
    e->linked = g_new0(AnkaLinked, 1);
    if (replay) {
        fp_image(e, file, len);
        memory_region_init_rom_nomigrate(&mirror, OBJECT(ms), "anka64.fp",
                                         e->resource_window, &error_fatal);
        memcpy(memory_region_get_ram_ptr(&mirror), file, e->length);
        memory_region_add_subregion(get_system_memory(), 0, &mirror);
        qemu_register_reset(board_reset, cpu);
        return;
    }
    if (g_getenv("ANKA_RESOURCES")) {
        AnkaLinked *m = e->linked;
        const char *limits[] = {"ANKA_OBJECTS", "ANKA_DOMAINS", "ANKA_MAPS", "ANKA_BANKS"};
        if (!len || len > BANK || len % 4 || g_getenv("ANKA_CONTEXTS") ||
            g_getenv("ANKA_SUPERVISOR") || g_getenv("ANKA_LAUNCH") ||
            g_getenv("ANKA_PROTECTED_JOBS")) {
            bad();
        }
        for (unsigned i = 0; i < ARRAY_SIZE(limits); ++i) {
            uint64_t n = setting(limits[i]);
            if (!n || n > 4096) {
                bad();
            }
            m->page[17 + i] = n;
        }
        Resources *r = m->resources = g_new0(Resources, 1);
        r->serial = 1;
        r->objects = g_new0(ResourceObject, m->page[17]);
        r->domains = g_new0(uint64_t, m->page[18]);
        r->maps = g_new0(ResourceMap, m->page[19]);
        r->banks = g_new0(ResourceBank, m->page[20]);
        m->size = len;
        memcpy(m->rom, file, len);
        e->step_limit = 50000;
        e->resource_window = RESOURCE_VA_LIMIT + BANK;
        /* TB lookup needs a backing page. The helper resolves every fetch
         * through the resource table, including a fall-through fault. */
        memory_region_init_rom_nomigrate(&mirror, OBJECT(ms), "anka64.resources",
                                          RESOURCE_VA_LIMIT + BANK, &error_fatal);
        memory_region_add_subregion(get_system_memory(), 0, &mirror);
        qemu_register_reset(board_reset, cpu);
        return;
    }
    if (g_getenv("ANKA_CONTEXTS")) {
        AnkaLinked *m = e->linked;
        m->boundary[1] = setting("ANKA_PARENT");
        m->boundary[2] = setting("ANKA_CHILD");
        m->boundary[3] = len;
        if (len > BANK || g_getenv("ANKA_SUPERVISOR")) {
            bad();
        }
        for (int i = 0; i < 3; i++) {
            if (m->boundary[i] >= m->boundary[i+1] || m->boundary[i+1] % 4) {
                bad();
            }
        }
        m->contexts = true;
        m->size = len;
        m->page[2] = setting("ANKA_QUANTUM");
        m->inputs[0] = setting("ANKA_R8");
        memcpy(m->rom, file, len);
        e->vector = 0x4000;
        e->step_limit = 50000;
        memory_region_init_rom_nomigrate(&mirror, OBJECT(ms), "anka64.contexts",
                                         BANK, &error_fatal);
        memcpy(memory_region_get_ram_ptr(&mirror), file, len);
        memory_region_add_subregion(get_system_memory(), 0x4000, &mirror);
        qemu_register_reset(board_reset, cpu);
        return;
    }
    if (g_getenv("ANKA_LAUNCH") &&
        (!g_getenv("ANKA_PROTECTED_JOBS") || !g_getenv("ANKA_SUPERVISOR") ||
         g_getenv("ANKA_REPLY_OP") || g_getenv("ANKA_PARK_FAULT"))) {
        bad();
    }
    admit(e, file, len);
    memory_region_init_rom_nomigrate(&mirror, OBJECT(ms), "anka64.code",
                                     BANK, &error_fatal);
    memcpy(memory_region_get_ram_ptr(&mirror), file, e->length);
    memory_region_add_subregion(get_system_memory(), 0, &mirror);
    if (g_getenv("ANKA_SUPERVISOR")) {
        static MemoryRegion rom;
        AnkaLinked *m = e->linked;
        FILE *f = fopen(g_getenv("ANKA_SUPERVISOR"), "rb");
        if (!f) {
            bad();
        }
        m->size = fread(m->rom, 1, BANK, f);
        m->vector = g_getenv("ANKA_PROTECTED_JOBS") ? 0 : setting("ANKA_VECTOR");
        if (fgetc(f) != EOF || ferror(f) || m->size % 4 || (!m->vector && !g_getenv("ANKA_PROTECTED_JOBS")) ||
            m->vector >= m->size || m->vector % 4) {
            bad();
        }
        fclose(f);
        if (g_getenv("ANKA_PROTECTED_JOBS")) {
            AnkaLinked *ctl = g_new0(AnkaLinked, 1);
            if (g_getenv("ANKA_INJECT")) {
                bad();
            }
            ctl->size = ctl->boundary[1] = m->size;
            memcpy(ctl->rom, m->rom, m->size);
            ctl->contexts = ctl->protected_jobs = true;
            ctl->page[2] = setting("ANKA_QUANTUM");
            if (g_getenv("ANKA_PARK_FAULT")) {
                uint64_t mode = setting("ANKA_PARK_FAULT");
                if (!mode || mode > 6) {
                    bad();
                }
                ctl->park_fault = mode;
            }
            m->size = 0;
            m->controller = ctl;
            if (g_getenv("ANKA_LAUNCH")) {
                if (e->initial_pc || ctl->page[2]) {
                    bad();
                }
                ctl->sealed = m;
                ctl->last_id = ctl->page[76] = 1;
                ctl->page[77] = 0;
                ctl->page[78] = 1;
                ctl->page[79] = e->length;
                ctl->page[80] = len;
            } else {
                ctl->users[1] = m;
                ctl->users[2] = g_memdup2(m, sizeof(*m));
                ctl->users[2]->inputs[0] = setting("ANKA_SECOND_R8");
                ctl->users[2]->inputs[1] = setting("ANKA_SECOND_R9");
            }
            if (g_getenv("ANKA_REPLY_OP")) {
                ctl->reply_op = setting("ANKA_REPLY_OP");
                ctl->page[46] = setting("ANKA_FIRST");
                ctl->page[47] = setting("ANKA_REVOKE_WAIT");
                for (int j = 1; j <= 2; j++) {
                    for (int r = 0; r < 6; r++) {
                        char name[32];
                        snprintf(name, sizeof(name), "ANKA_ARG%d_%d", j, r);
                        ctl->users[j]->args[r] = setting(name);
                    }
                }
            }
            e->linked = ctl;
            e->step_limit = 50000;
        } else {
            for (int i = 0; i < 8; i++) {
                char name[32];
                snprintf(name, sizeof(name), "ANKA_BOOT%d", i);
                m->page[i] = setting(name);
            }
            m->args[0] = setting("ANKA_R0");
            m->args[1] = setting("ANKA_R1");
            m->args[4] = setting("ANKA_R4");
            m->args[5] = setting("ANKA_R5");
            m->used = setting("ANKA_USED");
            m->revoke = setting("ANKA_REVOKE");
        }
        memory_region_init_rom_nomigrate(&rom, OBJECT(ms), "anka64.supervisor",
                                         BANK, &error_fatal);
        memcpy(memory_region_get_ram_ptr(&rom), e->linked->rom, BANK);
        memory_region_add_subregion(get_system_memory(), 0x4000, &rom);
    }
    qemu_register_reset(board_reset, cpu);
}

static void board_class(MachineClass *mc)
{
    mc->desc = "Standalone Anka64 protected linked-function board";
    mc->init = board_init;
    mc->default_cpu_type = "anka64-anka64-cpu";
    mc->default_ram_size = 1024 * 1024;
    mc->max_cpus = 1;
    mc->no_serial = mc->no_parallel = mc->no_floppy = mc->no_cdrom = true;
    mc->is_default = true;
}
DEFINE_MACHINE("anka64-linked", board_class)
