# Anka64 QEMU bring-up

[FP07 floating-point replay](docs/FP07.md) runs linked Rust and AnkaCC
images on standalone TCG for comparison with Anka64Core and MCPUR2.

[K4L.3b scalar machine resources](docs/K4L.3b.md) verifies configurable
capacity, guest mappings, timer preemption and safe context reuse.

[K4L.2 guest-controlled launch](docs/K4L.2.md) checks creation, publication,
trap and retirement across two uses of one protected slot.

[K4B protected WAIT and POST](docs/K4B.md) checks one-shot scalar replies
across context switches and revocation during a wait.

[K4P protected preemption](docs/K4P-switches.md) checks pointer authority,
activation frames and return targets across timer-driven switches.

[K4 process and memory execution](docs/K4-contexts.md) runs a guest
scheduler with timer preemption, WAIT, scalar IPC and memory revocation
on the standalone target. Run `bash qemu/standalone.sh` to replay K2 through K4B.

[K3 supervisor execution](docs/K3-service.md) runs the compiled boot guards,
TRAP dispatch and bounded protected write through ERET on standalone QEMU.

[Standalone K2 execution](docs/K2-bridge-free.md) runs the saved Rust kernel wait-result encoder and runnable predicate without the Rust bridge. Build and verify it with `bash qemu/standalone.sh`.

Anka-QEMU is an experimental execution engine for Anka64. Its central question is whether we can accelerate the guest compiler and regression workloads while preserving the behavior of Anka’s reference implementation.

See [development run profiles](docs/run-profiles.md) to set module, scheduler, console and execution limits without rebuilding.

## Updating from Anka

With the three sibling checkouts, run `python3 -B ../anka-cranelift/scripts/sync_anka.py` here to rebuild QEMU, regenerate Cranelift fixtures and exercise them together. Add `--watch` for continuous local verification. The coordinator requires the sibling Anka source used by Cranelift. The standalone QEMU build still accepts other `ANKA_SRC` paths.

The sibling project maintains the [synchronization guide](https://github.com/engingithub/anka-cranelift/blob/main/docs/sync-anka.md) and [Anka64 platform roadmap](https://github.com/engingithub/anka-cranelift/blob/main/docs/Anka64-self-hosting.md).

## Project boundary

**Anka defines the architecture. Treat the Anka checkout selected by `ANKA_SRC` as read-only.** Anka owns the ISA, Fabric authorization, protected execution, kernel behavior and Kleis contracts. When Anka changes, adapt the emulator and its tests here.

- Keep experiments, instrumentation, benchmarks, differential tests and experimental Kleis theories in `anka-qemu`. Direct generated files, build products and logs to this project’s `build/` directory.
- Read and build against Anka’s existing interfaces. Changes to Anka source, configuration, tests, build scripts or theories require explicit authorization for that specific upstream change. The Q06.4a interactive console theory pair was a one-time exception.
- If an experiment needs a new Anka interface or exposes a discrepancy, record a reproducer and the proposed change here. The Anka project decides whether to change the architecture or adopt an execution engine.

## How we evaluate acceleration

Start by timing the same guest compiler and linker workloads on Anka’s Rust interpreter and QEMU. Record the Anka revision, local changes, inputs and build settings. Separate startup and bridge costs from guest execution time. Profile instruction frequencies and Fabric operations before choosing what to optimize.

Evaluate native scalar translation, basic blocks and authorized memory access against the reference. Compare compiler output, architectural state, pointer authority and fault behavior. The [C03.15 compiler fixed point](docs/C03.15-cc2-fixed-point.md) passed in a private QEMU build. An embeddable engine that runs regression workloads without starting a VM per test remains a longer-term goal. Speedup and upstream adoption remain open questions.

Run `python3 -B bench/fixed_point.py` after the native build to reproduce the complete CC2 witness. Use `--small-only` to compare strict dispatch and batched execution against the independent two-file reference.

### Guest compiler and linker benchmarks

Run `python3 -B bench/run.py --runs 3` after the native build, or add `--rust-only` for the interpreter and Fabric profiles. Then run `python3 -B bench/nop.py` to check the compact images and rank guest functions. [P2.2 compact emission](docs/P2.2-compact-emission.md) records the TC143 results under `build/perf-compact/`.

The [original P1/P2 measurements](docs/P1-P2-guest-tools.md) and [P2.1 NOP analysis](docs/P2.1-nop-provenance.md) cover the earlier padded format. Their local results remain under `build/perf/`.

[P2.3 paired timings](docs/P2.3-paired-timing.md) compare committed TC142 and TC143 releases. [P2.4 linker scan analysis](docs/P2.4-linker-scan.md) identifies a single validation loop for Anka to consider.

## Current status

**Q05 diagnostic execution is complete.** The single-core QEMU 10.2.0 `anka64-test` machine decodes all 57 Anka64 descriptors. It supports [scalar instructions](docs/Q04-scalar-translation.md), [Fabric data operations and protected CALL/RET](docs/Q05-protected-memory.md). The diagnostic profile uses protected frame manifest v7. Linked applications use AOM v6. The bridge delegates PFUNC, PCALL, PARG and PVA to Anka and rejects raw execution without frame authority. Protected TRAP, ERET and scheduled timer and device interrupts use a sealed diagnostic vector. The [Q06 kernel mode](docs/Q06-kernel-interface.md) runs raw bytecode and protected C applications through Anka’s scheduler and guest linker. Enrolled boot remains future work.

See the [native board notes](docs/Q03-native-board.md) for build inputs, test coverage and limitations.

## Run

Use GLib, Pixman, Ninja (or uv), make, tar, shasum, Bash, Rust with edition 2024 support, Cargo, Python 3, Git, curl, nm and a C11 compiler. The default Anka checkout is ~/git/cee/anka. The Anka checkout must include the opt-in `qemu-frames` and `qemu-kernel` features. Run from this project.

```bash
./build.sh
./run.sh                       # Run build/sum.bin
ANKA_TRACE=1 ./run.sh          # Print one row per committed instruction
./run.sh /path/to/program.bin  # Run a raw guest image
ANKA_TRACE=1 ./run.sh --kernel build/exit42.anka  # Development mode, expected guest exit 42
./run.sh --application build/applications/stage3-static_alias-0.aom
./run.sh --application build/applications/tc140-shared-{0,1}.aom
printf 'Hello Anka64\n' | ./run.sh --application --input - build/echo.aom
./run.sh --application --input examples/echo.c build/echo.aom > build/echo-copy.c
ANKA_FRAMES=build/frames/nested.frames ./run.sh build/frames/nested.bin
ANKA_FRAMES=build/frames/trap.frames ./run.sh build/frames/trap.bin
./build.sh --bridge-only       # Run Q01 and Q02 without the native QEMU build
# Include Anka's existing Kleis contracts
./build.sh --with-kleis
# Or use another checkout
ANKA_SRC=/absolute/path/to/anka ./build.sh
```

[Q06.3 console mode](docs/Q06-kernel-interface.md#q063--bounded-console) accepts a finite input file or pipe. Use `--console` for output only. Guest bytes go to stdout on normal guest exit. Diagnostics and the guest result go to stderr. The native build compiles [echo.c](examples/echo.c) with the checkout’s native AnkaCC2 stage-3 emitter.

The first build downloads QEMU v10.2.0 scripts/decodetree.py and checks its SHA-256 before execution. Cargo may download dependencies. For an offline build with cached crates, set CARGO_NET_OFFLINE=true and QEMU_DECODER to the absolute path of a trusted local decodetree.py. An explicit override skips the pinned checksum.

The generated Cargo workspace uses [the pinned bridge lockfile](bridge/Cargo.lock). The native build compiles the selected checkout’s userspace `ankald.c` with extended CC_B. It runs ten protected TC140, TC142 and TC144 fixtures through both Rust and QEMU. The 22-module locale case takes the longest. The normal build runs the Q01 decoder and reference loop, a differential Rust test, both C bridge suites and native QEMU tests. The first native build also downloads the QEMU source tarball and bootstraps missing tools locally. The optional theory checks use `KLEIS_BIN` (default `kleis` on PATH or `~/.cargo/bin/kleis`) and `KLEIS_ROOT` (default the sibling Kleis checkout). Use absolute paths for overrides. The bridge has been tested on macOS arm64.

## What to inspect after each change

- `build/frames/` contains paired programs, manifests and traces with pair tags, frame depth and return depth.

- `build/q05/cases.tsv` lists memory and control-flow cases. Compare the paired trace and data files. The three revocation cases require denied readback.

- `build/q04/cases.tsv` lists the 34 additional scalar programs. Compare each pair of Rust and QEMU traces in the same directory.

- `build/qemu-out/qemu-system-anka64` is the local executable. Compare `build/qemu.tsv` with `build/reference.tsv`. Configuration and build logs are under `build/`.

- build/anka-revision.txt records Git HEAD and source status. Local edits are included by Cargo. For reproducible comparisons use a clean source tree and preserve build/Cargo.lock.
- build/isa.tsv lists the opcode, operands, semantic tag, memory effect and flag effect from desc::INSNS. A difference from baseline.tsv fails the build. Review the diff and update the implementation and tests before copying build/isa.tsv to baseline.tsv.
- build/anka64.decode is the generated QEMU input. build/decode.inc is the generated C decoder. build/handlers.inc records operands for tests only. The 512 probes cover eight payloads for each six-bit opcode, including unknown opcodes. They test dispatch and extracted fields. Legality and execution are separate checks. R/I/B/S layouts are explicitly mapped in src/main.rs.
- build/sum.bin is a little-endian 32-byte code fixture at PC zero. build/reference.tsv records the Rust CPU executing through Fabric with sealed RX text. Expect 44 steps, final PC 28, R0 = 55, and Halted. This is a diagnostic fixture, not an enrolled system image.
- [bridge/include/anka_fabric.h](bridge/include/anka_fabric.h) and `build/libanka_fabric.a` are the normal ABI and release-profile archive. The script generates the shared Cargo manifest under build/ so the Anka dependency follows ANKA_SRC.
- [tests/fabric_bridge.c](tests/fabric_bridge.c) runs as `build/check-bridge` and `build/check-diagnostics`. Only the latter includes staged writes and physical inspection. The build checks the normal archive's symbols.
- build/cargo.log and build/bridge-cargo.log contain compiler diagnostics. Treat outputs as valid only after a successful script exit. Changes to execution that preserve descriptor tags require more differential tests.

## Native QEMU roadmap

- **Q01 — Decoder and reference tests · complete.** Generate decoder patterns from Anka and compare the generated decoder with Rust. Run the reference loop through Fabric.
- **Q02 — [Rust Fabric bridge](docs/Q02-rust-fabric-bridge.md) · complete.** Verify authorization, transactions, revocation and fault records through a standalone C client.
- **Q03 — [Native target and board](docs/Q03-native-board.md) · complete.** Build a single-core anka64-test board, reset at PC zero and execute sealed text through TCG with runtime Fabric checks.
- **Q04 — [Scalar translation and differential tests](docs/Q04-scalar-translation.md) · complete.** Compare 33 scalar opcodes, all 16 branch encodings and 30 fault cases with Rust.
- **Q05 — [Protected memory and control flow](docs/Q05-protected-memory.md) · complete for the diagnostic board.** Guest data access and protected calls run through the Rust bridge. The current frame loader validates manifest v7 and protected register kinds. Protected events restore the interrupted context through ERET.
- **Q06 — Operating environment and boot · in progress.** [Q06.3](docs/Q06-kernel-interface.md) keeps scheduling, process launch and services in Anka and yields one child instruction at a time to QEMU. The kernel path translates MOVI through TCG and delegates other instructions to the live Rust core. Preserve HB117 enrollment, artifact and attempt verification for hosted boot. Treat multicore, devices, snapshots and migration as later milestones. Keep snapshots disabled until protected state and replay rules are specified.

References: [QEMU decodetree](https://www.qemu.org/docs/master/devel/decodetree.html), [TCG](https://www.qemu.org/docs/master/devel/tcg.html), [build system](https://www.qemu.org/docs/master/devel/build-system.html).
