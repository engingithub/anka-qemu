from pathlib import Path
import sys

root = Path(__file__).resolve().parent
build = root.parent / "build"
standalone = sys.argv[1:] == ["--standalone"]
src = (build / "standalone" if standalone else build) / "qemu-10.2.0"
def install(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)

def edit(file, anchor, added):
    path = src / file
    s = path.read_text()
    if added in s:
        return
    if s.count(anchor) != 1:
        sys.exit(f"Unexpected QEMU input at {file}: {anchor}")
    install(path, s.replace(anchor, added).encode())

for tree in (["overlay", "standalone"] if standalone else ["overlay"]):
    for p in (root / tree).rglob("*"):
        if p.is_file():
            relative = p.relative_to(root / tree)
            if standalone and tree == "overlay" and (
                (root / "standalone" / relative).exists() or p.suffix == ".inc"
            ):
                continue
            install(src / relative, p.read_bytes())
if not standalone:
    install(src / "target/anka64/insn.decode", (build / "anka64.decode").read_bytes())
    install(src / "target/anka64/anka_fabric.h", (root.parent / "bridge/include/anka_fabric.h").read_bytes())
for part in ("target", "hw"):
    edit(part+"/meson.build", "subdir('avr')", "subdir('anka64')\nsubdir('avr')")
edit("target/Kconfig","source avr/Kconfig","source anka64/Kconfig\nsource avr/Kconfig")
edit("include/system/arch_init.h","    QEMU_ARCH_AVR =", "    QEMU_ARCH_ANKA64 = (1 << 24),\n    QEMU_ARCH_AVR =")
edit("qapi/machine.json", "'arm', 'avr'", "'anka64', 'arm', 'avr'")
edit("meson.build","  'avr' : ['CONFIG_AVR_DIS'],","  'anka64' : [],\n  'avr' : ['CONFIG_AVR_DIS'],")
if standalone:
    sys.exit(0)
supported = set("""
    MOV MOVI LEA NOP B HALT ADD ADDI SUB SUBI CMP CMPI
    AND ANDI OR ORI XOR XORI MUL SHL SHR ASR
    LD ST LDB STB LDH STH XCHG CALL RET
    DIV REM UDIV UREM ADDV SUBV MULV SHLV LSLV ASRV LSRV
""".split())
names = [line.split()[0] for line in (build/"anka64.decode").read_text().splitlines()]
stubs = "".join(f"static bool trans_{op}(DisasContext *ctx, arg_{op} *a) {{ return false; }}\n"
                for op in names if op not in supported)
install(src / "target/anka64/unsupported.inc", stubs.encode())
