# Anka64 development run profiles

Build once with `./build.sh`. Select trusted, read-only files in the launcher environment. Each process reads the settings once. Keep the files stable between packaging and execution. Omit both variables for the historical QEMU defaults.

```bash
cat >build/board.conf <<'PROFILE'
version=1
max_modules=80
bundle_bytes=8388608
PROFILE
cat >build/application.conf <<'PROFILE'
version=1
quantum=64
max_rounds=8192
dispatch_limit=600000
socket_dispatch_limit=1234
PROFILE
export ANKA_QEMU_CONFIG="$PWD/build/board.conf"
export ANKA_APPLICATION_RUN_CONFIG="$PWD/build/application.conf"
build/target/release/anka-linker --limits
./run.sh --kernel build/long-exit42.anka
./run.sh --application build/applications/tc140-shared-{0,1}.aom
```

Both guests return 42. The first takes 135,005 steps. For the upstream application policy, point `ANKA_APPLICATION_RUN_CONFIG` at `../anka/config/application-run.conf` instead. Use absolute paths for tools that change directories.

## Scheduler

Anka's `DevelopmentRunConfig` parser validates the application file. The five keys in the example are required. Optional `virtual_limit`, `supervisor_stack_size` and `child_stack_size` use Anka's page geometry rules. With no file, QEMU uses quantum 32, 4,096 rounds, dispatch limit 131,072 and Anka defaults for the other fields.

The raw and linked workers and the all-Rust reference pass this configuration to Anka. The checked product of quantum and rounds must fit within the dispatch limit. Raising the limit alone does not increase that product. A syscall can end a turn early. Socket dispatch applies to network waits. The example allows 524,288 dispatches. An independent QEMU ticket limit can end a run earlier.

## Board and tools

`ANKA_QEMU_CONFIG` accepts up to 4,096 UTF-8 bytes. Include `version=1`. Every other key is optional. Use one positive decimal integer per line without spaces. Blank lines and lines starting with `#` are allowed. Unknown or duplicate keys, overflow and invalid settings stop the run.

| Key | Default | Scope |
| --- | ---: | --- |
| `max_modules` | 64 | Application AOMs, excluding the guest linker. The total part count must fit in u32. |
| `bundle_bytes` | 4,194,304 | ANKAQM01 header, lengths, linker, modules and padding. Multiple of four from 24 through 4,294,967,292. |
| `console_bytes` | 65,536 | Separate input and completed output caps. Can only tighten Anka's 64 KiB bound. |
| `mirror_bytes` | Application virtual limit, normally 2 MiB | Page-aligned translation mirror bound with room for a vector page in 32 bits. |
| `diagnostic_steps` | 100,000 | Diagnostic execution and allowable interrupt and revocation schedules. |
| `kernel_steps` | 100,000 without an application file, otherwise quantum × rounds | Raw and linked QEMU tickets, including supervisor execution. |
| `tool_steps` | 10,000,000 | Private compiler VM and handoff ticket limit. |
| `stage_steps` | 4,000,000,000 | Fixed-point instructions per stage, including work between QEMU tickets. |

The packager queries the built Rust profile reader. The board obtains validated limits through Fabric ABI 5. Rust checks the input again for direct callers. Board limits do not grant guest authority, expand raw images beyond 4 KiB or change Anka's independent linker, memory and application admission rules. Large profiles can increase host allocations and retained execution history.

Benchmark scripts preserve both profile paths and Anka's compiler run and memory profiles. Fixed-point receipts include their content hashes. Supply the same settings when running `bench/fixed_point.py --verify`. The tools use Anka's separate compiler budgets.

## Verification

Run `python3 -B tests/resource_profiles.py` after the native build. The build also runs this test automatically. It launches fresh processes with controlled settings, bypasses packaging for malformed bundles, exercises scheduler exhaustion on both execution paths, links 65 separately compiled AOMs and runs a guest past the old step caps. Run the standard build with profile variables unset so its fixed fixtures have their expected resources.
