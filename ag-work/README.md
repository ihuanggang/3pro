# Antigravity -> Codex 隔离交付包（`ag-work` v8）

本目录汇总 Antigravity 按照双 Agent 分工独立完成的商业级全栈子模块、v1.2.0 Phase A/B/C 上游特性引入与独立审计成果，严格隔离在 `D:/myprojects/3pro/ag-work/` 与 WSL2 `~/unixnu-opd2513/ag-work/` 内，**未触碰 Codex 主线的任何源码、内核镜像或构建目录**。

> **状态声明**：所有成果已完成离线构建、**30 套宿主测试（29 套 C++20 `ASan+UBSan` + 1 套 Python）**、**4 份主线只读 `git apply --check` 零冲突补丁验证**、**22 份 `arm64e` 4 KiB 页 ad-hoc 签名 / CDHash / 权限 / `DELIVERY.json` v8 全量核验**，以及**面向本机 macOS 27.3（`26C5035r`）真实 `dyld_shared_cache_arm64e` 的静态导入/导出与 TurnipMetal 1.2.0 Metal SPI 契约全量零缺失核验**（`hardware_tested: false`）。

## 一键全量复验（WSL2）

```bash
bash /mnt/d/myprojects/3pro/ag-work/verify_all_wsl.sh
```

## v8 重大新增内容（三大工程支柱：TurnipMetal 双栈门控 + Phase B 稳定性/内存翻倍 + Phase C Gunyah 虚拟化）

### 1. 支柱一：TurnipMetal 1.2.0 内核门控与 Adreno 840 UBWC 6.0 策略（`turnipmetal/`）
- **`0003-iceland-gpu-backend-turnip-gate.patch`**（只读 `git apply --check` 通过 `UniXNU-iceland`）：在 `IcelandGpuPower.cpp` 中以 `#ifdef ICELAND_TURNIP_METAL` + 启动参数 `gpu-backend=turnip` 门控接入 `IcelandTurnipBridge`，默认零改动保留 `NativeAdrenoMetal`，且若 `iceland_turnip_start()` 失败自动回退 `NativeAdrenoMetal`。
- **`0004-native-adreno-accelerator-turnip-dispatch.patch`**（只读 `git apply --check` 通过 `UniXNU`）：在 `AGXAccelerator::newUserClient` 中按运行时 `iceland_turnip_active()` 无缝分流至 `TurnipMetal`。
- **`IcelandA840SurfacePolicy.h` + `test_a840_surface_policy.cpp`**：统一 OPD2513 DPU13 直扫 UBWC 6.0 实测常量（`3392×2400` `pixelPitch=13568`、`flagPitch=256`、`metaBytes=0x26000`、`totalBytes=32,718,848` ≤ 32 MiB）与 TurnipMetal 1.2.0 线性/UBWC 6.0、10-bit（`XR10`/`&BGA`）、EDR（`w40a`）、NV12 表面裁决策略。

### 2. 支柱二：Phase B1（39-bit 低端 VA 压缩内存翻倍）+ Phase B2（16 项商业稳定性加固）（`phase-b/`）
- **`phase-b/va-double-compressor/`**：移植 `e670c272`（`ARM64_LINK_ADDR=0xffffffe007004000`），将内核收集与 physmap 移至 `LOW_GLOBAL_BASE_ADDRESS` 以下的闲置 64 GiB 区域，12 GB OPD2513 保留完整 48 GiB 内核堆，压缩内存上限提升至 **~257,000+ 段（~16.4 GiB 压缩态）**（较旧布局提升 +50% 以上）。含独立头文件 `iceland_arm_vm_layout.h`、XNU 12377 参考补丁及 8/12/16/24 GB 矩阵 `ASan+UBSan` 验证。
- **`phase-b/system-hardening/`**：独立零堆内存头文件 + 16/16 全量 `ASan+UBSan` 回归测试：
  - `IcelandSleepHardening.h`（5 项深睡修复：`0ce6e8e9` 空 USB-C 口防误唤醒、`22037e08` 键盘盖电量上报防误唤醒、`294ca6c0` 连续入睡看门狗喂狗、`b6ccceb6` 长按电源键期间 IPCC 门铃 EOI 与时钟超时、`664600c3` 系统深睡无条件三阶段显示断电与逆序回滚）
  - `IcelandInputStoragePolicy.h`（6 项输入/存储/显示修复：`cd0f0109` 物理按键独立 32 ms 去抖、`f505b9c7` 松键停升频仅留修饰键、`703cf3ef` UFS 仅由超大核提交时升超大核、`f2091122` UFS 单复位恢复屏障、`346c7e3f` 切刷新率帧保活防黑条撕裂、`2dda2577` 面板真实刷新率回报）
  - `IcelandNetKeystorePolicy.h`（5 项 Wi-Fi/蓝牙/钥匙串修复：`3b176168` Wi-Fi 逐线程扫描游标防 `-3902`、`84dc5c51` 超时定向扫描不误计空结果、`cbb71e97` 热点改开放清旧 RSN IE、`9eb8d9f9` 蓝牙随机地址以控制器应答为准、`a040eef8` 无密码账户解锁设备钥匙包触发 `first_unlock` + 盐值缓存唤醒零 PBKDF2 拒空）

### 3. 支柱三：Phase C — SM8850P Gunyah 1.0 虚拟化与原生 Linux VM / Docker 底座（`virt/`）
- 基于 OPD2513 实机 `inputs/live.dts`（L44166–44186：`qcom,vmid=0x03`、`qcom,free-irq-start=0x3c0`、RM SPI 960/961 → INTID 992/993、240 B 消息队列深度 8）构建 `IcelandGunyahAbi.h` + `IcelandGunyahVmPolicy.h` + `test_gunyah_virt.cpp`。
- **`0001-darwinboot-gunyah-rm-fdt-to-adt.patch`**（只读 `git apply --check` 通过 `UniXNU`）：DarwinBoot 将固件 FDT `/hypervisor/<gunyah-resource-manager>` 40 字节句柄与 SPI 中断转发至 ADT `/chosen/gunyah-resource-manager`。
- **`0002-xnu-12377-cpm-contiguous-memory-entry.patch`**（`5c56a774`）+ **`0003-xnu-12377-sched-runnable-cpu.patch`**（`717971ba`）：XNU 12377 连续大页命名内存条目 + 可运行线程核检查。
- **新增第 22 份 `arm64e` 产物 `iceland-virt-probe`**（`/usr/local/bin/iceland-virt-probe`，`org.unixnu.iceland.virt-probe`）：实时探查 `/chosen/gunyah-resource-manager`、Gunyah IORegistry 驱动及 12 GB 安全虚拟机内存预算（支持 `--json`）。

## 22 项 `arm64e` 产物 CDHash 速查（`owner-trust.bundle` 登记用）

| 组件 | Identifier | 4K 页 | CDHash (40-hex) | 安装目标路径 |
|---|---|---:|---|---|
| TurnipMetal 1.2.0 驱动 | `org.erhai.TurnipMetal` | 1,198 | `1601b4d02425061044ade849d3a0e3ae7398a7dd` | `/System/Library/Extensions/TurnipMetal.bundle` |
| TurnipMetal 1.2.0 编译器 | `libAdrenoCompiler` | 2,759 | `7b4a0f44ac7299ba680137e4b67b66ef1dfa36a2` | `.../TurnipMetal.bundle/Contents/Resources/libAdrenoCompiler.dylib` |
| 启动确认守护进程 | `org.unixnu.iceland.boot-confirm` | 9 | `8d42fc106c29fbb301495cde04697859dec5b055` | `/usr/local/libexec/iceland-boot-confirm` |
| Darwin 26 / VM16K ABI 核验 | `org.unixnu.iceland.abi-probe` | 9 | `0a2f0318011d4d1903981877b0a7c93625e3e866` | `/usr/local/bin/iceland-abi-probe` |
| 12 子系统商业验收 Doctor | `org.unixnu.iceland.doctor` | 13 | `db3d810685e0aa45d350ef957342e4559d6b0c2d` | `/usr/local/bin/iceland-doctor` |
| Gunyah 虚拟化就绪探针 (NEW) | `org.unixnu.iceland.virt-probe` | 13 | `f1b14e8d61d4cd2816c7de3139825c764e978aa4` | `/usr/local/bin/iceland-virt-probe` |
| 热压力映射守护进程 (v7) | `org.unixnu.iceland.thermald` | 13 | `10312b38fbd95e216a13d6b0dc1b59c88a6bd61a` | `/usr/local/libexec/iceland-thermald` |
| 刷新率策略代理 | `org.unixnu.iceland.panel-rate` | 14 | `5ef02bbc8130bd5665d209237d9198c678be7389` | `/usr/local/libexec/iceland-panel-rate` |
| 事件驱动旋屏代理 | `org.unixnu.iceland.rotated` | 18 | `7ea3a289b4a1e5c6a067acda489fc9790050ed67` | `/usr/local/libexec/iceland-rotated` |
| Metal A/B 验收工具 | `org.unixnu.iceland.metal-probe` | 17 | `77233af96ebfebfd7dbcb61ec9abb9e3f00d4b85` | `/usr/local/bin/iceland-metal-probe` |
| VideoToolbox 沙盒硬解插件 | `org.unixnu.iceland.videoservice` | 9 | `89dc154e59b26ac52fe97cfef0316078f0ea389f` | `/System/Library/Video/Plug-Ins/IcelandVideoService.bundle` |
| Iris 视频硬解探针 | `org.unixnu.iceland.video-probe` | 13 | `9dad1bc38789b3b075a621eaea59642843667da1` | `/usr/local/bin/iceland-video-probe` |
| 蓝牙 LE/Classic/A2DP 探针 | `org.unixnu.iceland.bt-probe` | 17 | `51601812bfc91f4ddf39f5e18b936ffb2fcaa253` | `/usr/local/bin/iceland-bt-probe` |
| Wi-Fi 2.4/5/6 GHz 探针 | `org.unixnu.iceland.wifi-probe` | 13 | `e9da8e3342f882152f62cc5101b13aca95f04bc9` | `/usr/local/bin/iceland-wifi-probe` |
| 系统功耗/CPU/帧率基准 | `org.unixnu.iceland.bench` | 13 | `1b89340a16e0a79589cdd189dd570ded5c36cb1a` | `/usr/local/bin/iceland-bench` |
| 紧急 macOS USB 救援终端 | `org.unixnu.iceland.usb-shell` | 9 | `87ca479e192dd4b55b111a96074dea98f1da2932` | `/usr/local/libexec/iceland-usb-shell` |
| 主动手写笔伴侣应用 | `org.unixnu.iceland.pen` | 18 | `7b1f3244e6a4e786e3d3d4e63927c88ffc2b1f9a` | `/Applications/IcelandPen.app` |
| 手写笔诊断控制 CLI | `org.unixnu.iceland.pen.cli` | 9 | `7272ee3a61792863ef8a6882def23f3b11d47c7a` | `/usr/local/bin/iceland-pen` |
| 屏幕键盘守护进程 (v1.2.0) | `org.unixnu.iceland.osk` | 18 | `1de53c8af36d0b8b07b90fc6dd95d1cb72ad178e` | `/usr/local/libexec/iceland-osk` |
| 触控键盘输入法 (v1.2.0) | `org.unixnu.iceland.inputmethod.touchkeyboard` | 24 | `ea5a1cc162e5e1f3c6dbaccc0924210dba3fd3d5` | `/System/Library/TextInput/IcelandTouchKeyboard.app`（+ `/Library/Input Methods/` 软链） |
| CoreMediaIO 摄像头 (v1.2.0) | `org.unixnu.iceland.camera.extension` | 18 | `94d7b2c1b00c87f3d9a15f447b2cec85c11a81a7` | `/usr/local/libexec/IcelandCameraExtension.systemextension` |
| 键盘盖 BLE/电量代理 (v1.2.0) | `org.unixnu.iceland.cover` | 14 | `e3913cf831f8ac012feb6994bd1f5e8463262679` | `/usr/local/libexec/iceland-cover` |

## 独立审计报告（`reviews/`）
- [审查 #1（PAC & Aruona）](reviews/2026-12-31-codex-pac-and-aruona-turnipmetal.md)
- [审查 #2（`IcelandBootBSwitch` 256 GB/A 槽高危缺陷 & `ram-usb` 复核）](reviews/2026-12-31-bootb-256g-and-ram-usb-audit.md)
- [审查 #3（SM8850P CPU/GPU 调度、LLCC 与 ARM64 热路径审计）](reviews/2026-12-31-cpu-gpu-sched-and-llcc-audit.md)
- [审查 #4（Codex 真机发布前独立审计）](reviews/2026-12-31-codex-prerelease-audit.md)
- [审查 #5（2 Pro v1.2.0 升级审计与 OPD2513 分阶段引入方案）](reviews/2026-12-31-2pro-v120-audit-and-adoption-plan.md)
- [审查 #6（NativeMetal vs TurnipMetal 架构上限、扩展性与可靠性深度审计）](reviews/2026-12-31-nativemetal-vs-turnipmetal-audit.md)
