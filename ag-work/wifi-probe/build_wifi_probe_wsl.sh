#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan/UBSan test, arm64e cross-compile, and 4 KiB sign/verify for OPD2513 Wi-Fi Probe.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/wifi-probe"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$OUT/usr/local/bin"

echo "=== 1. Host ASan+UBSan Wi-Fi Probe Policy Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/test_wifi_probe.cpp" -o "$WORK/host/test_wifi_probe"
"$WORK/host/test_wifi_probe"

echo "=== 2. Cross-Compile iceland-wifi-probe (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 -fobjc-arc -fblocks \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/iceland-wifi-probe.m" -o "$WORK/objs/iceland-wifi-probe.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-wifi-probe.o" \
    -framework CoreFoundation -framework CoreWLAN -framework Foundation \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/bin/iceland-wifi-probe"
"$STRIP" -x "$OUT/usr/local/bin/iceland-wifi-probe"
chmod 0755 "$OUT/usr/local/bin/iceland-wifi-probe"

echo "=== 3. Ad-Hoc 4 KiB Signature & Strict Verification ==="
"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.wifi-probe \
    "$OUT/usr/local/bin/iceland-wifi-probe"

python3 "$VERIFY" exe "$OUT/usr/local/bin/iceland-wifi-probe" org.unixnu.iceland.wifi-probe \
    > "$WORK/wifi-probe.verified.json"
cat "$WORK/wifi-probe.verified.json"
llvm-otool -L "$OUT/usr/local/bin/iceland-wifi-probe"
echo "=== PASS: OPD2513 Wi-Fi Probe built, signed (4K pages), and verified ==="
