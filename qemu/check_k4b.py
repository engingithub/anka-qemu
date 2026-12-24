"""Replay protected bank events and live authority against the MCPUR trace."""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

FILES = Path(__file__).resolve().parents[2] / "anka-cranelift/docs/evidence/k4b"
DIGESTS = {
    "kernel.bin": "ad97c314700a56f19ce8a75ef324df62e2dc7f82970cb34c411ac5109610de5f",
    "user.bin": "d29299daaa9d2fc5a0e4a3353aef535eb6a07a94e13136e3b031ccf4238b300b",
    "reference.tsv": "07481d60a32f47f670a7f90a4cfe6fa355ccfd0f717b61f751a72f91c3e33edb",
}


def pinned(name):
    data = (FILES / name).read_bytes()
    if hashlib.sha256(data).hexdigest() != DIGESTS[name]:
        raise SystemExit(f"K4B input changed: {name}")
    return data


def run(exe, period, mode, args, image):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ANKA_")}
    env.update(ANKA_PROTECTED_JOBS="1", ANKA_ENTRY="0", ANKA_CODE_SIZE="80",
               ANKA_R8="41", ANKA_R9="81", ANKA_SECOND_R8="42", ANKA_SECOND_R9="82",
               ANKA_QUANTUM=str(period), ANKA_SUPERVISOR=str(image))
    env.update(ANKA_REPLY_OP="38", ANKA_FIRST="2" if mode=="1" else "1",
               ANKA_REVOKE_WAIT=str(int(mode=="5")))
    for j, words in enumerate(([38,4,*args,55],[38,1,3,77,0,66]),1):
        for i, word in enumerate(words):
            env[f"ANKA_ARG{j}_{i}"] = str(word)
    return subprocess.run([exe, "-M", "anka64-linked", "-cpu", "anka64", "-accel",
                           "tcg", "-display", "none", "-nodefaults", "-kernel",
                           FILES / "user.bin"], env=env, timeout=15,
                          capture_output=True, text=True)


def replay(exe):
    kernel = pinned("kernel.bin")
    user = pinned("user.bin")
    for row in pinned("reference.tsv").decode().splitlines():
        period, mode, grant, observed, block, irqs, blocked, status, value, path = row.split()
        p = run(exe, period, mode, [grant,observed,block], FILES/"kernel.bin")
        pending = set()
        expected = []
        for step in path.split(","):
            if ":" in step:
                slot, pc, mask, depth, target = map(int, step.split(":"))
                word = int.from_bytes(user[pc:pc+4], "little")
                if slot in pending:
                    result = f"{status} {value}" if slot == 1 else "0 1"
                    expected.append(f"RESULT {slot} {result} 0 0 0 0")
                    pending.remove(slot)
                expected.append(f"USER {step} {word:08x}")
                if word == 0xe4000000:
                    if pc == 64:
                        pending.add(slot)
                        expected.append(f"CALL {slot} 38 {4 if slot==1 else 1} 0")
                    else:
                        expected.append(f"CALL {slot} 0 {40+slot} {80+slot}")
            else:
                off = int(step) - 0x4000
                word = int.from_bytes(kernel[off:off+4], "little")
                expected.append(f"K4 {off} {word:08x}")
        expected.append(f"EXITP {irqs} 41 42")
        actual = p.stdout.splitlines()
        if p.returncode or actual != expected:
            i = next((j for j, pair in enumerate(zip(actual, expected))
                      if pair[0] != pair[1]), min(len(actual), len(expected)))
            raise SystemExit(f"K4B mode={mode} period={period} line={i} expected {expected[i:i+1]}, "
                             f"got {actual[i:i+1]} {p.stderr}")
        print(f"PASS K4B mode={mode} period={period} interrupts={irqs} fetches={len(path.split(","))}")
    # Alter only temporary supervisor images. Try the other bank's live
    # ticket, a duplicate submission and a return without any submission.
    submit = bytes.fromhex("50013084")
    for change, before, after, reason in [
        ("foreign", bytes.fromhex("0100005868013084"), bytes.fromhex("0200005868013084"), "reply identity"),
        ("duplicate", submit, submit + submit, "reply identity"),
        ("missing", submit, bytes.fromhex("60013084"), "missing reply"),
    ]:
        with tempfile.TemporaryDirectory() as tmp:
            image = Path(tmp)/"kernel.bin"
            data = bytearray(kernel)
            for off in range(0,len(kernel),4):
                if kernel[off:off+len(before)] == before:
                    data[off:off+len(after)] = after
            image.write_bytes(data)
            p = run(exe, "0", "0", [2,0,1], image)
            if p.returncode != 1 or reason not in p.stderr or "RESULT" in p.stdout:
                raise SystemExit(f"K4B failed to reject {change}: {p.stderr}")
            print(f"PASS K4B rejected {change} reply")
    for name in DIGESTS:
        pinned(name)
