#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan/UBSan host test, arm64e cross-compile, and 4 KiB ad-hoc sign/verify for OPD2513 OSK (v1.2.0).
# Stages IcelandTouchKeyboard.app under System/Library/TextInput/ (readable by sandboxed apps like Notes & Safari, 1f36e069)
# with a symlink at Library/Input Methods/IcelandTouchKeyboard.app so HIToolbox discovers it immediately.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/osk"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

ID="org.unixnu.iceland.inputmethod.touchkeyboard"
NAME="IcelandTouchKeyboard"
APP_SYS_REL="System/Library/TextInput/${NAME}.app"
APP_LINK_REL="Library/Input Methods/${NAME}.app"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$OUT/usr/local/libexec" "$OUT/Library/LaunchAgents" \
    "$OUT/$APP_SYS_REL/Contents/MacOS" "$OUT/$APP_SYS_REL/Contents/Resources" "$OUT/Library/Input Methods"

echo "=== 1. Host ASan+UBSan Unit Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/osk_policy.cpp" -o "$WORK/host/test_osk_policy"
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/touch_keys.cpp" -o "$WORK/host/test_touch_keys"
"$WORK/host/test_osk_policy"
"$WORK/host/test_touch_keys"

echo "=== 2. Cross-Compile iceland-osk (arm64e-apple-macos27.0) ==="
COMMON_CFLAGS=(
    -target arm64e-apple-macos27.0
    -isysroot "$SDK"
    -O2 -fobjc-arc -fblocks -fstack-protector-strong
    -Wall -Wextra -Werror
    "-DTOUCH_KEYBOARD_ID=\"$ID\""
    "-DTOUCH_KEYBOARD_PRODUCT=\"$NAME\""
    "-DTOUCH_KEYBOARD_APP=\"/$APP_LINK_REL\""
)

/usr/bin/clang "${COMMON_CFLAGS[@]}" -c "$SCRIPT_DIR/iceland-osk.m" -o "$WORK/objs/iceland-osk.o"
"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-osk.o" \
    -framework Carbon -framework CoreFoundation -framework CoreGraphics -framework Foundation -framework IOKit \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/libexec/iceland-osk"
"$STRIP" -x "$OUT/usr/local/libexec/iceland-osk"
chmod 0755 "$OUT/usr/local/libexec/iceland-osk"

echo "=== 3. Cross-Compile IcelandTouchKeyboard.app (arm64e-apple-macos27.0) ==="
/usr/bin/clang "${COMMON_CFLAGS[@]}" -c "$SCRIPT_DIR/TouchKeyboard.m" -o "$WORK/objs/TouchKeyboard.o"
"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    -F"$SDK/System/Library/PrivateFrameworks" \
    "$WORK/objs/TouchKeyboard.o" \
    -framework AppKit -framework ApplicationServices -framework Carbon -framework CoreFoundation -framework CoreGraphics \
    -framework Foundation -framework InputMethodKit -framework IOKit -framework QuartzCore -framework SkyLight \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/$APP_SYS_REL/Contents/MacOS/$NAME"
"$STRIP" -x "$OUT/$APP_SYS_REL/Contents/MacOS/$NAME"
chmod 0755 "$OUT/$APP_SYS_REL/Contents/MacOS/$NAME"

echo "=== 4. Generate Info.plist, Localizations, Sandbox Symlink & LaunchAgents ==="
python3 - "$OUT/$APP_SYS_REL" "$ID" "$NAME" <<'PY'
import plistlib, sys
from pathlib import Path

app = Path(sys.argv[1])
ident, name = sys.argv[2], sys.argv[3]
title = {'en': 'On-Screen Keyboard', 'zh-Hans': '屏幕键盘'}
info = dict(
    CFBundleDevelopmentRegion='en',
    CFBundleDisplayName=title['en'],
    CFBundleExecutable=name,
    CFBundleIdentifier=ident,
    CFBundleName=title['en'],
    CFBundlePackageType='APPL',
    CFBundleVersion='2',
    CFBundleShortVersionString='1.2.0',
    LSMinimumSystemVersion='27.0',
    LSUIElement=True,
    InputMethodType='palette',
    ComponentInvisibleInSystemUI=True,
    InputMethodConnectionName=f'{ident}_Connection',
    InputMethodServerControllerClass='TouchKeyboardController',
    tsInputMethodCharacterRepertoireKey=['Latn'],
)
(app / 'Contents/Info.plist').write_bytes(plistlib.dumps(info))
for lang, t in title.items():
    p = app / f'Contents/Resources/{lang}.lproj/InfoPlist.strings'
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(plistlib.dumps({'CFBundleDisplayName': t, 'CFBundleName': t}))
PY

ln -sfn "/$APP_SYS_REL" "$OUT/$APP_LINK_REL"
install -m 0644 "$SCRIPT_DIR/org.unixnu.iceland.osk.plist" "$OUT/Library/LaunchAgents/"
install -m 0644 "$SCRIPT_DIR/org.unixnu.iceland.touchkeyboard.plist" "$OUT/Library/LaunchAgents/"

echo "=== 5. Ad-Hoc Sign (SHA-256 / 4 KiB Pages + Entitlements) ==="
python3 - "$WORK" <<'PY'
import plistlib, sys
from pathlib import Path
w = Path(sys.argv[1])
(w / 'osk.entitlements.plist').write_bytes(plistlib.dumps({
    'com.apple.private.accessibility.visuals': True,
}))
(w / 'touchkeyboard.entitlements.plist').write_bytes(plistlib.dumps({
    'com.apple.developer.hid.virtual.device': True,
    'com.apple.private.SkyLight.accessibility.ui': True,
    'com.apple.private.tcc.allow': ['kTCCServiceAccessibility'],
}))
PY

"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.osk \
    --entitlements-xml-file "$WORK/osk.entitlements.plist" \
    "$OUT/usr/local/libexec/iceland-osk"

"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --entitlements-xml-file "$WORK/touchkeyboard.entitlements.plist" \
    "$OUT/$APP_SYS_REL"

echo "=== 6. Strict 4 KiB Signature, Entitlement, Import & CDHash Verification ==="
python3 "$VERIFY" exe "$OUT/usr/local/libexec/iceland-osk" org.unixnu.iceland.osk \
    com.apple.private.accessibility.visuals > "$WORK/iceland-osk.verified.json"
python3 "$VERIFY" app "$OUT/$APP_SYS_REL" "$ID" \
    com.apple.developer.hid.virtual.device com.apple.private.SkyLight.accessibility.ui com.apple.private.tcc.allow > "$WORK/touchkeyboard.verified.json"

cat "$WORK/iceland-osk.verified.json"
cat "$WORK/touchkeyboard.verified.json"
echo "--- Linked Libraries ---"
llvm-otool -L "$OUT/usr/local/libexec/iceland-osk"
llvm-otool -L "$OUT/$APP_SYS_REL/Contents/MacOS/$NAME"
echo "=== PASS: OPD2513 OSK v1.2.0 built, signed (4K pages), and verified in $OUT ==="
