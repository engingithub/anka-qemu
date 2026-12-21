# Q05 — Fabric memory and protected control flow

The decoder covers 57 descriptors. The raw board supports 42 instructions. The diagnostic frame tests exercise nine pointer instructions, protected TRAP and supervisor ERET. The four TC144 instructions PFUNC, PCALL, PARG and PVA require protected execution. Q05 tests their rejection in raw mode. [Q06](Q06-kernel-interface.md) tests successful execution with linked call metadata.

## Reproduce

```bash
./build.sh --with-kleis
./run.sh build/q05/nested-call.bin
ANKA_TRACE=1 ./run.sh build/q05/mixed-width.bin
cmp build/q05/mixed-width.rust.data build/q05/mixed-width.qemu.data
```

A nested call saves LR through Fabric before a second CALL and restores it before RET. It should halt with R0 equal to 42. To see a deliberate fault, run `ANKA_TRACE=1 ./run.sh build/q05/wrong-link.bin`. It must stop with ControlFlowViolation. To reproduce the scheduled revocation case manually, use `ANKA_REVOKE_DATA_AFTER=5 ANKA_DUMP_DATA=1 ./run.sh build/q05/revoked-load.bin`. The guest and the diagnostic readback both lose access.

## Raw board contract

The [board](../qemu/overlay/hw/anka64/test.c) maps the exact sealed image at zero with RX authority. One separate 4 KiB data object is initially zero. It has three non-overlapping grants. A transaction must fit in one grant. Adjacent grants cannot be combined.

| Guest bytes inclusive | Permission |
| --- | --- |
| 0x8000–0x8fbf | Read, write and atomic exchange |
| 0x8fc0–0x8fdf | Read and write |
| 0x8fe0–0x8fff | Read only |

[TCG memory helpers](../qemu/overlay/target/anka64/memory.c.inc) snapshot both operands before access. LDB, STB, LDH, STH, LD, ST and XCHG check signed displacement addition for overflow and underflow. The bridge uses Anka's `resolve_range_single_entry` to check the virtual span, mapping uniqueness and object offset including the exclusive end. An invalid address or a span crossing a mapping boundary raises TranslationFault before an operand transaction. A span inside one mapping that crosses grants on this board raises WrongPermission. Data is little-endian. Narrow stores truncate, narrow loads zero-extend, and XCHG performs one Fabric exchange. Destination writes occur after success. The data object has no QEMU RAM alias.

The [control bridge](../bridge/src/control.rs) keeps a separate stack of return authorities per context. Immediately after the authorized instruction fetch, CALL checks execute permission and records the code object, generation and return address. RET checks LR and generation before popping. A failed check leaves the stack intact. Board reset clears return authority. Data is initialized at machine creation. Use a fresh invocation for independent tests.

## Evidence

The [Rust generator](../src/q05.rs) records 56 cases in `build/q05/cases.tsv`. The [verifier](../qemu/verify.py) compares 1,367 attempted steps, including the final PC, register file, flags and outcome for all 51 fault cases. It checks all 4,096 bytes at termination for 53 cases. QEMU reads through the guest context after termination, before process exit. Those diagnostic reads are additional Fabric transactions. For the three revoked cases, the verifier requires StaleGeneration on readback and makes no byte comparison. The harness does not compare every internal Fabric transaction.

For each of the seven operations, three programs test MAX + 1, MAX + 0x8001 and zero minus one. Wrapping the first two would reach sealed text and writable data respectively. The verifier requires TranslationFault, an unchanged PC, registers and flags, and an intact seeded page independently of agreement between Rust and QEMU. The boundaries program checks that exact subtraction to zero still succeeds. The Kleis gate runs 67 checked-addressing examples and requires explicit disproof of all 67 false witnesses.

Tests include overlapping operands, unaligned accesses, endianness, truncation, split spans, no atomic permission, sealed text, unmapped addresses, revocation, nested and backward calls, forged LR, replay and missing frame admission. The bridge unit test also verifies context isolation, preservation after failed RET, reset and stale code generation. Kleis checks the existing pointer encoding and frame contracts. Those checks alone do not prove the QEMU implementation.

## Admitted stack frames

```bash
./build.sh --with-kleis
ANKA_TRACE=1 ANKA_FRAMES=build/frames/nested.frames ./run.sh build/frames/nested.bin
cmp build/frames/nested.rust.tsv build/frames/nested.qemu.tsv
```

The nested program passes a local through a pointer slot. A callee increments its value from 42 to 43. Expect `Anka64 FRAME EXIT pc=52 steps=19 r0=43`. The diagnostic board stops after the root PUNFRAME immediately before its RET. It has no caller to supply root return authority. Nested RET executes normally. A tag can remain visible after a scope ends. Dereferencing that expired token faults.

The trusted host supplies raw code and a separate canonical Anka version 7 manifest via `ANKA_FRAMES`. The board appends the manifest at `align8(code_size)`, zeroes any four-byte gap and seals the combined image. Only code receives RX permission. The manifest must be a nonempty multiple of eight bytes. The combined image must fit below the supervisor vector at 4096. The frame-only profile requires zero counts for literals, static objects and static references. The bridge reads code through Fabric and calls Anka's opt-in `qemu-frames` API. Anka validates the manifest against the instructions and binds it to the sealed image and stack generation. There is no artifact signature or OS enrollment in this profile. Without metadata the board stays raw. Invalid metadata stops loading.

The stack replaces the raw data page at 0x8000–0x8fff with one RW grant in a private domain. Initial SP is 0x9000. The bridge blocks scalar data access, raw call hooks, remapping and domain sharing for this context. Protected stack dumps and in-place resets are unsupported. Start a fresh machine to reset the program.

### Execution and checks

- [Rust bridge](../bridge/src/frames.rs) keeps pointer authority in Anka. For pointer instructions and protected CALL/RET, a TCG helper checks the expected PC and admitted word and invokes one Anka core step with a live Fabric fetch. It copies out register values, tag bits and depths. These operations share the reference semantics.
- [TCG](../qemu/overlay/target/anka64/translate.c) executes scalar instructions. Rust checks the fetched word, tagged operands and expected next PC. Every scalar destination commits through `write_register`, including same-value writes to either lane. Bit i in the trace denotes the pair starting at register 2i. No guest register can supply a tag.
- [Fixtures](../src/frames.rs) compare 117 steps across 12 programs with a separate all-Rust execution. Tests cover the nine frame and pointer opcodes, nested calls, all four payload widths, stale locals, same-value writes, copied integers, arithmetic fault priority, bounds, slot alignment and skipped frame exit. The [native verifier](../qemu/verify.py) also checks code and stack revocation, 19 admission rejections including a v6 manifest, raw rejection and stack dump denial. These tests check integration and scalar translation. They do not independently prove the shared Rust pointer implementation.

## Protected events

```bash
ANKA_TRACE=1 ANKA_FRAMES=build/frames/trap.frames ./run.sh build/frames/trap.bin
ANKA_TRACE=1 ANKA_TIMER_AFTER=8 ANKA_DEVICE_AFTER=8 \
  ANKA_FRAMES=build/frames/masked.frames ./run.sh build/frames/masked.bin
cmp build/frames/masked.rust.tsv build/frames/masked.qemu.tsv
```

The first run exits at PC 28 after 18 instructions with R0 equal to 43. The second exits at the same PC and value after 24 instructions. The trace files compared above are produced by the build verifier.

A nested function traps at PC 40 with a live pointer in R2/R3, two active frames and one pending return. Anka suspends those authorities, masks interrupts and transfers to 0x1000. The [fixed supervisor handler](../src/vector.rs) writes R2 and LR, changes ZNCV and executes ERET at 0x1008. The bridge requires a live supervisor event at the expected PC before it dispatches a vector word. Anka checks the header against its private saved image, consumes it once and restores the interrupted state. The caller resumes at PC 44, increments the pointed-to value, and returns through the original CALL authority.

The vector has a separate sealed RX Fabric object and a second translation page. The handler, TRAP and ERET run through the protected TCG helper and Anka core step, including a fresh Fabric fetch. ABI 2 copies out observations. The private event image stays in Rust. Raw programs have no vector. Raw ERET faults with ControlFlowViolation and the admitted user manifest excludes ERET. The board supplies no system services, result lanes, arbitrary supervisor code or OS boot.

### Interrupt timing and traces

`ANKA_TIMER_AFTER` and `ANKA_DEVICE_AFTER` post one interrupt each after the selected instruction retires (1–100000, protected programs only). The root frame exit terminates execution before sampling. Pending requests remain latched while masked. Anka arbitrates at instruction boundaries and may immediately enter a pending handler on return. These are deterministic test injections. Hardware devices and real-time scheduling remain future work.

Trace rows show state after retirement and interrupt sampling. The six fields following return depth are supervisor mode, interrupt enable, event depth, cause (0 none, 1 syscall, 2 timer, 3 device), resume PC and pending bits (1 timer, 2 device). In the masked example the cause sequence is 1, 2, 3 and pending bits are 3, 2, 0. All three return PCs are 44.

The four event fixtures compare 84 steps against direct Rust execution. The verifier also checks the expected cause sequence, restored flags, tags and depths, and denial of resumed fetch after text revocation. Bridge tests cover corrupted event headers, foreign contexts and replay. The handler semantics are shared with the reference CPU. The differential tests exercise integration with TCG and the board.

The Kleis gate runs the pointer event and interrupt suites and all 66 examples in `anka_block_device.kleis`. It requires 63 passes and explicit Z3 disproofs of the three named false witnesses. DMA-13 now uses the same 64-bit generation width as the DMA helpers.
