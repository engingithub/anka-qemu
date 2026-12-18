# Q02 — Rust Fabric bridge

**Status — implemented and tested on macOS arm64.** Q01 generates and tests a decoder. Q02 exercises Anka's Rust Fabric from standalone C. [Q03](Q03-native-board.md) connects the native QEMU target and board to this bridge.

## Decision

Keep one Rust Fabric per machine. It owns the object table, domains, capabilities, placement, transaction state and physical bytes. QEMU will translate guest instructions and drive execution. Every architectural fetch, load, store and atomic exchange must pass through the Fabric. Device and DMA requests will use their own registered agents when those devices arrive.

This keeps the authorization rules in one implementation as Anka evolves. A shared Fabric also limits what differential testing can establish. Comparing CPU traces can uncover integration errors. Fabric invariants still need direct Rust tests and Kleis checks.

## Current implementation

The Q01 runner in [src/main.rs](../src/main.rs) creates a Rust Fabric, places and initializes a text object, seals it, grants RX, maps it at PC zero and calls `Anka64Core::step`. The separate [C decoder test](../src/check.c) checks opcode dispatch and fields. It does not execute guest memory operations.

The source references below use paths relative to `$ANKA_SRC/src/anka64/`. The design was checked against Anka revision `3c9979b`.

| Source | Relevant behavior |
| --- | --- |
| `core.rs` | `AddressMap`, PC alignment, fetch, CPU access context, instruction-specific checks, fault ordering and register updates |
| `core/addressing.rs` | Checked signed displacement, single mapping and object range validation |
| `state.rs` | Objects, domains, access kinds, widths, requests, transaction states and fault records |
| `fabric.rs` | Placement, grants, sealing, revocation, authorization, translation, commit and atomic exchange |
| `isa.rs` and `desc.rs` | Encoding, operand legality and instruction semantics |

## Planned QEMU execution path

```text
QEMU vCPU 0       QEMU vCPU 1             device or DMA agent
     |                 |                           |
     +---- TCG helpers +                           |
               |                                   |
        C ABI and Rust CPU adapter          device adapter
               |                                   |
     AddressMap resolves guest address             |
          to object + offset                       |
               +-------------+---------------------+
                             |
                   Rust Fabric instance
                             |
         authorize -> translate -> revalidate -> commit
                             |
                  Rust-owned physical bytes
```

For `ld r3, [r1 + 16]`, the CPU helper computes the effective address with checked signed addition. The adapter resolves the entire range through `AddressMap::resolve_range_single_entry` and builds a read request with the active agent, domain, privilege, object, offset, width and length. The Fabric checks the capability over the requested span before translating the object and offset to physical storage. On success the helper returns the little-endian value and the CPU writes R3. On a fault it preserves R3 and reports the faulting PC and reason. An exchange uses a single atomic Fabric transaction.

A QEMU RAM mapping or cached host pointer must never provide a second way to access protected bytes. Start with runtime helpers for all accesses. Preserve the core's checks for scoped pointers, protected frames and instruction legality when adding those instructions. Fabric authorization alone does not implement the entire CPU contract.

## Transaction contract

| Current state | Action | Successful next state |
| --- | --- | --- |
| Submitted | Reject empty or overflowing spans | Requested |
| Requested | Check the domain, capability range, permission and generation | Authorized |
| Authorized | Resolve physical placement with checked arithmetic | Prepared |
| Prepared | Reauthorize and validate the physical span, initialization and payload as applicable | Committed |

A failed check produces a fault. Committed and faulted transactions are terminal. The critical test pauses a write at Prepared, revokes its object and resumes the transaction. Revocation advances the generation, making the original capability stale. The write must fault and the original bytes must remain unchanged. Use a deterministic interleaving in Q02 so this test needs no concurrent host threads.

## Q02 implementation scope

The generated `build/Cargo.toml` builds the exporter and a Rust static library against the selected Anka checkout. The bridge uses public Anka APIs. ABI version 4 passes arguments and results by value. The frame step result includes flags, privilege, interrupt state and the current event header fields. Rebuild the library and emulator together. No host pointer enters Rust. One process-wide mutex serializes calls, including calls to different machines.

| Implementation | Responsibility |
| --- | --- |
| [lib.rs](../bridge/src/lib.rs) | Machine and CPU lifetime, context binding, setup, address resolution and checked runtime calls |
| [anka_fabric.h](../bridge/include/anka_fabric.h) | C types, status codes, fault codes and operations |
| [result.rs](../bridge/src/result.rs) | Stable conversion of architectural faults, including presence bits for optional or zero-valued fields |
| [diagnostics.rs](../bridge/src/diagnostics.rs) | Test-only staged writes, single-use tickets and memory inspection |
| [tests.rs](../bridge/src/tests.rs) | Compare ABI and direct Rust calls on separate Fabric instances over 32 offsets and four widths |
| [fabric_bridge.c](../tests/fabric_bridge.c) | Standalone normal and diagnostic C tests |
| [theories.py](../tests/theories.py) | Optional checks of existing Anka contracts |

### Calling convention and limits

1. Check `af_version()`, create a machine, then a domain and context. Check `status` before using each result. A successful value of zero can be a valid domain or object ID.
2. Create and place objects with `af_object`. Initialize each value with `af_initialize` in little-endian order. Seal text before granting RX. Map the entire object once per virtual range. Mappings cannot overlap. Domain and object IDs are machine-local and belong to trusted setup code.
3. Call `af_fetch`, `af_load`, `af_store` or `af_exchange` with the machine and context handles. Data widths are 1, 2, 4 or 8 bytes. Fetch requires a four-byte-aligned PC. Exchange uses eight bytes. The bridge accepts the effective virtual address. Instruction-specific operand checks remain the future CPU's responsibility.
4. Handle `AF_FAULT` as a guest fault. `AF_INVALID`, `AF_DENIED` and `AF_INTERNAL` indicate host errors or rejected setup. A caught panic poisons the registry and subsequent calls fail closed. Restart the host after an internal failure.
5. Close contexts and destroy the machine. Destruction drops all remaining child state. The prototype limits RAM to 1 GiB per machine. Fabric retains transaction and fault history until destruction. Bound that history before long VM runs. No concurrent vCPU scheduling, protected pointer ABI, guest boot or translation cache is implemented here.

### Boundary rules

- The trusted host setup API creates the machine, allocates and places objects, initializes bytes, seals text, grants authority, maps objects and revokes authority. Guest instructions cannot invoke setup operations.
- Runtime calls take a validated context handle and guest operands. The bridge derives authority from the context. Keep raw physical addresses, Rust references and mutable backing pointers private.
- Separate successful results, guest faults and host API errors. Preserve fault reason, access context, object, generation when present, offset, access kind, width, length, transaction identity and PC when available. Invalid handles must fail safely. Rust panics must never unwind into C.
- Start with serialized calls and one CPU. Define ownership and destruction order. Keep staged submit/advance operations and byte inspection in the test harness. Use them to check revocation without exposing a guest bypass.

### Acceptance tests

| Case | Required observation |
| --- | --- |
| Machine lifecycle | Create and destroy a machine, domain, CPU context and mapped objects from C. Reject stale context handles. |
| Text lifecycle | Initialize active text, seal it and grant RX. Fetch the expected word. Refuse new write and atomic grants on sealed text. |
| Data access | Round-trip byte, halfword and 64-bit values. Check endianness and unchanged neighboring bytes. |
| Authorization | Reject a foreign domain without a grant, an out-of-range access and a store through read-only authority. Compare each fault with Rust. |
| Span checks | Exercise zero length and offset overflow through the staged test interface. Expect InvalidSpan. |
| Exchange | Return the old value and install the new value in one transaction. A denied exchange leaves memory unchanged. |
| Revocation | Pause a prepared store, revoke the object, then advance. Expect a stale-generation fault and unchanged bytes. |
| Fetch revocation | Fetch from sealed text, revoke the object and repeat the fetch at the same PC. The second fetch must fault. |

### Verification

Run `./build.sh --bridge-only` to reproduce Q01, check 234 loads and stores against a separate Rust Fabric and 29 mapping failures against expected transaction-free fault records and execute the C tests. The normal build checks 86 assertions. The diagnostic build repeats them and includes the staged cases for 106 checks total. The control write changes 99 to 100. Revoking the object after preparing a write of 101 produces StaleGeneration and leaves 100 in memory. The normal archive is checked for accidental test exports.

Run `./build.sh --with-kleis` to check these files under `$ANKA_SRC/theories/`. Per-suite logs are in build/. The runner verifies the named examples and requires an explicit Z3 disproof for every false witness.

| Suite | Baseline | Scope |
| --- | ---: | --- |
| anka110_checked_addressing.kleis | 67 pass | Checked addressing and translation |
| anka110_checked_addressing_false_witnesses.kleis | 67 disproved | Rejected addressing claims |
| anka64_state_invariants.kleis | 35 pass | Authority, revocation, generation and sealing |
| anka64_memory_model.kleis | 13 pass | Ordering and exchange |
| anka107_byte_transactions.kleis | 41 pass | Exact byte spans and committed effects |
| anka107_byte_transactions_false_witnesses.kleis | 36 disproved | Rejected byte transaction claims |

These theories specify Anka behavior. They do not prove the C layout, handle lifetime, Rust adapter or future TCG implementation. The executable checks cover selected cases at that boundary. A future bridge-specific theory could model context invalidation and preservation of fault records across the ABI.

## After Q02 — QEMU translation and fetch safety

Start with one instruction per translation block. Translation-time inspection must be side-effect-free and restricted to eligible code. At execution, perform the architectural fetch through Fabric even on a cache hit. Confirm the current mapping, executable identity, generation and instruction bytes correspond to the translated code. A denied fetch raises the architectural fault. A valid but changed instruction requires retranslation without duplicating the architectural fetch transaction.

Invalidate affected blocks on changes to mappings, authority, executable identity or contents. Before enabling multicore execution, define synchronization between fetch authorization, revocation and execution. Test a warmed translation cache followed by revocation, remapping and domain switches. A single-instruction block alone cannot protect against stale execution.

Use the Q01 loop as the first CPU comparison. Check PC before and after each instruction, registers, flags, halt and faults. Extend the trace with transaction outcomes and committed effects as data operations arrive. Keep hosted boot, multicore scheduling, devices, snapshots and migration outside Q02.

## QEMU references

- [TCG operations and helpers](https://www.qemu.org/docs/master/devel/tcg-ops.html)
- [Translator internals and translation blocks](https://www.qemu.org/docs/master/devel/tcg.html)
- [Memory regions and address spaces](https://www.qemu.org/docs/master/devel/memory.html)
