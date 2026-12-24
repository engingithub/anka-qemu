"""Replay pinned ankald images on the independent Anka64 TCG target."""
import hashlib
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build/standalone/out"
FILES = ROOT.parent / "anka-cranelift/docs/evidence/k2"
EXE = BUILD / "qemu-system-anka64"
MAX = 2**64 - 1
DIGESTS = {
    "is_schedulable.aom": "62b9adbaf3465c689f7230c95ea3f42be3184e17446d413fb7c4da9c515abc35",
    "predicate-first.bin": "0b553715a1df5d35cf88aaebb67beabcc7477264736a78b89191d8acc6d0daff",
    "process-first.bin": "0ad7902a353bc28f72b2b5112c3118c718fc28995ae4e1cd9c1c71b6d6353aaf",
    "schedule.tsv": "de706b69320f5155ffdb17fa9cfc56337c7bb4ec62c680f181783c3853e99fea",
    "encode_wait_result.aom": "f8ebafe3ab74cd1f3b6c809125bd3ca41ff65bad43c537484423e87bf6b4919a",
    "encoder-first.bin": "55b72c56552b1df65e5fb223b54a3f35e9346849ab7d5244e927588d314ef3f4",
    "caller-first.bin": "3b844a25b6b5d62394c9109969a3fca0ff3fc869f4992e36b26fec770f71a114",
}


def require(ok, message):
    if not ok:
        raise SystemExit(message)


def pinned(name):
    data = (FILES / name).read_bytes()
    require(hashlib.sha256(data).hexdigest() == DIGESTS[name], f"changed input: {name}")
    return data


def check_link():
    # Inspect the actual unstripped link as well as the executable we launch.
    unsigned = BUILD / "qemu-system-anka64-unsigned"
    target = unsigned if unsigned.exists() else EXE
    graph = (BUILD / "build.ninja").read_text()
    require("anka_fabric" not in graph and "/bridge/" not in graph, "bridge in build graph")
    ninja = ROOT / "build/venv/bin/ninja"
    commands = subprocess.check_output(
        [ninja if ninja.exists() else "ninja", "-t", "commands", target.name],
        cwd=BUILD, text=True)
    require("anka_fabric" not in commands and "/bridge/" not in commands,
            "bridge in QEMU link inputs")
    for executable in {target, EXE}:
        symbols = subprocess.check_output(["nm", str(executable)], text=True)
        require(not re.search(r"\s_?af_\w+", symbols), "Rust bridge symbol present")
        require("helper_anka_protected" in symbols, "missing standalone helper")
    print("PASS independent QEMU link", hashlib.sha256(EXE.read_bytes()).hexdigest())


def run(path, entry, d=0, payload=42, failure=None, code_size=196, **options):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ANKA_")}
    env.update(ANKA_CODE_SIZE=str(code_size), ANKA_ENTRY=str(entry), ANKA_R8=str(d),
               ANKA_R9=str(payload), **options)
    result = subprocess.run([EXE, "-M", "anka64-linked", "-cpu", "anka64", "-accel", "tcg",
                             "-display", "none", "-nodefaults", "-kernel", path],
                            env=env, capture_output=True, text=True, timeout=10)
    diagnostic = f"{path.name} entry={entry} d={d} payload={payload}\n{result.stderr}{result.stdout}"
    if failure:
        require(result.returncode == 1 and failure in result.stderr and "EXIT" not in result.stdout,
                diagnostic)
        if "ANKA_INJECT" in options:
            require("ATOMIC" in result.stderr, diagnostic)
        return
    require(result.returncode == 0, diagnostic)
    return result.stdout.splitlines()


def replay(name, entry, leaf):
    path = FILES / name
    image = pinned(name)
    saved = pinned("encode_wait_result.aom")[112:252]
    expected = saved if leaf == 0 else bytes([1]) + saved[1:]
    require(image[leaf:leaf + 140] == expected, "unexpected encoder relocation")
    seen = set()
    for d, payload, tag, detail, steps in [
        (0, 0, 0, 0, 24), (0, 42, 0, 42, 24), (0, 1 << 63, 0, 1 << 63, 24),
        (0, MAX, 0, MAX, 24), (1, 99, 1, 0, 24), (2, 99, 2, 0, 26), (3, 99, 3, 0, 28),
        (4, 0, MAX, 77, 26), (1 << 32, 0, MAX, 77, 26), (MAX, 0, MAX, 77, 26),
    ]:
        lines = run(path, entry, d, payload)
        require(len(lines) == steps + 1 and lines[-1] == f"EXIT {entry+52} {steps} {tag} {detail}",
                str(lines))
        pc = entry
        for i, line in enumerate(lines[:-1]):
            kind, at, raw, dest, depth, returns = line.split()
            require(kind == "STEP" and int(at) == pc and
                    int(raw, 16).to_bytes(4, "little") == image[pc:pc+4], line)
            if 10 <= i < steps - 3:
                require(leaf <= pc < leaf + 140, line)
                seen.add(pc - leaf)
            if i == 9:
                require(pc == entry+36 and int(dest) == leaf, line)
            if i == steps-4:
                require(raw == "e0000000" and int(dest) == entry+40, line)
            expected_depth = 0 if i == steps-1 else 2 if 10 <= i < steps-5 else 1
            require(int(depth) == expected_depth and int(returns) == int(9 <= i < steps-4), line)
            pc = int(dest)
        require(pc == entry+52, "root exit")
    require(seen == set(range(0, 140, 4)), "missing instruction coverage")
    for offset, steps in [(4, 11), (24, 16), (28, 17)]:
        for mode, reason in [("drop", "tag"), ("stale", "generation")]:
            pc = leaf + offset
            run(path, entry, failure=f"FAULT pc={pc} steps={steps} {reason}",
                ANKA_INJECT=mode, ANKA_INJECT_PC=str(pc))
    print(f"PASS {name}: 10 results, 35/35 instructions, 6 atomic faults")


def scheduler():
    # The same 11-instruction QEMU target executes the new AOM unchanged.
    # Rust and MCPUR supplied these answers and PC traces before replay.
    rows = iter(pinned("schedule.tsv").decode().splitlines())
    saved = pinned("is_schedulable.aom")[112:292]
    for name, entry, leaf in [("predicate-first", 180, 0), ("process-first", 0, 24)]:
        path = FILES / (name + ".bin")
        image = pinned(path.name)
        expected = saved if leaf == 0 else bytes([1]) + saved[1:]
        require(image[leaf:leaf+180] == expected, "scheduler relocation mismatch")
        seen = set()
        for n in range(512):
            order, word, value, trace = next(rows).split()
            record = bytes([n & 3] + [(n >> i) & 1 for i in range(2, 9)])
            require(order == name and int(word) == int.from_bytes(record, "little"),
                    "missing or reordered scheduling case")
            pcs = [int(p) for p in trace.split(",")]
            lines = run(path, entry, int(word), 0, code_size=204)
            require(len(lines) == len(pcs)+1 and
                    lines[-1] == f"EXIT {entry+20} {len(pcs)} {value} 0", str(lines))
            for index, pc in enumerate(pcs):
                kind, at, raw, dest, depth, returns = lines[index].split()
                target = pcs[index+1] if index+1 < len(pcs) else entry+20
                require(kind == "STEP" and int(at) == pc and int(dest) == target and
                        int(raw, 16).to_bytes(4, "little") == image[pc:pc+4], lines[index])
                if leaf <= pc < leaf+180:
                    seen.add(pc-leaf)
            if n == 0:
                require(value == "1", "missing positive oracle")
                # The unblocked path reads all eight fields. Inject faults
                # at the actual read site, after PADD has derived each pair.
                reads = [(i, pc) for i, pc in enumerate(pcs)
                         if int.from_bytes(image[pc:pc+4], "little") >> 26 == 0x2a]
                require(len(reads) == 8, "missing protected scheduler read")
                for steps, pc in reads:
                    for mode, reason in [("drop", "tag"), ("stale", "generation")]:
                        run(path, entry, 0, 0, f"FAULT pc={pc} steps={steps} {reason}",
                            code_size=204, ANKA_INJECT=mode, ANKA_INJECT_PC=str(pc))
        require(seen == set(range(0, 180, 4)), "incomplete scheduler coverage")
        print(f"PASS {name}: 512 matching Rust results and MCPUR traces, 45/45 instructions, 16 atomic faults")
    require(next(rows, None) is None, "unexpected extra scheduler cases")


def controls():
    image = pinned("encoder-first.bin")
    bad = "Invalid standalone image"
    run(FILES / "encoder-first.bin", 144, failure=bad)
    run(FILES / "encoder-first.bin", 140, failure="pc=188 steps=23 fetch", ANKA_STEP_LIMIT="23")
    run(FILES / "encoder-first.bin", 140, failure=bad, ANKA_KERNEL="linked")
    run(FILES / "encoder-first.bin", 140, failure=bad, ANKA_FRAMES="ignored")
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / "negative.bin"
        for offset, delta, why in [
            (200 + 8 * 8, 1, bad), (196, 1, bad), (176, 1, "pc=176 steps=9 call"),
            (152, 24, "pc=160 steps=5 bounds"),  # one-past PADD, then PWRITE
            (160, 4, "pc=160 steps=5 encoding"), (0, 1, bad),
            (155, 0x58, "pc=152 steps=3 unsupported"),
        ]:
            b = bytearray(image)
            b[offset] ^= delta
            path.write_bytes(b)
            run(path, 140, failure=why)
        # A scalar write of the same offset bits destroys the tag.
        # Removing initialization must not expose scrubbed bytes as input.
        for offset, word, why in [
            (152, 0x58400000, "pc=156 steps=4 tag"),
            (148, 0x59000000, "pc=4 steps=11 uninitialized"),
            (144, 0xb4000001, "pc=144 steps=1 local"),
            (12, 0xc0000020, "pc=12 steps=13 branch"),
        ]:
            b = bytearray(image)
            b[offset:offset+4] = word.to_bytes(4, "little")
            path.write_bytes(b)
            run(path, 140, failure=why)
        path.write_bytes(image[:-1])
        run(path, 140, failure=bad)
    print("PASS invalid launch, metadata, frame, bounds, encoding and call controls")


if __name__ == "__main__":
    check_link()
    replay("encoder-first.bin", 140, 0)
    replay("caller-first.bin", 0, 56)
    controls()
    scheduler()
    for filename in DIGESTS:
        pinned(filename)

    import check_k3
    check_k3.replay(EXE)
    import check_k4
    check_k4.replay(EXE)
    import check_k4p
    check_k4p.replay(EXE)
    import check_k4b
    check_k4b.replay(EXE)
    import check_k4l
    check_k4l.replay(EXE)
    import check_k4l3b
    check_k4l3b.replay(EXE)
