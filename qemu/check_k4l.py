"""K4L.2. Feed only the supervisor and immutable object to the TCG board."""
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from check_k4p import FILES, pinned


def replay(exe):
    root = FILES.parent / "k4l2"
    rom = (root / "launch.bin").read_bytes()
    if hashlib.sha256(rom).hexdigest() != "3e5882fa97e00686434e9f71e5cbd8fd4009ab6d6ad7c7bd23578750c02a1260":
        raise SystemExit("K4L.2 supervisor changed")
    user = pinned("user.bin")
    env = {k: v for k, v in os.environ.items() if not k.startswith("ANKA_")}
    env.update(ANKA_PROTECTED_JOBS="1", ANKA_LAUNCH="1", ANKA_ENTRY="0",
               ANKA_CODE_SIZE="76", ANKA_QUANTUM="0")

    def run(path):
        return subprocess.run([exe, "-M", "anka64-linked", "-cpu", "anka64",
                               "-accel", "tcg", "-display", "none", "-nodefaults",
                               "-kernel", FILES / "user.bin"], timeout=15,
                              env=dict(env, ANKA_SUPERVISOR=str(path)),
                              capture_output=True, text=True)

    expected = []
    trace = (root / "launch.trace").read_bytes()
    if hashlib.sha256(trace).hexdigest() != "fd53ae8202822ce6e54564f14a5e8adc2cd82da3ac9bc0301199c70c1e4c174c":
        raise SystemExit("K4L.2 trace changed")
    for step in trace.decode().split():
        child = ":" in step
        off = int(step.split(":")[1] if child else step)
        word, = struct.unpack_from("<I", user if child else rom, off)
        expected.append(f"{'USER' if child else 'K4'} {step} {word:08x}")
        if child and word == 0xe4000000:
            expected.append("TRAP 1 0 0 0")
    expected.append("EXITP 0 0 0")
    p = run(root / "launch.bin")
    if p.returncode or p.stdout.splitlines() != expected or expected.count("TRAP 1 0 0 0") != 2:
        raise SystemExit(f"K4L.2 launch trace mismatch {p.stderr}")
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / "bad.bin"
        for index in (4, 6, 7, 15, *range(75, 81)):
            path.write_bytes(struct.pack("<III", 0x5b005000, 0x58000001, 0x84300000 | index*8))
            p = run(path)
            if p.returncode != 1 or "launch port" not in p.stderr or "USER " in p.stdout:
                raise SystemExit(f"K4L.2 failed to reject port {index} {p.stderr}")
    print("PASS K4L.2 two guest launches, retirement, stale IDs and ten port denials")
