#!/usr/bin/env bash
# Build a separate system emulator without Rust or the development bridge.
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
export PATH="$root/build/tools/bin:$root/build/venv/bin:$PATH:$HOME/.local/bin"
export PKG_CONFIG_PATH="/opt/homebrew/lib/pkgconfig:/opt/homebrew/share/pkgconfig:${PKG_CONFIG_PATH:-}"
mkdir -p build/standalone/out
cd build/standalone
if [[ ! -f qemu-10.2.0/configure ]]; then
    archive=../qemu-10.2.0.tar.xz
    if [[ ! -f $archive ]]; then
        curl -fsSL https://download.qemu.org/qemu-10.2.0.tar.xz -o "$archive"
    fi
    echo "9e30ad1b8b9f7b4463001582d1ab297f39cfccea5d08540c0ca6d6672785883a  $archive" | shasum -a 256 -c -
    tar -xf "$archive"
fi
python3 "$root/qemu/prepare.py" --standalone
cd out
if [[ ! -f build.ninja ]]; then
    ../qemu-10.2.0/configure --target-list=anka64-softmmu --disable-download \
        --disable-docs --disable-tools --disable-werror --without-default-features \
        --enable-tcg --enable-system --enable-pixman --disable-install-blobs
fi
ninja -j"${JOBS:-8}" qemu-system-anka64
python3 -B "$root/qemu/check-standalone.py"
