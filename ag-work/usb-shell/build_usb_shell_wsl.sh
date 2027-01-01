#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan/UBSan test, arm64e cross-compile, and 4 KiB sign/verify for OPD2513 USB Shell.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/usb-shell"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$OUT/usr/local/libexec" "$OUT/Library/LaunchDaemons"

echo "=== 1. Host ASan+UBSan USB Shell Gate Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/test_usb_shell_gate.cpp" -o "$WORK/host/test_usb_shell_gate"
"$WORK/host/test_usb_shell_gate"

echo "=== 2. Cross-Compile iceland-usb-shell (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/iceland-usb-shell.c" -o "$WORK/objs/iceland-usb-shell.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-usb-shell.o" \
    -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/libexec/iceland-usb-shell"
"$STRIP" -x "$OUT/usr/local/libexec/iceland-usb-shell"
chmod 0755 "$OUT/usr/local/libexec/iceland-usb-shell"

install -m 0644 "$SCRIPT_DIR/org.unixnu.iceland.usb-shell.plist" "$OUT/Library/LaunchDaemons/"

echo "=== 3. Ad-Hoc 4 KiB Signature & Strict Verification ==="
"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.usb-shell \
    "$OUT/usr/local/libexec/iceland-usb-shell"

python3 "$VERIFY" exe "$OUT/usr/local/libexec/iceland-usb-shell" org.unixnu.iceland.usb-shell \
    > "$WORK/usb-shell.verified.json"
cat "$WORK/usb-shell.verified.json"
llvm-otool -L "$OUT/usr/local/libexec/iceland-usb-shell"
echo "=== PASS: OPD2513 USB Rescue Shell built, signed (4K pages), and verified ==="
