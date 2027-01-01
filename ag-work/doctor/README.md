# OPD2513 一键商业级 12 子系统验收工具（`iceland-doctor`）

非破坏性、免提权的一键终端诊断 CLI（`/usr/local/bin/iceland-doctor`，支持 `--json`），覆盖 P0/P1/P2 共 12 项实机验收门禁：
- **P0（5 项）**：8 核 SM8850P SMP、12 GB + VM16K 页粒度、UFS 根卷、GPU `AGXAccelerator`（自动识别 `TurnipMetal` / `NativeAdrenoMetal`）、3392×2400 主屏刷新率；
- **P1（5 项）**：电池/温控/CPU-GPU 遥测、Wi-Fi `en0`、CoreAudio 默认输出、Iris VPU 4.0、触控/Pogo HID；
- **P2（2 项）**：WCN7860 蓝牙、CoreMediaIO 摄像头扩展。

返回码：`0` = P0+P1 全绿；`1` = 存在 P0 阻塞项；`2` = P0 全绿但存在 P1 降级项。
