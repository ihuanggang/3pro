# SM8850P CPU / GPU 调度与系统缓存升级套件（`ag-work/sched-upgrade`）

本目录配套独立审计报告 [2026-12-31-cpu-gpu-sched-and-llcc-audit.md](../reviews/2026-12-31-cpu-gpu-sched-and-llcc-audit.md)，提供 3 份隔离参考补丁与 4 份零分配、零浮点、可独立接入内核的 C++20 核心头文件，目标是将一加平板 3 Pro（SM8850P + Adreno 840）的 CPU/GPU 调度与访存效率全面推高到超越 2 Pro 的水准。

## 隔离参考补丁（`patches/`，由 Codex 审查后合入主线）

| 补丁 | 作用目标 | 解决的问题 |
|---|---|---|
| `patches/0001-iceland-dts-cluster-type-and-edge.patch` | `UniXNU-iceland`（`dts/iceland.dts` + `board.toml`） | 补齐 `cpu0..5="E"` / `cpu6..7="P"` 的 `unixnu,cluster-type` 并开启 `armcpu-edge=1`，解除 `iceland-edge-prefer-p-cluster.patch` 当前空转状态 |
| `patches/0002-arm64-inner-shareable-normal-memory.patch` | `UniXNU`（`osfmk/arm64/proc_reg.h`） | 将普通内存与页表遍历切为 Inner Shareable（与 Linux `arm64` 及 SM8850P SMMU 对齐） |
| `patches/0003-arm64-range-tlbi-bcm2837.patch` | `UniXNU`（`pexpert/pexpert/arm64/BCM2837.h`） | 启用 Oryon V3 的 `FEAT_TLBIRANGE`（`__ARM_RANGE_TLBI__`），消除 `> 1 MiB` 解映射时的整进程 TLB 冲刷 |

## 4 份独立内核升级头文件（全套 `ASan+UBSan` 验证）

| 模块 | 头文件 | 宿主单测 | 核心升级点 |
|---|---|---|---|
| **CPU PELT 调频** | `IcelandCpuPeltGovernor.h` | `tests/test_cpu_pelt_governor.cpp` | 挂接 `sched_perfcontrol` 上下文切换级 PELT + `fiUtil` + `UTIL_EST`（含长睡指数衰减）+ **簇级单写者 `ClusterOwner`（热限抢占、6,000 组回归、低于首档显式报不可满足）** + 5333 MHz DDR / 1350 MHz LLCC |
| **GPU 截止期 DCVS** | `IcelandA840DcvsGovernor.h` | `tests/test_a840_dcvs_governor.cpp` | 帧截止期感知（120/144 Hz 防锁 60 fps）+ 倒序/重叠/跨调频帧过滤 + `onWake()` 清史 + 缩短频率表/缺温热限带宽门控 + 1200/646 MHz 双迟到回归 |
| **GPU 多环抢占** | `IcelandA840RingPreempt.h` | `tests/test_a840_ring_preempt.cpp` | 桌面合成高优 Ring 0 + 应用 Ring 1..3 公平虚拟时间调度 + 防饥饿 `PatienceNs`/`TurnNs` + 抢占超时与 Hang 升级恢复 |
| **SM8850P LLCC** | `IcelandSm8850Llcc.h` | `tests/test_sm8850_llcc.cpp` | 对齐原厂 Canoe `llcc-qcom.ko` 偏移 **`0x64000`/`0x6400c`** 与 GPU 标志 `0/1`；默认 Mode 1 只读探测 + Mode 2 混态拒写、逐 Bank 保存原值与回读核验回滚 |

> **实机验证状态**：`hardware_tested: false`；LLCC 默认仅使用 Mode 1 只读探针，核实 Canoe 真实硬件状态前禁用 Mode 2 写入。
