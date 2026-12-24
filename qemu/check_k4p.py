"""Replay protected bank events and live authority against the MCPUR trace."""
import hashlib
import os
from pathlib import Path
import subprocess

FILES = Path(__file__).resolve().parents[2] / "anka-cranelift/docs/evidence/k4p"
DIGESTS = {
    "kernel.bin": "c2416c0b411200ac14dc17b88acbdada248d92ad0ae48f66bf19cec37536b0f2",
    "user.bin": "30db2d5caaaf87fb5a608e7ca7a700f9f61708761af383b488a5045074dd85ab",
    "reference.tsv": "d57d0fa86d7de05a03562abacb419278699e89fb2dd2c638d3f84b6899be0a46",
}


def pinned(name):
    data = (FILES / name).read_bytes()
    if hashlib.sha256(data).hexdigest() != DIGESTS[name]:
        raise SystemExit(f"K4P input changed: {name}")
    return data


def run(exe, period, fault=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ANKA_")}
    env.update(ANKA_PROTECTED_JOBS="1", ANKA_ENTRY="0", ANKA_CODE_SIZE="76",
               ANKA_R8="41", ANKA_R9="81", ANKA_SECOND_R8="42", ANKA_SECOND_R9="82",
               ANKA_QUANTUM=str(period), ANKA_SUPERVISOR=str(FILES / "kernel.bin"))
    if fault:
        env["ANKA_PARK_FAULT"] = str(fault)
    return subprocess.run([exe, "-M", "anka64-linked", "-cpu", "anka64", "-accel",
                           "tcg", "-display", "none", "-nodefaults", "-kernel",
                           FILES / "user.bin"], env=env, timeout=15,
                          capture_output=True, text=True)


def replay(exe):
    kernel = pinned("kernel.bin")
    user = pinned("user.bin")
    for row in pinned("reference.tsv").decode().splitlines():
        period, irqs, path = row.split()
        p = run(exe, period)
        expected = []
        for step in path.split(","):
            if ":" in step:
                slot, pc, mask, depth, target = map(int, step.split(":"))
                word = int.from_bytes(user[pc:pc+4], "little")
                expected.append(f"USER {step} {word:08x}")
                if word == 0xe4000000:
                    expected.append(f"TRAP {slot} {40+slot} {80+slot} {40+slot}")
            else:
                off = int(step) - 0x4000
                word = int.from_bytes(kernel[off:off+4], "little")
                expected.append(f"K4 {off} {word:08x}")
        expected.append(f"EXITP {irqs} 41 42")
        actual = p.stdout.splitlines()
        if p.returncode or actual != expected:
            i = next((j for j, pair in enumerate(zip(actual, expected))
                      if pair[0] != pair[1]), min(len(actual), len(expected)))
            raise SystemExit(f"K4P period={period} line={i} expected {expected[i:i+1]}, "
                             f"got {actual[i:i+1]} {p.stderr}")
        print(f"PASS K4P period={period} interrupts={irqs} fetches={len(expected)-3}")
    for i, change in enumerate(("tag", "generation", "return PC", "frame base",
                                "SP", "foreign bank"), 1):
        p = run(exe, 1, i)
        if (p.returncode != 1 or "suspended authority" not in p.stderr or
                "EXITP" in p.stdout or "TRAP " in p.stdout):
            raise SystemExit(f"K4P failed to reject {change}: {p.stderr}")
        print(f"PASS K4P rejected {change} corruption before resume")
    for name in DIGESTS:
        pinned(name)
