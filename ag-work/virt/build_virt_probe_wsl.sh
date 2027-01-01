#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan+UBSan test, arm64e cross-compile, and 4 KiB sign/verify for iceland-virt-probe.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/virt"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$OUT/usr/local/bin"

echo "=== 1. Host ASan+UBSan Gunyah Virt Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/test_gunyah_virt.cpp" -o "$WORK/host/test_gunyah_virt"
"$WORK/host/test_gunyah_virt"

echo "=== 2. Cross-Compile iceland-virt-probe (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 -fobjc-arc -fblocks \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/iceland-virt-probe.m" -o "$WORK/objs/iceland-virt-probe.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-virt-probe.o" \
    -framework CoreFoundation -framework Foundation -framework IOKit \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/bin/iceland-virt-probe"
"$STRIP" -x "$OUT/usr/local/bin/iceland-virt-probe"
chmod 0755 "$OUT/usr/local/bin/iceland-virt-probe"

echo "=== 3. Ad-Hoc 4 KiB Signature & Strict Verification ==="
"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.virt-probe \
    "$OUT/usr/local/bin/iceland-virt-probe"

python3 "$VERIFY" exe "$OUT/usr/local/bin/iceland-virt-probe" org.unixnu.iceland.virt-probe \
    > "$WORK/virt_probe.verified.json"
cat "$WORK/virt_probe.verified.json"
llvm-otool -L "$OUT/usr/local/bin/iceland-virt-probe"
echo "=== PASS: OPD2513 iceland-virt-probe built, signed (4K pages), and verified ==="
