# Q03 — Native Anka64 diagnostic board

Run these commands from the project root.

```bash
./build.sh --with-kleis
./run.sh
build/qemu-out/qemu-system-anka64 -machine help
build/qemu-out/qemu-system-anka64 -cpu help
cmp build/reference.tsv build/qemu.tsv
```

The default program sums 1 through 10. Expect `Anka64 HALT pc=28 steps=44 r0=55`. A successful HALT exits with status zero. The register value is independent of the host exit code. Use `ANKA_TRACE=1 ./run.sh` for per-step registers and ZNCV flags. See [Q04](Q04-scalar-translation.md) for the current instruction set and precise fault traces.

## Rebuilds as Anka evolves

The build regenerates the instruction descriptions and Rust reference trace from the local checkout. Review any baseline difference before updating baseline.tsv. New instruction descriptions produce rejecting translator stubs until the corresponding semantics have been reviewed and implemented.

[compile.sh](../qemu/compile.sh) downloads the QEMU 10.2.0 release from download.qemu.org and checks the archive SHA-256 before extracting. The first build requires network access or cached archives. On the tested Apple Silicon Mac, GLib and Pixman are from Homebrew. Missing pkg-config is built locally from a checksum-pinned pkgconf 2.4.3 archive. If Ninja is missing, uv provisions Python 3.12 and Ninja 1.11.1.4 in a local environment. Set JOBS to change the default eight build jobs.

[prepare.py](../qemu/prepare.py) installs the [overlay](../qemu/overlay) and adds target registration to the private extracted QEMU tree. Edit the overlay and registration script in this project. All files under build/ are disposable. Preserve source archives for offline builds. Use a fresh build directory after moving the project or changing toolchains. No system QEMU installation is modified.

## Execution model

The [board](../qemu/overlay/hw/anka64/test.c) accepts one little-endian raw image, 4 to 4096 bytes, aligned to four bytes. A single user context receives RX authority over exactly the initialized, sealed text object. The board creates a 1 MiB Rust Fabric. A separate 4 KiB read-only mirror supplies translation bytes. The guest has no data mapping into that mirror. [Q05](Q05-protected-memory.md) adds a separate Fabric data object.

The [CPU](../qemu/overlay/target/anka64/cpu.c) resets to PC zero. The [translator](../qemu/overlay/target/anka64/translate.c) emits one instruction per translation block. Its first runtime helper calls af_fetch and checks the returned word against the translated word before any instruction effects. The board stops on authority loss, mismatched code, invalid fetches or unsupported operations. There is no guest exception handler. A 100,000-step cap bounds retained transaction history. The board blocks migration and offers no guest devices, dynamic remapping, hosted boot or multicore execution.

[verify.py](../qemu/verify.py) compares the Rust and QEMU traces at every step. It also checks signed addition and carry, unsupported and unknown instructions, malformed images, fall-through, the step limit and revocation. For a manual negative test, run `ANKA_REVOKE_AFTER=7 ANKA_TRACE=1 ./run.sh`. After the first backward branch the next fetch at PC 12 must fail with stale generation. This diagnostic intentionally exits with status one.

This prototype is intended for local development. Review the upstream QEMU and Anka licenses before distributing a linked binary.
