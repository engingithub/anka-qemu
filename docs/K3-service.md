# K3 · Standalone supervisor execution

Run `bash qemu/standalone.sh` with the matching anka-cranelift sibling.
The final [checker](../qemu/check_k3.py) pins the two linked images,
case inputs and MCPUR traces before and after replay. The same standalone
executable runs K2 first. Its Ninja commands, build graph and symbols
are checked for bridge dependencies. See the [recorded run](K3-results.txt).

The linked board enables a second ROM when ANKA_SUPERVISOR is supplied.
Reset starts at 0x4000. The board supplies the boot descriptor, initial
registers and output occupancy. The guest checks the descriptor and issues
the launch store. The user executes a protected CALL and TRAP. QEMU
freezes the register bank, keeps pointer tags and activations inaccessible
to scalar supervisor code and enters the vector at 0x4198.

The [TCG helper](../qemu/standalone/target/anka64/service.c.inc) executes
one supervisor instruction per translation block. It models the event
page at 0x5000, checks the live user span, and publishes staged bytes on
a valid ERET. The guest instructions select the service, apply quota,
copy each byte and determine the result. UART trace lines represent the
output transaction. This board has one event, two user frames and eight
staging bytes. It does not provide a complete UART driver or OS boot.

All 35 cases matched the saved PCs, instruction words, terminal outcomes
and output. The two temporary ROM mutations faulted at the vector and
successful ERET with no output. The previous Rust bridge target remains
available separately through qemu/compile.sh.

See the sibling [compiler and reference report](https://github.com/engingithub/anka-cranelift/blob/main/docs/K3-service.md)
for the source projection, ABI, limitations and artifact digests.
