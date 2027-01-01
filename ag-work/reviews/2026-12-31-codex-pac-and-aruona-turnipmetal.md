# 独立代码审查记录（2026-12-31）

本文件由 Antigravity 在只读隔离模式下生成，供 Codex 集成与排障参考。

---

## 审查 1：Codex `root-retry`（内核 `7622eef1`）`IOService::_Dispatch` PAC 修复

- **审查对象**：`preparation/experimental/root-retry/{README.md, retry.py, audit_retry.py, checked.log, checked_packed.log}`
- **结论**：**局部修复正确且 ABI/PAC 安全，但建议从根因全局消除同类 `iig` 生成缺陷**。
- **详细发现**：
  1. `IOService.iig.cpp` 中 42 处 `SimpleMemberFunctionCast` 替换为精确签名的非捕获 lambda，保留了 Apple `arm64e` PAC 签名语义，避免了经 `union` 强制转换导致的签名/验证器类型不匹配（`IB` / `IA` 认证崩溃）。
  2. **全局扩展风险**：同一套 `iig` 生成器同样作用于所有 DriverKit / IOKit `*.iig.cpp` 文件（如 `IOUserClient`、`IOMemoryDescriptor`、`IOBufferMemoryDescriptor`、`IOEventSource`、`IOUserHIDEventService`、`IOUserAudio*` 等）。当进入桌面并拉起更多系统驱动时，其他 `*.iig.cpp` 中的 `SimpleMemberFunctionCast` 仍可能再次触发同类 PAC 故障。
  3. **建议参考的 2 Pro 全局方案**：
     - `onepluspad-2pro-macos/kernel/patches/xnu-12377.121.6/droidvm/0007-macOS-target-build-ext_resolver-config-KC-segment-ad.patch`（L71–76）：在构建链路统一改写 `iig` 生成的 `SimpleMemberFunctionCast` / 成员函数派发宏；
     - `onepluspad-2pro-macos/kernel/patches/xnu-12377.121.6/local/libkern-resolve-virtual-thunks-in-OSMetaClassBase-_ptmf2ptf.patch`：修正 `OSMetaClassBase::_ptmf2ptf` 对虚函数 thunk 的解析，防止 C++ 虚成员回调在 `arm64e` 下落入错误 PAC 路径。

---

## 审查 2：Aruona 仓库 TurnipMetal 移植补丁与内核桥接

- **审查对象**：
  - `Aruona-UniXNU-iceland-opd2513-12g/patches/turnipmetal/0001-turnipmetal-adreno840-chipid-and-linear-scanout.patch`
  - `Aruona-UniXNU-iceland-opd2513-12g/patches/turnipmetal/0002-turnipmetal-kernel-vm16k-opd2513.patch`
  - `Aruona-UniXNU-iceland-opd2513-12g/package/adreno840/IcelandTurnipBridge.cpp`
  - `Aruona-UniXNU-iceland-opd2513-12g/scripts/build-iceland-turnipmetal.py`
- **结论**：**方向极有价值（上游锁定同一 `TurnipMetal` 提交 `39d81f48`），但存在 3 处实质性稳定性/正确性缺陷，不可原样直接合并进生产内核**；所有 3 处缺陷已在 `ag-work/turnipmetal/` 中修复并通过宿主 ASan+UBSan 测试。

| # | 缺陷位置 | 问题描述 | `ag-work/turnipmetal/` 修复方案 |
|---|---|---|---|
| 1 | `0002-turnipmetal-kernel-vm16k-opd2513.patch` (`kernel/GpuCache.cpp`) | 当请求映射字节数不足 16 KiB 或偏移未按页对齐时，整页按 `16 KiB` 向下取整并批量设置 `VM_WIMG_WCOMB` / 清洗缓存，可能误改相邻无关内核/用户页的缓存属性（缓存属性爆炸半径过大），且缺少整数溢出与全页前置校验。 | `patches/0002-turnipmetal-kernel-vm16k-hardened.patch`：强制 `offset` 与 `bytes` 严格 `PAGE_SIZE` 对齐、溢出检查、映射前对全部物理页前置验证，杜绝部分应用与跨页污染。 |
| 2 | `IcelandTurnipBridge.cpp` (`IcelandTurnipRings::submit`) | ① 固定 256 槽 `tickets_[]` 环形表未检测 `head - tail >= 256`，突发提交会静默覆盖尚未退休的围栏（fence 永久卡死）；② 超过 `words_[]` 容量的多 IB 提交会被静默截断，导致 GPU 执行残缺 PM4 命令流（悬挂/页错）；③ `lastContext_` 在 `ringSubmit` 返回前或失败时可能与硬件真实状态脱节。 | `kernel/IcelandTurnipRingMux.h` + `kernel/IcelandTurnipBridge.cpp`：提交前先 `pollCompletedLocked()` 回收已完成槽位，满载时返回 `kIOReturnNoResources` 施加背压；提交前原子计算完整 PM4 字预算，超限即拒绝绝不截断；仅在 `ringSubmit == kIOReturnSuccess` 后更新 `lastContext_`。 |
| 3 | `IcelandTurnipBridge.cpp` (`pairClock` & `budget_bytes`) | CPU/GPU 时间戳配对未取中点夹逼，在中断抢占下会放大时钟抖动；此外 12 GB OPD2513 显存预算配置需保守控制以避免早期系统内存紧张。 | 采用 `cpu0 -> gpuRd64 -> cpu1` 中点夹逼算法；12 GB 机型暂设保守 `4 GiB` 显存预算与 `256 MiB` 渲染保留，并与 `NativeMetal` 通过启动参数隔离共存。 |
| 4 | `build-iceland-turnipmetal.py` | 强依赖 macOS 宿主 `xcrun`/`codesign`，无法在本机 WSL2 流水线复现构建。 | `ag-work/turnipmetal/build_turnipmetal_wsl.py`：完全切换至 WSL2 本地 LLVM 21.1.8 + cctools `ld64` + `MacOSX26.5.sdk` + `rcodesign`（4 KiB 页）+ `ag_sign_verify.py`。 |
