# OPD2513 面板色度覆写与日志轮转配置 (`ag-work/display-profile`)

移植 `onepluspad-2pro-macos` v1.2.0 的两项系统级打磨（`968b609d` + `1fda77d0`）：

1. **面板 Display P3 色度 `DisplayProductID` 覆写生成器 (`generate_display_override.py`)**
   - 对应 `UniXNU-iceland/package/dp/NativeLegacyDisplay.cpp` 实际发布的内置面板身份：`DisplayVendorID = 0x55d8`（`"UNX"`）、`DisplayProductID = 0x1`（安装目标：`/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-55d8/DisplayProductID-1`）。
   - 同时写入 OPD2513 原生 7:5 比例的 5 档 HiDPI 缩放模式（`1908×1350` ~ `1060×750`）与 `Display{Red,Green,Blue,White}Point{X,Y}` 色度坐标，防止 macOS 27.3 ColorSync 退回 sRGB 导致 Safari SDR 视频过饱和。
   - **配合说明**：当前 `UniXNU-iceland/board.toml` 的 `artwork-display-gamut` 仍为 `"sRGB"` 且 `NativeLegacyDisplay.cpp` 写入 sRGB 原色；Codex 切到 Display P3 面板模式时直接传入 `--gamut p3`（默认），保留 sRGB 对比时可传入 `--gamut srgb`。
2. **`/etc/newsyslog.d/iceland.conf` (`iceland-newsyslog.conf`)**
   - 限制 `/var/log/iceland-*.log` 单文件上限 `100 KiB`、保留 `1` 份 gzip 归档，防止守护进程日志长期运行占满 Data 卷。

复现校验：
```bash
python3 /mnt/d/myprojects/3pro/ag-work/display-profile/tests/test_display_profile.py
```
