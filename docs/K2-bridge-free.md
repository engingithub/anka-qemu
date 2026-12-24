# K2 · Running the Rust wait-result encoder without a Rust execution bridge

**Level 5 passed for encode_wait_result and Process::is_schedulable.** The standalone QEMU 10.2.0
board runs both saved linked images via TCG. The executable SHA-256 for
the tested macOS build was
`e31c8ee71e80265ac46d1e4773ebf7ce5249cb0e826766ab94cd610358fe7841`.
The executable hash may vary across builds. The guest hashes are fixed.

## Reproduce

Run from anka-qemu with the sibling anka-cranelift evidence including both K2
functions in docs/evidence/k2. The original 4df0b3f has only the encoder. Use the same QEMU build
prerequisites as the development build, including Ninja, pkg-config,
GLib and Pixman. The script uses the cached QEMU archive when available.
No Rust toolchain, Anka build, AOM regeneration or relink is required.

```sh
bash qemu/standalone.sh
python3 -B qemu/check-standalone.py
ANKA_CODE_SIZE=196 ANKA_ENTRY=140 ANKA_R8=0 ANKA_R9=42 \
  build/standalone/out/qemu-system-anka64 -M anka64-linked -cpu anka64 \
  -accel tcg -display none -nodefaults \
  -kernel ../anka-cranelift/docs/evidence/k2/encoder-first.bin
```

The [recorded run](evidence/K2-exited42.txt) ends with `EXIT 192 24 0 42`.
Each STEP reports PC, instruction word, next PC, live frames and return
depth. EXIT reports outer RET PC, retired instructions, R0 and R5.
The guest caller constructs both pointer pairs. The encoder returns
through its own RET and the caller reads back detail before retiring its
frame. As in MCPUR2 the test boundary stops before the outer RET.
The diagnostic step budget defaults to 4096 and accepts ANKA_STEP_LIMIT.

## Evidence and limits

[The checker](../qemu/check-standalone.py) pins all input digests
before and after execution. It examines Ninja's graph and commands and
checks the executable and unstripped symbols for bridge dependencies.
Both orders passed ten cases each, with all 35 encoder instructions
observed in each order. Twelve fault injections removed a live tag or
changed stack generation just before a protected access. Each produced
the expected precise fault with CPU and memory state unchanged after
injection. Negative tests use temporary files and leave the inputs intact.

The [separate board](../qemu/standalone/hw/anka64/test.c) admits exactly
two v7 frame layouts with contiguous 16-byte locals, empty auxiliary
tables, a 4 KiB code bank and a private 4 KiB stack. It rejects the old
kernel and frame modes. [TCG translation and C helpers](../qemu/standalone/target/anka64/translate.c)
model register-pair authority, frame lifetimes, protected memory and a
single nested call. The standalone decoder contains the eleven instruction
families needed here, with equality and inequality branches. Unsupported
operations fault. This is a limited hardware profile. General Fabric
objects, multiple processes, interrupts, OS boot and FPGA execution
remain outside this result. The bridge-enabled board still passes its
separate verification suite through Q06.3.

## Runnable predicate

The same standalone executable passed all 512 lifecycle and wait-flag
combinations per link order. The checker compares R0 and the entire PC
sequence against the pinned Rust and MCPUR results in schedule.tsv,
checks each fetched word and covers all 45 predicate instructions.
Thirty-two additional tests drop a pointer tag or invalidate the stack
generation at each of eight field reads in each order.

For the [saved runnable predicate](evidence/K2-runnable.txt), R8 holds
the little-endian state byte and seven flags. The guest caller uses
PWRITE to materialize this snapshot and passes a protected reference.
R8=0 returns 1 in 47 instructions. R8=1 (Zombie) returns 0 in 12.

```sh
ANKA_CODE_SIZE=204 ANKA_ENTRY=180 ANKA_R8=0 ANKA_R9=0 \
  build/standalone/out/qemu-system-anka64 -M anka64-linked -cpu anka64 \
  -accel tcg -display none -nodefaults \
  -kernel ../anka-cranelift/docs/evidence/k2/predicate-first.bin
```

This exercises the decision on a snapshot. Updating a live process table
and switching CPU contexts are separate kernel responsibilities.

## Original investigation at d4872d5

At this revision level 5 was open. The existing board can
exercise a linked caller through Rust. A separate build of the Anka64
target can prove that QEMU owns every instruction and protection check.

## Inputs and control runs

Use the [saved files at anka-cranelift 4df0b3f](https://github.com/engingithub/anka-cranelift/tree/4df0b3f/docs/evidence/k2).
The 600-byte AOM has SHA-256
`f8ebafe3ab74cd1f3b6c809125bd3ca41ff65bad43c537484423e87bf6b4919a`.
The primary input is the 544-byte encoder-first.bin, SHA-256
`55b72c56552b1df65e5fb223b54a3f35e9346849ab7d5244e927588d314ef3f4`.
Bytes 0–139 match the AOM code exactly. The caller starts at byte 140.
The second input, caller-first.bin, starts the caller at zero and has
the ordinary ankald frame-index relocation in the encoder at byte 56.

I exercised the installed anka64-test board with TCG, no ANKA_KERNEL,
and the existing QEMU executable (SHA-256
`b6c9c9fbc737a937e1c50e971870ba520507fda5703476b78b3fa78b3ebc91ec`).
For the current board only, supply bytes 0–195 as code and bytes 200–543
as the ANKA_FRAMES sidecar. The four intervening bytes are alignment.

| Image | Without ANKA_FRAMES | With ANKA_FRAMES |
| --- | --- | --- |
| Encoder first | ControlFlowViolation at 0 | PFRAME at zero succeeds, PREAD at 4 faults because the caller never created R0:R1 |
| Caller first | ControlFlowViolation at 0 | 24 steps to PC 52, R0 and R5 both zero for zero-initialized inputs |

The successful control uses the Rust bridge. Removing ANKA_FRAMES also
removes protected admission. Neither setting supplies independent execution.

## Where the bridge sits

* [Target Meson](../qemu/overlay/target/anka64/meson.build) links
  libanka_fabric.a unconditionally. [Board setup](../qemu/overlay/hw/anka64/test.c)
  creates the Fabric, grants and stack through af_* and resets the frame
  profile at PC zero. Only the kernel-dispatch path sets initial_pc.
* [Translation](../qemu/overlay/target/anka64/translate.c) uses
  af_frame_prepare and af_frame_commit around protected scalar TCG.
  Even raw mode checks af_fetch. The kernel path uses af_kernel_next.
* [Frame dispatch](../bridge/src/frames.rs) sends protected operations,
  CALL and RET to Anka64Core::step. The [ordinary CALL and RET helpers](../qemu/overlay/target/anka64/memory.c.inc)
  also call Rust. [prepare.py](../qemu/prepare.py) emits unsupported
  stubs for the six protected operations below.

## Smallest independent execution path

1. Add a separate build directory and Meson selection for a standalone
   board and translator. Preserve the bridge build as a differential
   oracle. Exclude the Rust archive and bridge-dependent helpers from
   the standalone link. Check the link command and symbols in the
   unstripped binary. Fail on af_* imports or definitions. Reject
   unsupported instructions without falling back to the reference CPU.
2. Accept the exact linked file and explicit launch descriptor with
   code length 196, metadata offset 200, caller entry, R8 discriminant
   and R9 payload. Check the digest in the test driver. Validate bounds,
   alignment, v7 frame ranges, local geometry and entry before execution.
   Map only code executable. Give the CPU a private non-executable stack.
   Do not prepend a jump, synthesize tags or change the guest bytes.
3. Reuse scalar MOVI, CMPI and conditional B translation. Implement
   PFRAME, PLOCAL, PADD, PREAD, PWRITE and PUNFRAME with QEMU CPU state
   and C helpers for emulated hardware. Implement protected CALL and RET
   using a private return stack. Check scalar writes clear pair tags.
   Bind pointers to live frame identities and stack generation, enforce
   bounds, alignment, initialization and permissions before commit.
   Preserve caller references across the leaf and retire callee aliases.
   Use the current Anka ISA and core as authority and the
   [MCPUR2 profile](https://github.com/engingithub/anka-cranelift/blob/4df0b3f/mcpur2/src/boot/entry/protected/linked.rs)
   for comparison. Keep OS policy and the encoder out of the helpers.
4. Replay [the same test vectors](https://github.com/engingithub/anka-cranelift/blob/4df0b3f/mcpur2/tests/wait_result.rs)
   in both orders. First demonstrate Exited(42) from PC 140 through
   CALL at 176, encoder at 0, return to 180 and frame exit at 192.
   Expect R0=0 and R5=42 after 24 instructions. Stop before the outer
   RET as on MCPUR2. Require all 20 results, coverage of all 35 encoder
   instructions per order, matching fetched words and restored stack.
   Inject tag loss and stale generations at both reads and the write.
   Require precise faults without side effects. Reject a malformed local
   and a CALL past PFRAME. Record the binary hashes and traces.

This gate needs no scheduler, TRAP handler, Keycloak, runtime linker or
full OS boot. Passing it establishes the two-function profile only.
