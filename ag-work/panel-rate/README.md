# OPD2513 60–144 Hz Refresh Rate Policy Agent (`ag-work/panel-rate`)

对接 `NativeLegacyDisplay.cpp` 发布的 4 档系统刷新率（144 / 120 / 90 / 60 Hz）以及内核静止降刷：
- 首次见到某组显示器 UUID 组合时，将默认刷新率设为 **120 Hz**（避免 macOS 默认锁死在耗电的 144 Hz）；
- 用户在“系统设置 → 显示器”手动修改后永久记住并尊重用户选择；
- 手写笔使用时（`IcelandPenInUse` / `ErhaiPenInUse`）临时限制 `<= 120 Hz`（若已在 60/90 Hz 则不抬升）；
- 系统开启低电量模式（Low Power Mode）时自动临时限制 `<= 60 Hz`，退出后恢复；
- 可选 `--adaptive` 模式支持 HID 静止 8 秒自动降 60 Hz、触摸/键鼠输入瞬间恢复。

- **复现构建**：`bash /mnt/d/myprojects/3pro/ag-work/panel-rate/build_panel_rate_wsl.sh`
- **已签名产物**：`/usr/local/libexec/iceland-panel-rate`（61,712 B，14×4K 页，CDHash `5ef02bbc8130bd5665d209237d9198c678be7389`）+ `org.unixnu.iceland.panel-rate.plist`
- **已吸收 Codex `ag-intake/panel.patch`**：低电量 + 手写笔并发时以 60 Hz 为准；30 Hz / 未知档位透传给内核不覆盖；模式匹配同时校验逻辑高度 `CGDisplayModeGetHeight`；288 组合矩阵单测全绿。
- **诊断命令**：`iceland-panel-rate --probe`
