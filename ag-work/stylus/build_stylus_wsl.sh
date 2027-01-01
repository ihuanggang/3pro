#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan/UBSan test, arm64e cross-compile, and 4 KiB sign/verify for OPD2513 Stylus Suite.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/stylus"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

APP_ID="org.unixnu.iceland.pen"
APP="$OUT/Applications/IcelandPen.app"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$APP/Contents/MacOS" "$OUT/usr/local/bin" "$OUT/Library/LaunchAgents"

echo "=== 1. Host ASan+UBSan Stylus & NT36536 Pen Bridge Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/test_stylus.cpp" -o "$WORK/host/test_stylus"
"$WORK/host/test_stylus"

echo "=== 2. Cross-Compile IcelandPen.app (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 -fobjc-arc -fblocks \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/IcelandPen.m" -o "$WORK/objs/IcelandPen.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/IcelandPen.o" \
    -framework AppKit -framework CoreBluetooth -framework CoreFoundation -framework CoreGraphics \
    -framework Foundation -framework IOKit \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$APP/Contents/MacOS/IcelandPen"
"$STRIP" -x "$APP/Contents/MacOS/IcelandPen"
chmod 0755 "$APP/Contents/MacOS/IcelandPen"

echo "=== 3. Cross-Compile iceland-pen CLI (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/iceland-pen.c" -o "$WORK/objs/iceland-pen.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-pen.o" \
    -framework CoreFoundation -framework IOKit -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/bin/iceland-pen"
"$STRIP" -x "$OUT/usr/local/bin/iceland-pen"
chmod 0755 "$OUT/usr/local/bin/iceland-pen"

echo "=== 4. Info.plist, Entitlements, LaunchAgent & 4 KiB Ad-Hoc Signatures ==="
python3 - "$APP/Contents/Info.plist" "$WORK/pen.entitlements.plist" "$APP_ID" <<'PY'
import plistlib, sys
from pathlib import Path
Path(sys.argv[1]).write_bytes(plistlib.dumps({
    'CFBundleDevelopmentRegion': 'en',
    'CFBundleDisplayName': 'Iceland Pen',
    'CFBundleExecutable': 'IcelandPen',
    'CFBundleIdentifier': sys.argv[3],
    'CFBundleName': 'Iceland Pen',
    'CFBundlePackageType': 'APPL',
    'CFBundleShortVersionString': '1.0.0',
    'CFBundleVersion': '1',
    'LSMinimumSystemVersion': '27.0',
    'LSUIElement': True,
}))
Path(sys.argv[2]).write_bytes(plistlib.dumps({
    'com.apple.private.tcc.allow': ['kTCCServiceBluetoothAlways'],
}))
PY

install -m 0644 "$SCRIPT_DIR/org.unixnu.iceland.pen.plist" "$OUT/Library/LaunchAgents/"

"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --entitlements-xml-file "$WORK/pen.entitlements.plist" "$APP"
"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.pen.cli "$OUT/usr/local/bin/iceland-pen"

echo "=== 5. Strict 4 KiB Signature, Entitlement & Import Verification ==="
python3 "$VERIFY" app "$APP" "$APP_ID" com.apple.private.tcc.allow > "$WORK/pen-app.verified.json"
python3 "$VERIFY" exe "$OUT/usr/local/bin/iceland-pen" org.unixnu.iceland.pen.cli > "$WORK/pen-cli.verified.json"
cat "$WORK/pen-app.verified.json"
cat "$WORK/pen-cli.verified.json"
llvm-otool -L "$APP/Contents/MacOS/IcelandPen"
llvm-otool -L "$OUT/usr/local/bin/iceland-pen"
echo "=== PASS: OPD2513 Stylus Suite built, signed (4K pages), and verified ==="
