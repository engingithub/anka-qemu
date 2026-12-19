#!/usr/bin/env python3
"""P1/P2 release measurements. All output stays under build/perf-compact."""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import statistics
import subprocess
import sys
import time

sys.dont_write_bytecode = True
from prepare import ANKA, HERE, OUT, ROOT, build, instrument, relay, qemu

TASKS = ("compile-main", "compile-transform", "link")
BIN = OUT / "target/release"


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def provenance():
    # Ignore generated files, but cover local, untracked Anka sources too.
    paths = [ANKA / n for n in ("Cargo.toml", "Cargo.lock")]
    for folder in ("src", "userspace", "config", "theories", "scripts"):
        paths.extend(p for p in (ANKA / folder).rglob("*")
                     if p.is_file() and "__pycache__" not in p.parts)
    inputs = {str(p.relative_to(ANKA)): sha(p) for p in sorted(paths)}
    return hashlib.sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest()


def command(*args, cwd=OUT):
    return subprocess.check_output(args, cwd=cwd, text=True).strip()


def invoke(argv, log, env=None):
    start = time.perf_counter_ns()
    with (OUT/log).open("w") as f:
        p = subprocess.run(argv, cwd=OUT, env=env, timeout=300, stdout=f, stderr=subprocess.STDOUT)
    elapsed = time.perf_counter_ns() - start
    if p.returncode:
        raise RuntimeError(f"{argv[0]} failed. See {OUT/log}")
    return elapsed


def measure(task, mode, i):
    stem = f"{task}.{mode}.{i}"
    env = dict(os.environ, PERF_TASK=task, PERF_OUTPUT=stem, PERF_SEED=str(12345+7919*i))
    if mode == "qemu":
        env["ANKA_KERNEL"] = "linked"
        argv = [OUT/"qemu-system-anka64-perf", "-M", "anka64-test", "-cpu", "anka64",
                "-accel", "tcg", "-display", "none", "-nodefaults", "-kernel", "start.bin"]
    elif mode == "handoff":
        argv = [BIN/mode]
    else:
        argv = [BIN/mode, task, stem]
    wall = invoke(argv, stem+".log", env)
    for suffix in ("", ".meta"):
        if (OUT/(stem+suffix)).read_bytes() != (OUT/(task+".ref"+suffix)).read_bytes():
            raise RuntimeError(f"{stem}{suffix} differs from reference")
    row = dict(task=task, mode=mode, trial=i, tool_ns=int((OUT/(stem+".ns")).read_text()), wall_ns=wall)
    if mode in ("handoff", "qemu"):
        log = (OUT/(stem+".log")).read_text()
        match = re.search(r"steps=(\d+) tcg=(\d+)", log)
        if not match:
            raise RuntimeError(f"Missing dispatch totals in {stem}")
        row.update(steps=int(match[1]), movi=int(match[2]))
    return row


def profile(task, i):
    data = (OUT/f"{task}.profile.{i}.tsv").read_text().splitlines()
    ops, costs = {}, {}
    submissions = None
    for line in data:
        kind, label, *values = line.split("\t")
        if kind == "op":
            ops[label] = int(values[0])
        elif kind == "fabric":
            costs[label] = list(map(int, values))
        elif kind == "submit":
            submissions = int(values[0])
    if not ops or sum(ops.values()) != costs["fetch"][0] or sum(c[0] for c in costs.values()) != submissions:
        raise RuntimeError(f"{task} incomplete Fabric coverage")
    return ops, costs


def table(filename, rows):
    with (OUT/filename).open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=sorted(set().union(*(row.keys() for row in rows))))
        writer.writeheader()
        writer.writerows(rows)


def report(rows, modes, n):
    instructions, fabric, summary = [], [], []
    for task in TASKS:
        runs = [r for r in rows if r["task"] == task]
        op, costs = profile(task, 0)
        steps = sum(op.values())
        for r in runs:
            if "steps" in r and (r["steps"], r["movi"]) != (steps, op.get("movi",0)):
                raise RuntimeError(f"TCG or dispatch count differs: {r}")
        for i in range(1,n+1):
            current, sampled = profile(task,i)
            if op != current or any(costs[k][:2] != v[:2] for k,v in sampled.items()):
                raise RuntimeError("non-deterministic instruction or transaction counts")
        for name, count in sorted(op.items(), key=lambda x:-x[1]):
            instructions.append(dict(task=task,opcode=name,count=count,percent=round(count*100/steps,3)))
        for kind, (count, size, _, _) in costs.items():
            samples,elapsed = [sum(profile(task,i)[1][kind][j] for i in range(1,n+1)) for j in (2,3)]
            mean = elapsed/samples if samples else None
            fabric.append(dict(task=task,kind=kind,calls=count,bytes=size,samples=samples,
                               mean_ns=round(mean,2) if samples else None,
                               estimated_ms=round(mean*count/1e6,3) if samples else None))
        for mode in modes:
            trials = [r for r in runs if r["trial"] and r["mode"]==mode]
            times = [r["tool_ns"]/1e6 for r in trials]
            median = statistics.median(times)
            summary.append(dict(task=task,mode=mode,steps=steps,median_ms=round(median,3),
                                min_ms=round(min(times),3),max_ms=round(max(times),3),
                                wall_ms=round(statistics.median(r["wall_ns"] for r in trials)/1e6,3),
                                ns_per_instruction=round(median*1e6/steps,2)))
            print(f"{task:18} {mode:10} {median:10.3f} ms  {steps:,} instructions")
    table("trials.csv",rows)
    table("summary.csv",summary)
    table("instructions.csv",instructions)
    table("fabric.csv",fabric)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--runs",type=int,default=3,help="measured trials after one warmup per mode")
    ap.add_argument("--rust-only", action="store_true",help="omit QEMU and the worker control")
    args=ap.parse_args()
    if args.runs<1:
        ap.error("need at least one measured trial")
    if OUT.resolve().is_relative_to(ANKA):
        ap.error("Anka must be separate from the benchmark output")
    OUT.mkdir(parents=True,exist_ok=True)
    os.environ["GIT_OPTIONAL_LOCKS"]="0"
    # Never inherit trace, fault-injection or configuration overrides.
    for name in list(os.environ):
        if name.startswith("ANKA_"):
            del os.environ[name]
    os.environ["TMPDIR"]=str(OUT)
    initial=provenance()
    info=dict(anka_head=command("git","rev-parse","HEAD",cwd=ANKA),anka_digest=initial,
              anka_status=command("git","status","--short",cwd=ANKA).splitlines(),
              project_head=command("git","rev-parse","HEAD",cwd=ROOT),platform=platform.platform(),
              rustc=command("rustc","-Vv"),runs=args.runs,bootstrap="extended CC_B")
    print("Building release tools and bootstrapping guest AnkaCC2 and ankald",flush=True)
    build("reference")
    info["bootstrap_wall_ns"]=invoke([BIN/"reference","bootstrap",ANKA],"bootstrap.log")
    for task in TASKS:
        invoke([BIN/"reference",task,task+".ref"],task+".ref.log")
    instrument()
    build("profile")
    modes=["reference","profile"]
    if not args.rust_only:
        relay()
        build("relay")
        qemu()
        (OUT/"start.bin").write_bytes(bytes(4))
        modes.extend(["handoff","qemu"])
    info["sha256"]={p.name:sha(p) for p in [OUT/"stage3.bin",OUT/"ankald.bin",
                     *(HERE/f for f in ("main.c","transform.c")),*(OUT/(t+".ref") for t in TASKS)]}
    rows=[]
    for i in range(args.runs+1):
        print("Warmup" if not i else f"Trial {i}/{args.runs}",flush=True)
        for task in TASKS:
            for mode in modes[::1 if i%2 else -1]:
                rows.append(measure(task, mode, i))
    if provenance()!=initial:
        raise RuntimeError("Anka inputs changed during measurement. Repeat on stable sources.")
    info["modes"]=modes
    report(rows,modes,args.runs)
    (OUT/"run.json").write_text(json.dumps(info,indent=2)+"\n")
    print("Verified identical artifacts, metadata, and consistent counts.",OUT)


if __name__=="__main__":
    main()
