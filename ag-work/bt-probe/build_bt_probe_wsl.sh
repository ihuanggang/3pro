#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan/UBSan test, arm64e cross-compile, and 4 KiB sign/verify for OPD2513 BT Probe.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/bt-probe"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$OUT/usr/local/bin"

echo "=== 1. Host ASan+UBSan BT Probe Policy Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/test_bt_probe.cpp" -o "$WORK/host/test_bt_probe"
"$WORK/host/test_bt_probe"

echo "=== 2. Cross-Compile iceland-bt-probe (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 -fobjc-arc -fblocks \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/iceland-bt-probe.m" -o "$WORK/objs/iceland-bt-probe.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-bt-probe.o" \
    -framework CoreAudio -framework CoreBluetooth -framework CoreFoundation \
    -framework Foundation -framework IOBluetooth \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/bin/iceland-bt-probe"
"$STRIP" -x "$OUT/usr/local/bin/iceland-bt-probe"
chmod 0755 "$OUT/usr/local/bin/iceland-bt-probe"

echo "=== 3. Ad-Hoc 4 KiB Signature & Strict Verification ==="
python3 - "$WORK/bt-probe.entitlements.plist" <<'PY'
import plistlib, sys
from pathlib import Path
Path(sys.argv[1]).write_bytes(plistlib.dumps({
    'com.apple.private.security.no-container': True,
    'com.apple.private.tcc.allow': ['kTCCServiceBluetoothAlways'],
}))
PY

"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.bt-probe \
    --entitlements-xml-file "$WORK/bt-probe.entitlements.plist" \
    "$OUT/usr/local/bin/iceland-bt-probe"

python3 "$VERIFY" exe "$OUT/usr/local/bin/iceland-bt-probe" org.unixnu.iceland.bt-probe \
    com.apple.private.security.no-container com.apple.private.tcc.allow \
    > "$WORK/bt-probe.verified.json"
cat "$WORK/bt-probe.verified.json"
llvm-otool -L "$OUT/usr/local/bin/iceland-bt-probe"
echo "=== PASS: OPD2513 Bluetooth Probe built, signed (4K pages), and verified ==="
