"""P2.3 paired runs of committed Anka sources with a common QEMU harness."""
import json
import os
import platform
import subprocess
import sys
import time
import statistics

sys.dont_write_bytecode = True
import prepare
import run

REPO = prepare.ANKA
ROOT = prepare.ROOT
REVS = {
    "padded": "653c40579ac4cd06c4462f2b0c651b79e3241261",
    "compact": "1093a10ea2ca80d1c31b7cadc0ff1af59b5d9dc8",
}
MODES = ["reference", "profile", "handoff", "qemu"]
RUNS = 6


def select(label):
    out = ROOT / "build" / ("paired-" + label)
    out.mkdir(exist_ok=True)
    prepare.OUT = run.OUT = out
    prepare.ANKA = run.ANKA = out / "source"
    run.BIN = out / "target/release"
    os.environ["TMPDIR"] = str(out)
    return out


def build(label):
    out = select(label)
    source = run.ANKA
    if (out/"inputs.json").exists():
        validate(label)
        return
    source.mkdir(exist_ok=True)
    archive = out / "source.tar"
    subprocess.run(["git", "archive", "--output", archive, REVS[label]], cwd=REPO, check=True)
    subprocess.run(["tar", "-xf", archive, "-C", source], check=True)
    digest = run.provenance()
    print("Building", label, digest, flush=True)
    prepare.build("reference")
    run.invoke([run.BIN/"reference", "bootstrap", source], "bootstrap.log")
    for task in run.TASKS:
        run.invoke([run.BIN/"reference", task, task+".ref"], task+".ref.log")
    prepare.instrument()
    prepare.build("profile")
    prepare.relay()
    prepare.build("relay")
    prepare.qemu()
    (out/"start.bin").write_bytes(bytes(4))
    if digest != run.provenance():
        raise RuntimeError("Source changed during build")
    files = [out/"stage3.bin", out/"ankald.bin", run.HERE/"main.c", run.HERE/"transform.c",
             *(out/(t+".ref") for t in run.TASKS), out/"qemu-system-anka64-perf",
             *(run.BIN/m for m in MODES[:-1])]
    info = dict(anka_head=REVS[label], anka_digest=digest, runs=RUNS, modes=MODES,
                project_head=run.command("git","rev-parse","HEAD",cwd=ROOT),
                platform=platform.platform(), rustc=run.command("rustc","-Vv"),
                sha256={f.name:run.sha(f) for f in files})
    (out/"inputs.json").write_text(json.dumps(info,indent=2)+"\n")


def clean_env():
    for key in list(os.environ):
        if key.startswith(("ANKA_", "PERF_", "NOP_")):
            del os.environ[key]
    os.environ["GIT_OPTIONAL_LOCKS"] = "0"


def activity():
    # Only record aggregate host load, never command lines.
    output = subprocess.check_output(["ps", "-A", "-o", "pcpu=,comm="], text=True)
    total = peak = 0.0
    for line in output.splitlines():
        pct, name = line.strip().split(None, 1)
        if name.split("/")[-1] in ("cargo", "rustc", "ninja", "kleis"):
            raise RuntimeError("Build or test process detected. Retry when idle.")
        total += float(pct)
        peak = max(peak, float(pct))
    return round(total, 1), peak


def validate(label):
    out = select(label)
    info = json.loads((out/"inputs.json").read_text())
    if (info["anka_head"] != REVS[label] or info["anka_digest"] != run.provenance()
            or info["project_head"] != run.command("git", "rev-parse", "HEAD", cwd=ROOT)):
        raise RuntimeError("Changed revisions or source inputs")
    for name, digest in info["sha256"].items():
        base = run.BIN if name in MODES else run.HERE if name.endswith(".c") else out
        if run.sha(base/name) != digest:
            raise RuntimeError(f"Input changed: {name}")
    return info


def compare():
    info = [validate(label) for label in REVS]
    for key in ("platform", "project_head", "rustc", "modes"):
        if info[0][key] != info[1][key]:
            raise RuntimeError("Unmatched " + key)
    rows = {label: [] for label in REVS}
    samples = []
    for i in range(RUNS+1):
        print("Trial", i, flush=True)
        for task in run.TASKS:
            # Wait outside the measured intervals for transient desktop activity.
            for _ in range(30):
                busy, peak = activity()
                if busy <= 200 and peak < 50:
                    break
                time.sleep(2)
            samples.append(dict(trial=i, task=task, cpu_percent=busy, peak_percent=peak))
            if busy > 200 or peak >= 50:
                raise RuntimeError(f"Host busy before {task}: {busy}% total, {peak}% peak")
            for mode in MODES[::1 if i%2 else -1]:
                for label in list(REVS)[::1 if i%2 else -1]:
                    select(label)
                    rows[label].append(run.measure(task, mode, i))
    for label in REVS:
        validate(label)
        run.report(rows[label], MODES, RUNS)
    ratios = []
    for task in run.TASKS:
        for mode in MODES:
            left, right = [[r["tool_ns"] for r in rows[label] if r["task"] == task
                            and r["mode"] == mode and r["trial"]] for label in REVS]
            values = [a/b for a,b in zip(left,right)]
            ratios.append(dict(task=task,mode=mode,paired_median=round(statistics.median(values),3),
                               minimum=round(min(values),3),maximum=round(max(values),3)))
    run.table("ratios.csv", ratios)
    run.table("activity.csv", samples)


if __name__ == "__main__":
    clean_env()
    if sys.argv[1:] == ["build"]:
        for label in REVS:
            build(label)
    elif sys.argv[1:] == ["measure"]:
        compare()
    else:
        sys.exit("Use compare.py build then compare.py measure")
