"""Exercise profile boundaries in fresh processes, including a packager bypass."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
RUN = ROOT / "run.sh"
PACK = ROOT / "qemu/application.py"
RAW = BUILD / "exit42.anka"
MODULES = [BUILD / f"applications/tc140-shared-{i}.aom" for i in range(2)]
ENV = {k: v for k, v in os.environ.items() if not k.startswith("ANKA_")}


def run(*args, ok=True, expect=b"", data=b"", **env):
    result = subprocess.run(args, input=data, capture_output=True, timeout=60,
                            env={**ENV, **env})
    output = result.stdout + result.stderr
    if (result.returncode == 0) != ok or result.returncode < 0 or expect not in output:
        raise AssertionError((args[:3], result.returncode, output[-1200:]))
    return result.stdout


def check(tmp):
    board, app, bundle = (tmp / name for name in ("board", "scheduler", "bundle"))
    vm = [BUILD / "qemu-out/qemu-system-anka64", "-machine", "anka64-test", "-cpu",
          "anka64", "-accel", "tcg", "-nodefaults", "-display", "none", "-kernel", bundle]
    pack = [sys.executable, PACK, bundle, BUILD / "ankald.bin"]
    config = dict(ANKA_QEMU_CONFIG=str(board))
    linked = dict(config, ANKA_KERNEL="linked")
    scheduler = dict(config, ANKA_APPLICATION_RUN_CONFIG=str(app))

    def policy(text):
        board.write_text("version=1\n" + text + "\n")

    def schedule(q, rounds, limit):
        app.write_text(f"version=1\nquantum={q}\nmax_rounds={rounds}\n"
                       f"dispatch_limit={limit}\nsocket_dispatch_limit=17\n")

    run(RUN, "--kernel", RAW, expect=b"code=42 steps=4")
    for bad in ("max_modules=0", "version=1", "extra=1", "console_bytes=65537",
                "bundle_bytes=25", "mirror_bytes=4097", "kernel_steps=18446744073709551616"):
        policy(bad)
        run(RUN, "--kernel", RAW, ok=False, expect=b"Invalid Anka run profile", **config)
    policy("diagnostic_steps=1\nkernel_steps=3")
    run(RUN, ok=False, expect=b"diagnostic step limit", **config)
    run(RUN, "--kernel", RAW, ok=False, expect=b"step limit", **config)
    policy("kernel_steps=4")
    run(RUN, "--kernel", RAW, expect=b"code=42 steps=4", **config)
    policy("max_modules=2")
    for q, rounds, limit in [(17, 9, 152), (2**63, 2, 2**64 - 1)]:
        schedule(q, rounds, limit)
        for command in [pack + MODULES, [RUN, "--kernel", RAW]]:
            run(*command, ok=False, expect=b"overflows or exceeds", **scheduler)
    # Give QEMU enough tickets to expose the upstream scheduler's own error.
    policy("kernel_steps=1000")
    schedule(2, 1, 13)
    for command in [[RUN, "--kernel", RAW], [RUN, "--application", *MODULES]]:
        run(*command, ok=False, expect=b"quantum=2, max_rounds=1, dispatch_limit=13", **scheduler)
    schedule(41, 5000, 210000)
    policy("max_modules=2")
    run(RUN, "--kernel", BUILD / "long-exit42.anka",
        expect=b"code=42 steps=135005", **scheduler)
    run(*pack, *MODULES, **scheduler)
    size = bundle.stat().st_size
    policy(f"max_modules=2\nbundle_bytes={size}")
    run(*vm, ANKA_KERNEL="linked", expect=b"code=42", **scheduler)
    policy(f"bundle_bytes={size - 4}")
    run(*vm, ok=False, expect=b"needs -kernel ANKAQM01", **linked)
    run(*pack, *MODULES, ok=False, expect=b"bundle_bytes", **config)
    policy("max_modules=1")
    run(*vm, ok=False, expect=b"application count", **linked)
    run(*pack, *MODULES, ok=False, expect=b"1..1 AOM", **config)
    many = [BUILD / "profile-modules" / f"{i}.aom" for i in range(65)]
    run(*pack, *many, ok=False, expect=b"1..64 AOM")
    policy("max_modules=65")
    run(RUN, "--application", *many, expect=b"code=42", **scheduler)

    # Cross both former ceilings and reach Anka admission with an invalid AOM.
    bad = tmp / "invalid"
    bad.write_bytes(bytes(65536))
    policy("max_modules=65\nbundle_bytes=8388608")
    run(*pack, *([bad] * 65), **config)
    run(*vm, ok=False, expect=b"module admission", **linked)
    run(*pack, *([bad] * 66), ok=False, expect=b"1..65 AOM", **config)

    policy("console_bytes=4096")
    run(RUN, "--application", "--input", "-", BUILD / "console_limits.aom",
        data=bytes(4096), ok=False, expect=b"output exceeds 4096", **scheduler)
    policy("console_bytes=3")
    echo = [RUN, "--application", "--input", "-", BUILD / "echo.aom"]
    if run(*echo, data=b"a\x00b", **scheduler) != b"a\x00b":
        raise AssertionError("console changed input")
    run(*echo, data=b"abcd", ok=False, expect=b"exceeds 3", **scheduler)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        check(Path(folder))
    print("PASS QEMU profile boundaries and raw/linked scheduler propagation")
