# OPD2513 CoreMediaIO Camera Extension (`ag-work/camera`)

CoreMediaIO (`CMIOExtension`) userland camera driver bridging `UniXNU-iceland`'s existing `IcelandCamera` kernel service (`IcelandCameraABI == 1`, front `SC820CS` `1632x1224` MIPI RAW10 `BGGR10`) into standard macOS camera apps (FaceTime, Photo Booth, Zoom, Chrome/Safari).

> **Verification Status**: `hardware_tested: false` — host ASan+UBSan ISP unit tests, `arm64e` cross-compilation (`-Wall -Wextra -Werror`), 4 KiB ad-hoc signing, entitlement checks, and `llvm-otool -L` import checks all passed offline in WSL2. Ready for Codex to stage after desktop bring-up.

## Verified Artifact

Built via:
```bash
bash /mnt/d/myprojects/3pro/ag-work/camera/build_camera_wsl.sh
```

Staged install root in WSL2: `~/unixnu-opd2513/ag-work/camera/install/`

| Installed Target Path | Bundle ID | Size | 4K Pages | SHA-256 | CDHash (40-hex for `owner-trust.bundle`) | Entitlements |
|---|---|---:|---:|---|---|---|
| `/usr/local/libexec/IcelandCameraExtension.systemextension` | `org.unixnu.iceland.camera.extension` | 80,256 B | 18 | `82125a387fbae63b2989ea39443ae79533b7eb64a2ba5415dcc5a4f262f7508b` | `2bec12e7760a89d47e3ccff905cbe01c8aa2384d` | `com.apple.private.cmio.extension.configuration`, `com.apple.private.tcc.manager.check-by-audit-token` (`["kTCCServiceCamera"]`), `com.apple.systemstatus.publisher.domains` (`["media"]`) |
| `/Library/LaunchDaemons/org.unixnu.iceland.camera.extension.plist` | LaunchDaemon (`MachServices`) | — | — | — | — | — |

## Kernel ABI Contract (Verified Against `UniXNU-iceland/package/camera/IcelandCameraStream.h`)

- Matching IOService: `IcelandCamera` with `IcelandCameraABI == 1`
- External method selectors:
  - `0` = `start`
  - `1` = `stop`
  - `2` = `wait` (blocking wait for next captured frame slot + monotonic timestamp)
  - `3` = `info` (queries active buffer geometry/count)
  - `4` = `note` (returns frame slot back to kernel ring)
- Shared frame ring: `IOConnectMapMemory64(..., memoryType = 0, ...)` matching `CAM_BUF_BYTES = 0x300000`, `stride = 2048` (`1632x1224` MIPI RAW10 `BGGR10`)

## Software ISP (`IcelandCameraRaw10Isp.h`)

- Unpacks 5-byte MIPI RAW10 packed groups (4×10-bit pixels) directly into 2×2 Bayer quads -> `816x612` output (`420v` NV12 primary stream + `BGRA` fallback format) with zero heap allocations per frame.
- Includes black-level subtraction, 10-bit sRGB gamma LUT, and gray-world AWB with smooth EMA damping (validated under ASan+UBSan in `tests/test_camera_isp.cpp`).
- Rear `SC1320CS` dual-camera support can be added cleanly once `IcelandCamera` exposes a second sensor/device instance or `IcelandCameraABI >= 2` selector for camera index.
