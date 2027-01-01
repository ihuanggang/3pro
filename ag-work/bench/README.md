# OPD2513 商业级性能、功耗与帧率验收套件（`ag-work/bench`）

面向 SM8850P（2P+6M 8 核）+ 120/144 Hz 屏幕 + UFS 4.1 的 JSON 基准与 QA 回归工具：
- `iceland-bench power [SEC]`：采样 `AppleSmartBattery` 电压/电流/实时瓦数、电池温度、`thermalState` 与低电量模式（用于验收亮屏 ~2 W 与低功耗优化收益）；
- `iceland-bench cpu [THREADS] [SEC]`：屏障对齐单核/8 核吞吐测试及前后温升记录；
- `iceland-bench vsync [SEC]`：实测内屏 `CVDisplayLink` 帧间隔 `p50/p95/p99` 与掉帧率（`> 2 × period`）；
- `iceland-bench storage [MB] [PATH]`：`F_NOCACHE + F_FULLFSYNC` 顺序读写带宽；
- `iceland-bench all`：一键跑完功耗、1 核/8 核 CPU 与 VSync 回归。

- **复现构建**：`bash /mnt/d/myprojects/3pro/ag-work/bench/build_bench_wsl.sh`
- **已签名产物**：`/usr/local/bin/iceland-bench`（59,312 B，13×4K 页，CDHash `1b89340a16e0a79589cdd189dd570ded5c36cb1a`）
