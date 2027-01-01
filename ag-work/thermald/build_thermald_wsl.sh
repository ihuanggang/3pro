#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan/UBSan test, arm64e cross-compile, and 4 KiB sign/verify for OPD2513 Thermald.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/thermald"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$OUT/usr/local/libexec" "$OUT/Library/LaunchDaemons"

echo "=== 1. Host ASan+UBSan Thermal Policy Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/test_thermal_policy.cpp" -o "$WORK/host/test_thermal_policy"
"$WORK/host/test_thermal_policy"

echo "=== 2. Cross-Compile iceland-thermald (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 -fobjc-arc -fblocks \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/iceland-thermald.m" -o "$WORK/objs/iceland-thermald.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-thermald.o" \
    -framework CoreFoundation -framework Foundation -framework IOKit \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/libexec/iceland-thermald"
"$STRIP" -x "$OUT/usr/local/libexec/iceland-thermald"
chmod 0755 "$OUT/usr/local/libexec/iceland-thermald"

install -m 0644 "$SCRIPT_DIR/org.unixnu.iceland.thermald.plist" "$OUT/Library/LaunchDaemons/"

echo "=== 3. Ad-Hoc 4 KiB Signature & Strict Verification ==="
"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.thermald \
    "$OUT/usr/local/libexec/iceland-thermald"

python3 "$VERIFY" exe "$OUT/usr/local/libexec/iceland-thermald" org.unixnu.iceland.thermald \
    > "$WORK/thermald.verified.json"
cat "$WORK/thermald.verified.json"
llvm-otool -L "$OUT/usr/local/libexec/iceland-thermald"
echo "=== PASS: OPD2513 Thermald built, signed (4K pages), and verified ==="
