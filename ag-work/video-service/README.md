# OPD2513 SM8850P Iris VPU 4.0 VideoToolbox 沙盒硬解插件与探针（`ag-work/video-service`）

解决 macOS 27.3（`26C5035r`）下 `VTDecoderXPCService` 跳过进程内 `vt_paravirt` 硬解器、导致 **Safari / WebKit / Chrome / QuickTime / Bilibili / Apple TV 等所有沙盒应用无法调用 SM8850P Iris VPU 4.0 硬件解码** 的核心缺口。

> **ABI 精确对齐**：已直接核对 `UniXNU-iceland/package/video/build_video.py` 所编译的 `UniXNU-sheng/drivers/QcomIris/kernel/VtHost.cpp`（L2789–2803、L3078），精确匹配内核注册的 4 个解码器 ID：
> - `avc1` → `paravirtualized:com.unixnu.videodecoder.iris.avc`（H.264 8K L6.2）
> - `hvc1` / `hev1` → `paravirtualized:com.unixnu.videodecoder.iris.hevc`（HEVC Main/Main10 8K L6.2）
> - `vp09` → `paravirtualized:com.unixnu.videodecoder.iris.vp9`（VP9 8/10-bit 4K L5.2）
> - `av01` → `paravirtualized:com.unixnu.videodecoder.iris.av1`（AV1 Main 10-bit 8K L6.1）
>
> 插件 `VTRating = 300`（低于内核 `400`），因此非沙盒进程继续走零开销进程内解码，沙盒应用自动经 `VTDecoderXPCService` 透明路由到 Iris VPU 4.0；且补齐了完整 `VTDecoderCapabilities`（`VTSupportedProfiles` + `VTPerProfileSupport`），让浏览器 `MediaCapabilities` API 正确识别 4K/8K 硬解能力。

## 已验证产物（WSL2 `~/unixnu-opd2513/ag-work/video-service/install/`）

复现构建：
```bash
bash /mnt/d/myprojects/3pro/ag-work/video-service/build_video_service_wsl.sh
```

| 目标路径 | Identifier | 大小 | 4K 页 | SHA-256 | CDHash (40-hex) |
|---|---|---:|---:|---|---|
| `/System/Library/Video/Plug-Ins/IcelandVideoService.bundle` | `org.unixnu.iceland.videoservice` | 39,936 B | 9 | `2d1d12f5f062db178b4d1742cbda25a5f80c448feef104724d3dc484cf10f463` | `89dc154e59b26ac52fe97cfef0316078f0ea389f` |
| `/usr/local/bin/iceland-video-probe` | `org.unixnu.iceland.video-probe` | 58,352 B | 13 | `fadb1237333d7184083b4c30a980957916cb1a30b3430d70ce650d81c52380e1` | `9dad1bc38789b3b075a621eaea59642843667da1` |

## 真机验收命令（首启桌面后）

```bash
iceland-video-probe --decode-test
```
