# SM8850P (OPD2513) 功耗、深睡与传感器落地技术蓝图

基于本机 `inputs/live.dts`、`tmp/psci-topology.json` 以及 `onepluspad-2pro-macos` v1.1.0 参考架构整理，所有状态机均已编写独立头文件并通过 WSL2 ASan+UBSan 宿主测试。

## 1. CPU 空闲与系统深睡（`psci/sm8850p_psci_policy.h`）

本机 `live.dts`（第 323–363 行）实测 PSCI 状态表为：
- 单核保持 `ret`：`0x00000004`（bit 30 = 0，保持上下文不掉电，M 核最小驻留 `560 us`，P 核 `686 us`）
- 簇级停钟 `ret-pll-off`：`0x01000054`（最小驻留 `9144 us`）
- 系统级 APSS 掉电 `apps-pc`：`0x0200c354`（最小驻留 `10150 us`，需 `LowResetVectorBase` 唤醒和 PoC 刷缓存）
- **明确禁止**：共享 `ArmCpu` 沿用的 SM8550 单核掉电参数 `0x40000004`（不在本机状态表中）。

**分阶段真机启用顺序**（全部受 `armcpu-psci-idle` / `platform-sleep` 门控）：
1. **Stage 1（`kSm8850pIdleCoreRet`）**：先开启单核 `0x04` 保持态（无上下文丢失、不触及复位向量），验证 8 核空闲功耗下降且无卡顿。
2. **Stage 2（`kSm8850pIdleClusterPll`）**：验证整簇全空闲且无本地定时器时进入 `0x01000054`（需确认 SM8850P OSI 模式支持情况）。
3. **Stage 3（`kSm8850pIdleAppsPcSleep`）**：在 `IcelandButtonsProbe` 电源键 INTID 778 就绪、7 颗从核 `CPU_OFF`、TLMM 避开保留引脚（`{36,8}`、`{74,1}`、`{119,2}`、`{144,4}`）、SuperVOOC 电荷泵关闭、外设静默且 PoC 刷完 `cpu_data_ptr`/`CpuDataEntries`/`cpu_ttep`/`wake_abstime` 后，才允许进入 `0x0200c354`。

## 2. Adreno 840 空闲断电、DDR 带宽投票与 UFS AHIT（`gpu-idle/a840_slumber_policy.h`）

> **与现有 `UniXNU-iceland` 衔接说明**：`UniXNU-iceland/package/adreno840/IcelandGpuPower.cpp` 已实现 Adreno 840 HWCG（`a8xx_set_hwcg(true)`）与灭屏 `iceland_gpu_sleep()` DCVS 停泊，因此本模块不重复造轮子，直接补齐下一阶段的亮屏空闲 Slumber、系统级 5 客户端 DDR 聚合投票与 UFS AHIT 保护：

对照 2 Pro 的 `A830Idle.h` 与 `Sm8750Bandwidth.h`（亮屏空闲 ~2 W 的核心来源）：
- **GPU Slumber（4 秒空闲整颗断电）**：在提交队列完全排空、无显示提交且 GPU 未故障时进入 Slumber（折叠 CX/GX 投票、释放 GMU RSC），新提交到达时同步唤醒并记录唤醒微秒数。
- **全系统 DDR 带宽聚合投票**：Display / External / Storage 需求上升时 **0 ms 立即升档**；CPU0/CPU1 需求持续 **8 ms** 后升档；所有负载下降保持 **64 ms** 后再降档，避免抖动。
- **UFS 4.1 AHIT 空闲休眠**：在队列 v2 稳定且无 DMA 错误标记（`!dma_poisoned`）时写入 `AHIT = (3 << 10) | 150`（150 ms 空闲自动进 HIBERN8），出错时立即写 0 禁用。
- **静止降刷（120 ↔ 30 Hz）**：集成 Codex 已验证的 `dfps_wake_v4`（8 路 DISPCC 时钟分支 + 双 DSI 帧计数推进核验），并补上与显示电源管理共享的互斥锁以消除双路写入期间的供电竞态。

## 3. 环境光、原彩与四向自动旋屏（`sensors/IcelandSensorsBridge.h`）

对照本机 `live.dts`（第 12302–12556 行 `qcom,glink-channels = "IPCRTR"`）与 2 Pro `Sm8750Sensors`：
1. **内核 ADSP 通道扩展**：当前 `IcelandAudioProbe` 仅打开 `adsp_apps`；需在 `adsp=2` 下并行打开 `IPCRTR` 通道，接入 QRTR 服务 `400 (0x190)`（无需改动音频通路）。
2. **只读传感器包与 FastRPC（按需验证）**：若实机发现 `sensor_pd` 需 `fastrpcglink-apps-dsp` 反向文件服务，严格限定只读白名单，只提供本机 `/odm/etc/sensor/config/kaanapali_mtp_alsps_hw_stk36c01.json` 与本机校准文件，不接受任意路径或写入。
3. **单位与事件隔离**：
   - `ambient_light`（STK36C01）与 `rgb` 拆分为独立 SUID 订阅；拒绝 `UniXNU-sheng` 4-float 截断与跨事件覆盖准确度的问题，绝不把 `rgb` 通道 0 的色温（K）当作照度（lux）。
   - `IcelandSensorsBridge.h` 实现纯整数对数调光曲线（内核态零浮点寄存器访问）、15% 迟滞防闪烁、手动亮度优先权、双 `KTZ8869` 健康检查及唤醒后丢弃旧会话样本。
   - 加速度计以 10 Hz 驱动四向自动旋屏（平放死区 `|z|>820 mg`、主轴优势 `>=550 mg`、350 ms 消抖），并在 Pogo 键盘盖吸附时强制锁定正常横屏（与 2 Pro 一致）。

## 4. 事件驱动自动旋屏守护进程（`rotated/iceland-rotated.m`，v1.2.0 `87000cd7`）

- 移植 `onepluspad-2pro-macos` v1.2.0 `Sm8750Rotate` 并彻底消除 250 ms 轮询定时器：由 `IcelandSensors`/`Sm8750Sensors` 与 Pogo 键盘盖的 `kIOMessageServicePropertyChange`、`IODisplayWrangler` 的 `kIOMessageDeviceHasPoweredOn`（唤醒后 100 ms × 3 s 有界重试），以及 `kCGNotifyGUIConsoleSessionChanged` 驱动；
- 合入 `AutoRotatePolicy.h` `blocked` 状态位修复：`!can_apply`（锁屏/熄屏/切会话/仅观察模式）时 `iceland_par_deadline()` 归零，杜绝 1 ms 空转唤醒；
- 复现构建：`bash /mnt/d/myprojects/3pro/ag-work/power-sensors/rotated/build_rotated_wsl.sh`；
- 已签名产物：`/usr/local/libexec/iceland-rotated`（77,568 B，18×4K 页，CDHash `7ea3a289b4a1e5c6a067acda489fc9790050ed67`）+ `org.unixnu.iceland.rotated.plist`。
