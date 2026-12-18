#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../build"
export PATH="$PWD/tools/bin:$PWD/venv/bin:$PATH:$HOME/.local/bin"
export PKG_CONFIG_PATH="/opt/homebrew/lib/pkgconfig:/opt/homebrew/share/pkgconfig:${PKG_CONFIG_PATH:-}"

fetch() {
    local url=$1 file=$2 sha=$3
    if [[ ! -f $file ]]; then
        curl -fsSL --retry 2 "$url" -o "$file.tmp"
        mv "$file.tmp" "$file"
    fi
    printf '%s  %s\n' "$sha" "$file" | shasum -a 256 -c -
}

if ! command -v pkg-config >/dev/null; then
    fetch https://distfiles.ariadne.space/pkgconf/pkgconf-2.4.3.tar.xz pkgconf.tar.xz \
        51203d99ed573fa7344bf07ca626f10c7cc094e0846ac4aa0023bd0c83c25a41
    tar -xf pkgconf.tar.xz
    (cd pkgconf-2.4.3 && ./configure --prefix="$PWD/../tools" --disable-shared &&
        make -j4 install && ln -s pkgconf ../tools/bin/pkg-config) >pkgconf.log 2>&1 ||
        { tail -20 pkgconf.log; exit 1; }
fi
if ! command -v ninja >/dev/null; then
    command -v uv >/dev/null || { echo "Install Ninja or uv" >&2; exit 1; }
    if [[ ! -x venv/bin/python ]]; then
        uv venv --python 3.12 venv
    fi
    uv pip install --python venv/bin/python ninja==1.11.1.4
fi
pkg-config --print-errors --exists glib-2.0 pixman-1
if [[ ! -f qemu-10.2.0/configure ]]; then
    fetch https://download.qemu.org/qemu-10.2.0.tar.xz qemu-10.2.0.tar.xz \
        9e30ad1b8b9f7b4463001582d1ab297f39cfccea5d08540c0ca6d6672785883a
    tar -xf qemu-10.2.0.tar.xz
fi
python3 ../qemu/prepare.py
mkdir -p qemu-out
cd qemu-out
if [[ ! -f build.ninja ]]; then
    echo "Configuring QEMU 10.2.0 for anka64-softmmu"
    ../qemu-10.2.0/configure --target-list=anka64-softmmu --disable-download \
        --disable-docs --disable-tools --disable-werror --without-default-features \
        --enable-tcg --enable-system --enable-pixman --disable-install-blobs \
        > ../configure.log 2>&1 || { tail -24 ../configure.log; exit 1; }
fi
echo "Building qemu-system-anka64 (see build/ninja.log)"
ninja -j"${JOBS:-8}" qemu-system-anka64 > ../ninja.log 2>&1 ||
    { tail -16 ../ninja.log; exit 1; }
python3 ../../qemu/verify.py
