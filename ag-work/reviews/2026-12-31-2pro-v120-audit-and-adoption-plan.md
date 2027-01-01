# `onepluspad-2pro-macos` v1.2.0 全面审计与 OnePlus Pad 3 Pro (OPD2513) 引入执行方案

- **审计时间**：2026-12-31 15:30 (+08:00)
- **审计基准**：`yzddmr6/onepluspad-2pro-macos` `v1.1.0` (`7e6ee04`) → `v1.2.0` (`f54fbf6c`，共 182 个提交、300 个变更文件) + `yzddmr6/TurnipMetal` `v1.2.0` (`13d1782c909ceb9c2be45ab45d6e3fd8f5826193`)
- **对照基线**：OnePlus Pad 3 Pro（`OPD2513` / SM8850P / Adreno 840 `0x44050a31` / 12 GB RAM / 256 GB UFS 4.1 / macOS 27.3 `26C5035r` 4 KiB 页 / 单 macOS 路线），涵盖 `UniXNU-iceland`、`UniXNU`、`inputs/live.dts`、`ag-work` v6

---

## 1. 总结论：v1.2.0 含金量极高，**约 75% 的核心功能可引入 3 Pro**

182 个提交中，除去约 25% 属于 2 Pro 多机型适配（如第二台 OLED 手机 `PJZ110` 的命令模式面板/屏下光感/I2S 功放）及 Android/Ubuntu 多启动安装器调整之外，**其余核心能力几乎全部命中 3 Pro（12 GB 内存、单 macOS、高刷大屏、SM8850P）的关键痛点**。

最关键的三项硬件/架构实证核对结果：
1. **Docker & Linux 虚拟机（Gunyah + `krunkit`）100% 可行**：实测核对本机真机导出的 `inputs/live.dts` 第 44166–44186 行，**OPD2513（SM8850P）完整暴露了与 2 Pro 同构的 `qcom,gunyah-hypervisor-1.0` 与 `gunyah-resource-manager` 节点**（全双工 240 B / 深度 8 消息队列，`free-irq-start = 0x3c0`）。
2. **压缩内存翻倍（支持 14 GB 大程序）对 12 GB 的 3 Pro 收益比 16 GB 机型更大**：3 Pro 同样采用 4 KiB 页 + 39-bit 内核 VA（`T1SZ_BOOT = 25`）且当前链接在 `0xfffffff007004000`，将内核下移到未使用的底层 64 GiB 窗口（`0xffffffe007004000`）后，压缩器上限直接从 ~13.6 万段（~9 GB）翻倍至 ~25.5 万段（~17.3 GB）。
3. **大量用户态/策略升级（TurnipMetal 1.2.0、OSK 5 大修复、键盘盖修复、IOKit 旋转、弱充防重启、NEON 相机降噪、色域覆盖、newsyslog）可在 `ag-work/` 立刻独立实施**，完全不阻塞 Codex 当前的真机首装主线。

---

## 2. v1.2.0 全功能逐项审计矩阵

### A 类：立即可由 Antigravity 在 `ag-work/` 独立落地（零影响 Codex 首装）

| 模块 | 2 Pro v1.2.0 提交 | 3 Pro 现状 | 引入收益 | 实施难度 |
|---|---|---|---|---|
| **TurnipMetal 1.2.0** | `31ae8690` → `13d1782c` | `ag-work/turnipmetal` 已在 WSL2 跑通 v1.1.0（仅 6 处小补丁） | 矩阵乘显著提速（MLX/llama.cpp）；停顿 3.2 s 后清屏 20.2→6.8 ms；2K 临时贴图 2.55→0.31 ms；驻留集增量更新去卡顿 | **低**（刷新 2 个 patch + 重编签名） |
| **屏幕键盘 5 大修复** | `2a04516c` / `1f36e069` / `dccd6d54` / `8be2e6ef` / `fc905af0` | `ag-work/osk` 移植自 2 Pro v1.1.0，存在同样的全部 5 个坑 | 彻底解决：① 改键软件隐藏 OSK ② 附近连键盘时锁屏无法打字解锁 ③ 启动台/空白处乱弹 OSK ④ 密码自动填充弹窗抢焦点 ⑤ Notes/Safari 等沙盒应用弹不出 OSK | **低-中**（已有完整单测与交叉编译链） |
| **键盘盖电量与去重修复** | `e54a3d16` | `ag-work/cover` 移植自 v1.1.0，把充电态误当 1、会显示 0% 假电池、改名后 BT 重复显示 | 正确识别充电态 `3`/满电 `2`、无电池 0% 隐藏、按 VID/PID 去重 | **极低** |
| **弱电源防反复重启 + PPS 关机看门狗** | `6bf26fb2` / `473cade0` | `ag-work/charge-guard` 未覆盖“弱充放电时误触发断充重试”与关机前等待 5 s PPS 看门狗 | 接电脑 USB/扩展坞不再每 1–16 分钟反复断充重启；关机断泵更安全 | **极低** |
| **事件驱动自动旋转 (`iceland-rotated`)** | `87000cd7` | `ag-work/power-sensors` 仅有策略头，尚缺独立旋转守护进程 | 消除 250 ms 轮询与光感抖动唤醒 WindowServer，待机功耗更低 | **低** |
| **相机 NEON 420v 降噪 + 偶行 AE 对齐** | `b75c6fc6` / `074103e1` / `e12c6b4e` | `ag-work/camera` 已有 420v ISP 管线，仅标量处理 | arm64 NEON 8 块并行降噪（与标量逐 bit 一致），大幅降低视频会议 CPU 占用；预留后摄偶行 AE 修复 | **低-中** |
| **视频编码器关键帧间隔修复** | `2500f514` | `ag-work/video-service` 仅覆盖解码器插件，可在策略头补齐编码关键帧约束 | 同时设置 `MaxKeyFrameInterval` 与 `Duration` 时取更严值 | **极低** |
| **面板色域校准 Override + `newsyslog`** | `968b609d` / `1fda77d0` | `board.toml` 仍声明 `sRGB`，`NativeLegacyDisplay` 无色域覆盖；`/var/log` 无自动轮转 | 避免 Safari SDR 视频过饱和（待首启读实测/面板色域坐标）；守护进程日志限 100 KB 不撑爆 Data 卷 | **极低** |

### B 类：需在 Codex 完成首次真机进桌面后，合入内核 / 引导的 P1 高价值升级

| 模块 | 2 Pro v1.2.0 提交 | 3 Pro 适配要点 | 引入收益 | 实施难度 |
|---|---|---|---|---|
| **内核移至 39-bit VA 底端（压缩内存 2×）** | `e670c272` | 将 `ARM64_PLKSEG_ADDR` / `ARM64_LINK_ADDR` 下移至 `0xffffffe004004000` / `0xffffffe007004000` 并同步 `DarwinBoot` 与 `iceland-4k-39bit-va.patch` | **12 GB 机型可稳定运行 14 GB 大程序/大模型/Docker 而不提前 OOM** | **中**（需同步内核+引导，必须放首启后） |
| **深度睡眠 5 大稳定性修复** | `0ce6e8e9` / `22037e08` / `294ca6c0` / `b6ccceb6` / `664600c3` | 合入 `IcelandSleep.cpp` / `IcelandButtonsProbe.cpp` / `IcelandPogoKeyboard.cpp` / `IcelandDpuDirect.cpp` | 解决空 USB-C 10 s 自唤醒、键盘盖充电唤醒、连续休眠看门狗 32 s 重启、按住电源键门铃中断卡死、CX 掉电统一关屏 | **中**（需在 `platform-sleep=1` 实机验收） |
| **实体按键独立防抖 + 抬键不升频 + UFS 存储调频/复位** | `cd0f0109` / `f505b9c7` / `703cf3ef` / `f2091122` | 合入 `IcelandButtonsProbe.cpp` / `IcelandPogoKeyboard.cpp` / `IcelandCpuFreqProbe.cpp` / `IcelandSourceStorage.cpp` | 截图组合键防抖更稳；打字抬键不拉高频省电；后台 UFS 读写不唤醒 Prime 大核；休眠唤醒 UFS 恢复不双复位 | **低-中** |
| **显示模式切换防闪黑条 + 真实刷新率上报** | `346c7e3f` / `2dda2577` | 合入 `NativeLegacyDisplay.cpp` + `IcelandDpuDirect.cpp` | 切刷新率/连手写笔不再闪黑条；唤醒切刷新率失败时正确回退状态 | **低-中** |
| **单 macOS 关机充电画面** | `2bb8756f` | 复用 Codex 已跑通的独立 Linux RAM 内核 + ADSP 充电固件 + 启动菜单检测充电器唤醒 | **解决单 macOS 平板关机插充电器自动开机的核心体验痛点** | **中**（依赖 P1 持久启动菜单与 ESP） |
| **Wi-Fi 扫描/Supplicant/BT 低功耗与稳定修复** | `82d31ab1` / `cbb71e97` / `84dc5c51` / `3b176168` / `9eb8d9f9` / `77d16874` | 适配到 `UniXNU-iceland/package/wifi/` & `bluetooth/`（WCN7860 栈） | supplicant 从 1 Hz 轮询改为纯 `poll()` 省电；修复扫描超时与开放网络加密残留；BT 随机地址提交与去 5 s 日志刷屏 | **中** |
| **无密码账户 KeyStore 核验** | `a040eef8` | 核对 `UniXNU/drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp` 在空密码首次解锁时是否正确广播 `first_unlock`（确保 Music/小组件/Siri 不卡住） | 避免无密码账户音乐/小组件/Siri 失效 | **低**（实机确认后按需微调） |

### C 类：P1/P2 杀手级特性——原生 Docker & Linux 虚拟机（Gunyah + `krunkit`）

| 组件 | 2 Pro v1.2.0 提交 | 3 Pro 适配要点与核验结论 | 实施难度 |
|---|---|---|---|
| **1. 引导透传 Gunyah RM 队列** | `d291f86f` | 在 `uefi-iceland` / `DarwinBoot` 将运行时 FDT `/hypervisor/qcom,resource-manager-rpc` 的 `reg`/`interrupts` 拷入 ADT `/chosen`（已从 `inputs/live.dts` 实锤存在） | **低** |
| **2. XNU 2 枚微补丁** | `5c56a774` / `717971ba` | `cpm_allocate` 连续页命名内存项 + `sched` 检查可运行线程是否有核可用（适配 XNU 12377） | **低-中** |
| **3. `IcelandGunyah` 内核驱动** | `a54d7fa5` | 移植 `Sm8750Gunyah`（`GunyahRm` + `GunyahMachine` + UserClient），核对 SM8850P `free-irq-start = 0x3c0` 与 4 KiB 映射粒度 | **中-高** |
| **4. `libgunyah` + `libkrun` + `krunkit` + UEFI** | `fad5fa48` / `6f4e46cc` | 纯用户态 `arm64e` 交叉编译（Rust + C + EDK2），4 KiB ad-hoc 签名并签 `com.apple.security.hypervisor` 权限 | **中** |

> **关键前置**：强烈建议先合入 B1（压缩内存翻倍）再在 12 GB 3 Pro 上重度跑 Docker/Linux VM，否则虚拟机独占 2–4 GB 物理内存后 macOS 压缩段空间会偏紧。

### D 类：P2 旗舰级外设/影音抛光 & 明确不引入项

- **P2 后续按需引入**：
  - 外接显示器 2K/4K HiDPI 多档缩放（GPU 2D 引擎 `7f75ffbc` + `251a75e5` + `2a9037dc`）—— 依赖 DP Alt-Mode 与 TurnipMetal 1.2.0 实机跑通；
  - 全屏 10-bit `l10r`/`w30r` 色彩格式（`dd60138e`）与 DPU 局部渲染（`b308b130`）—— 依赖 SM8850P DPU13 pipe CSC/UCSC 寄存器核对；
  - 音频 DSP 扬声器保护（`2d23e591` + `49e3e312`）与 "Hey Siri" `/System/Library/Audio/Plug-Ins/HAL` 沙盒路径修复（`1f36e069` + `6524e998`）；
  - AWDL / AirDrop（`4f6968ee` / `646e9966` / `6e5f9190` / `e7a63f0d`）—— 需等 3 Pro WCN7860 驱动实现 `awdl0` 后直接带入这些修复。
- **明确不引入（2 Pro 专属，不适用于 OPD2513）**：
  - 第二台 OLED 手机（`PJZ110`）相关提交（命令模式 OLED 重建、屏下光感、无独立电量计、AW88261/AW88461 I2S 功放、充电芯片固件直管 SUPERVOOC）；
  - Android + Ubuntu + macOS 多启动重装保护脚本（3 Pro 为单 macOS 路线，由 Codex 独立 RAM 安装器负责，但可借鉴 `9c654e60` 的 `dirsync` 原子写 ESP 与 `b626e614` 过滤手写笔电量）。

---

## 3. 分阶段可执行引入方案（建议执行路线）

为确保与 Codex 当前的“真机首装进桌面”零冲突、双线并行提速，建议分 4 个阶段推进：

### Phase A：Antigravity 立即独立执行（`ag-work` v7，不碰 Codex 任何目录）
1. **升级 `ag-work/turnipmetal` 至 TurnipMetal 1.2.0 (`13d1782c`)**：刷新 Adreno 840 补丁与 VM16K 补丁，WSL2 全量交叉重编 `TurnipMetal.bundle` + `libAdrenoCompiler.dylib`，通过 4K 签名、导入、系统缓存与宿主单测。
2. **升级 `ag-work/osk`（合入 v1.2.0 全部 5 项修复）**：虚拟无 transport 键盘忽略、锁屏触摸保底唤起（含 5 s 回退）、HID 坐标 + Accessibility 精准输入框命中、密码弹窗不抢焦点、沙盒可读 `/System/Library/Input Methods` 安装布局，补齐宿主 ASan+UBSan 测试并重编签名。
3. **升级 `ag-work/cover`（合入 `e54a3d16`）**：修复充电状态 `3`、0% 无电池不误报、BT VID/PID 去重，更新单测并重编签名。
4. **升级 `ag-work/charge-guard`（合入 `6bf26fb2` + `473cade0`）**：新增弱电源放电态防断充循环保护 + 关机前 5 s PPS 看门狗等待状态机及单测。
5. **补齐体验与日志微组件**：
   - 在 `ag-work/power-sensors` 实现纯 IOKit 事件驱动的 `iceland-rotated` 守护进程（`87000cd7`）；
   - 在 `ag-work/camera` 增加 arm64 NEON 420v 降噪（含与标量逐 bit 一致性单测，`b75c6fc6`）与偶行 AE 约束（`e12c6b4e`）；
   - 在 `ag-work/video-service` 补齐 `maxKeyFrameDurationMs` 较严值约束（`2500f514`）；
   - 新增 `DisplayProductID` 面板色域 override 生成工具（`968b609d`）与 `/etc/newsyslog.d/iceland.conf`（`1fda77d0`）。
6. **一并修复 Codex 在 `sched-review` & `ag-v6` 中指出的 4 处 `ag-work` v6 真实缺陷**：
   - 修正 `IcelandSm8850Llcc.h` Canoe v6 寄存器偏移为 `0x64000`/`0x6400c`、严禁混合态广播、保存原始寄存器值再回滚、仅默认只读诊断；
   - `IcelandCpuPeltGovernor.h` 改为簇级单写者提交模型（热限抢先、过期丢弃、空闲补算）；
   - `ThermalPolicy.h` + `iceland-thermald.m` 分离滞回状态与送达状态、失败限速重试、传感器失联/兜底值拒发正常态；
   - `IcelandA840DcvsGovernor.h` 增加倒序/重叠/跨频帧过滤与睡醒清历史。
7. **全量验证**：运行 `verify_all_wsl.sh`，全部 C++20 `ASan+UBSan` 单测、全部 `arm64e` 4K 签名、全部 `26C5035r` 共享缓存导入 100% 通过后产出 **`DELIVERY.json` v7** 交付给 Codex。

### Phase B：Codex 首次真机进桌面后，P1 内核与系统底座合入
- 优先顺序：① 内核 VA 下移（压缩内存 2×）→ ② 显示模式切换防黑条 & 刷新率上报 → ③ Wi-Fi/BT 稳定与低功耗修复 → ④ 深度睡眠 5 大修复 + 按键独立防抖/抬键不升频 + UFS 调频/单次复位 → ⑤ 单 macOS 关机充电画面。

### Phase C：Docker & Linux 虚拟机（Gunyah + `krunkit`）专项攻关
- 可在 Phase A 之后、由 Antigravity 在 `ag-work/virt/` 提前产出 `IcelandGunyah` 协议层、XNU 两枚补丁与 `libgunyah`/`krunkit` WSL2 交叉构建配方；待 Phase B 压缩内存翻倍稳定后由 Codex 接入内核并真机验证 `lima` / `docker`。

### Phase D：P2 旗舰抛光
- TurnipMetal 1.2.0 实机对比切换 → 外接显示器 2K/4K HiDPI + 全屏 10-bit + DPU 局部渲染 → 音频 DSP 扬声器保护 + "Hey Siri" → AWDL / AirDrop。
