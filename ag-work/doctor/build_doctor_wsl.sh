#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan/UBSan test, arm64e cross-compile, and 4 KiB sign/verify for OPD2513 Doctor.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/doctor"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$OUT/usr/local/bin"

echo "=== 1. Host ASan+UBSan Doctor Report Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/test_doctor_report.cpp" -o "$WORK/host/test_doctor_report"
"$WORK/host/test_doctor_report"

echo "=== 2. Cross-Compile iceland-doctor (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 -fobjc-arc -fblocks \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/iceland-doctor.m" -o "$WORK/objs/iceland-doctor.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-doctor.o" \
    -framework CoreAudio -framework CoreFoundation -framework CoreGraphics -framework Foundation -framework IOKit \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/bin/iceland-doctor"
"$STRIP" -x "$OUT/usr/local/bin/iceland-doctor"
chmod 0755 "$OUT/usr/local/bin/iceland-doctor"

echo "=== 3. Ad-Hoc 4 KiB Signature & Strict Verification ==="
"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.doctor \
    "$OUT/usr/local/bin/iceland-doctor"

python3 "$VERIFY" exe "$OUT/usr/local/bin/iceland-doctor" org.unixnu.iceland.doctor \
    > "$WORK/doctor.verified.json"
cat "$WORK/doctor.verified.json"
llvm-otool -L "$OUT/usr/local/bin/iceland-doctor"
echo "=== PASS: OPD2513 Doctor built, signed (4K pages), and verified ==="
