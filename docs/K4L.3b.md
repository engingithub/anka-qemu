# K4L.3b · Scalar machine resources

Run `bash qemu/standalone.sh` with the sibling anka-cranelift tree
available. The [checker](../qemu/check_k4l3b.py) selects ANKA_RESOURCES
on anka64-linked, provides one supervisor ROM and sets ANKA_OBJECTS,
ANKA_DOMAINS, ANKA_MAPS and ANKA_BANKS. The guest allocates and maps
objects and creates and selects contexts. QEMU has no launch or WAIT
policy. No Rust bridge is linked into this target.

The [hardware implementation](../qemu/standalone/target/anka64/resources.c.inc)
resolves the current domain's executable mapping on every TCG helper
invocation. Two programs use the same virtual PC and different code.
The translation lookup window is enabled only for the resource profile.
A TCG cache hit cannot substitute a prior context's code. User accesses
always go through domain maps. Supervisor port writes cannot supply
saved registers or a new return PC.

Both machines executed four identical diagnostics. The switch case took
523 steps, including a timer, two traps and a user access fault. The maps
case took 461. The one- and three-context capacity tests took 238 and
410. Twenty additional bad configurations and forbidden operations were
rejected. See the [port contract and evidence](https://github.com/engingithub/anka-cranelift/blob/main/docs/K4L.3b-resources.md).

This profile supports scalar contexts. Protected execution still uses
the separate linked-machine profiles. The actual Anka OS must supply
scheduling, launch and collection when compiled for native execution.
