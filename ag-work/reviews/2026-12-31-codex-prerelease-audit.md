# OnePlus Pad 3 Pro (OPD2513) 发布前准备独立审计报告（Review #4）

- **审计时间**：2026-12-31 15:00 (+08:00)
- **审计方**：Antigravity（严格只读审查，零侵入 Codex 工作区与上游构建目录）
- **审计对象**：Codex 截至 14:59 的真机发布准备工作，涵盖：
  - `preparation/release-status.json`、`preparation/真机发布方案.md`
  - 真机测试证据 #22–#32（`payload-hardware.json`、`rejoin-hardware.json`、`observe-hardware.json`）
  - 首启候选镜像 `8ed3b9e0`（`preparation/experimental/iig-desktop/`、`integrated-v7/`、`typed-release/`、`ufs-identity-v6/`）
  - 双向 GPT 维护工具（`ram-layout/`、`layout-commit/`、`layout-io/`、`layout-wire/`、`layout-host/`、`layout-replay/`、`restore-planner/`）
  - 介质清零与首装写盘链路（`blank-check/`、`install-target/`、`install-session/`、`media-io/`、`media-clear/`、`media-session/`）
  - `UniXNU-iceland` 仓库工作树与 `ag-v6` / `sched-review` 独立复核结论

---

## 1. 总结论：工程质量极高，但当前明确为 **NO-GO（尚未到可动盘/首装阶段）**

| 维度 | 评级 | 结论 |
|---|---|---|
| 真机维护底座（Linux RAM 环境 + USB + UFS 读） | ⭐⭐⭐⭐⭐ 优秀 | #28–#32 全部真机通过，17.47 GB 全量 RAM 传输、断线重连、主动回 Fastboot、72 扇区核验均已实证 |
| 写盘安全工程设计（GPT + 介质清零 + 首装状态机） | ⭐⭐⭐⭐⭐ 极严密 | 固定单向镜像、无通用 shell/LBA 写口、双表校验、`O_DIRECT\|O_SYNC`+`fsync`+独立回读、零盲目重试 |
| 首启内核候选 `8ed3b9e0` 收敛度 | ⭐⭐⭐⭐☆ 良好 | 已统一 97 处 IIG PAC 回调、Wi-Fi v7 修复、16 项兼容布局 GUID 钉死与 `svooc=0` 安全参数；但与主仓源码存在叠层分叉 |
| 发布前完备度（此刻能否刷机） | ❌ **未就绪 (NO-GO)** | Codex 自身亦标注 `deployment_ready: false`；`media-clear`/`media-session` 正在收尾中，且存在 3 项 P0 阻断门禁 |
| 距离“2 Pro 商业级日用体验”的距离 | ⏳ 仍处于 P0 首启前夜 | macOS 桌面尚未在真机启动过一次；桌面验收、外设日用与性能/功耗/TurnipMetal 升级均在首启之后 |

---

## 2. Codex 做得极其出色的亮点（实事求是肯定）

1. **真机实测推进扎实且纪律极严（第 22–32 次临时启动）**：
   - `#22` (`d903579c`)：验证修复第 21 次 `IOService::_Dispatch` PAC 崩溃，实机推进到 `IOFindBSDRoot`。
   - `#28` (`b049fc75`)、`#29` (`5a19bdd1`)、`#30` (`6759f886`)、`#31` (`48c6f3c1`)、`#32` (`ea252d8b`)：构建出经 `fastboot boot` 临时引导的**独立 Linux RAM 维护系统**，并在真机实证了：
     - 完整 6 个 UFS LUN + 72 个 4 KiB 关键扇区（含 `boot_a`/`recovery_a` 抽样）摘要与本地原厂备份逐字节一致；
     - 全量 **17.47 GB（`17,472,425,984 B`，1,045 段）** 首装包写入平板 RAM 且双端 SHA-256 一致（耗时 864.12 s，电池全程 100%，温度 25.4→29.8 °C）；
     - 2 次 USB 断开重连恢复 + 独立 Linux 主动切回 Fastboot（64.41 s / 52.21 s）；
     - 补充备份了 `pvmfw_a/b` 与完整 `super`（16.63 GB，17 个 A 槽逻辑分区自洽）。
2. **GPT 双向工具（`ram-layout`）达到工业级安全标准**：
   - 物理拆分为两个独立只做单一方向的镜像：`f42dabbc`（仅原厂 → 16 项兼容布局）与 `cc88a2c8`（仅异常/首装 → 原厂布局）；
   - `layout-commit/commit.c` 严格执行“先备表条目 `61853691` → 备表头 `61853695` → 主表条目 `2` → 主表头 `1`”的顺序，保留至少一份完整 GPT；每步做独占 `O_EXCL|O_DIRECT|O_SYNC` 写、`fsync`（syscall 82）与 72 扇区全量重读；
   - `ram-layout/build.py` 特意移除了对写入子进程的 `kill` 超时（`assert not kills`），彻底避免写盘中途杀进程导致 GPT 撕裂；
   - 已在原厂第 32 次真机快照上完成 ARM64 系统调用级双向仿真与中断故障注入（81 种初始态 × 93 种中断态）。
3. **首启候选 `8ed3b9e0` 统一且保守，避免多变量混杂**：
   - 合并了全部 19 个原生 IIG 对象的 **97 处回调类型适配**（42 处 `IOService` + 17 类 55 处，经静态统计 `br=0, blr=0`，保留 `pacibsp`/`retab`/`blraa` 指针认证）；
   - 合并了 Wi-Fi v7 的全部离线修复（启动扫描重试、冷启动 launchd bootstrap、非阻塞 `en0`、计数统计）和 UFS 16 项兼容布局 GUID 钉死；
   - 首启明确关闭高风险特性：`svooc=0 svooc-cp=0`（禁超充泵）、`dpu-dfps=120 vsync=120`、`platform-sleep=0`、`NativeAdrenoMetal` 基线；
   - `IcelandSourceStorage.cpp` 不再暴露未格式化 `Extra` 裸盘，避免“此电脑不能读取你连接的磁盘”弹窗。
4. **独立交叉审计水平极高（对 `ag-work` v6 的反向把关非常精准）**：
   - Codex 在 `preparation/experimental/sched-review/` 与 `ag-v6/` 中逐项核验了我们的 20 份 Mach-O 和 23 组宿主单测，并抓出多处极具价值的真实问题：
     - 从原厂 `vendor_boot_a` 的 `llcc-qcom.ko` 核实 SM8850P/Canoe LLCC v6 寄存器偏移为 `0x64000`/`0x6400c`（而非 `0x34000`/`0x3400c`），成功阻止了盲写错误寄存器；
     - 确认当前 `8ed3b9e0` 未编入 `__ARM_AMP__` / EDGE 调度器，仅凭 `armcpu-edge=1` 不会启用 EDGE；
     - 构造复现了 `IcelandCpuFreqProbe` 并发热限被旧升频覆盖的问题并给出单写者模型；
     - 复现了 `ThermalPolicy` 通知失败不重试以及传感器缺失时 `battery=2` 兜底 30 °C 误报正常的问题。

---

## 3. 审计发现的阻断项、代码缺陷与工程风险

### [P0-1] 阻断：无 Android 下的“物理按键冷启进 Fastboot”尚未实机留证
- **证据**：`preparation/release-status.json:1184-1195`（`slot-unbootable:b = yes`，`cold_entry_instrumented: false`，`post_layout_cold_entry_tested: false`）；`preparation/experimental/ram-layout/README.md:17`。
- **风险**：本机 B 槽不可启动（`slot-unbootable:b: yes`），第 31/32 次均经由 Android `adb reboot bootloader` 进入 Fastboot。一旦用 `f42dabbc` 将 `userdata` 缩短为 4 GiB + 80 KiB 以切出 `unixnu`，原厂加密 F2FS 即不可启动，**届时 `adb` 通道彻底消失**，物理按键冷启进 Fastboot 是唯一不拆机/不进 9008 的退路。
- **要求**：在授权任何 GPT 写入之前，先在原厂状态下完整演练并留证一次：**彻底关机 → 仅按实体键冷启进 Fastboot → PC `fastboot getvar all` 正常通信**。

### [P0-2] 阻断：`media-clear` / `media-session` 正在收尾中，尚未完成镜像打包与仿真验收
- **证据**：截至 14:59，`preparation/experimental/media-io/`、`media-clear/`、`media-session/` 仅刚写完核心 C 与 Python 协议代码（`io.c` 14:59:17 更新，`media_host.py` 14:57:59 更新，`clear/check.py` 14:58:18 更新），尚缺：
  - 独立 Linux RAM 镜像的入口与打包脚本（类似 `ram-layout/boot.c` + `build.py`）；
  - ARM64 Unicorn/系统调用级完整回放与故障注入日志（`result.json`、`results.log`）；
  - Windows 端带 PnP 身份绑定和授权参数的执行脚本（类似 `layout-host/once.py`）。
- **结论**：必须等这两套镜像像 `ram-layout` 一样跑完 ARM64 仿真 + Windows 预检，才能进入真机流程。

### [P0-3] 阻断（架构级运维死锁）：`media-session` 中途失败后会因 `MI_LOG0`/`MI_LOG1` 的 `"OIJ1"` 标记陷入无工具可恢复的死锁
- **位置**：
  - `preparation/experimental/media-io/io.c:277-318`（`marked()` 检查 4 个头页含 `"SHNG"` 或 `"OIJ1"` 即返回 `MI_EXISTING`）
  - `preparation/experimental/media-clear/clear.c:16-18,78-89`（仅清零 `[5,493,504, 60,090,881)`，不触碰 `MI_LOG0=60,107,265` / `MI_LOG1=60,107,266`，且 `mi_open` 与 `headers()` 均拒绝 `"OIJ1"`）
  - `preparation/experimental/media-session/media.c:183`（首装在写入第 0 段前就会调用 `mi_init()` 往 `MI_LOG0`/`MI_LOG1` 写入 `"OIJ1"`）
  - `preparation/experimental/install-target/README.md:10`（明确禁止从旧进度续传）
- **故障链推演**：
  1. 首装启动并完成 `mi_init()`，闪存 `LBA 60,107,265..60,107,266` 落盘 `"OIJ1"`；
  2. 在长达 15–35 分钟的 17.47 GB USB 写入期间，若发生任何一次 USB 线松动、端口抖动或主机异常退出；
  3. 此时设备陷入**操作死锁**：
     - macOS 尚未写完根清单，无法启动；
     - 重新跑 `media-session` → `mi_open(MI_INSTALL)` 因 `MI_LOG0/MI_LOG1` 含 `"OIJ1"` 报 `MI_EXISTING` 拒绝；
     - 跑 `media-clear` 清盘重来 → `mi_open(MI_PACKAGE)` 同样因 `MI_LOG0/MI_LOG1` 含 `"OIJ1"` 报 `MI_EXISTING` 拒绝，且 `media-clear` 根本无权写 `MI_LOG0/MI_LOG1`；
     - 用 `cc88a2c8` 回退原厂 GPT 再用 `f42dabbc` 切回首装 GPT → GPT 只改 4 扇区，`MI_LOG0/MI_LOG1` 里的 `"OIJ1"` 仍在闪存上！
- **叠加触发源（Windows `os.replace` 竞态）**：
  - `preparation/experimental/media-session/media_host.py:66-81` 在每段前后连续执行 2,091 次 `temp.open("xb") -> fsync -> os.replace(temp, dest)`。Windows 环境下（NTFS + Windows Defender 实时扫描）高频 `os.replace` 极易偶发 `PermissionError (WinError 5)` 或共享冲突 (`WinError 32`)，一旦抛出就会当场中止首装并触发上述 `"OIJ1"` 死锁！
- **改进建议**：
  1. 准备一个**独立授权的失败首装清理工具（例如 `media-reset`）**：严格校验 `IT_FIRST` 与 `OVERLAY_LBA` 均不含有效 `"SHNG"` 已安装头（证明未进入正式系统，仅是中断的首装）、核对主机保存的失败会话 `OIJ1` 绑定后，才允许清零 `MI_LOG0`/`MI_LOG1` 及已写段，解除死锁；
  2. 在 `media_host.py` 的 `Journal.save()` 中，对 Windows `os.replace` 的瞬时 `PermissionError` (`winerror in (5, 32)`) 增加极短退避重试（例如 5 次 × 20 ms），且将日志目录放入排除实时扫描的路径。

### [P1-1] 性能与 2 小时超时预算风险：`media-session` 8 遍标量 SHA-256（~140 GB）+ `media-clear` 210 GiB 全零同步写
- **位置**：`preparation/experimental/media-session/media.c`、`media-io/io.c`、`ufs-digest/opd2513_sha256.h`、`media-clear/clear.c`。
- **事实核对**：
  1. `media-session` 对 17.47 GB 首装包执行了 **8 遍纯 C 标量 SHA-256（总计 ~139.8 GB）**：`SCAN_BLANK` 1 遍 + `install_row` 每段重复哈希 4 遍（`session_intent` 算一遍 `input`、`mi_write` 再算一遍 `input`、`install_read` 算一遍 `readbuf`、`session_readback` 再算一遍 `readbuf`）+ `SECOND_PASS` 1 遍 + `LAST_PASS` 分段与整包 2 遍；
  2. `check_blank()` 已在 `mi_init` 前读完 17.47 GB 全空检查，`SCAN_BLANK` 紧接着又全量重读并做了一遍 SHA-256；
  3. `media-clear/clear.c:76` 与 `media-session/media.c:44` 的 `nonzero()`/`empty()` 仍为逐字节循环（`media-io/io.c:248` 已优化为 64-bit 展开，建议对齐）；
  4. `media-clear` 会把 192 GiB Data 区（12,288 × 16 MiB）也全量预写零并全量回读（合计 ~210 GiB `O_DIRECT|O_SYNC` + 13,330 次 `fsync` + 13,330 次 USB 往返 + ~420 GiB 读取），而 `blank-check/README.md` 已论证新建空位图逻辑上并不依赖 192 GiB 预清零。
- **风险评估**：
  - 虽能彻底杜绝位图损坏时读到旧加密残留，但会带来 ~210 GiB NAND 写入量与较长连续运行时间；若 Linux RAM 内核启动后 CPU 停留在低频，140 GB 标量 SHA-256 + 864 s USB 传输 + 2,091 次同步日志写，总耗时需重点监控，谨防接近 `SESSION_TIMEOUT = 7200 s`（2 小时）硬超时而中断触发 P0-3 死锁。
  - **建议**：保持安全语义不变的前提下，避免 `media-session` 对同一内存缓冲做无意义的“连续两遍标量 SHA-256”，或在 ARM64 编译时确认 `-march=armv8-a+crypto`（或先在真机 RAM 实测 1 GiB 标量 SHA-256 吞吐确认 7200 s 余量充足）。

### [P1-2] 源码与候选镜像分叉 + `IcelandBootBSwitch.c` 遗留 512 GB 常数
- **位置**：
  - `UniXNU-iceland/board.toml:14-16` 仍写 `first_lba = 4444928`（15 项方案）；
  - `UniXNU-iceland/patches/xnu-12377/iceland-dynamic-unixnu-gpt.patch:10-12` 仍写 `OPD_OS_FIRST 4444928ULL` 且不含 16 项兼容布局和 `opd_expected` 身份钉死；
  - `UniXNU-iceland/package/power/IcelandBootBSwitch.c:39` 仍残留 `SDA_TOTAL_SECS = 124444672ULL`（512 GB，OPD2513 256 GB 应为 `61853696ULL`）。
- **风险核实**：经检查 `UniXNU-iceland/package/power/build_power.py`，`IcelandBootBSwitch.c` **未被编入 `8ed3b9e0`**，所以不影响首启安全；但首启镜像 `8ed3b9e0` 的最终产出高度依赖 `preparation/experimental/*` 多层热修脚本（`integrated-v7` → `typed-release` → `iig-desktop`），与主仓库源码不同步。建议首次桌面成功后尽快将已验证补丁回收到 `UniXNU-iceland` 正式分支，避免后续重构丢补丁。

### [P2-1] 体验预期校准：首启成功 ≠ 达到 2 Pro 商业级日用
- 当前首启候选 `8ed3b9e0` 的唯一目标是**首次安全进入 macOS 27.3 桌面并拿到真机基线**；
- 截至目前，macOS 桌面从未在真机运行过，以下能力全部处于“待首启后实机验收 / 分阶段合入”状态：
  - **P0 验收**：桌面完整进系统、Data 持久化读写与重启保持、独立恢复回退实测；
  - **P1 日用**：Wi-Fi 2.4/5 GHz 双频连接与唤醒重连、触控/蓝牙/音频/电池上报与安全充电；
  - **P1 追平并超越 2 Pro**：TurnipMetal 图形栈对比切换、30–144 Hz DFPS、深度睡眠（`platform-sleep=1`）、CPU 拓扑/单写者调频 + A840 帧截止期 DCVS + 修正后的 Canoe LLCC（`0x64000`/`0x6400c`）、屏幕键盘与控制面板。

---

## 4. 建议的放行前检查清单（Go / No-Go Gate）

在您向 Codex 授出“动盘/写 GPT/写首装包”许可前，建议按以下顺序逐项过关：

1. **[必须先做]** 实机完成 1 次「彻底关机 → 仅物理按键冷启进 Fastboot → PC `fastboot getvar all` 留证」（解决 P0-1）。
2. **[必须先做]** 等 Codex 完成 `media-clear` 与 `media-session` 的独立 Linux RAM 镜像打包、ARM64 系统调用回放与 Windows 预检（解决 P0-2）。
3. **[强烈建议先补]** 补充失败首装 `OIJ1` 清理工具（`media-reset`）+ Windows `Journal.save()` `os.replace` 瞬态重试，并核实 ARM64 下标量 SHA-256 吞吐在 7200 s 内有充裕余量（解决 P0-3 & P1-1）。
4. **[分步授权动盘]** 坚持 Codex 设计的分步单次授权原则：
   - 第 1 步：`f42dabbc` 仅切 GPT（完成后立即留在 Fastboot 复核 `userdata` 与 `unixnu` 分区大小，并顺便验证一次“新布局下物理按键冷启进 Fastboot”！）；
   - 第 2 步：`media-clear` 清零目标区；
   - 第 3 步：`media-session` 写入并全量回读 17.47 GB 首装包；
   - 第 4 步：临时 `fastboot boot` 首启 `8ed3b9e0` 验证 macOS 桌面与 Data 持久挂载（确认桌面稳妥前不刷写持久化 `boot_a`）。
