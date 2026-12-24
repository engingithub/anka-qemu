"""Compare individual TCG fetches against the K4 MCPUR record."""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

FILES = Path(__file__).resolve().parents[2] / "anka-cranelift/docs/evidence/k4"
DIGESTS = {
    "entries.txt": "72d48d6c157dfb6b4b1ecffee502592ba0f172624a7cac416350eb5fe696a896",
    "system.bin": "bd1225df419f77694c76e036e862220f8f3b971576a8a1c515c1e7ac218485a9",
    "reference.tsv": "9a95b11b0a2125b6fd01f8eacfbf3c5bb2bc2f5cdaed3d9baccee7e4082d0c0d",
}


def pinned(name):
    data = (FILES / name).read_bytes()
    if hashlib.sha256(data).hexdigest() != DIGESTS[name]:
        raise SystemExit(f"K4 input changed: {name}")
    return data


def run(exe, path, q, mode):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ANKA_")}
    parent, child = pinned("entries.txt").decode().split()
    env.update(ANKA_CONTEXTS="1", ANKA_PARENT=parent, ANKA_CHILD=child,
               ANKA_R8=str(mode), ANKA_QUANTUM=str(q))
    return subprocess.run([exe, "-M", "anka64-linked", "-cpu", "anka64", "-accel",
                           "tcg", "-display", "none", "-nodefaults", "-kernel", path],
                          env=env, timeout=15, capture_output=True, text=True)


def replay(exe):
    image = pinned("system.bin")
    for row in pinned("reference.tsv").decode().splitlines():
        q, mode, irq, blocked, result, path = row.split()
        p = run(exe, FILES / "system.bin", q, mode)
        lines = p.stdout.splitlines()
        offsets = [int(x) for x in path.split(",")]
        denied = mode in ("2", "4")
        end = f"DONE {irq} {result} 0 2 3 0"
        if denied:
            end = f"DENIED {irq} " + ("0 2" if mode == "2" else "2 1")
        if (len(lines) != len(offsets)+1 or lines[-1] != end or
                p.returncode != int(denied) or (denied and "grant" not in p.stderr)):
            raise SystemExit(f"K4 {q}/{mode} expected {end}, got {lines[-4:]} {p.stderr}")
        for off, line in zip(offsets, lines):
            word = int.from_bytes(image[off:off+4], "little")
            if line != f"K4 {off} {word:08x}":
                raise SystemExit(f"K4 {q}/{mode} expected {off} {word:x}, got {line}")
        print(f"PASS K4 quantum={q} mode={mode} fetches={len(offsets)} {end}")
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "mutant.bin"
        parent, child = map(int, pinned("entries.txt").split())
        controls = [(0, 0xe8000000, "no event"),
                    (parent, 0xc3c00000 | ((child-parent)//4), "context fetch")]
        # Redirect each exit's bank discard to an ordinary scratch word.
        for off in range(0, parent, 4):
            if image[off:off+4] == bytes.fromhex("78003084"):
                controls.append((off, 0x84300180, "live resources"))
        if len(controls) != 4:
            raise SystemExit("K4 retirement sites changed")
        for off, replacement, reason in controls:
            path.write_bytes(image[:off] + replacement.to_bytes(4, "little") + image[off+4:])
            p = run(exe, path, 1, 0)
            if p.returncode != 1 or reason not in p.stderr or "DONE" in p.stdout:
                raise SystemExit(f"K4 control at {off}: {p.stderr}")
            print(f"PASS K4 rejected mutation at {off}: {reason}")
    for name in DIGESTS:
        pinned(name)
