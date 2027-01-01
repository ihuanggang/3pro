#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan/UBSan test, arm64e cross-compile, and 4 KiB sign/verify for OPD2513 Camera Extension.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/camera"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

BUNDLE_ID="org.unixnu.iceland.camera.extension"
BUNDLE_NAME="IcelandCameraExtension.systemextension"
EXEC_NAME="IcelandCameraExtension"
EXT="$OUT/usr/local/libexec/$BUNDLE_NAME"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$EXT/Contents/MacOS" "$OUT/Library/LaunchDaemons"

echo "=== 1. Host ASan+UBSan RAW10 ISP Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/test_camera_isp.cpp" -o "$WORK/host/test_camera_isp"
"$WORK/host/test_camera_isp"

echo "=== 2. Cross-Compile IcelandCameraExtension (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O3 -fobjc-arc -fblocks \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/IcelandCameraExtension.m" -o "$WORK/objs/IcelandCameraExtension.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/IcelandCameraExtension.o" \
    -framework CoreMediaIO -framework CoreMedia -framework CoreVideo \
    -framework Foundation -framework CoreFoundation -framework IOKit \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$EXT/Contents/MacOS/$EXEC_NAME"
"$STRIP" -x "$EXT/Contents/MacOS/$EXEC_NAME"
chmod 0755 "$EXT/Contents/MacOS/$EXEC_NAME"

echo "=== 3. Info.plist, LaunchDaemon & Ad-Hoc 4 KiB Signature ==="
python3 - "$EXT" "$WORK" "$BUNDLE_ID" "$EXEC_NAME" <<'PY'
import plistlib, sys
from pathlib import Path
ext, work, bid, exe = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], sys.argv[4]
(ext / 'Contents/Info.plist').write_bytes(plistlib.dumps({
    'CFBundleDevelopmentRegion': 'en',
    'CFBundleDisplayName': 'OPD2513 Camera',
    'CFBundleExecutable': exe,
    'CFBundleIdentifier': bid,
    'CFBundleInfoDictionaryVersion': '6.0',
    'CFBundleName': exe,
    'CFBundlePackageType': 'SYSX',
    'CFBundleSupportedPlatforms': ['MacOSX'],
    'CFBundleVersion': '1',
    'CFBundleShortVersionString': '1.0.0',
    'LSMinimumSystemVersion': '27.0',
    'NSSystemExtensionUsageDescription': 'Provides the built-in camera on OnePlus Pad 3 Pro (OPD2513).',
    'CMIOExtension': {'CMIOExtensionMachServiceName': bid},
}))
(work / 'camera.entitlements.plist').write_bytes(plistlib.dumps({
    'com.apple.private.cmio.extension.configuration': True,
    'com.apple.private.tcc.manager.check-by-audit-token': ['kTCCServiceCamera'],
    'com.apple.systemstatus.publisher.domains': ['media'],
}))
PY

install -m 0644 "$SCRIPT_DIR/org.unixnu.iceland.camera.extension.plist" "$OUT/Library/LaunchDaemons/"

"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --entitlements-xml-file "$WORK/camera.entitlements.plist" "$EXT"
chmod 0755 "$EXT/Contents/MacOS/$EXEC_NAME"

echo "=== 4. Strict 4 KiB Signature & CDHash Verification ==="
python3 "$VERIFY" app "$EXT" "$BUNDLE_ID" \
    com.apple.private.cmio.extension.configuration \
    com.apple.private.tcc.manager.check-by-audit-token \
    com.apple.systemstatus.publisher.domains > "$WORK/camera.verified.json"
cat "$WORK/camera.verified.json"
llvm-otool -L "$EXT/Contents/MacOS/$EXEC_NAME"
echo "=== PASS: OPD2513 CoreMediaIO Camera Extension built, signed (4K pages), and verified ==="
