#!/bin/bash
# Build ntidd + ntidctl with CLT clang (no Xcode required).
# Usage: bash Tools/build-daemon-clang.sh [outdir]   (default: ./build-ft9365)
set -euo pipefail
cd "$(dirname "$0")/.."

OUT="${1:-build-ft9365}"
mkdir -p "$OUT"

SDK="$(xcrun --show-sdk-path)"
DAEMON_SRCS=$(find NativeTouchID/daemon -name '*.cpp' | sort)

echo "[+] building libgoodix_milan.a"
MILAN_DIR="$PWD/Dependencies/goodix53x5-libfprint/drivers/goodix53x5"
mkdir -p "$OUT/milan-obj"
MILAN_OBJS=""
for src in $(find "$MILAN_DIR/milan" -name '*.c' | sort); do
    obj="$OUT/milan-obj/$(echo "$src" | sed "s|$MILAN_DIR/milan/||; s|/|_|g; s|\.c$|.o|")"
    clang -O2 -arch x86_64 -mmacosx-version-min=13.0 -isysroot "$SDK" \
        -I"$PWD/NativeTouchID/daemon/matcher/milan/compat" \
        -I"$MILAN_DIR" \
        -include "$PWD/Tools/compat_memset_s.h" \
        -c "$src" -o "$obj"
    MILAN_OBJS="$MILAN_OBJS $obj"
done
ar rcs "$OUT/libgoodix_milan.a" $MILAN_OBJS

echo "[+] building ntidd ($OUT/ntidd)"
# shellcheck disable=SC2086
clang++ -std=c++17 -O2 -g -arch x86_64 -mmacosx-version-min=13.0 \
    -isysroot "$SDK" \
    -I"$PWD/NativeTouchID/common" \
    -I"$PWD/NativeTouchID/daemon/matcher/milan/compat" \
    -I"$MILAN_DIR" \
    -include "$PWD/Tools/compat_memset_s.h" \
    $DAEMON_SRCS \
    "$OUT/libgoodix_milan.a" \
    -framework IOKit -framework CoreFoundation -framework Security \
    -o "$OUT/ntidd"

echo "[+] building ntidctl ($OUT/ntidctl)"
clang -O2 -g -arch x86_64 -mmacosx-version-min=13.0 \
    -isysroot "$SDK" \
    NativeTouchID/daemon/cli/ntidctl_main.c \
    -o "$OUT/ntidctl"

echo "[+] done: $OUT/ntidd $OUT/ntidctl"
