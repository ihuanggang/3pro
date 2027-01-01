#!/usr/bin/env bash
set -euo pipefail
SDK="$HOME/unixnu-opd2513/apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
echo "=== SDK CHECK ==="
for fw in AppKit Carbon CoreFoundation CoreGraphics Foundation InputMethodKit IOKit QuartzCore Metal; do
    if [ -d "$SDK/System/Library/Frameworks/$fw.framework" ]; then
        echo "FW OK: $fw"
    else
        echo "FW MISSING: $fw"
    fi
done
if [ -d "$SDK/System/Library/PrivateFrameworks/SkyLight.framework" ]; then
    echo "PRIVATE FW OK: SkyLight"
else
    echo "PRIVATE FW MISSING: SkyLight (will use dlopen/dlsym)"
fi
echo "=== HEADER CHECK ==="
for hdr in \
    "$SDK/System/Library/Frameworks/IOKit.framework/Headers/hidsystem/IOHIDUserDevice.h" \
    "$SDK/System/Library/Frameworks/InputMethodKit.framework/Headers/InputMethodKit.h" \
    "$SDK/System/Library/Frameworks/Carbon.framework/Headers/Carbon.h"; do
    if [ -f "$hdr" ]; then echo "HDR OK: $hdr"; else echo "HDR MISSING: $hdr"; fi
done
echo "=== TISEnableInputSourceWithOptions TBD CHECK ==="
grep -rn "TISEnableInputSourceWithOptions" "$SDK/System/Library/Frameworks/Carbon.framework" 2>/dev/null | head -n 5 || echo "NOT IN CARBON TBD"
echo "=== IOHIDUserDevice TBD CHECK ==="
grep -rn "IOHIDUserDeviceCreateWithProperties" "$SDK/System/Library/Frameworks/IOKit.framework" 2>/dev/null | head -n 5 || echo "NOT IN IOKIT TBD"
echo "=== MESON / PYTHON / DISK ==="
"$HOME/unixnu-opd2513/metal/venv/bin/meson" --version 2>&1 || true
df -h "$HOME" | tail -n 1
echo "=== GIT REMOTE CHECK (TurnipMetal) ==="
git ls-remote https://github.com/yzddmr6/TurnipMetal.git HEAD 2>&1 || echo "NO NETWORK OR BLOCKED"
