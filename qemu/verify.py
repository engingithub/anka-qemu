"""Exercise the native board and compare every committed step with Rust."""
from pathlib import Path
import difflib
import os
import csv
import struct
import subprocess
import tempfile

build = Path(__file__).resolve().parent.parent / "build"
binary = build / "qemu-out/qemu-system-anka64"
command = [str(binary), "-M", "anka64-test", "-cpu", "anka64", "-accel", "tcg",
           "-display", "none", "-nodefaults", "-kernel"]
env = dict(os.environ, ANKA_TRACE="1")
for key in ("ANKA_KERNEL", "ANKA_TIMER_AFTER", "ANKA_DEVICE_AFTER", "ANKA_FRAMES", "ANKA_REVOKE_AFTER", "ANKA_REVOKE_DATA_AFTER", "ANKA_DUMP_DATA"):
    env.pop(key, None)


def run(image, expected_error=None, **options):
    r = subprocess.run(command + [str(image)], cwd=build, capture_output=True,
                       text=True, env={**env, **options}, timeout=180 if options.get("ANKA_KERNEL") == "linked" else 10)
    if expected_error is None:
        good = r.returncode == 0
    else:
        good = r.returncode == 1 and expected_error in r.stderr and "HALT" not in r.stdout
    if not good:
        raise SystemExit(f"{image}: expected {expected_error or 'success'}, "
                         f"exit {r.returncode}\n{r.stderr}\n{r.stdout[-500:]}")
    return r.stdout.splitlines()


reference = (build / "reference.tsv").read_text().splitlines()
result = run("sum.bin")
expected = reference[1:] + ["Anka64 HALT pc=28 steps=44 r0=55"]
if result != expected:
    raise SystemExit("\n".join(difflib.unified_diff(expected, result, "Rust", "QEMU")))
(build / "qemu.tsv").write_text("\n".join([reference[0], *result[:-1]]) + "\n")
print(result[-1], "— all 44 steps match Rust")

# After step seven the back edge takes us to PC 12, already translated.
revoked = run("sum.bin", "fetch rejected at 0xc (status 1, reason 2)", ANKA_REVOKE_AFTER="7")
if revoked != result[:7]:
    raise SystemExit("Revocation changed the prefix or allowed an extra instruction")

with tempfile.TemporaryDirectory(dir=build) as tmp:
    image = Path(tmp) / "test.bin"
    for raw in (b"", b"abc", bytes(4100)):
        image.write_bytes(raw)
        run(image, "needs -kernel RAW")
    with (build / "isa.tsv").open() as f:
        codes = {row["name"]: int(row["opcode"],16) << 26
                 for row in csv.DictReader(f, delimiter="\t")}
    # Signed imm18 and carry, including a destination that aliases its source.
    image.write_bytes(struct.pack("<III", codes["movi"] | 0x3ffff,
                                  codes["addi"] | 1, codes["halt"]))
    carry = run(image)
    if (len(carry) != 4 or not carry[1].endswith("\t1010\tContinue")
            or carry[-1] != "Anka64 HALT pc=8 steps=3 r0=0"):
        raise SystemExit(f"Signed add and carry mismatch: {carry}")
    image.write_bytes(struct.pack("<I", codes["eret"]))
    run(image, "Anka64 fault ControlFlowViolation at 0x0")
    image.write_bytes(struct.pack("<I", codes["trap"]))
    run(image, "Unsupported Anka64 instruction")
    image.write_bytes(struct.pack("<I", codes["b"] | (15 << 22)))
    run(image, "diagnostic step limit", ANKA_TRACE="0")
    image.write_bytes(bytes(4))
    run(image, "Anka64 fault IllegalInstruction")
    image.write_bytes((build / "sum.bin").read_bytes()[:4])
    run(image, "fetch rejected at 0x4")
print("QEMU rejected stale execution, malformed images, unknown opcode and fall-through")

# A generic process failure never satisfies a negative case.
def check_program(directory, name, count, outcome, revoke=None):
    image = directory / f"{name}.bin"
    header, *rows = (directory / f"{name}.rust.tsv").read_text().splitlines()
    if not rows or len(rows) != int(count) or rows[-1].split("\t")[-1] != outcome:
        raise SystemExit(f"{name}: invalid reference trace")
    if name.startswith("address-"):
        previous, fault = (row.split("\t") for row in rows[-2:])
        if (outcome != "TranslationFault" or fault[1] != previous[2]
                or fault[2:5] != previous[2:5]):
            raise SystemExit(f"{name}: address fault changed CPU state")
        if (directory / f"{name}.rust.data").read_bytes() != b"\xff" * 8 + bytes(4088):
            raise SystemExit(f"{name}: address fault changed seeded data")
    failed = outcome != "Halted"
    error = f"Anka64 fault {outcome} at 0x{int(rows[-1].split()[1]):x}" if failed else None
    options = {}
    if revoke is not None:
        options["ANKA_DUMP_DATA"] = "1"
        if revoke:
            options["ANKA_REVOKE_DATA_AFTER"] = str(revoke)
    actual = run(image, error, **options)
    if not failed:
        if not actual or not actual[-1].startswith("Anka64 HALT "):
            raise SystemExit(f"{name}: missing HALT")
        actual.pop()
    if revoke is not None:
        if not actual or not actual[-1].startswith("DATA "):
            raise SystemExit(f"{name}: missing readback")
        check_page(directory, name, actual.pop()[5:], revoke)
    (directory / f"{name}.qemu.tsv").write_text("\n".join([header, *actual]) + "\n")
    if actual != rows:
        diff = difflib.unified_diff(rows, actual, f"{name} Rust", f"{name} QEMU", n=1)
        raise SystemExit("\n".join(diff)[:2500])
    return rows, image.read_bytes()


def check_page(directory, name, data, revoke):
    # Readback uses the guest's context. Revocation also denies observation.
    if revoke:
        if data != "denied 1 2":
            raise SystemExit(f"{name}: expected revoked readback")
        return
    observed = bytes.fromhex(data)
    expected_page = (directory / f"{name}.rust.data").read_bytes()
    (directory / f"{name}.qemu.data").write_bytes(observed)
    if len(observed) != 4096 or len(expected_page) != 4096:
        raise SystemExit(f"{name}: incomplete data page")
    if observed != expected_page:
        at = next(i for i in range(4096) if observed[i] != expected_page[i])
        raise SystemExit(f"{name}: mismatch at VA {0x8000+at:#x}, "
                         f"Rust {expected_page[at]:02x} QEMU {observed[at]:02x}")


def check_suite(suite):
    directory = build / suite
    seen, executed = set(), set()
    outcomes = {i: set() for i in range(16)}
    steps = faults = pages = revoked_pages = 0
    with (directory / "cases.tsv").open() as manifest:
        for name, count, outcome, *extra in csv.reader(manifest, delimiter="\t"):
            if name in seen:
                raise SystemExit(f"Duplicate fixture {name}")
            seen.add(name)
            revoke = int(extra[0]) if suite == "q05" else None
            rows, raw = check_program(directory, name, count, outcome, revoke)
            steps += len(rows)
            faults += outcome != "Halted"
            pages += revoke == 0
            revoked_pages += bool(revoke)
            for row in rows:
                _, pc, next_pc, _, _, status = row.split("\t")
                if status not in ("Continue", "Halted"):
                    continue
                word, = struct.unpack_from("<I", raw, int(pc))
                op = word & (63 << 26)
                executed.add(op)
                if op == codes["b"]:
                    outcomes[(word >> 22) & 15].add(int(next_pc) != int(pc) + 4)

    if suite == "q04":
        for cond, observed in outcomes.items():
            if observed != ({True, False} if cond < 10 else {True}):
                raise SystemExit(f"Branch coverage mismatch for condition {cond}: {observed}")
        if len(executed) != 33 or faults != 30 or len(seen) != 34:
            raise SystemExit(f"Incomplete Q04 coverage: {len(executed)} opcodes, {faults} faults, {len(seen)} cases")
        print(f"Q04: {len(seen)} programs, {steps} matching steps, {len(executed)} opcodes, "
              f"16 branch encodings, {faults} precise faults")
    else:
        for op in "ld st ldb stb ldh sth xchg call ret".split():
            if codes[op] not in executed:
                raise SystemExit(f"Missing successful {op}")
        if (len(seen), faults, pages, revoked_pages) != (56, 51, 53, 3):
            raise SystemExit(f"Incomplete Q05 coverage: {len(seen)}, {faults}, {pages}, {revoked_pages}")
        print(f"Q05: {len(seen)} programs, {steps} matching steps, {faults} precise faults, "
              f"{pages} matching data pages, {revoked_pages} revoked readbacks denied")


check_suite("q04")
check_suite("q05")

def check_frames():
    directory = build / "frames"
    success = {"nested": 43, "widths": 1, "cleared": 10}
    failures = "same-low same-high numeric-copy tag-div tag-add bounds slot skip-exit retired".split()
    required = {codes[n] for n in "pframe plocal pmov padd pstore pload pread pwrite punframe call ret".split()}
    steps = 0
    for name in [*success, *failures]:
        image = directory / f"{name}.bin"
        raw = image.read_bytes()
        header, *rows = (directory / f"{name}.rust.tsv").read_text().splitlines()
        last = rows[-1].split("\t")
        error = None
        if name in failures:
            reason = "ArithmeticOperandKind" if name.startswith("tag-") else "ControlFlowViolation"
            error = f"Anka64 fault {reason} at 0x{int(last[1]):x}"
        actual = run(image, error, ANKA_FRAMES=str(image.with_suffix(".frames")))
        if not error:
            summary = f"Anka64 FRAME EXIT pc={last[2]} steps={len(rows)} r0={success[name]}"
            if not actual or actual.pop() != summary or last[6:8] != ["0", "0"]:
                raise SystemExit(f"{name}: invalid root frame exit")
        (directory / f"{name}.qemu.tsv").write_text("\n".join([header, *actual]) + "\n")
        if actual != rows:
            raise SystemExit("\n".join(difflib.unified_diff(rows, actual, name+" Rust", name+" QEMU"))[:2500])
        steps += len(rows)
        for row in rows:
            fields = row.split("\t")
            if fields[-1] == "Continue":
                word, = struct.unpack_from("<I", raw, int(fields[1]))
                required.discard(word & (63 << 26))
    if required:
        raise SystemExit(f"Missing admitted instruction coverage {required}")

    image = directory / "nested.bin"
    metadata = image.with_suffix(".frames")
    if run(image, "Anka64 fault ControlFlowViolation at 0x0")[-1].split("\t")[1] != "0":
        raise SystemExit("Raw image entered a frame")
    run(image, "protected stack dump requested", ANKA_FRAMES=str(metadata), ANKA_DUMP_DATA="1")
    for key, reason in [("ANKA_REVOKE_AFTER", "StaleGeneration"),
                        ("ANKA_REVOKE_DATA_AFTER", "ControlFlowViolation")]:
        rows = run(image, f"Anka64 fault {reason} at 0x4", ANKA_FRAMES=str(metadata), **{key:"1"})
        if len(rows) != 2 or rows[-1].split("\t")[2:8] != rows[0].split("\t")[2:8]:
            raise SystemExit("Revocation changed protected state")

    with tempfile.TemporaryDirectory(dir=build) as tmp:
        test = Path(tmp) / "image.bin"
        meta = test.with_suffix(".frames")
        original = metadata.read_bytes()
        test.write_bytes(image.read_bytes())
        # The aligned image and metadata must end before the vector page.
        meta.write_bytes(bytes(4096))
        run(test, "Invalid frame metadata", ANKA_FRAMES=str(meta))
        for malformed in (original[:-8], original+bytes(8), bytes(len(original)),
                          original[:8]+struct.pack("<Q", 2)+original[16:-24],
                          original[:8]+struct.pack("<Q", 3)+original[16:],
                          original[:8]+struct.pack("<Q", 6)+original[16:],
                          original[:96]+bytes(8)+original[104:]):
            meta.write_bytes(malformed)
            run(test, "frame admission failed", ANKA_FRAMES=str(meta))
        meta.write_bytes(original)
        for op in "ld st ldb stb ldh sth xchg ret halt eret call".split():
            # CALL + 0 targets the interior of the function.
            raw = bytearray(image.read_bytes())
            struct.pack_into("<I", raw, 4, codes[op])
            test.write_bytes(raw)
            run(test, "frame admission failed", ANKA_FRAMES=str(meta))
    print(f"Q05 frames: {len(success)+len(failures)} programs, {steps} matching steps, "
          "9 pointer opcodes, 2 revocations and 19 admission rejections")


check_frames()


def check_events():
    directory = build / "frames"
    steps = 0
    # Pairs are cause and saved return PC in delivery order.
    cases = {
        "trap": (0, 0, [(1, 44)]),
        "masked": (8, 8, [(1, 44), (2, 44), (3, 44)]),
        "timer": (5, 0, [(2, 32), (1, 44)]),
        "device": (0, 6, [(3, 36), (1, 44)]),
    }
    for name, (timer, device, expected) in cases.items():
        image = directory / f"{name}.bin"
        options = {"ANKA_FRAMES": str(image.with_suffix(".frames"))}
        if timer:
            options["ANKA_TIMER_AFTER"] = str(timer)
        if device:
            options["ANKA_DEVICE_AFTER"] = str(device)
        header, *rows = (directory / f"{name}.rust.tsv").read_text().splitlines()
        actual = run(image, **options)
        if not actual or actual.pop() != f"Anka64 FRAME EXIT pc=28 steps={len(rows)} r0=43":
            raise SystemExit(f"{name}: lost caller result or root exit")
        (directory / f"{name}.qemu.tsv").write_text("\n".join([header, *actual])+"\n")
        if actual != rows:
            raise SystemExit("\n".join(difflib.unified_diff(rows, actual, name+" Rust", name+" QEMU")))
        steps += len(rows)
        trace = [r.split("\t") for r in actual]
        entries = [r for r in trace if r[2] == "4096"]
        if [(int(r[11]), int(r[12])) for r in entries] != expected:
            raise SystemExit(f"{name}: wrong event ordering or return address")
        if name == "masked" and [r[13] for r in entries] != ["3", "2", "0"]:
            raise SystemExit("Masked requests lost or consumed together")
        for i, row in enumerate(trace):
            if row[8:11] == ["1", "0", "1"]:
                if row[5:8] != ["0", "0", "0"]:
                    raise SystemExit("Supervisor inherited authority")
            elif row[8:14] != ["0", "1", "0", "0", "0", "0"]:
                raise SystemExit(f"Bad privilege, mask or event state: {row}")
            if row[1] == "4104":
                entry, scratch = trace[i-3], trace[i-1]
                if (row[2] not in (entry[12], "4096") or row[3:5] != entry[3:5]
                        or scratch[3] == entry[3]):
                    raise SystemExit(f"{name}: ERET failed to restore state")
        trap = next(i for i, row in enumerate(trace) if row[1] == "40")
        returned = next(row for row in trace[trap:] if row[2] == "44")
        if returned[3:8] != trace[trap-1][3:8] or returned[5:8] != ["2", "2", "1"]:
            raise SystemExit(f"{name}: incorrect restoration of nested frame or tags")

    # Revoke suspended user text. The supervisor still returns, then fetch fails.
    image = directory / "trap.bin"
    result = run(image, "Anka64 fault StaleGeneration at 0x2c",
                 ANKA_FRAMES=str(image.with_suffix(".frames")), ANKA_REVOKE_AFTER="8")
    if len(result) != 12 or result[-1].split("\t")[2:-1] != result[-2].split("\t")[2:-1]:
        raise SystemExit("Revoked return executed guest code or changed state")
    run("sum.bin", "requires ANKA_FRAMES", ANKA_TIMER_AFTER="1")
    print(f"Q05 events: {len(cases)} programs, {steps} matching steps, "
          "TRAP, ERET, timer, device, masked arbitration and revoked resume")


check_events()


def check_kernel():
    image = build / "exit42.anka"
    rows = run(image, ANKA_KERNEL="1")
    expected = [0, 4, 8, 0x5000]
    words = [*struct.unpack("<III", image.read_bytes()), codes["halt"]]
    trace = [f"KERNEL step={i+1} pc={pc} word={word:08x} backend={'tcg' if i<2 else 'rust'}"
             for i, (pc, word) in enumerate(zip(expected, words))]
    if rows != trace + ["Anka64 KERNEL EXIT code=42 steps=4 tcg=2"]:
        raise SystemExit(f"Unexpected kernel dispatch trace: {rows}")
    (build / "kernel-exit42.log").write_text("\n".join(rows)+"\n")
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        path = Path(tmp) / "child.anka"
        # SYS_YIELD returns through the host trap gate before a second SYS_EXIT.
        path.write_bytes(struct.pack("<II", codes["movi"] | 2, codes["trap"]) + image.read_bytes())
        resumed = run(path, ANKA_KERNEL="1")
        if resumed[-1] != "Anka64 KERNEL EXIT code=42 steps=7 tcg=3":
            raise SystemExit(f"Failed to resume after SYS_YIELD: {resumed}")
        path.write_bytes(struct.pack("<I", codes["movi"] | (1 << 22) | 0x3ffff)
                         + image.read_bytes()[4:])
        negative = run(path, ANKA_KERNEL="1")
        if negative[-1] != "Anka64 KERNEL EXIT code=18446744073709551615 steps=4 tcg=2":
            raise SystemExit("Kernel lost signed MOVI or truncated the child result")
        path.write_bytes(bytes(4))
        fault = run(path, "Anka64 kernel ProtectionFault", ANKA_KERNEL="1")
        if any("KERNEL EXIT" in row for row in fault):
            raise SystemExit("Fault reported as a child exit")
        run(image, "standalone development image", ANKA_KERNEL="1", ANKA_TIMER_AFTER="1")
    print("Q06.1a: kernel exit 42, 2 TCG MOVIs, supervisor HALT, yield/resume, 64-bit exit and fault")


check_kernel()



def check_applications():
    from application import pack
    root = build / "applications"
    linker = build / "ankald.bin"
    cases = (build / "applications.tsv").read_text().splitlines()
    if len(cases) != 10:
        raise SystemExit(f"Missing TC140/TC142/TC144 cases: {cases}")
    total = 0
    required = {codes[name]: name for name in ("pfunc", "pcall", "parg", "pva")}
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        path = Path(tmp) / "linked"
        for case in cases:
            name, count, fault = case.split()
            modules = [root / f"{name}-{i}.aom" for i in range(int(count))]
            path.write_bytes(pack(linker, modules))
            expected = (root / f"{name}.trace").read_text().splitlines()
            error = "Anka64 kernel ProtectionFault" if fault == "true" else None
            rows = run(path, error, ANKA_KERNEL="linked")
            trace = [f"KERNEL step={i} {row}" for i, row in enumerate(expected, 1)]
            if not error:
                native = sum(row.endswith("=tcg") for row in expected)
                trace.append(f"Anka64 KERNEL EXIT code=42 steps={len(expected)} tcg={native}")
            if rows != trace or not expected:
                mismatch = next((i for i, (a, b) in enumerate(zip(rows, trace)) if a != b),
                                min(len(rows), len(trace)))
                raise SystemExit(f"{name} mismatch at {mismatch}: "
                                 f"{rows[mismatch:mismatch+2]} vs {trace[mismatch:mismatch+2]}")
            if not error:
                for row in expected:
                    word = int(row.split()[1].split("=")[1], 16)
                    required.pop(word & 0xfc000000, None)
            if name == "stage3-complete":
                pcs = [int(row.split()[0][3:]) for row in expected]
                vector = pcs[0] - 16
                if not any(4096 <= pc < vector for pc in pcs) or pcs[-4:] != [
                        vector + 20, vector + 24, vector + 28, vector]:
                    raise SystemExit("Missing second code page or authenticated launcher return")
            total += len(expected)
        if required:
            raise SystemExit(f"Missing successful protected calls coverage {list(required.values())}")
        bad = Path(tmp) / "bad.aom"
        legacy = bytearray((root / "stage3-static_alias-0.aom").read_bytes())
        if struct.unpack_from("<Q", legacy, 8)[0] != 6:
            raise SystemExit("Expected AOM v6 fixture")
        struct.pack_into("<Q", legacy, 8, 4)
        bad.write_bytes(legacy)
        path.write_bytes(pack(linker, [bad]))
        if run(path, "did not admit", ANKA_KERNEL="linked"):
            raise SystemExit("Dispatched a legacy AOM")
        bad.write_bytes(b"bogus")
        packed = pack(linker, [bad])
        for data in [packed, packed[:-8], packed + bytes(4), bytes(12)]:
            path.write_bytes(data)
            if run(path, "did not admit", ANKA_KERNEL="linked"):
                raise SystemExit("Dispatched an invalid application")
    print(f"Q06.2: {len(cases)} TC140/TC142/TC144 programs, {total} matching steps, 5 input rejections")


check_applications()


def check_console():
    wrapper = build.parent / "run.sh"

    def console(name, data, expected, code, *, file=None, trace=False, error=None):
        args = [str(wrapper), "--application"]
        args += ["--console"] if data is None and file is None else ["--input", str(file or "-")]
        args.append(str(build / (name + ".aom")))
        result = subprocess.run(args, input=data, capture_output=True, timeout=90,
                                env={**env, "ANKA_TRACE": "1" if trace else "0"})
        status = result.stderr.decode(errors="replace")
        if error:
            valid = result.returncode == 1 and error in status and "KERNEL step=" not in status
        else:
            valid = (result.returncode == 0 and f"KERNEL EXIT code={code} " in status
                     and (not trace or "KERNEL step=" in status))
        if not valid or result.stdout != expected:
            raise SystemExit(f"{name} input={len(data or b'')} output={len(result.stdout)} "
                             f"expected={len(expected)} host={result.returncode}\n{status[-650:]}")

    block = bytes(range(256)) * 16
    console("echo", None, b"", 1)
    console("echo", b"", b"", 0)
    console("echo", block * 16, block * 16, 0)
    console("echo", block * 16 + b"x", b"", None, trace=True, error="exceeds 65536")
    console("console_limits", block, block * 16, 42)
    console("typed_input_probe", b"A\0\xffBC", b"A\0\xffBC", 0, trace=True)
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        source = Path(tmp) / "input with spaces"
        source.write_bytes(block + b"\0\xff\n")
        console("echo", None, source.read_bytes(), 0, file=source)
    print("Q06.3: absent input, EOF, binary pipes, file, short reads, 4 KiB calls and 64 KiB limits")


check_console()
