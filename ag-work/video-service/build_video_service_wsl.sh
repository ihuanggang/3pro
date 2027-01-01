#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Isolated WSL2 build, ASan/UBSan test, arm64e cross-compile, and 4 KiB sign/verify for OPD2513 Iris Video Service.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BASE="$HOME/unixnu-opd2513"
WORK="$BASE/ag-work/video-service"
OUT="$WORK/install"
SDK="$BASE/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
LD="$BASE/metal/darwin/bin/ld"
STRIP="$BASE/metal/darwin/bin/strip"
RCODESIGN="$BASE/metal/bin/rcodesign"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

NAME="IcelandVideoService"
BUNDLE_ID="org.unixnu.iceland.videoservice"
BUNDLE="$OUT/System/Library/Video/Plug-Ins/${NAME}.bundle"

rm -rf "$WORK"
mkdir -p "$WORK/host" "$WORK/objs" "$BUNDLE/Contents/MacOS" "$OUT/usr/local/bin"

echo "=== 1. Host ASan+UBSan Iris Video Service Tests ==="
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    "$SCRIPT_DIR/tests/test_video_service.cpp" -o "$WORK/host/test_video_service"
"$WORK/host/test_video_service"

echo "=== 2. Cross-Compile IcelandVideoService.bundle (arm64e-apple-macos27.0) ==="
/usr/bin/clang++ -target arm64e-apple-macos27.0 -isysroot "$SDK" -std=c++17 -O2 \
    -fno-exceptions -fno-rtti -fvisibility=hidden -fstack-protector-strong \
    -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/IcelandVideoService.cpp" -o "$WORK/objs/${NAME}.o"

"$LD" -arch arm64e -no_adhoc_codesign -bundle -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    -exported_symbol _IcelandVideoServiceCreateInstance \
    "$WORK/objs/${NAME}.o" \
    -framework VideoToolbox -framework CoreFoundation -lSystem -dead_strip -dead_strip_dylibs \
    -o "$BUNDLE/Contents/MacOS/$NAME"
"$STRIP" -x "$BUNDLE/Contents/MacOS/$NAME"
chmod 0755 "$BUNDLE/Contents/MacOS/$NAME"

echo "=== 3. Generate VideoToolbox CMClassImplementations Info.plist ==="
python3 - "$BUNDLE/Contents/Info.plist" "$NAME" "$BUNDLE_ID" <<'PY'
import plistlib, sys
from pathlib import Path

plist_path, name, bid = Path(sys.argv[1]), sys.argv[2], sys.argv[3]
# Rating 300 < VtHost.cpp rating 400: in-process clients use paravirt directly; sandboxed VTDecoderXPCService selects this plug-in.
codecs = [
    ('avc',  ['avc1'],         'UniXNU Iris VPU 4.0 AVC Service',  62,  [66, 77, 100]),
    ('hevc', ['hvc1', 'hev1'], 'UniXNU Iris VPU 4.0 HEVC Service', 186, [1, 2, 3]),
    ('vp9',  ['vp09'],         'UniXNU Iris VPU 4.0 VP9 Service',  52,  [0, 2]),
    ('av1',  ['av01'],         'UniXNU Iris VPU 4.0 AV1 Service',  17,  [0]),
]
impls = []
for short, fourccs, display, max_level, profiles in codecs:
    per_profile = {
        str(p): {
            'VTIsHardwareAccelerated': True,
            'VTMaxDecodeLevel': max_level,
            'VTMaxPlaybackLevel': max_level,
        }
        for p in profiles
    }
    impls.append({
        'CMClassID': 'com.apple.videotoolbox.videodecoder',
        'CMClassImplementationID': f'{bid}.{short}',
        'CMClassImplementationName': display,
        'CMClassImplementationVersion': 1,
        'CMExecutableArchitectures': ['arm64e'],
        'CMFactoryFunction': 'IcelandVideoServiceCreateInstance',
        'CMMatchingInfo': {
            'VTCodecType': fourccs,
            'VTDecoderCapabilities': {
                'VTSupportedProfiles': profiles,
                'VTPerProfileSupport': per_profile,
            },
            'VTIsHardwareAccelerated': True,
            'VTRating': 300,
        },
    })

info = {
    'CFBundleDevelopmentRegion': 'en',
    'CFBundleExecutable': name,
    'CFBundleIdentifier': bid,
    'CFBundleInfoDictionaryVersion': '6.0',
    'CFBundleName': name,
    'CFBundlePackageType': 'BNDL',
    'CFBundleShortVersionString': '1.0.0',
    'CFBundleVersion': '1',
    'CFBundleSupportedPlatforms': ['MacOSX'],
    'CMClassImplementations': impls,
    'LSMinimumSystemVersion': '27.0',
}
plist_path.write_bytes(plistlib.dumps(info))
PY

echo "=== 4. Cross-Compile iceland-video-probe (arm64e-apple-macos27.0) ==="
/usr/bin/clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 -fobjc-arc -fblocks \
    -fstack-protector-strong -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/iceland-video-probe.m" -o "$WORK/objs/iceland-video-probe.o"

"$LD" -arch arm64e -no_adhoc_codesign -execute -platform_version macos 27.0 26.5 -syslibroot "$SDK" \
    "$WORK/objs/iceland-video-probe.o" \
    -framework CoreFoundation -framework CoreMedia -framework Foundation \
    -framework IOKit -framework Security -framework VideoToolbox \
    -lobjc -lSystem -dead_strip -dead_strip_dylibs \
    -o "$OUT/usr/local/bin/iceland-video-probe"
"$STRIP" -x "$OUT/usr/local/bin/iceland-video-probe"
chmod 0755 "$OUT/usr/local/bin/iceland-video-probe"

echo "=== 5. Ad-Hoc 4 KiB Signatures & Strict Verification ==="
"$RCODESIGN" --config-file /dev/null sign --digest sha256 "$BUNDLE"
"$RCODESIGN" --config-file /dev/null sign --digest sha256 \
    --binary-identifier org.unixnu.iceland.video-probe \
    "$OUT/usr/local/bin/iceland-video-probe"

python3 "$VERIFY" bundle "$BUNDLE" "$BUNDLE_ID" > "$WORK/video-service.verified.json"
python3 "$VERIFY" exe "$OUT/usr/local/bin/iceland-video-probe" org.unixnu.iceland.video-probe \
    > "$WORK/video-probe.verified.json"

cat "$WORK/video-service.verified.json"
cat "$WORK/video-probe.verified.json"
llvm-otool -L "$BUNDLE/Contents/MacOS/$NAME"
llvm-otool -L "$OUT/usr/local/bin/iceland-video-probe"
echo "=== PASS: OPD2513 Iris Video Service + Probe built, signed (4K pages), and verified ==="
