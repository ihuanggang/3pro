# Independent Code Review #3: SM8850P CPU/GPU Scheduling, LLCC & ARM64 Hotpath Audit (`UniXNU-iceland` vs `onepluspad-2pro-macos` v1.1.0)

- **Reviewer**: Antigravity (read-only audit against Codex mainline; zero modifications outside `ag-work/`)
- **Date**: 2026-12-31
- **Scope**:
  - `UniXNU-iceland` (`dts/iceland.dts`, `board.toml`, `patches/xnu-12377/`, `package/power/IcelandCpuFreqProbe.cpp`, `package/adreno840/{IcelandGpuPower.cpp,NativeAdrenoRing.cpp,IcelandHfi.c}`)
  - `UniXNU-sm8850-common/dts/sm8850.dtsi`
  - `UniXNU` (`scripts/unixnu/devicetree.py`, `drivers/ArmCpu/ArmCpu.cpp`, `profiles/arch/arm64e/patches/xnu/series`, `profiles/os/macos-27.3-26C5035r/patches/xnu/series`)
  - `inputs/live.dts` (real OPD2513 factory DTB dump)
  - Baseline reference: `onepluspad-2pro-macos` v1.1.0 (`boards/erhai/erhai.dts`, `drivers/soc/thermal/{Governor.h,SchedulerCallbacks.inc}`, `drivers/soc/gpu/Sm8750Gpu/adreno830/{A830Governor.h,A830Rings.cpp,A830Idle.h}`, `kernel/patches/xnu-12377.121.6/local/`)

---

## Executive Verdict

SM8850P (3nm Oryon V3 6×M + 2×P, Adreno 840 3-Slice 18 MiB GMEM @ 1200 MHz, LPDDR5X-10667 @ 5333 MHz, DPU 13.0 4-layer HW composition @ 144 Hz) holds a **20–35% raw hardware lead** over OnePlus Pad 2 Pro (`SM8750` + Adreno 830 12 MiB GMEM @ 1100 MHz, LPDDR5X @ 4761 MHz).

However, live code inspection shows **6 concrete scheduling, memory-hierarchy, and GPU-pipeline defects/gaps** in `UniXNU-iceland` that currently prevent SM8850P from realizing that lead — including **two silent no-op bugs** where already-merged kernel patches are effectively disabled by missing DTS properties and boot-args.

---

## Findings (Ordered by Severity & ROI)

### [P0 / Silent Bug #1] Heterogeneous 6×M + 2×P Edge Scheduling Is Silently Inactive

- **Evidence**:
  1. `UniXNU/scripts/unixnu/devicetree.py` L423–L428 only emits the ADT `cluster-type` property (`'E'` or `'P'`) when a CPU node explicitly sets `unixnu,cluster-type`.
  2. `UniXNU-sm8850-common/dts/sm8850.dtsi` L22–L29 and `UniXNU-iceland/dts/iceland.dts` **omit `unixnu,cluster-type` on all 8 CPUs** (`cpu0..cpu7`). Compare `onepluspad-2pro-macos/boards/erhai/erhai.dts` L29–L36, which sets `&cpu0..&cpu5 { unixnu,cluster-type = "E"; }` and `&cpu6..&cpu7 { unixnu,cluster-type = "P"; }`.
  3. Consequently, in `UniXNU-iceland/patches/xnu-12377/iceland-edge-prefer-p-cluster.patch`:
     - `sched_p_cluster_cpu_mask()` scans `topo->cpus[i].cluster_type == CLUSTER_TYPE_P` and returns **`0`** permanently.
     - `sched_edge_cpu_init_completed()` finds no `PSET_AMP_P`, leaving `sched_edge_default_p_pset_id = -1`.
  4. Furthermore, `UniXNU-iceland/board.toml` L140–L202 omits `armcpu-edge=1` (and sets `platform-sleep=0`). In `UniXNU/drivers/ArmCpu/ArmCpu.cpp` L952–L959, `edge == 0` skips `ml_cpu_init_completed()` and leaves the XNU Edge migration matrix all-disallowed.
- **Impact**: XNU treats 6× Oryon M (`3.63 GHz`) and 2× Oryon P (`4.23–4.40 GHz`) as 8 identical homogeneous cores; foreground UI/WindowServer/single-threaded bursts land randomly on M-cores instead of preferring idle P-cores.
- **Fix (isolated reference patch)**: `ag-work/sched-upgrade/patches/0001-iceland-dts-cluster-type-and-edge.patch`.

---

### [P0 / High-Impact Gap #2] SM8850P LLCC System Level Cache Is Never Activated

- **Evidence**:
  1. No driver or kernel patch in `UniXNU-iceland` programs or activates SM8850P's `qcom,canoe-llcc` slices.
  2. Real OPD2513 hardware addresses verified from `inputs/live.dts` L7867–L7894 (`cache-controller@31800000`, `compatible = "qcom,canoe-llcc"`):
     - `llcc0_base` = `0x31800000` (size `0x200000`)
     - `llcc1_base` = `0x32800000` (size `0x200000`)
     - `llcc2_base` = `0x31c00000` (size `0x200000`)
     - `llcc3_base` = `0x32c00000` (size `0x200000`)
     - `llcc_broadcast_or_base` = `0x34800000` (size `0x200000`)
     - `llcc_broadcast_and_base` = `0x34c00000` (size `0x200000`)
     - `cap-based-alloc-and-pwr-collapse;`
  3. As confirmed on SM8750 (`onepluspad-2pro-macos` commits `arm64-activate-the-CPU-slices-of-the-system-cache.patch` and `arm64-activate-the-GPU-s-slices-of-the-system-cache.patch`), unactivated LLCC slices cause CPUSS, SMMU (`MMUHWT`), `WRCACHE`, `GPU` (SCID 9), and `GPUHTW` (SCID 11) traffic to bypass the multi-MiB system cache directly to DRAM.
- **Safety Gate**: Before writing LLCC TRP configuration registers on SM8850P, first run a **read-only probe** on real hardware reading `COMMON_HW_INFO` (LLCC version), `COMMON_STATUS0` (bank count), and existing ABL/TZ-configured slice status words across all 4 banks so exact Canoe v6 offsets and per-SCID capacities are verified on live silicon (never blind-write unverified capacities).
- **Deliverable**: Freestanding probe + rollback-safe activation engine in `ag-work/sched-upgrade/IcelandSm8850Llcc.h` (defaults to read-only probe mode until explicitly enabled with verified slice descriptors).

---

### [P1 / Architecture Gap #3] GPU Runs Single Ring Without CP Preemption or Hang Recovery (Plus `NativeAdrenoMetal` Default)

- **Evidence**:
  1. `UniXNU-iceland/package/adreno840/NativeAdrenoRing.cpp` already implements `attachSecondary()`, `setPreempt()`, `restorePreemptState()`, and `nudgePreemptYield()` for A8XX.
  2. However, `UniXNU-iceland/package/adreno840/IcelandGpuPower.cpp` L1456–L1526 only attaches a single ring (`gRing`) and never calls `attachSecondary()` or `setPreempt()`.
  3. Compare `onepluspad-2pro-macos/drivers/soc/gpu/Sm8750Gpu/adreno830/A830Rings.cpp`: dedicates Ring 0 (`Desktop`) to WindowServer/compositor, puts apps/compute on Ring `1..N`, triggers hardware CP preemption (`CP_CONTEXT_SWITCH_CNTL`), prevents starvation via `PatienceNs`/`TurnNs`, and isolates hangs via `A830Recovery.cpp`.
  4. Additionally, `IcelandGpuPower.cpp` L1570–L1571 hardcodes `MetalPluginName = NativeAdrenoMetal`, whereas 2 Pro ships `TurnipMetal` (Mesa Turnip + `ir3`). Our 4 KiB-signed `TurnipMetal.bundle` + `libAdrenoCompiler.dylib` + hardened kernel bridge are already verified against the real `26C5035r` Metal SPI contract in `ag-work/turnipmetal/`.
- **Impact**: Any heavy WebGL, 3D, or Metal compute submission blocks `WindowServer` 120/144 Hz presentation in FIFO order, causing visible desktop jank; and `NativeAdrenoMetal` leaves major GPU shader/compute throughput unused.
- **Deliverable**: Freestanding multi-ring preemption & hang-escalation scheduler in `ag-work/sched-upgrade/IcelandA840RingPreempt.h`.

---

### [P1 / Algorithm Gap #4] CPU DVFS Uses 25–140 ms Tick Polling Instead of Event-Driven `sched_perfcontrol` PELT + `UTIL_EST`

- **Evidence**:
  1. `UniXNU-iceland/package/power/IcelandCpuFreqProbe.cpp` L417–L433 polls `processor_cpu_load_info()` (100 Hz ticks) from a background thread, waiting for `>= 4 ticks` (~40 ms) before refreshing cluster utilization.
  2. 40 ms spans **5 frames at 120 Hz** (6 frames at 144 Hz). Short interactive bursts, cross-core migrating threads, and UFS I/O-bound stalls miss rapid ramp-up; additionally, the first 75 seconds after boot are capped at `bootCapLvl` (~2.1 GHz).
  3. SM8850P's real factory `qcom,memlat` tables in `inputs/live.dts` L13781–L13825 prove the LPDDR5X fabric scales all the way to **5,333 MHz (`0x516008` kHz, LPDDR5X-10667)** on the Prime cluster (vs 4,761 MHz on 2 Pro) and **1,350 MHz (`0x149970` kHz)** on LLCC — yet `IcelandCpuFreqProbe.cpp` does not feed CPU/UFS demand into a DDR bandwidth curve.
- **Deliverable**: Freestanding, IRQ-safe, zero-float `sched_perfcontrol` PELT + `fiUtil` + `UTIL_EST` + 4-mode perf policy + SM8850P `live.dts`-verified DDR/LLCC bandwidth curve in `ag-work/sched-upgrade/IcelandCpuPeltGovernor.h`.

---

### [P1 / Algorithm Gap #5] GPU DCVS Is Pure Busy% Reactive (No VSync Frame-Deadline Awareness) & Lacks Idle Slumber

- **Evidence**:
  1. `IcelandGpuPower.cpp` L912–L1294 already implements solid Adreno 840 foundations: 18 OPP levels (`160–1200 MHz`), HWCG cycle-by-cycle clock gating, SMMU IO-coherence self-test, dedicated `tsens5` GPU thermal polling, and DDR BW levels `2..11`.
  2. However, a workload taking `9 ms/frame` at `600 MHz` misses a 120 Hz VSync (`8.33 ms`) and locks down to `60 fps` (`16.67 ms` interval), producing only `54%` GPU busy — **below** Balanced mode's `62%/68%` ramp-up threshold! Pure busy-percentage DCVS thinks the GPU is comfortable and never clocks up to recover 120 Hz.
  3. Idle GPU currently sits powered at `L1 = 160 MHz` + `bw = 2` without GMU IFPC/Slumber power collapse, spending idle milliwatts that erode the `40.5/42.5 °C` battery thermal envelope.
- **Deliverable**: Freestanding Deadline-Aware + Multi-Window + Multi-Client CeilingSlots GPU DCVS Governor in `ag-work/sched-upgrade/IcelandA840DcvsGovernor.h` (complements `ag-work/power-sensors/gpu-idle/a840_slumber_policy.h`).

---

### [P2 / Microarchitecture Gap #6] Missing ARM64 Inner-Shareable Normal Memory & `FEAT_TLBIRANGE`

- **Verified Already Present in Base `UniXNU` `arm64e` + `macos-27.3` Series** (no duplicate work needed):
  - `arm64-ccidx-cache-info.patch`, `arm64-hotpath-cache-idle.patch`, `arm64-pmap-remove-batch.patch`, `arm64-ui-critical-tg-ageout.patch`, `arm64-user-ssbs-default.patch`, `macos-perf-strip-dev-overhead.patch`.
- **Verified Missing in `UniXNU` / `UniXNU-iceland`**:
  1. `SH_OUTER_MEMORY` and `TCR_EL1.SH0/SH1` still use Outer Shareable instead of Inner Shareable (`osfmk/arm64/proc_reg.h`). On SM8850P (where SMMU/DMA masters use Inner Shareable tables just as in Linux `arm64`), switching to Inner Shareable reduces unnecessary outer-bus coherency traffic.
  2. `pexpert/pexpert/arm64/BCM2837.h` does not define `__ARM_RANGE_TLBI__ 1`. Oryon V3 implements `FEAT_TLBIRANGE`; without it, unmapping `> 1 MiB` drops the entire process ASID TLB and `madvise` clears reference bits page-by-page.
  3. **Boot-arg note**: `board.toml` does not yet enable `armcpu-psci-idle=1` (keep opt-in until first desktop boot succeeds, then enable with `sm8850p_psci_policy.h` guards so cores enter C4 power-down instead of WFI).
  4. **Follow-up to check on silicon**: `evidence/full-6subsys-v15-boot.log` L8 shows `tcr_el1=0x80022a5192511` (`TCR_EL1.AS == 0`, 8-bit ASID). Enabling `HAS_16BIT_ASID` + global shared-region PTEs should be evaluated separately after verifying `ID_AA64MMFR0_EL1.ASIDBits` and `UniXNU`'s `pmap.c` ASID allocator.
- **Deliverables (isolated reference patches)**:
  - `ag-work/sched-upgrade/patches/0002-arm64-inner-shareable-normal-memory.patch`
  - `ag-work/sched-upgrade/patches/0003-arm64-range-tlbi-bcm2837.patch`

---

## Recommended Merge Sequence for Codex

1. **Pre-Desktop / Immediate (Low Risk, Highest Immediate Gain)**:
   - Apply `0001-iceland-dts-cluster-type-and-edge.patch` (unlocks 6×M + 2×P Edge scheduling immediately).
   - Apply `0002-arm64-inner-shareable-normal-memory.patch` and `0003-arm64-range-tlbi-bcm2837.patch`.
2. **First Desktop Bring-Up + Telemetry**:
   - Run `IcelandSm8850Llcc.h` in **read-only probe mode** (`iceland-llcc=1`) to capture real SM8850P `qcom,canoe-llcc` `COMMON_HW_INFO`, bank count, and boot slice status; then enable verified CPUSS/GPU/HTW/MMUHWT/WRCACHE slice activation (`iceland-llcc=2`).
   - Run `iceland-bench` + `iceland-metal-probe` to establish baseline numbers before and after each upgrade.
3. **Exceeding 2 Pro Commercial Polish**:
   - Gate `TurnipMetal.bundle` behind `gpu-backend=turnip` + `IcelandBootGuard` 2-strike fallback.
   - Wire `IcelandA840RingPreempt.h` (Desktop Ring 0 + App Rings) and `IcelandA840DcvsGovernor.h` (Deadline-Aware VSync DCVS) into `IcelandGpuPower.cpp`.
   - Wire `IcelandCpuPeltGovernor.h` into `IcelandCpuFreqProbe.cpp` via `sched_perfcontrol_register_callbacks`.
