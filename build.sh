#!/usr/bin/env bash
set -euo pipefail
kleis=no
native=yes
for arg in "$@"; do
    case "$arg" in
        --with-kleis) kleis=yes ;;
        --bridge-only) native=no ;;
        *) echo "Usage: ./build.sh [--with-kleis] [--bridge-only]" >&2; exit 2 ;;
    esac
done
cd "$(dirname "$0")"
root=$PWD
anka=$(cd "${ANKA_SRC:-$HOME/git/cee/anka}" && pwd)
test -f "$anka/src/anka64/desc.rs" || { echo "Set ANKA_SRC to the Anka repository" >&2; exit 1; }
mkdir -p build
cd build
export CARGO_TARGET_DIR="$PWD/target"
python3 - "$anka" <<'PY'
import json,sys,pathlib
fixtures = pathlib.Path(sys.argv[1]) / "src/anka64/userspace_rebuild"
pathlib.Path("fixtures.rs").write_text("".join(
    f'#[path = {json.dumps(str(fixtures / path), ensure_ascii=False)}] mod {name};\n'
    for name, path in [("tc140", "static_storage_execution_cases.rs"),
                       ("tc142", "unions_locale_fixtures/mod.rs"),
                       ("tc144", "calls_fixtures/mod.rs")]))
pathlib.Path("Cargo.toml").write_text("""[workspace]
[package]
name = "anka-qemu-export"
version = "0.1.0"
edition = "2024"
[lib]
name = "anka_fabric"
path = "../bridge/src/lib.rs"
crate-type = ["staticlib"]
[features]
diagnostics = []
[[bin]]
name = "anka-qemu-export"
path = "../src/main.rs"
[[bin]]
name = "anka-linker"
path = "../src/linker.rs"
[dependencies]
anka = { path = %s, features = ["qemu-frames", "qemu-kernel"] }
""" % json.dumps(sys.argv[1],ensure_ascii=False))
PY
cp "$root/bridge/Cargo.lock" Cargo.lock
cargo run --locked --bin anka-qemu-export --quiet 2>cargo.log || { cat cargo.log >&2; exit 1; }
if grep -q '^warning:' cargo.log; then echo "Cargo warnings recorded in build/cargo.log"; fi
git -C "$anka" rev-parse HEAD > anka-revision.txt
git --no-optional-locks -C "$anka" status --short -- src Cargo.toml Cargo.lock >> anka-revision.txt
generator="${QEMU_DECODER:-$PWD/decodetree.py}"
if [[ -z "${QEMU_DECODER:-}" ]]; then
    if [[ ! -f "$generator" ]]; then
        curl -fsSL --retry 2 https://raw.githubusercontent.com/qemu/qemu/v10.2.0/scripts/decodetree.py -o "$generator.tmp"
        mv "$generator.tmp" "$generator"
    fi
    python3 - "$generator" <<'PY'
import hashlib,sys,pathlib
if hashlib.sha256(pathlib.Path(sys.argv[1]).read_bytes()).hexdigest() != "91e068b1993166ba9bf259573f457342c54de70a117f7db42355a3a50fcc0c68":
    sys.exit("Unexpected QEMU decodetree.py checksum. Inspect build/decodetree.py before retrying.")
PY
fi
python3 "$generator" -o decode.inc anka64.decode
"${CC:-cc}" -std=c11 -Wall -I. "$root/src/check.c" -o check-decode
./check-decode < vectors.txt
if [[ -f "$root/baseline.tsv" ]]; then
    diff -u "$root/baseline.tsv" isa.tsv || {
        echo "ISA changed. Review the decoder and execution rules before updating baseline.tsv." >&2
        exit 1
    }
fi

# Build the diagnostic library first. Leave Cargo's default output free of
# staged transactions and physical inspection when the build finishes.
bridge_cargo() {
    cargo --locked "$@" 2>bridge-cargo.log || { cat bridge-cargo.log >&2; exit 1; }
}
bridge_cargo test --quiet --lib
check_bridge() {
    local archive="$1" binary="$2"
    shift 2
    if [[ "$(uname -s)" == Linux ]]; then
        set -- "$@" -ldl -lpthread -lm
    fi
    "${CC:-cc}" -std=c11 -Wall -Wextra -Werror -I"$root/bridge/include" \
        "$root/tests/fabric_bridge.c" "$archive" "$@" -o "$binary"
    "./$binary"
}
bridge_cargo build --quiet --lib --features diagnostics
check_bridge target/debug/libanka_fabric.a check-diagnostics -DAF_TESTING
bridge_cargo build --quiet --release --lib
cp target/release/libanka_fabric.a libanka_fabric.a
# Apple nm may be older than Rust's embedded LLVM bitcode.
if [[ "$(uname -s)" == Darwin ]]; then
    nm --no-llvm-bc -g libanka_fabric.a > bridge-symbols.txt 2>nm.log
else
    nm -g libanka_fabric.a > bridge-symbols.txt 2>nm.log
fi
grep -Eq '[[:space:]]_?af_version$' bridge-symbols.txt
if grep -Eq '[[:space:]]_?af_test_' bridge-symbols.txt; then
    echo "Test-only API found in the normal archive" >&2
    exit 1
fi
check_bridge libanka_fabric.a check-bridge
if [[ "$kleis" == yes ]]; then
    python3 "$root/tests/theories.py" "$anka"
fi
echo "Q01 decoder and Q02 Rust Fabric bridge passed."
if [[ "$native" == yes ]]; then
    export ANKA_SRC="$anka"
    python3 -B - "$root" "$anka" <<'PY'
from pathlib import Path
import sys
root, anka = map(Path, sys.argv[1:])
sys.path.insert(0, str(root / "qemu"))
from application import compile_examples
compile_examples(anka, root, Path.cwd())
PY
    cargo run --locked --release --quiet --bin anka-linker -- "$anka/userspace/system/compiler/ankald.c" >applications.tsv 2>linker.log ||
        { tail -20 linker.log; exit 1; }
    "$root/qemu/compile.sh"
    python3 -B "$root/tests/resource_profiles.py"
fi
