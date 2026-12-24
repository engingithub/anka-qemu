# K4P · Protected timer preemption under TCG

Run `bash qemu/standalone.sh` with the matching anka-cranelift sibling.
The [checker](../qemu/check_k4p.py) pins the two images and reference
trace before and after replay. The [recorded results](K4P-results.txt)
include the standalone executable digest and all 17 timer settings.

ANKA_PROTECTED_JOBS selects two independent protected frame machines
using the same admitted user text. The guest scheduler runs from a
separate supervisor ROM. The [event helper](../qemu/standalone/target/anka64/park.c.inc)
binds the saved CPU to its private frame machine. The machine retains
the stack bytes, initialization map, pointer scopes, activation records,
CALL target and intermediate entry or return phase. The supervisor can
select the bank, but timer ERET cannot replace its register words.
The terminal TRAP path instead consumes and clears the saved bank.

The jobs execute different CALL sites targeting the same function.
The replay compares each fetched word and PC, the process identifier,
pointer mask, frame depth, return PC and the values read through both
pointers. At period one the scheduler takes 29 interrupts. Job 1 returns
to PC 24 and exits with 41. Job 2 returns to PC 32 and exits with 42.

Six diagnostic runs alter suspended state after capture. Each must fail
before user resume. The full shadow copies are diagnostic emulator state.
This profile covers two active frames and one outstanding return per job.
It does not model arbitrary call depth or blocking protected services.

See the [compiler and reference report](https://github.com/engingithub/anka-cranelift/blob/main/docs/K4P-protected-switches.md)
for the source boundary and evidence.
