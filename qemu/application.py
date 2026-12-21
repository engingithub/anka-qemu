"""Package development inputs. Anka performs all parsing, linking and admission."""
from pathlib import Path
import subprocess
import struct
import sys


def profile():
    # Use the same Rust parser as the board, including upstream scheduler validation.
    binary = Path(__file__).resolve().parents[1] / "build/target/release/anka-linker"
    result = subprocess.run([binary, "--limits"], capture_output=True, text=True)
    if result.returncode:
        raise ValueError(result.stderr.strip())
    return {key: int(value) for key, value in
            (line.split("=") for line in result.stdout.splitlines())}


def pack(linker, modules):
    limits = profile()
    maximum = limits["max_modules"]
    if not 1 <= len(modules) <= maximum:
        raise ValueError(f"expected 1..{maximum} AOM modules")
    parts = []
    remaining = limits["bundle_bytes"] - 12 - 4 * (1 + len(modules))
    if remaining < 1 + len(modules):
        raise ValueError("application exceeds bundle_bytes")
    for path in [linker, *modules]:
        with Path(path).open("rb") as source:
            data = source.read(remaining + 1)
        if not data or len(data) > remaining:
            raise ValueError("empty input or application exceeds bundle_bytes")
        remaining -= len(data)
        parts.append(data)
    header = struct.pack(f"<8sI{len(parts)}I", b"ANKAQM01", len(parts), *map(len, parts))
    data = header + b"".join(parts)
    return data + bytes(-len(data) % 4)


if __name__ == "__main__":
    try:
        Path(sys.argv[1]).write_bytes(pack(sys.argv[2], sys.argv[3:]))
    except (ValueError, OSError) as error:
        sys.exit(str(error))


def compile_examples(anka, root, dest):
    """Reuse Anka's protected native stage-3 emitter for console and module-count fixtures."""
    sys.path.insert(0, str(anka / "scripts"))
    from test_anka110_short_circuit import NativeLogic
    import ctypes
    limits = dict(line.split("=", 1) for line in (anka / "config/structures.conf").read_text().splitlines()
                  if line and not line.startswith("#"))
    policy = [int(limits[k]) for k in ("object_bytes", "frame_bytes", "array_elements",
                                       "shape_records", "nesting")]
    NativeLogic.setUpClass()
    try:
        compiler = NativeLogic()

        def emit(source, contents):
            status, _ = compiler.compile(contents, 1048576, protected=True, structures=policy)
            if status:
                raise RuntimeError(f"{source}: AnkaCC2 rejected source ({status})")
            size = compiler.lib.tc_get(49224)
            if not 0 < size <= 1048576:
                raise RuntimeError(f"{source}: invalid module size {size}")
            data = ctypes.create_string_buffer(size)
            compiler.lib.tc_copy(data, size)
            source.write_bytes(data.raw)

        for source in [root / "examples/echo.c", root / "tests/console_limits.c",
                       anka / "userspace/bin/typed_input_probe.c"]:
            emit(dest / (source.stem + ".aom"), source.read_bytes())
        many = dest / "profile-modules"
        many.mkdir(exist_ok=True)
        for index in range(65):
            name = "main" if index == 0 else f"unit{index}"
            emit(many / f"{index}.aom", f"int {name}(){{return 42;}}".encode())
    finally:
        NativeLogic.doClassCleanups()
