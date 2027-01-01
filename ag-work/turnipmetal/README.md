# OPD2513 TurnipMetal v1.2.0 (Adreno 840) — WSL2 交叉构建与加固内核桥接

基于上游 `yzddmr6/TurnipMetal` 锁定提交 `13d1782c909ceb9c2be45ab45d6e3fd8f5826193`（同步 `onepluspad-2pro-macos` v1.2.0）、Mesa `410402205e4a54f6b596f30afbfa48903b2a574b` 与 LLVM `21.1.8`，面向 OnePlus Pad 3 Pro（`OPD2513` / SM8850P / Adreno 840 `0x44050a31`）完成**纯 WSL2 无 macOS 宿主交叉编译、4 KiB 页 ad-hoc 签名及内核桥接缺陷加固**。

> **验证边界**：`hardware_tested: false` — 全量 WSL2 交叉编译、宿主 ASan+UBSan 桥接与 VM16K 单元测试、4 KiB 签名与 `CodeResources` 校验、`llvm-otool -L` 导入检查全部离线通过；**尚未进行真机渲染与稳定性基准测试**。请务必保留 `NativeAdrenoMetal` 作为默认及首启回退图形栈，通过启动参数 `gpu-backend=turnip` 隔离对比验证后再决定默认切换。

## 已验证产物清单

复现命令（WSL2 隔离目录 `~/unixnu-opd2513/ag-work/turnipmetal/`）：
```bash
bash /mnt/d/myprojects/3pro/ag-work/turnipmetal/prepare_repo.sh
python3 -u /mnt/d/myprojects/3pro/ag-work/turnipmetal/build_turnipmetal_wsl.py
```

| 产物（WSL2 路径 `~/unixnu-opd2513/ag-work/turnipmetal/work/...`） | Identifier | 类型 | 大小 | 4K 页数 | SHA-256 | CDHash（40-hex，登记 `owner-trust.bundle`） |
|---|---|---|---:|---:|---|---|
| `TurnipMetal.bundle/Contents/MacOS/TurnipMetal` | `org.erhai.TurnipMetal` | `MH_BUNDLE` (8) | 4,948,080 B | 1,198 | `8a2d9643aef6bec55521015895383515268c4677e8eca9b69994606bf6ee1117` | `1601b4d02425061044ade849d3a0e3ae7398a7dd` |
| `TurnipMetal.bundle/Contents/Resources/libAdrenoCompiler.dylib` | `libAdrenoCompiler` | `MH_DYLIB` (6) | 11,394,320 B | 2,759 | `85b2115819999b6f18540755f3afd7028d02d56a1efa1bcb31c7dbe93012bd5c` | `7b4a0f44ac7299ba680137e4b67b66ef1dfa36a2` |
| `TurnipMetal.verified.json` | 校验元数据 | JSON | — | — | — | 见同目录 JSON |

动态库导入已通过 `llvm-otool -L` 核验：
- `TurnipMetal` 仅链接系统 `Foundation` / `CoreFoundation` / `Metal` / `IOSurface` / `IOKit` / `PrivateFrameworks/IOGPU` / `libobjc` / `libc++` / `libz` / `libSystem`；
- `libAdrenoCompiler.dylib` 仅链接 `@rpath/libAdrenoCompiler.dylib` / `libc++` / `libz` / `libSystem`（零宿主/第三方残留依赖）。

## 修复的 3 处 Aruona 移植缺陷（全部附带宿主 ASan+UBSan 测试）

1. **`patches/0002-turnipmetal-kernel-vm16k-hardened.patch`（`kernel/GpuCache.cpp`）**
   - 原 Aruona 补丁对不足 16 KiB 或未对齐范围直接按 16 KiB 向下取整设置 `VM_WIMG_WCOMB`，存在误改相邻页缓存属性的风险。
   - 改为严格校验 `offset` 与 `bytes` 的 `PAGE_SIZE` 对齐及整数溢出，并对全范围物理页执行前置校验，避免部分修改或跨页污染。
2. **`kernel/IcelandTurnipRingMux.h` + `kernel/IcelandTurnipBridge.cpp`**
   - **256 槽围栏表溢出防护**：提交前先 `pollCompletedLocked()` 回收已完成围栏；若仍满载返回 `kIOReturnNoResources` 施加背压，绝不覆写未退休围栏。
   - **PM4 命令流禁止静默截断**：通过 `iceland_turnip_emit_words()` 原子校验总字数预算，超限直接拒绝，杜绝残缺 IB 导致 GPU 悬挂/页错。
   - **`lastContext_` 状态一致性**：仅在 `ops_->ringSubmit()` 返回 `kIOReturnSuccess` 后更新 `lastContext_`。
   - **时钟配对与 12 GB 内存预算**：采用 `cpu0 -> gpuRd64 -> cpu1` 中点夹逼算法；12 GB 机型暂设保守 `4 GiB` 显存预算与 `256 MiB` 渲染保留。
3. **宿主 ASan+UBSan 验证**：
   - `kernel/tests/test_turnip_bridge.cpp`：`PASS hardened TurnipMetal bridge (PM4 no-truncation, 256-ticket backpressure/wrap, VM16K WC guard)`。

## 给 Codex 的双图形栈安全共存接线建议（保留 `NativeAdrenoMetal` 默认回退）

1. **Bundle 安装位置（`gpuaddon.bin` / 系统扩展包）**：
   - 将 `TurnipMetal.bundle` 安装至 `/System/Library/Extensions/TurnipMetal.bundle`（与现有 `NativeAdrenoMetal.bundle` 并存，互不覆盖）；
   - 将上述两条 40-hex CDHash 加入 `owner-trust.bundle`（与 `NativeAdrenoMetal` 条目并存）。
2. **`UniXNU-iceland/package/adreno840/IcelandGpuPower.cpp` 最小门控改动**：
   - 默认不传参数时 100% 保持现行 `NativeAdrenoMetal` 路径；
   - 仅当内核以 `-DICELAND_TURNIP_METAL` 编译且 boot-arg 传入 `gpu-backend=turnip` 时：
     - `publishMetal()` 设置 `MetalPluginName = "TurnipMetal"`、`MetalPluginClassName = "TurnipMetalDevice"`（已在 `driver/Info.plist` `NSPrincipalClass` 核实）；
     - 调用 `iceland_turnip_start(...)` 接管 SMMU `TTBR0`、用户客户端（`iceland_turnip_new_user_client`）、GPU 中断（`iceland_turnip_irq`）与页错（`iceland_turnip_fault`）。
3. **可选的 macOS 27.3 协议契约离线核验**：
   - 若后续从 IPSW 解包出 macOS 27.3 `26C5035r` 的 `dyld_shared_cache_arm64e*`，可直接运行上游 `~/unixnu-opd2513/ag-work/turnipmetal/repo/tests/driver_contract.py <SHARED_CACHE_DIR> ~/unixnu-opd2513/ag-work/turnipmetal/work/driver/TurnipMetal`，零真机即可核对 macOS 27.3 `Metal.framework` 是否新增任何未应答的 SPI 方法。
