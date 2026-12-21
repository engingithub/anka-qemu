#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "cpu.h"
#include "hw/boards.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "migration/blocker.h"
#include "qemu/cutils.h"
#include "anka_fabric.h"

static AfLimits limits;

static uint64_t checked(AfResult r, const char *op)
{
    if (r.status != AF_OK) {
        error_report("Anka64 %s failed (status %u, reason %u)", op, r.status, r.fault.reason);
        exit(1);
    }
    return r.value;
}

static void board_reset(void *opaque)
{
    CPUAnkaState *env = cpu_env(CPU(opaque));
    if (env->kernel) {
        if (env->started) {
            error_report("Kernel reset requires a fresh session");
            exit(1);
        }
        cpu_reset(CPU(opaque));
        env->pc = env->initial_pc;
        env->started = true;
        return;
    }
    if (env->frames) {
        if (env->started) {
            error_report("Protected reset requires a fresh Anka64 machine");
            exit(1);
        }
        cpu_reset(CPU(opaque));
        env->r[15] = env->initial_sp;
        env->enabled = 1;
        env->started = true;
        return;
    }
    checked(af_clear_returns(env->machine, env->context), "reset returns");
    cpu_reset(CPU(opaque));
}

static uint64_t irq_schedule(const char *key, bool admitted)
{
    const char *s = g_getenv(key);
    uint64_t step = 0;
    if (s && (!admitted || qemu_strtou64(s, NULL, 10, &step) ||
              !step || step > limits.diagnostic_steps)) {
        error_report("%s requires ANKA_FRAMES and a step in 1..%" PRIu64, key, limits.diagnostic_steps);
        exit(1);
    }
    return step;
}

static void kernel_init(MachineState *ms, const uint8_t *image, size_t len)
{
    static MemoryRegion rom;
    bool linked = !g_strcmp0(g_getenv("ANKA_KERNEL"), "linked");
    uint64_t id = checked(linked ? af_application_open() : af_kernel_open(), "kernel open");
    for (size_t i = 0; i < len; i += 4) {
        checked(af_kernel_word(id, ldl_le_p(image + i)), "kernel image");
    }
    const char *console = g_getenv("ANKA_CONSOLE");
    if (console && !strcmp(console, "input")) {
        checked(af_application_input(id, AF_CONSOLE_END), "begin input");
        int byte;
        size_t count = 0;
        while ((byte = fgetc(stdin)) != EOF) {
            if (++count > limits.console_bytes) {
                af_kernel_close(id);
                error_report("Anka64 console input exceeds %" PRIu64 " bytes", limits.console_bytes);
                exit(1);
            }
            checked(af_application_input(id, byte), "input");
        }
        if (ferror(stdin)) {
            af_kernel_close(id);
            error_report("Anka64 console input read failed");
            exit(1);
        }
    }
    AfDispatch d = af_kernel_next(id, 0, 0, 0, 0, 0);
    if (d.status != AF_ISSUE || d.supervisor || !d.ticket ||
        !d.value || d.value > limits.mirror_bytes || (d.value & 3) ||
        d.vector < d.value || (d.vector & 4095) || d.vector > limits.mirror_bytes ||
        (linked ? d.pc != d.vector + 16 : (d.pc || d.value != len))) {
        af_kernel_close(id);
        error_report("Anka kernel did not admit the development child");
        exit(1);
    }
    /* Translation-only mirror. The worker owns Fabric, stack and trap page. */
    size_t code_pages = ROUND_UP(d.value, 4096);
    memory_region_init_rom_nomigrate(&rom, OBJECT(ms), "anka64.kernel",
                                     code_pages + 4096, &error_fatal);
    uint8_t *bytes = memory_region_get_ram_ptr(&rom);
    if (linked) {
        stl_le_p(bytes + code_pages + 16, d.word);
    } else {
        memcpy(bytes, image, len);
    }
    stl_le_p(bytes + code_pages, af_kernel_halt());
    memory_region_add_subregion(get_system_memory(), 0, &rom);
    CPUState *cpu = cpu_create(ms->cpu_type);
    CPUAnkaState *e = cpu_env(cpu);
    e->step_limit = limits.kernel_steps;
    e->console_limit = limits.console_bytes;
    e->kernel = id;
    e->console = console != NULL;
    e->ticket = d.ticket;
    e->issued_word = d.word;
    e->vector = d.vector;
    e->length = d.value;
    e->initial_pc = d.pc;
    e->mirror = linked ? bytes : NULL;
    e->trace = g_strcmp0(g_getenv("ANKA_TRACE"), "1") == 0;
    qemu_register_reset(board_reset, cpu);
}

static void board_init(MachineState *ms)
{
    static MemoryRegion mirror;
    static Error *blocker;
    if (af_version() != AF_ABI_VERSION) {
        error_report("Anka Fabric ABI mismatch");
        exit(1);
    }
    limits = af_limits();
    if (!limits.max_modules) {
        error_report("Invalid Anka run profile");
        exit(1);
    }
    bool linked = !g_strcmp0(g_getenv("ANKA_KERNEL"), "linked");
    size_t limit = linked ? limits.bundle_bytes : 4096;
    g_autofree uint8_t *image = g_try_malloc(limit + 1);
    if (!image) {
        error_report("Anka64 image buffer allocation failed");
        exit(1);
    }
    size_t len = 0;
    const char *manifest = g_getenv("ANKA_FRAMES");
    const char *revoke = g_getenv("ANKA_REVOKE_AFTER");
    FILE *fp = ms->kernel_filename ? fopen(ms->kernel_filename, "rb") : NULL;
    uint64_t m, d, ctx, text, data;
    CPUState *cpu;
    CPUAnkaState *env;
    if (fp) {
        len = fread(image, 1, limit + 1, fp);
        if (ferror(fp)) {
            len = 0;
        }
        fclose(fp);
    }
    if (!len || len > limit || len % 4) {
        error_report("anka64-test needs -kernel %s (4..%zu bytes, multiple of 4)",
                     linked ? "ANKAQM01" : "RAW", limit);
        exit(1);
    }
    error_setg(&blocker, "Anka64 Fabric migration is unsupported");
    migrate_add_blocker(&blocker, &error_fatal);
    const char *console = g_getenv("ANKA_CONSOLE");
    if (console && (g_strcmp0(g_getenv("ANKA_KERNEL"), "linked") ||
                    (strcmp(console, "input") && strcmp(console, "output")))) {
        error_report("Anka64 console requires a linked application and input or output mode");
        exit(1);
    }
    if (g_getenv("ANKA_KERNEL")) {
        if ((g_strcmp0(g_getenv("ANKA_KERNEL"), "1") &&
             g_strcmp0(g_getenv("ANKA_KERNEL"), "linked")) || manifest || revoke ||
            g_getenv("ANKA_REVOKE_DATA_AFTER") || g_getenv("ANKA_DUMP_DATA") ||
            g_getenv("ANKA_TIMER_AFTER") || g_getenv("ANKA_DEVICE_AFTER")) {
            error_report("ANKA_KERNEL=1 requires a standalone development image");
            exit(1);
        }
        kernel_init(ms, image, len);
        return;
    }
    m = checked(af_create(1024 * 1024), "create");
    d = checked(af_domain(m), "domain");
    ctx = checked(af_context(m, d, AF_USER), "context");
    /* TC143 binds metadata to the sealed object. Only code gets RX. */
    size_t sealed_len = len;
    if (manifest) {
        size_t start = ROUND_UP(len, 8);
        size_t room = 4096 - start; /* next page is the supervisor vector */
        memset(image + len, 0, start - len);
        fp = fopen(manifest, "rb");
        size_t n = fp ? fread(image + start, 1, room + 1, fp) : 0;
        if (!n || n > room || n % 8 || ferror(fp) || g_strcmp0(g_getenv("ANKA_DUMP_DATA"), "1") == 0) {
            error_report("Invalid frame metadata or protected stack dump requested");
            exit(1);
        }
        fclose(fp);
        sealed_len = start + n;
        for (size_t i = start; i < sealed_len; i += 8) {
            checked(af_frame_metadata(m, ctx, ldq_le_p(image + i)), "frame metadata");
        }
    }
    text = checked(af_object(m, 0, sealed_len), "text");
    for (size_t off = 0; off < sealed_len; off += 4) {
        checked(af_initialize(m, text, off, 4, ldl_le_p(image + off)), "initialize");
    }
    checked(af_seal(m, text), "seal");
    checked(af_grant(m, d, text, 0, len, AF_R | AF_X), "grant RX");
    checked(af_map(m, ctx, text, 0), "map");
    /* The data object lives entirely in Fabric. Separate grants test
     * atomic permission, read-only access and spans crossing a boundary. */
    data = checked(af_object(m, 0x10000, 4096), "data");
    if (manifest) {
        checked(af_grant(m, d, data, 0, 4096, AF_R | AF_W), "stack RW");
    } else {
        checked(af_grant(m, d, data, 0, 4032, AF_R | AF_W | AF_A), "data RWA");
        checked(af_grant(m, d, data, 4032, 32, AF_R | AF_W), "data RW");
        checked(af_grant(m, d, data, 4064, 32, AF_R), "data R");
    }
    checked(af_map(m, ctx, data, 0x8000), "map data");
    /* Only translation reads this mirror. Every executed instruction must
     * independently fetch the same word from the sealed Fabric object. */
    memory_region_init_rom_nomigrate(&mirror, OBJECT(ms), "anka64.translation",
                                     manifest ? 8192 : 4096, &error_fatal);
    uint8_t *rom = memory_region_get_ram_ptr(&mirror);
    memcpy(rom, image, len);
    if (manifest) {
        for (unsigned i = 0; i < 3; i++) {
            stl_le_p(rom + 4096 + 4 * i, af_vector_word(i));
        }
    }
    memory_region_add_subregion(get_system_memory(), 0, &mirror);
    cpu = cpu_create(ms->cpu_type);
    env = cpu_env(cpu);
    env->step_limit = limits.diagnostic_steps;
    env->machine = m;
    env->context = ctx;
    env->text = text;
    env->data = data;
    env->dump_data = g_strcmp0(g_getenv("ANKA_DUMP_DATA"), "1") == 0;
    if (manifest) {
        env->initial_sp = checked(af_frame_admit(m, ctx, len), "frame admission");
        env->frames = true;
    }
    const char *data_revoke = g_getenv("ANKA_REVOKE_DATA_AFTER");
    if (data_revoke && (qemu_strtou64(data_revoke, NULL, 10, &env->data_revoke_after) ||
                        !env->data_revoke_after || env->data_revoke_after > limits.diagnostic_steps)) {
        error_report("ANKA_REVOKE_DATA_AFTER must be 1..%" PRIu64, limits.diagnostic_steps);
        exit(1);
    }
    env->timer_after = irq_schedule("ANKA_TIMER_AFTER", env->frames);
    env->device_after = irq_schedule("ANKA_DEVICE_AFTER", env->frames);
    env->length = len;
    if (revoke && (qemu_strtou64(revoke, NULL, 10, &env->revoke_after) ||
                   !env->revoke_after || env->revoke_after > limits.diagnostic_steps)) {
        error_report("ANKA_REVOKE_AFTER must be 1..%" PRIu64, limits.diagnostic_steps);
        exit(1);
    }
    env->trace = g_strcmp0(g_getenv("ANKA_TRACE"), "1") == 0;
    qemu_register_reset(board_reset, cpu);
}

static void board_class(MachineClass *mc)
{
    mc->desc = "Anka64 single-core Fabric diagnostic board";
    mc->init = board_init;
    mc->default_cpu_type = "anka64-anka64-cpu";
    mc->default_ram_size = 1024 * 1024;
    mc->max_cpus = 1;
    mc->no_serial = mc->no_parallel = mc->no_floppy = mc->no_cdrom = true;
    mc->is_default = true;
}
DEFINE_MACHINE("anka64-test", board_class)
