# OPD2513 On-Screen Touch Keyboard (`ag-work/osk`)

Ported from `onepluspad-2pro-macos` v1.2.0 `osk` + `TouchKeyboard` (including all 5 v1.2.0 fixes: `2a04516c`, `dccd6d54`, `8be2e6ef`, `fc905af0`, `1f36e069`) and adapted for OnePlus Pad 3 Pro (`OPD2513` / `iceland`, `arm64e-apple-macos27.0`, 4 KiB pages, ad-hoc signed with `rcodesign`).

> **Verification Status**: `hardware_tested: false` — host ASan+UBSan logic/layout tests, `arm64e` cross-compilation, 4 KiB ad-hoc signing, entitlement checks, and `llvm-otool -L` import checks all passed offline in WSL2. Ready for Codex to stage after desktop bring-up.

## Components & Verified Artifacts

Built via:
```bash
bash /mnt/d/myprojects/3pro/ag-work/osk/build_osk_wsl.sh
```

Staged install root in WSL2: `~/unixnu-opd2513/ag-work/osk/install/`

| Installed Target Path | Bundle / Binary ID | Size | 4K Pages | SHA-256 | CDHash (40-hex for `owner-trust.bundle`) | Entitlements |
|---|---|---:|---:|---|---|---|
| `/usr/local/libexec/iceland-osk` | `org.unixnu.iceland.osk` | 76,960 B | 18 | `bb6956347b95e3397b2ff0a3a012e21c851d799b2b11154b0a5f923b02ef7383` | `1de53c8af36d0b8b07b90fc6dd95d1cb72ad178e` | `com.apple.private.accessibility.visuals` |
| `/System/Library/TextInput/IcelandTouchKeyboard.app` (+ `/Library/Input Methods/IcelandTouchKeyboard.app` symlink) | `org.unixnu.iceland.inputmethod.touchkeyboard` | 102,048 B | 24 | `0e71472d577e1020676a34ea79010c48201e9ca2bc0d71e0ec4780613233fd9a` | `ea5a1cc162e5e1f3c6dbaccc0924210dba3fd3d5` | `com.apple.developer.hid.virtual.device`, `com.apple.private.SkyLight.accessibility.ui`, `com.apple.private.tcc.allow` |
| `/Library/LaunchAgents/org.unixnu.iceland.osk.plist` | LaunchAgent (`Aqua` + `LoginWindow`) | — | — | — | — | — |
| `/Library/LaunchAgents/org.unixnu.iceland.touchkeyboard.plist` | LaunchAgent (`Aqua`) | — | — | — | — | — |

## Key OPD2513 Adaptations

1. **Unified Cover Service Watch (Aligned with `iceland-cover`)**: Watches `IcelandPogoKeyboard`, `IcelandPogoCover`, `iceland-keyboard`, `ErhaiKeyboard`, and `sm8750-keyboard` (`iceland-keyboard-in-use` / `erhai-keyboard-in-use`). Unknown cover state is NEVER treated as an attached keyboard. When no cover service is published yet (initial OPD2513 desktop bring-up), initial settle grace shortens from 5 s to 2 s and external USB/BT keyboards still auto-suppress the OSK cleanly.
2. **HID Virtual Keyboard + Split/Dock Modes**: `IcelandTouchKeyboard.app` creates a 13-byte standard HID keyboard (`IOHIDUserDeviceCreateWithProperties`) with `Product="IcelandTouchKeyboard"`, `SerialNumber=<uid>` so `iceland-osk` ignores its own virtual HID device while still detecting physical USB/Bluetooth keyboards.
3. **LoginWindow & Lock-Screen Fallback**: Automatically switches to macOS Accessibility Keyboard (`AssistiveControl`) on LoginWindow / locked screen, or via hardware screenshot key combo (Power + Volume Down).
4. **Offline Unit Tests (`g++ -std=c++20 -fsanitize=address,undefined -Wall -Wextra -Werror`)**:
   - `tests/osk_policy.cpp`: exhaustively checks all 256 policy input combinations, 36 state-switch transitions, and HID keyboard classification edge cases.
   - `tests/touch_keys.cpp`: validates full & split-thumb key geometry, 13-byte HID report descriptor, key-repeat/modifier state machine.

## Optional Kernel Hook Spec for Codex (Pogo Keyboard Auto-Suppression)

When OPD2513 Pogo keyboard driver bring-up lands in `UniXNU-iceland`, publishing a single boolean IORegistry property enables instant OSK hide/show without touching userland:
- Service name: `IcelandPogoCover`
- Property key: `"iceland-keyboard-in-use"` (`kOSBooleanTrue` when docked in typing posture, `kOSBooleanFalse` when folded/detached)

## On-Device Smoke Commands (Post-Desktop)

```bash
/usr/local/libexec/iceland-osk --probe
/Library/Input\ Methods/IcelandTouchKeyboard.app/Contents/MacOS/IcelandTouchKeyboard --layout
```
