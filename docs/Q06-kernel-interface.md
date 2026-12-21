# Q06 — Kernel execution interface

Status — Q06.1a covers raw bytecode. Q06.2 adds linked development applications. Q06.3 provides a bounded console. The baseline is Anka 3c9979b with local changes including the QEMU frame feature and ongoing kernel work. Source references are relative to the selected Anka checkout under `src/anka64/`.

Fabric ABI 5 exposes the validated [run profiles](run-profiles.md) through `af_limits`. The limits below describe the default configuration.

## Run the development child

```bash
./build.sh --with-kleis
ANKA_TRACE=1 ./run.sh --kernel build/exit42.anka
```

Expected summary is `Anka64 KERNEL EXIT code=42 steps=4 tcg=2`. The host exits successfully on normal guest completion and prints the full unsigned guest result. A guest fault fails the run. Step counts cover only child dispatch, including its supervisor HALT.

| PC | Instruction | Execution |
| --- | --- | --- |
| 0 | MOVI R1,42 | QEMU TCG |
| 4 | MOVI R0,0 | QEMU TCG |
| 8 | TRAP 0 | Rust core enters the supervisor |
| 0x5000 | HALT | Rust kernel dispatches SYS_EXIT |

The board option enables developer ingress and execution for the supplied 4–4096 byte, word-aligned raw image. Use trusted development programs. The bridge provisions a private 4 MiB Fabric and selects a 32-instruction quantum with 4,096 rounds. QEMU caps child dispatch at 100,000 steps. The registered artifact, init supervisor and child follow Anka's existing placement and process lifecycle. This path has no linked C metadata, console forwarding, external interrupts or enrolled boot. Diagnostic frame, dump and revocation options are rejected. Use a fresh VM for each run.

## Q06.2 — Linked development applications

```bash
./run.sh --application build/applications/stage3-static_alias-0.aom
./run.sh --application build/applications/tc140-shared-{0,1}.aom
# The invalid Boolean should yield ProtectionFault and a nonzero host status.
./run.sh --application build/applications/abi2-invalid_bool-0.aom
```

Use trusted development inputs. Pass AOM modules in link order. The native build produces `build/ankald.bin` from the selected checkout’s userspace linker using Anka’s extended CC_B. Rebuild when that checkout changes. [application.py](../qemu/application.py) packages that linker followed by 1–64 modules. The 4 MiB transport limit includes the eight-byte ANKAQM01 header, little-endian u32 part count and lengths, payloads and up to three zero padding bytes. The standard Anka application profile independently limits admission. Raw diagnostic and raw kernel images retain their 4 KiB limit.

Anka’s `dev_runner::run_development_modules_stepped` validates each module, executes the guest linker, verifies the resulting image against the modules, seals it and registers it in a fresh application Fabric. Anka owns type evidence, protected frame manifest v7, union guards and relocations, pointer authority and locale services including SYS_LOCALE_REF and SYS_LOCALE_VALUE. QEMU uses the current Anka validation rules without parsing these formats. The separate in-process `RebuildArtifactStore::run_linked_c_application_stepped` requires execution authority, a current receipt, matching dependencies and the current profile including locale limits. Development files carry no receipt or enrollment authority.

ABI 3 adds `af_application_open`. Each issued ticket carries the executable prefix size in `value`. EXIT uses that field for the full guest result. The board reserves rounded code pages and one vector page for translation. It populates individual words after authorized Fabric fetches. Data and metadata stay in Anka. The launcher at vector + 16 executes a real CALL. Root RET reaches the return-to-exit stub, then TRAP and the supervisor HALT. Rust checks the sealed mapping and the canonical launcher words. The same 100,000-step QEMU limit applies here.

[The Rust reference](../src/linker.rs) exports ten all-Rust traces into `build/applications/`. [The native gate](../qemu/verify.py) checks each PC, instruction word, selected backend and final result. It covers shared static storage, read-only literal protection, static aliasing, invalid Boolean access, invalidated union aliases and the complete 22-module locale program. TC144 adds a local callback, 16 fixed arguments, variadic scalar access and a fault on an expired cursor. Successful traces must collectively execute PFUNC, PCALL, PARG and PVA. The verifier checks the current AOM v6 fixture and rejects a v4 version field and four malformed inputs before child dispatch. The fixtures come from Anka’s native emitters. Guest compiler fixed-point verification is separate. `--with-kleis` includes the paired static storage, union access, copy, layout, locale resource, handle and selection suites.

## Q06.3 — Bounded console

```bash
printf 'Hello Anka64\n' | ./run.sh --application --input - build/echo.aom
./run.sh --application --input examples/echo.c build/echo.aom > build/echo-copy.c
cmp examples/echo.c build/echo-copy.c
./run.sh --application --console build/echo.aom
```

The last invocation deliberately omits input. Echo returns guest code 1 on a read error. An empty file supplies EOF and echo returns 0. The host reports a normal guest exit with host status 0, including nonzero guest codes. Faults, invalid input and host I/O failures cause a nonzero host status. Without either console flag the existing diagnostic output format remains available.

| Resource | Behavior |
| --- | --- |
| Input | `--input FILE` or `--input -` reads up to 65,536 bytes before execution. A pipe must reach EOF. Byte 65,537 rejects the launch. |
| Guest operations | Protected `read_bytes` and `write_bytes` use SYS_READ_BYTES and SYS_WRITE. Anka checks the pointer and the entire requested span. The limit is 4,096 bytes per call. A rejected call returns −1. |
| Output | Anka accumulates up to 65,536 bytes. A write beyond the remaining space fails as a whole. QEMU forwards the completed buffer to stdout only on guest exit. A guest fault discards it. |
| Diagnostics | Console mode routes instruction traces and the result to stderr. Redirect stdout to capture arbitrary binary data. |

ABI 4 adds `af_application_input` and `af_application_output`. The value 256 starts an explicit input image and marks the end of indexed output. The session rejects input after dispatch and output before normal guest completion. Raw machines cannot acquire this channel. No host descriptor or memory pointer passes to guest code.

The developer runner drops the linker machine after image verification. Following Anka’s bounded publication path, it provisions a private 16 MiB Fabric with an application heap, checks storage, publishes the verified image and starts the bounded kernel policy. Input authority binds the image to the spawned child before its first instruction. The runner scrubs the retired private memory. The separate in-process receipt API retains its original execution policy.

The native gate compiles [echo](../examples/echo.c), [boundary checks](../tests/console_limits.c) and Anka’s typed input probe using the native protected AnkaCC2 emitter and current structure limits. The guest linker and kernel execute in Anka. The tests cover embedded NUL and 0xff, short reads, rejected ranges, EOF, absent authority, files, pipes and both limits. The optional Kleis gate includes the application run, typed input and typed syscall I/O suites and their false witnesses.

## Decision

Use the existing Rust Kernel as the sole owner of Fabric, processes, scheduling, events and services. Add a resumable instruction boundary inside the kernel. Initially run the transient parent and cleanup workers in Rust and translate only the admitted application child in QEMU. Keep the Q05 diagnostic board available for isolated ISA tests.

The Q05 diagnostic machine owns its own Fabric and a separate frame core in [frames.rs](../bridge/src/frames.rs). Reusing those objects for kernel execution would duplicate process state. A kernel-backed machine must use the actual scheduled process core on the actual kernel Fabric. Treat QEMU registers as a cache. Never reconstruct pointer kinds, event images, return stacks or grants from the cache.

## Traced execution path

| Stage | Existing code | Consequence for the bridge |
| --- | --- | --- |
| Development input | `dev_shell.rs` · `import_bytecode_file`, `register_linked_application` | Raw bytecode import sets code size to the whole file and literal start to zero. A linked C image needs its code, metadata, entry and profile preserved. A filename suffix alone cannot supply them. |
| Validation | `dev_runner.rs` · `resolve_artifact`, `validate_artifact_geometry`, `prepare_run_geometry` | Resolve the current object and generation, check placement, lengths and entry, then prepare transient supervisor and control objects. Ingress and execution use separate authority. |
| Launch | `dev_runner.rs` · `execute_prepared_run_gated`, `build_spawn_supervisor` | The runner moves Fabric into Kernel, selects the entry, boots init and provisions services. Init executes SYS_SPAWN and waits on the returned lifecycle handle. Keep the existing admission callback before the first child instruction. |
| Child creation | `os.rs` · `handle_spawn`, `prepare_process`, `spawn` | Anka builds mappings, private stack and sealed trap page, parses the actual sealed image metadata, and binds protected frames. Identify the child by parent, artifact and generation-qualified ProcessKey. A slot number alone can be reused. |
| Callable C entry | `os/application_entry.rs` · `selected_application_startup`, `launcher` | The launcher at trap VA + 16 executes CALL, MOV R1,R0, MOVI R0,SYS_EXIT, TRAP. Execute the root RET back to this launcher. Q05's early stop at root PUNFRAME would lose the exit. Direct entries follow their own selection rules. |
| Scheduling | `os.rs` · `Kernel::run`, `run_process_with_exit_stop` | Preserve wakeups, round membership, quantum and dispatch budgets. A child cannot run in its birth round. Pre-fetch delivery can consume the turn. Tick devices once on Continue or Halted and never on a fault. |
| Syscall | `os.rs` · `classify_halt`, `handle_syscall`, `resume_from_trap` | TRAP saves the event image. The sealed vector executes HALT. The kernel classifies privilege, vector PC and cause before dispatch. A returning syscall uses core.event_return() and clears halted. Never execute a second ERET. |
| Exit and collection | `os.rs` · `finish_process`, `handle_wait`, `reclaim_process` and `dev_runner.rs` · `execute_prepared_run_gated` | Exit closes resources, retires frames and leaves a zombie. WAIT collects the child. Init preserves the wait tag and detail in R9 and R10. Let the runner produce the report, reclaim init, scrub dynamic storage, release transient objects and return Fabric. |

### What the first application needs

Protected syscalls read the saved words and kinds. SYS_EXIT (0) uses scalar R1 with pair 0 untagged. SYS_WRITE (1) requires a live tagged buffer in R2/R3, length in R4, zero R1 and R5, and untagged pairs 0 and 2. The kernel checks the range and authority, stages bytes, then publishes them atomically. The explicit R0 result is the count or u64::MAX. SYS_READ_BYTES (20) uses a protected destination and provisioned process input. Preserve the distinction between absent input and EOF.

The bounded application policy in `os/application_run.rs` limits chunks to 4 KiB and total output to 64 KiB. It excludes timer and device registration. Keep Q05 interrupt injection disabled in that profile. QEMU should consume the existing byte output and structured child result. A host process exit status alone cannot distinguish a guest fault from a guest exit code.

## Rust and C boundary

The opt-in Anka `qemu-kernel` feature adds `import_bytecode_buffer`, `run_registered_stepped` and `core::dispatch`. QEMU uses [kernel.rs](../bridge/src/kernel.rs) and [anka_fabric.h](../bridge/include/anka_fabric.h). The worker owns the scheduler stack, so each blocking request resumes inside the same quantum. The Rust callback executes after a successful fetch and before instruction execution. The kernel and Fabric remain exclusively borrowed until it returns.

`af_kernel_open` creates an empty session. Stage little-endian words with `af_kernel_word`. The first `af_kernel_next` takes ticket zero. Later calls require the issued ticket, PC, word, destination and scalar value. Destination 16 selects Rust for every non-MOVI word. The bridge rejects mismatches without consuming the pending instruction. On cancellation `af_kernel_close` disconnects the waiting worker and joins it. The driver turns cancellation into a protection fault so that the parent can collect its child. Gates below describe the wider design, including future linked images and multiple address spaces.

1. **Open** an opaque execution session under the existing runner. Keep its ownership, limits and teardown path live across yields. A development run and an enrolled boot must have distinct constructors.
2. **Advance** until the scheduler reaches the selected child immediately before `core.step(&mut self.fabric)` in `os.rs`. Return a single-use ticket with session identity, process key, dispatch sequence, PC and executable mapping identity. Hold the scheduler position until that ticket completes. Other processes stay on the ordinary Rust path.
3. **Execute** one instruction. Start with an all-Rust ticket consumer to test scheduling equivalence. For TCG, split authorized fetch from execution so a ticket performs exactly one architectural fetch. Check the actual word against the translation mirror and revalidate identity before mutation. Keep pointer, memory, control and event operations in Anka. Accept only the decoded scalar destination and flags from TCG. Use write_register even for unchanged values. Reject stale, foreign, duplicate or out-of-order tickets before writes.
4. **Complete** through the existing StepResult match. Keep all ticking, halt classification, blocking, termination and fault handling there. Return the next runnable observation, a scheduler stop, a bounded-run failure or the final report. Invalidate cached translations when switching process, mapping or code generation. A PC alone cannot identify code across processes.
5. **Close** through runner cleanup on completion, cancellation or error. No borrowed Rust references or guest memory pointers cross the C ABI. Consume outstanding tickets and prohibit snapshots until private state and replay rules exist.

Calling Kernel::run(1,1) and then executing a TCG instruction would advance the child twice. That API is suitable for a reference run. It can schedule multiple processes in a round. Likewise, making handle_syscall public would bypass checks surrounding the real trap gate.

## Hosted boot remains separate

`hosted_boot.rs` opens the reservation channel, validates enrollment and boot identity, checks bootstrap and target stores, and uses RestartGuest::download_and_launch. Follow `os/compiler_retry/publication/consumer/published/storage/restart.rs` into `storage/launch.rs` and `dev_runner::run_accounted_stored_application`. Preserve the admission decision and attempt consumption. Do not retry uncertain consumption or treat a local raw file as an enrolled image. No live boot attempt was made during this review.

## Acceptance and remaining work

The bridge compares the full ordinary and resumed Rust development reports for exit 42 and checks domain cleanup, placement count and artifact identity. Anka tests count Fabric fetches and reject stale process and artifact generations. Bridge tests reject duplicate, foreign and malformed completions and exercise cancellation. The [native verifier](../qemu/verify.py) requires two TCG executions and the expected trap path, tests a returning SYS_YIELD, checks a full-width result, and distinguishes an illegal instruction from exit. The first fixture trace is saved in `build/kernel-exit42.log`.

Interactive streaming and hosted boot remain separate work. The console currently consumes a complete input image and returns the completed output buffer.

## Review evidence

- `build/q06-baseline.log` records the native regression build with all 66 block-device examples, including three deliberately disproved witnesses.
- `build/q06-serial.log` records 41 passing focused tests for development execution, entry selection, bounded policy, input, output, events, wait and HB117 validation. This is a focused selection, not the whole Anka suite.
- The parallel run in `build/q06-kernel.log` passed 39 tests and failed two at temporary-file removal in `dev_runner.rs` lines 1163 and 1195. Both had completed their behavioral assertions. The helper uses the same tag and process ID with a wall-clock timestamp. A name collision is plausible but unconfirmed. The serial rerun used the same tests and passed.
