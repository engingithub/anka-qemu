"""Guest-controlled scalar resource tests on the standalone TCG board."""
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2] / "anka-cranelift/docs/evidence/k4l3b"
KEYS = ("ANKA_OBJECTS", "ANKA_DOMAINS", "ANKA_MAPS", "ANKA_BANKS")
EXPECTED = {
    "small": ["RESOURCES 238 7"],
    "large": ["RESOURCES 410 13"],
    "switch": ["EVENT 1 10 5 11", "EVENT 2 12 9 0", "EVENT 2 13 5 11",
               "EVENT 3 14 9 0", "RESOURCES 523 14"],
    "maps": ["EVENT 3 6 5 42", "EVENT 3 11 10 0", "RESOURCES 461 11"],
}


def replay(exe):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ANKA_")}

    def run(path, limits, reason=None):
        result = subprocess.run(
            [exe, "-M", "anka64-linked", "-cpu", "anka64", "-accel", "tcg",
             "-display", "none", "-nodefaults", "-kernel", path],
            env=dict(env, ANKA_RESOURCES="1", **dict(zip(KEYS, map(str, limits)))),
            timeout=15, capture_output=True, text=True)
        if reason:
            ok = result.returncode == 1 and reason in result.stderr and "RESOURCES" not in result.stdout
        else:
            ok = result.returncode == 0 and result.stdout.splitlines() == EXPECTED[path.stem]
        if not ok:
            raise SystemExit(f"K4L.3b {path.name} {limits} expected={reason or 'success'} "
                             f"got {result.returncode} {result.stdout} {result.stderr}")

    for name, digest in DIGESTS.items():
        if hashlib.sha256((ROOT/name).read_bytes()).hexdigest() != digest:
            raise SystemExit(f"K4L.3b changed input: {name}")
    for line in (ROOT / "profiles.txt").read_text().splitlines():
        name, *limits = line.split()
        run(ROOT / (name+".bin"), limits)
        print(f"PASS K4L.3b {line}")
    for i in range(4):
        for value in (0, 4097):
            limits = [1]*4
            limits[i] = value
            run(ROOT / "small.bin", limits, "Invalid standalone image")
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "denied.bin"
        for i in range(11, 21):
            path.write_bytes(struct.pack("<III", 0x5b005000, 0x58000001, 0x84300000 | i*8))
            run(path, [1]*4, "read only")
        path.write_bytes(struct.pack("<I", 0xe8000000))
        run(path, [1]*4, "resource instruction")
        path.write_bytes(struct.pack("<5I", 0x5b005000, 0x58000001, 0x84300008, 0x84300000, 0xf8000000))
        run(path, [1]*4, "live domain")
    print("PASS K4L.3b 20 capacity, event, ERET and live domain denials")


DIGESTS = {
    "large.bin": "efc99e162289405e3e3ab5905ff78e8ac0537b92b425693226784f4d31de266e",
    "maps.bin": "c7f1122ad3cb45f4efe6aa682ba4253712e05ee85c50719bc0165a478dbbd19d",
    "profiles.txt": "385d83dae51208a73076830aed43dee73e8a074b101167f51cfa605211b4d090",
    "small.bin": "6ba5cc493f1c73d3266eda64bd45a4c02b93be011a97d6a52e0e4cb5d84507e5",
    "switch.bin": "21fc6e4fd51865fbe3c55e5236fdcefb6978579edf06e935785c1210c7134d37",
}
