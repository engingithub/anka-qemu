# Q04 — Scalar CPU translation and differential tests

The single-core diagnostic board implements 33 of the 53 descriptors at Anka revision `5842450`. All scalar registers start untagged. Protected pointer state, guest memory operations, protected control flow and guest exception delivery remain outside this profile.

## Run and inspect

```bash
./build.sh                # Generate reference cases, rebuild and compare
./build.sh --with-kleis   # Also check Anka's existing theories
./run.sh build/q04/arithmetic.bin
ANKA_TRACE=1 ./run.sh build/q04/div-9-8.bin
cmp build/q04/arithmetic.rust.tsv build/q04/arithmetic.qemu.tsv
```

The division example deliberately exits with status 1. Its final row reports DivideByZero at PC 36. A fault row counts an attempted instruction. It captures the state at the faulting PC before any destination, PC or flag write. The diagnostic board then stops. A valid instruction outside the profile is reported separately as unsupported.

## Instruction groups

| Group | Operations | Effects |
| --- | --- | --- |
| Moves and address arithmetic | MOV, MOVI, LEA | Preserve flags. LEA only computes an address. |
| Arithmetic and comparison | ADD, ADDI, SUB, SUBI, CMP, CMPI | Set Z, N, C and V. Subtraction sets C on no borrow. CMP and CMPI discard the result. |
| Logic and wrapping multiply | AND, ANDI, OR, ORI, XOR, XORI, MUL | Set Z and N, clear C and V. |
| Masked shifts | SHL, SHR, ASR | Use the low six count bits and logic flags. |
| Checked division | DIV, REM, UDIV, UREM | Preserve flags. Reject zero divisors and signed MIN divided or reduced modulo −1. |
| Checked arithmetic | ADDV, SUBV, MULV | Preserve flags and reject signed overflow. |
| Checked shifts | SHLV, LSLV, ASRV, LSRV | Preserve flags. Reject counts ≥ 64. SHLV also rejects negative inputs and signed overflow. |
| Control | B, NOP, HALT | Branch relative to the current PC in words. HALT retains its PC. |

[TCG translation](../qemu/overlay/target/anka64/translate.c) calls the runtime Fabric fetch guard before instruction effects. [Integer translation](../qemu/overlay/target/anka64/integer.c.inc) uses TCG operations and checked C helpers. Checked helpers return the value before the destination store, so a fault exits without changing the destination. A nonzero function field on checked operations is illegal. Rejected words use the Rust decoder's legality predicate via the bridge. This classification is shared with the reference. Arithmetic and branch results are computed independently.

## Evidence and scope

The [Rust fixture generator](../src/q04.rs) writes images and reference traces to `build/q04/`. The [comparison script](../qemu/verify.py) uses `cases.tsv` to select the current fixtures. It checks exit status, fault reason and PC, and compares every row including the registers, PC before and after, ZNCV and result. A process crash or generic failure fails the gate.

| Fixture | Attempted steps | Coverage |
| --- | ---: | --- |
| conditions | 305 | Eight operand pairs per encoding. Conditions 0–9 both take and skip. Values 10–14 follow Rust's unconditional fallback, as does AL at 15. |
| arithmetic | 706 | Signed 18-bit limits, masked shifts, signed and unsigned boundaries, wrapping and flags |
| checked | 389 | Successful checked operations and preserved flags |
| alias | 193 | All 16 registers, destination equal to either or both sources |
| 30 fault cases | 288 | Four zero divisors, ten overflow cases, four invalid shifts and twelve illegal encodings |
| Total | 1,881 | 34 programs, in addition to the original 44-step sum loop |

The optional Kleis run adds 127 CPU division positives and 127 explicitly disproved false witnesses to the earlier suites. These check Anka's contracts. The executable comparisons test the implementation on selected inputs. No claim of exhaustive equivalence is implied.

## Next milestone

[Q05](Q05-protected-memory.md) adds guest loads, stores and exchange via Fabric. Before introducing pointer-producing operations, extend register state, operand checks and the trace schema to include pointer kinds. Checked arithmetic must then report ArithmeticOperandKind before performing scalar arithmetic on a tagged operand.
