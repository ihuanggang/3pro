#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan/UBSan test, arm64e cross-compile, and 4 KiB sign/verify for OPD2513 Boot Guard.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/boot-guard"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$OUT/usr/local/libexec" "$OUT/Library/LaunchDaemons"

echo "=== 1. Host ASan+UBSan Boot Guard Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/test_boot_guard.cpp" -o "$WORK/host/test_boot_guard"
"$WORK/host/test_boot_guard"

echo "=== 2. Cross-Compile iceland-boot-confirm (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 -fobjc-arc -fblocks \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/iceland-boot-confirm.m" -o "$WORK/objs/iceland-boot-confirm.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-boot-confirm.o" \
    -framework CoreFoundation -framework CoreGraphics -framework Foundation -framework IOKit \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/libexec/iceland-boot-confirm"
"$STRIP" -x "$OUT/usr/local/libexec/iceland-boot-confirm"
chmod 0755 "$OUT/usr/local/libexec/iceland-boot-confirm"

install -m 0644 "$SCRIPT_DIR/org.unixnu.iceland.boot-confirm.plist" "$OUT/Library/LaunchDaemons/"

echo "=== 3. Ad-Hoc 4 KiB Signature & Strict Verification ==="
"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.boot-confirm \
    "$OUT/usr/local/libexec/iceland-boot-confirm"

python3 "$VERIFY" exe "$OUT/usr/local/libexec/iceland-boot-confirm" org.unixnu.iceland.boot-confirm \
    > "$WORK/boot-confirm.verified.json"
cat "$WORK/boot-confirm.verified.json"
llvm-otool -L "$OUT/usr/local/libexec/iceland-boot-confirm"
echo "=== PASS: OPD2513 Boot Guard built, signed (4K pages), and verified ==="
