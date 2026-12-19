# P1 and P2 — Guest compiler and linker measurements

> Historical padded baseline from anka-qemu `072e46f`. For current commands and results see [P2.2 compact emission](P2.2-compact-emission.md).

The first experiment asks how much the current single-instruction boundary costs. The largest measured slowdown appears even with QEMU removed from the worker protocol. The next experiment should reduce crossings before expanding scalar translation.

## Reproduce

Run from the Anka-QEMU root with Python 3.9 or later and a populated Cargo cache. The full experiment uses the local QEMU 10.2.0 Ninja build produced by `./build.sh`. Rebuild it first if the board or bridge ABI changed.

```bash
python3 -B bench/run.py --runs 5
python3 -B bench/test_report.py
```

For direct Rust timings and instruction/Fabric profiles alone, run `python3 -B bench/run.py --rust-only --runs 5`. Set `ANKA_SRC` to select a different source checkout. The default is the sibling `anka` directory. Each invocation uses the source tree on disk, including local changes. The runner clears inherited Anka execution overrides and uses the selected checkout's default policy.

The runner owns `build/perf/`. Run one benchmark at a time and archive results before the next run. It uses a separate Cargo target directory. The reference builds Anka as a read-only path dependency. The profiler and worker use fresh source copies inside that directory. [prepare.py](../bench/prepare.py) checks each insertion site for a unique match. Review changes to those sites when updating Anka. The private QEMU executable reuses the existing Ninja compile and link commands and writes its two replacement objects and executable under `build/perf/`. The regular VM and upstream source stay unchanged.

## Workload and controls

Anka's extended CC_B compiles the checkout's `ankacc2_stage3.c` and `ankald.c` once. This bootstrap took 17.5 seconds here and is excluded from trial medians. The guest compiler emits ordinary AOM modules for [main.c](../bench/main.c) and [transform.c](../bench/transform.c). The guest linker resolves the imported call to `transform` with `main` as entry. All linker runs use the same two reference modules in the same order.

| Mode | Timed work |
| --- | --- |
| Reference | Uninstrumented Rust execution via `compile_c_to_aom_stage3` or `run_ankald` |
| Profile | Rust with exact opcode and transaction counters plus sampled Fabric durations |
| Handoff | The worker, bridge tickets, translation address mapping and result checks with a Rust consumer computing MOVI |
| QEMU | The same worker with the native QEMU TCG consumer computing MOVI and Rust executing other operations |

The ordinary Q06 path hands application instructions to QEMU after the guest link. This experiment routes the tools themselves through the existing ticket protocol, including compiler supervisor instructions. The benchmark hook runs after the real Fabric fetch and decode. Guest PCs stay in Rust. The mirror assigns distinct translation pages by execution context, sealed object, generation and object page. A checked HALT uses the vector page. Only the private VM accepts a tool entry in place of the application launcher and raises the dispatch ceiling from 100,000 to 10 million. Its four-byte startup file triggers the benchmark worker. It contains no executable tool payload.

Each trial runs in a fresh process. The inner timer surrounds the tool API including guest setup, scheduling, execution and teardown. It excludes input file reads and writing results. In the QEMU arm it includes board initialization after the first ticket. Wall time also captures process startup, file I/O and shutdown. Each mode gets one excluded warmup, then the runner alternates mode order. It compares exact output bytes, entry, code size, literal boundary and observed process count. It checks worker dispatches against the profiler instruction total and MOVI completions against its MOVI count. These checks establish output agreement on these workloads. They do not establish equivalence for every intermediate machine state.

## First measurements

Apple M5 Pro, macOS 27.0.1 arm64, rustc 1.98.1, release, QEMU 10.2.0 TCG. Anka HEAD was `3c9979b` with 191 working-tree status entries. The before/after input digest was `55d5e46ca75271eda007aac6e5189c72f3dc40c52bedaacb473a8c04352fd30c`. Five measured runs per mode, in milliseconds. Values are medians of the inner timer.

| Workload | Instructions | Reference | Profile | Handoff | QEMU | QEMU / reference |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Compile main | 241,446 | 18.966 | 20.368 | 742.416 | 859.367 | 45.3× |
| Compile transform | 409,287 | 30.845 | 32.088 | 1,234.240 | 1,532.633 | 49.7× |
| Link both modules | 570,250 | 42.003 | 44.650 | 1,639.629 | 1,761.532 | 41.9× |

All 60 measured executions and 12 warmups matched their reference outputs. The 752-byte linked image had SHA-256 `b7f074393dd1d708c3984c45d411faeaf1f039169ed05550fa21f34a112f49c0`. The benchmark stops at the linker result. These small inputs exercise cross-module calls and a loop. A compiler fixed point, protected application workloads and the full regression suite need separate measurements.

### Instruction mix and Fabric

Across one pass of the three tools, 1,220,983 instructions produced 1,543,578 Fabric submissions. The leading opcodes were NOP (48.59%), LD (14.79%), ST (11.63%), MOVI (7.73%) and B (3.15%). Fetches accounted for 79.1% of transactions. NOP still requires an authorized fetch and an architectural step.

| Fabric operation | Calls per pass | Sampled mean ns across individual workloads |
| --- | ---: | ---: |
| Fetch | 1,220,983 | 33.25–38.62 |
| Read | 180,616 | 38.97–46.60 |
| Write | 141,979 | 37.28–44.95 |
| Atomic exchange | 0 | No samples |

[observe.rs](../bench/observe.rs) samples about one in 32 synchronous Fabric calls with a different deterministic seed per trial. Timers span the Fabric method body, including submission, authorization, translation and completion. They exclude CPU address calculation. Counts and requested bytes are exact for each profile. A separate submission count catches unobserved paths. Sample durations include clock and probe effects. Estimated milliseconds multiply pooled sample means by one trial's call counts. The profiled tool medians were about 4–7% above the reference. Use these figures to rank work, not as an exact decomposition of uninstrumented time.

The handoff control costs 2.88–3.07 microseconds per guest instruction including Rust execution, versus 74–79 nanoseconds in the reference. It includes synchronization, dispatch validation, mirror lookup and result handling. Subtracting control medians cannot isolate TCG execution time. A useful next test is a bounded batch of straight-line instructions with per-instruction Fabric authorization, precise faults, scheduler budgets and event delivery preserved. Measure batch sizes against this same control.

## Local results

- `run.json` records compiler version, source status, input digest, tool and artifact hashes and bootstrap wall time.
- `summary.csv` and `trials.csv` give per-mode summaries and raw inner and wall timings. Trial zero is the warmup.
- `instructions.csv` lists opcode frequencies by workload. `fabric.csv` lists calls, bytes, pooled sample counts, mean durations and estimates.
- Per-trial artifacts, metadata, logs and profile TSV files remain beside these reports for inspection.
