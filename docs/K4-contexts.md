# K4 · Two guest contexts on standalone QEMU

Run `bash qemu/standalone.sh` alongside anka-cranelift. The [replay](../qemu/check_k4.py)
pins the linked image, entry table and MCPUR traces before and after
execution. The [run record](K4-results.txt) includes the bridge-free
executable digest, 30 cases and four negative controls.

With ANKA_CONTEXTS set, the linked board maps a sealed image at 0x4000
and admits three ordered, aligned ranges using the two linked user
entry offsets. Only the supervisor can address the control page.
The [TCG helper](../qemu/standalone/target/anka64/contexts.c.inc)
preserves registers and flags across events, enforces fetch ranges and
checks the grant on every user load or store. The guest chooses the
next bank and programs the timer. Returning to a suspended context
requires a live event. Retirement discards its saved state and requires
prior revocation of its data grant.

The linked program contains the scheduler and syscall policy. The
board supplies two scalar user banks and one revocable word. Protected
pointer frames, a general allocator and boot of the installed OS remain
open. See the [compiler report](https://github.com/engingithub/anka-cranelift/blob/main/docs/K4-processes.md)
for the guest source boundary and machine contract.

The replay compares 118,882 fetches, including 12 terminal access faults.
Eighteen runs exit with 42. Four additional images test a missing event,
a direct jump into another bank and a missing discard for each user.
