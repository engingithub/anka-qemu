"""Package development inputs. Anka performs all parsing, linking and admission."""
from pathlib import Path
import struct
import sys


def pack(linker, modules):
    if not 1 <= len(modules) <= 64:
        raise ValueError("expected 1..64 AOM modules")
    parts = []
    remaining = (4 << 20) - 12 - 4 * (1 + len(modules))
    for path in [linker, *modules]:
        with Path(path).open("rb") as source:
            data = source.read(remaining + 1)
        if not data or len(data) > remaining:
            raise ValueError("empty input or application exceeds 4 MiB")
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
    """Reuse Anka's protected native stage-3 emitter for the console fixtures."""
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
        for source in [root / "examples/echo.c", root / "tests/console_limits.c",
                       anka / "userspace/bin/typed_input_probe.c"]:
            status, _ = compiler.compile(source.read_bytes(), 1048576, protected=True, structures=policy)
            if status:
                raise RuntimeError(f"{source}: AnkaCC2 rejected source ({status})")
            size = compiler.lib.tc_get(49224)
            if not 0 < size <= 1048576:
                raise RuntimeError(f"{source}: invalid module size {size}")
            data = ctypes.create_string_buffer(size)
            compiler.lib.tc_copy(data, size)
            (dest / (source.stem + ".aom")).write_bytes(data.raw)
    finally:
        NativeLogic.doClassCleanups()
