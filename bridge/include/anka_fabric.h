#ifndef ANKA_FABRIC_H
#define ANKA_FABRIC_H
#include <stdint.h>

#define AF_ABI_VERSION 5
enum { AF_OK, AF_FAULT, AF_INVALID, AF_DENIED, AF_INTERNAL };
enum { AF_USER, AF_SUPERVISOR };
enum { AF_R=1, AF_W=2, AF_X=4, AF_A=8 };
enum { AF_FETCH=1, AF_READ, AF_WRITE, AF_ATOMIC };
enum {
    AF_NO_CAPABILITY=1, AF_STALE_GENERATION, AF_WRONG_PERMISSION, AF_INVALID_OBJECT,
    AF_TRANSLATION, AF_ALIGNMENT, AF_CONTROL_FLOW, AF_ILLEGAL_INSTRUCTION,
    AF_DIVIDE_BY_ZERO, AF_ARITHMETIC_OVERFLOW, AF_ARITHMETIC_SHIFT,
    AF_ARITHMETIC_OPERAND_KIND, AF_LENGTH_MISMATCH, AF_INVALID_SPAN
};

/* By-value ABI. Only AF_OK carries a value. Only AF_FAULT carries a fault.
 * IDs and generations can be zero. Check presence flags before using them. */
typedef struct {
    uint64_t agent, domain, transaction, object, generation, offset, length, pc;
    uint32_t privilege, width, kind, reason, has_generation, has_pc, has_transaction, reserved;
} AfFault;
typedef struct { uint32_t status, reserved; uint64_t value; AfFault fault; } AfResult;

#ifdef __cplusplus
extern "C" {
#endif
uint32_t af_version(void);
/* Zero max_modules indicates a configuration error. */
typedef struct {
    uint64_t max_modules, bundle_bytes, console_bytes, mirror_bytes;
    uint64_t diagnostic_steps, kernel_steps, tool_steps, stage_steps;
} AfLimits;
AfLimits af_limits(void);
uint32_t af_is_illegal(uint32_t word);
/* Trusted host setup. Object and domain IDs are local to their machine.
 * Machine destruction invalidates all child contexts. */
AfResult af_create(uint64_t ram_bytes);
AfResult af_destroy(uint64_t machine);
AfResult af_domain(uint64_t machine);
AfResult af_context(uint64_t machine, uint64_t domain, uint32_t privilege);
AfResult af_close_context(uint64_t machine, uint64_t context);
AfResult af_object(uint64_t machine, uint64_t base, uint64_t size);
AfResult af_initialize(uint64_t machine, uint64_t object, uint64_t offset, uint32_t width, uint64_t value);
AfResult af_seal(uint64_t machine, uint64_t object);
AfResult af_revoke(uint64_t machine, uint64_t object);
AfResult af_grant(uint64_t machine, uint64_t domain, uint64_t object, uint64_t offset, uint64_t length, uint32_t permissions);
AfResult af_map(uint64_t machine, uint64_t context, uint64_t object, uint64_t va);

/* Development kernel v2. Value is code size on ISSUE and the exit code on EXIT. A zero ticket starts a staged session once.
 * Status zero rejects the request. Dest 16 delegates the fetched word to Rust. */
enum { AF_ISSUE=1, AF_EXIT, AF_PROTECTION_FAULT, AF_SUPERVISOR_FAULT };
typedef struct {
    uint64_t ticket, pc, vector, object, generation, slot, value;
    uint32_t incarnation, word, supervisor, status;
} AfDispatch;
AfResult af_kernel_open(void);
AfResult af_application_open(void);
enum { AF_CONSOLE_END = 256 };
/* Start input with AF_CONSOLE_END, then stage bytes before the first ticket.
 * Read completed output by index until AF_CONSOLE_END, before closing. */
AfResult af_application_input(uint64_t id, uint32_t byte);
AfResult af_application_output(uint64_t id, uint32_t index);
AfResult af_kernel_word(uint64_t id, uint32_t word);
AfResult af_kernel_close(uint64_t id);
uint32_t af_kernel_dest(uint32_t word);
uint32_t af_kernel_halt(void);
AfDispatch af_kernel_next(uint64_t id, uint64_t ticket, uint64_t pc,
                          uint32_t word, uint32_t dest, uint64_t value);

/* Trusted raw CPU hooks. Call af_call after a successful CALL fetch. */
uint32_t af_requires_frame(uint32_t word);
AfResult af_clear_returns(uint64_t machine, uint64_t context);
AfResult af_call(uint64_t machine, uint64_t context, uint64_t pc);
AfResult af_ret(uint64_t machine, uint64_t context, uint64_t lr);

/* Trusted frame-only profile. All authority stays in the Rust context. */
typedef struct {
    AfResult result;
    uint64_t regs[16];
    uint32_t mask, depth, returns, finished;
    uint32_t flags, supervisor, enabled, events, cause, pending;
    uint64_t resume;
} AfFrameStep;
/* Fixed supervisor handler. Source bits are timer=1 and device=2. */
uint32_t af_vector_word(uint32_t index);
AfFrameStep af_frame_irq(uint64_t machine, uint64_t context, uint64_t pc, uint32_t sources);
AfResult af_frame_metadata(uint64_t machine, uint64_t context, uint64_t word);
AfResult af_frame_admit(uint64_t machine, uint64_t context, uint64_t length);
uint32_t af_frame_special(uint32_t word);
AfFrameStep af_frame_step(uint64_t machine, uint64_t context, uint64_t pc, uint32_t word);
AfResult af_frame_prepare(uint64_t machine, uint64_t context, uint64_t pc, uint32_t word);
AfResult af_frame_commit(uint64_t machine, uint64_t context, uint64_t next, uint64_t value, uint32_t flags);

/* CPU runtime. Addresses are virtual. Widths are in bytes. */
AfResult af_fetch(uint64_t machine, uint64_t context, uint64_t pc);
AfResult af_load(uint64_t machine, uint64_t context, uint64_t pc, uint64_t va, uint32_t width);
AfResult af_store(uint64_t machine, uint64_t context, uint64_t pc, uint64_t va, uint32_t width, uint64_t value);
AfResult af_exchange(uint64_t machine, uint64_t context, uint64_t pc, uint64_t va, uint64_t value);

#ifdef AF_TESTING
/* Diagnostic archive only. Never link these into the VM. */
AfResult af_test_prepare(uint64_t machine, uint64_t context, uint64_t object, uint64_t offset, uint64_t length, uint64_t value);
AfResult af_test_commit(uint64_t machine, uint64_t ticket);
AfResult af_test_peek(uint64_t machine, uint64_t base);
#endif
#ifdef __cplusplus
}
#endif
#endif
