"""C03.15. Run the canonical CC2 witness with QEMU and an independent reference."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import time

import prepare as p
from run import provenance

OUT = p.ROOT / "build/point"
HOOKS = {
    "bootstrap": "let ccb = bootstrap_extended_ccb()",
    "seed": "let seed = compile_c_with_extended_ccb(",
    "ankapp": "let preprocessor = compile_c_with_extended_ccb(",
    "ankald": "let linker = compile_c_with_extended_ccb(",
    "pp1": "let effective_1 = super::source_bundle::",
    "compile1": "let aom_1 = compile_bootstrap_aom_stage3(",
    "link1": "let cc2_1 = run_ankald(",
    "pp2": "let effective_2 = super::source_bundle::",
    "compile2": "let aom_2 = compile_bootstrap_aom_with_linked_compiler(",
    "link2": "let cc2_2 = run_ankald(",
}
SMALL = ["main.aom", "transform.aom", "link"]
FULL = [*HOOKS, "rebuild", "execute"]
ARTIFACTS = ["one", "two", "one.geometry", "two.geometry", "one.aom", "two.aom", "exit"]
FIELDS = ["steps", "tcg", "cached_movi", "rust", "tickets", "ms", "peak_rss"]


def build_vm():
    p.relay(source="point_relay.rs", workload="point.rs")
    a = OUT / "relay/anka/src/anka64"
    # ankapp has a single-process transport outside the ordinary scheduler.
    path = a / "os/preprocessor_transport.rs"
    anchor = "match self.processes[0].core.step(&mut self.fabric) {"
    p.replace(path, anchor, """super::super::relay::scheduled(super::ProcessKey{
                slot:0,generation:self.processes[0].generation});
            """ + anchor)
    for name, statement in HOOKS.items():
        p.replace(a / "cc2_fixed_point.rs", statement,
                  f'super::relay::stage("{name}");\n    ' + statement)
    kernel = OUT / "relay/bridge/kernel.rs"
    p.replace(kernel, "let _ = tx.send(Event::ToolDone);",
              'stage(""); let _ = tx.send(Event::ToolDone);')
    with kernel.open("a") as file:
        file.write("use anka::anka64::relay::stage;\n")
    p.build("relay", locked=True)
    p.qemu()


def check_log(log, names, strict=False):
    stage_steps = 4_000_000_000
    if "ANKA_QEMU_CONFIG" in os.environ:
        binary = p.ROOT / "build/target/release/anka-linker"
        values = subprocess.check_output([binary, "--limits"], text=True)
        stage_steps = int(dict(line.split("=") for line in values.splitlines())["stage_steps"])
    rows = []
    for line in log.splitlines():
        if line.startswith("POINT "):
            _, name, *values = line.split()
            if len(values) != len(FIELDS):
                raise ValueError(line)
            steps, tcg, hits, rust, tickets, ms, peak = map(int, values)
            if not (0 < steps <= stage_steps and steps == tcg + hits + rust
                    and min(hits, rust, ms) >= 0 and peak > 0
                    and 0 <= tcg <= tickets <= steps - hits
                    and tickets >= (steps + 4095) // 4096
                    and (not strict or tickets == steps)):
                raise ValueError(line)
            rows.append(dict(stage=name, **dict(zip(FIELDS, map(int, values)))))
    if [row["stage"] for row in rows] != names:
        raise ValueError("Incomplete or out-of-order guest execution")
    totals = re.findall(r"^Anka64 KERNEL EXIT code=0 steps=(\d+) tcg=(\d+)$", log, re.M)
    expected = tuple(str(sum(r[k] for r in rows)) for k in ("tickets", "tcg"))
    if totals != [expected]:
        raise ValueError(f"QEMU totals {totals} differ from relay {expected}")
    return rows


def same(first, second):
    a, b = first.read_bytes(), second.read_bytes()
    if not a or a != b:
        offset = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
        raise ValueError(f"{first} and {second} differ at byte {offset}")


def compare(run, reference, names):
    for name in names:
        same(run / name, reference / name)


def invoke(root, task, name, *, vm=False, strict=False, fail=None):
    target = root / name
    target.mkdir()
    log = root / (name + ".log")
    env = os.environ.copy()
    if vm:
        env.update(ANKA_KERNEL="linked", PERF_TASK=task, PERF_OUTPUT=str(target))
        if strict:
            env["POINT_STRICT"] = "1"
        if fail:
            env["POINT_FAIL"] = fail
        cmd = [OUT / "qemu-system-anka64-perf", "-M", "anka64-test", "-cpu", "anka64",
               "-accel", "tcg", "-display", "none", "-nodefaults", "-kernel", "start.bin"]
    else:
        cmd = [OUT / "target/release/reference", task, target]
    print(f"Running {name}, log {log}", flush=True)
    with log.open("w") as stream:
        proc = subprocess.run(cmd, cwd=root, env=env, stdout=stream,
                              stderr=subprocess.STDOUT, timeout=2400)
    data = log.read_text()
    if fail:
        if (proc.returncode == 0 or f"injected failure at {fail}\n" not in data
                or "KERNEL EXIT" in data or (target / "exit").exists()):
            raise RuntimeError(f"Failure injection did not stop {fail}, see {log}")
    elif proc.returncode:
        raise RuntimeError(f"{name} failed, see {log}")
    elif vm:
        return check_log(data, SMALL if task == "small" else FULL, strict)


def identities(root):
    profiles = {key: hashlib.sha256(Path(os.environ[key]).read_bytes()).hexdigest()
                for key in p.PROFILE_KEYS if key in os.environ}
    return {"anka": provenance(), "profiles": profiles, **{
        name: hashlib.sha256((root / "tools" / name).read_bytes()).hexdigest()
        for name in ("seed", "linker")
    }}


def check_inputs(root):
    expected = json.loads((root / "inputs.json").read_text())
    for key, value in identities(root).items():
        if expected.get(key, {} if key == "profiles" else None) != value:
            raise ValueError(f"Input changed during execution: {key}")


def validate(root, small_only=False):
    check_inputs(root)
    rows = {}
    for phase in SMALL:
        data = (root / ("fail-" + phase + ".log")).read_text()
        if f"injected failure at {phase}\n" not in data or "KERNEL EXIT" in data:
            raise ValueError(f"Missing failure control for {phase}")
    for name in ("strict", "fast"):
        rows[name] = check_log((root / (name + ".log")).read_text(), SMALL, name == "strict")
        compare(root / name, root / "smallref", [*SMALL[:2], "small", "small.geometry"])
    for x, y in zip(rows["strict"], rows["fast"]):
        if x["steps"] != y["steps"] or x["rust"] != y["rust"]:
            raise ValueError("Strict and batched instruction counts differ")
    if not small_only:
        for name in ("ref", "candidate"):
            log = (root / (name + ".log")).read_text()
            if ("Published Cc2FixedPointWitness" not in log or
                    "PASS rebuilt program exit 42, modified bytes and entry rejected" not in log):
                raise ValueError(f"Missing publication or tamper checks in {name}")
        rows["candidate"] = check_log((root / "candidate.log").read_text(), FULL)
        compare(root / "candidate", root / "ref", ARTIFACTS)
        for suffix in ("", ".geometry", ".aom"):
            same(root / "candidate" / ("one" + suffix), root / "candidate" / ("two" + suffix))
        if (root / "candidate/exit").read_bytes() != b"42\n":
            raise ValueError("Rebuilt application failed")
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify", type=Path, help="check a completed run against current inputs")
    parser.add_argument("--small-only", action="store_true")
    parser.add_argument("--fail-at", choices=FULL, help="stop the full VM at one stage")
    args = parser.parse_args()
    if args.fail_at and args.small_only:
        parser.error("--fail-at needs the full VM")
    p.OUT = OUT
    p.clean_environment(("ANKA_", "PERF_", "POINT_"))
    os.environ["ANKA_SRC"] = str(p.ANKA)
    if args.verify:
        if args.fail_at:
            parser.error("--verify cannot inject a failure")
        validate(args.verify, args.small_only)
        print("PASS verified", args.verify)
        return
    root = OUT / time.strftime("%Y%m%d-%H%M%S")
    root.mkdir(parents=True)
    (root / "start.bin").write_bytes(bytes(4))
    inputs = provenance()
    p.build("reference", main="reference.rs", locked=True)
    build_vm()
    invoke(root, "tools", "tools")
    recorded = identities(root)
    if recorded["anka"] != inputs:
        raise RuntimeError("Anka inputs changed during bootstrap")
    (root / "inputs.json").write_text(json.dumps(recorded, indent=2) + "\n")
    invoke(root, "small", "smallref")
    invoke(root, "small", "strict", vm=True, strict=True)
    invoke(root, "small", "fast", vm=True)
    for phase in SMALL:
        invoke(root, "small", "fail-" + phase, vm=True, fail=phase)
    rows = validate(root, True)
    if args.fail_at:
        invoke(root, "full", "fail-" + args.fail_at, vm=True, fail=args.fail_at)
        print("Expected rejection at", args.fail_at)
        return
    if not args.small_only:
        # The reference and the VM write disjoint outputs. Neither consumes the other's images.
        with ThreadPoolExecutor(max_workers=2) as pool:
            ref = pool.submit(invoke, root, "full", "ref")
            invoke(root, "full", "candidate", vm=True)
            ref.result()
        rows = validate(root)
    check_inputs(root)
    (root / "stages.json").write_text(json.dumps(rows, indent=2) + "\n")
    print("PASS", "small workloads" if args.small_only else "CC2 fixed point and exit 42", root)


if __name__ == "__main__":
    main()
