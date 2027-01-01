#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, arm64e cross-compile, and 4 KiB sign/verify for OPD2513 Metal A/B Probe & Bench.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/metal-probe"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

rm -rf "$WORK"
mkdir -p "$WORK/objs" "$OUT/usr/local/bin"

echo "=== 1. Cross-Compile iceland-metal-probe (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 -fobjc-arc -fblocks \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/iceland-metal-probe.m" -o "$WORK/objs/iceland-metal-probe.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-metal-probe.o" \
    -framework CoreFoundation -framework Foundation -framework IOKit -framework IOSurface \
    -framework Metal -framework Security \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/bin/iceland-metal-probe"
"$STRIP" -x "$OUT/usr/local/bin/iceland-metal-probe"
chmod 0755 "$OUT/usr/local/bin/iceland-metal-probe"

echo "=== 2. Ad-Hoc 4 KiB Signature & Strict Verification ==="
"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.metal-probe \
    "$OUT/usr/local/bin/iceland-metal-probe"

python3 "$VERIFY" exe "$OUT/usr/local/bin/iceland-metal-probe" org.unixnu.iceland.metal-probe \
    > "$WORK/metal-probe.verified.json"
cat "$WORK/metal-probe.verified.json"
llvm-otool -L "$OUT/usr/local/bin/iceland-metal-probe"
echo "=== PASS: OPD2513 Metal A/B Probe & Bench built, signed (4K pages), and verified ==="
