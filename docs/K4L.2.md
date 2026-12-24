# K4L.2 · Standalone guest-controlled launch

Run `bash qemu/standalone.sh` with the sibling anka-cranelift tree present.
The [checker](../qemu/check_k4l.py) selects ANKA_LAUNCH with protected
execution, entry zero and timer disabled. It supplies the sealed K4P image
and diagnostic supervisor. No host argument registers, child grants or
second user bank are needed. The board validates the v7 image at reset.
The [controller](../qemu/standalone/target/anka64/launch.c.inc) creates
a private copy only after the supervisor installs both exact mappings.

The common trace covers 567 fetches and two trips through a protected
CALL, RET and TRAP. Ten additional runs verify forbidden port writes
fault before child execution. The existing preloaded K4P and K4B profiles
remain available separately.

See the [port contract and scope](https://github.com/engingithub/anka-cranelift/blob/main/docs/K4L.2-launch.md)
for the single-object limitations and the path to guest SPAWN and WAIT.
The diagnostic runs without the Rust bridge. Interactive application
selection still requires the native guest kernel and shell.

## System boundary

Keep this one-slot diagnostic as a regression. A general-purpose Anka64
machine must support concurrent contexts, multiple objects per process,
timer preemption, protected sharing, revocation and reuse. The native kernel
schedules, allocates, blocks and reclaims. QEMU emulates CPU, hardware
Fabric and devices. The host terminal supplies bytes to a guest console.

For [system acceptance](https://github.com/engingithub/anka-cranelift/blob/main/docs/Interactive-QEMU.md),
boot once and sign in. Launch installed applications from the guest shell
while another process runs. Verify that exit, denial and child faults
return control to the prompt without host-side command selection or
another QEMU invocation.
