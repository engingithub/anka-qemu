# K4B · Protected WAIT and POST

Run `bash qemu/standalone.sh` with the sibling anka-cranelift tree present.
[The replay](../qemu/check_k4b.py) pins both linked images and the reference
trace. Standalone TCG executes guest scheduling and syscall policy without
a Rust execution or kernel bridge. All 31 runs matched 40,705 instruction
fetches and 273 interrupts. Temporary supervisor mutations cause faults
for a foreign target bank, duplicate reply or missing completion.

ANKA_REPLY_OP selects the trap class eligible for scalar completion on
the test board. Only the supervisor can stage and submit a result. A bank
and its outstanding ticket must match a saved syscall. ERET restores the
original protected state and consumes the latched result once. Timer ERET
ignores the staging area.

The board supplies two admitted jobs and arguments. This test assumes
trusted launch and checks authority during execution. It does not implement
developer ingress, installed boot, Keycloak enrollment or session admission.
See [K4B scope and authority sources](https://github.com/engingithub/anka-cranelift/blob/main/docs/K4B.md).
