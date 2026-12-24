# K2 · Running the Rust wait-result encoder without a Rust execution bridge

**Status at d4872d5** · Level 5 remains open. The existing board can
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
