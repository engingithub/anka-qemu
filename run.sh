#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")" && pwd)
binary="$root/build/qemu-out/qemu-system-anka64"
if [[ ! -x $binary ]]; then
    echo "Run ./build.sh first" >&2
    exit 1
fi
if [[ ${1:-} == --application ]]; then
    shift
    unset ANKA_CONSOLE
    if [[ ${1:-} == --input ]]; then
        if [[ $# -lt 3 ]]; then
            echo "Usage: ./run.sh --application --input FILE|- MODULE..." >&2
            exit 2
        fi
        if [[ $2 != - ]]; then
            exec < "$2"
        fi
        export ANKA_CONSOLE=input
        shift 2
    elif [[ ${1:-} == --console ]]; then
        export ANKA_CONSOLE=output
        shift
    fi
    bundle=$(mktemp "$root/build/application.XXXXXXXX")
    trap 'rm -f "$bundle"' EXIT
    python3 "$root/qemu/application.py" "$bundle" "$root/build/ankald.bin" "$@"
    ANKA_KERNEL=linked "$binary" -machine anka64-test -cpu anka64 -accel tcg -nodefaults \
        -display none -kernel "$bundle"
    exit $?
elif [[ ${1:-} == --kernel ]]; then
    if [[ $# -ne 2 ]]; then
        echo "Usage: ./run.sh --kernel BYTECODE" >&2
        exit 2
    fi
    export ANKA_KERNEL=1
    shift
fi
if [[ $# -gt 1 ]]; then
    echo "Usage: ./run.sh [RAW-IMAGE]" >&2
    exit 2
fi
exec "$binary" -machine anka64-test -cpu anka64 -accel tcg -nodefaults \
    -display none -kernel "${1:-$root/build/sum.bin}"
