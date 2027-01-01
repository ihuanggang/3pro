# 独立技术审计：`UniXNU/NativeMetal` vs `yzddmr6/TurnipMetal`（面向一加平板 3 Pro / Adreno 840 路线决策）

- **审计时间**：2026-12-31 16:08 (+08:00)
- **审计对象（均直接核对最新上游 HEAD 与本机实仓源码，无道听途说）**：
  1. **`UniXNU/NativeMetal`**：上游最新 HEAD `2ff51c48`（本机 `D:/myprojects/3pro/UniXNU/drivers/NativeMetal`）+ Codex 的 OPD2513 Adreno 840 私有移植（WSL `~/unixnu-opd2513/metal/source` `5620c19`，产物 `NativeAdrenoMetal.bundle` 15 MB）
  2. **`yzddmr6/TurnipMetal` v1.2.0**：上游最新 HEAD `13d1782c`（WSL `~/unixnu-opd2513/ag-work/turnipmetal/repo`，Mesa `41040220` + LLVM `21.1.8`，已为 OPD2513 `0x44050a31` 编译验签的 `TurnipMetal.bundle` 4.95 MB + `libAdrenoCompiler.dylib` 11.39 MB）
  3. **参考生态**：`AristraHane/AetherMetal`（HEAD `02e1f93e`，已将 TurnipMetal 移植至 Adreno 840 / iOS 27）

---

## 1. 一句话结论

**“NativeMetal 上限更高、更有扩展性、更可靠”这个说法，只说对了不到 20%（极端高 Draw-Call 游戏的理论 CPU 录制下限），在 3 Pro（Adreno 840）的现实工程里，其余 80% 恰恰相反：**

1. **绝大多数传言把“2 Pro 现在的 TurnipMetal”误当成了“旧版 `metal2vulkan` 转译层”**。事实上 2 Pro 从 `0.15.0` → `1.2.0` 早已彻底砍掉 `metal2vulkan` 与 SPIR-V，现在同样是 **直接 `AIR → NIR → IR3`**，且复用 macOS 系统自身的 `MTLCompilerService` 与系统缓存。
2. **扩展性（特别是 Adreno 840 / Gen8）**：`TurnipMetal` 远胜 `NativeMetal`。上游 `UniXNU/NativeMetal`（`2ff51c48`）**完全不包含 Adreno 830/840（Gen8）代码**（硬绑 `cpp/pm4-a740` / Adreno 740/750）；为了跑 840，Codex 不得不维护一份改动 **133 个文件、+26,299 / -92,081 行、8,310 行 A840 私有补丁**的分叉。而 `TurnipMetal` 的硬件寄存器/GMEM/UBWC/Gen8 勘误直接承接上游 **Mesa freedreno/Turnip**，从 830 切到 840 核心改动仅数十行。
3. **功能上限与生态**：`TurnipMetal` 当前领先 1–2 代。`NativeMetal` 在源码中明确硬编码返回 `NO`/`nil` 不支持 **Metal 4、硬件光追、网格着色器、瓦片着色器、动态库、函数指针、稀疏纹理、曲面细分、`bfloat16` / MLX**（`26C5035r` 系统着色器通过率 **72.6%**）；`TurnipMetal` 1.2.0 全部支持（**99.87%** 系统着色器通过率、360/360 一致性测试、MLX/PyTorch/llama.cpp/WebGPU/OpenGL/OpenCL 全通）。
4. **可靠性与维护成本**：`TurnipMetal` 用户态约 **2.44 万行**（105 个拆分清晰的小文件，**0 个 `getenv()` 运行时开关**）；`NativeMetal` 全仓 **33.76 万行**（单文件 `NativeAdrenoMetalV2.mm` 高达 **54,889 行**，含 **503 个 `getenv()` 开关**，且存在按 `WindowServer` 进程名特判 `Apple1..4` 的耦合逻辑）。
5. **最终路线建议**：**绝不是“二选一抛弃谁”，而是“短期靠 NativeMetal 先保首启进桌面，中长期必须以 TurnipMetal 1.2.0 为 3 Pro 商业级主力图形栈，NativeMetal 保留作零外部依赖回退栈”**。

---

## 2. 源码实测硬核对比表

| 评估维度 | `UniXNU/NativeMetal`（上游 `2ff51c48` + Codex A840 分叉 `5620c19`） | `yzddmr6/TurnipMetal` v1.2.0（`13d1782c`） | 源码证据与判定 |
|---|---|---|---|
| **着色器管线** | `AIR → NIR → IR3`（自研无 LLVM 解析器 `bitcode_reader.cpp` 2,159 行 + `air_to_nir.cpp` 16,276 行 + `ir3_pipeline.cpp` 13,392 行），在**应用进程内**编译 | `AIR → NIR → IR3`（上游 LLVM 21.1.8 读取 bitcode + `compiler/` 7,187 行 + Mesa NIR/ir3），在 **macOS 系统 `MTLCompilerService`** 编译并进系统缓存 | 两者都无 SPIR-V、无 `metal2vulkan`。`NativeMetal` 赢在无 `libLLVM` 依赖；`TurnipMetal` 赢在编译器完整性与跨 macOS 大版本抗漂移能力 |
| **macOS 27.3 系统着色器通过率** | **72.6%**（`11,353 / 15,638` 入口，`GESS/mlx.metallib` 超时；拒接 `bfloat16`/光追/曲面细分/TBDR imageblock/FC>63） | **99.87%**（`26,956 / 26,990` 函数） | **TurnipMetal 压倒性领先** |
| **命令录制与硬件层** | 自写 Rust `metal-plan`（71.6k 行）+ 自写 C++ `cpp/pm4-a740`（26.5k 行）直接发 PM4 | `driver/`（14.1k 行）→ `backend/`（3.1k 行）直接调用静态链接的 Mesa Turnip（`vkCmd*`/`tu_*`，65 枚补丁共 12.4k 行） | **NativeMetal** 在“千级小绘制游戏”场景理论上省 CPU 录制开销；**TurnipMetal** 在桌面/常规渲染实测更快（1.6 µs 录制、32 µs 提交等待、MotionMark ~4,500）且硬件勘误随 Mesa 上游演进 |
| **代码规模与复杂度** | **337,648 行**（`objc` 66.6k / `cpp` 195.4k / `rust` 71.6k / `schema` 4.1k）；单文件 `NativeAdrenoMetalV2.mm` = **54,889 行** | **24,407 行**用户态（`driver` 14.1k / `compiler` 7.2k / `backend` 3.1k）+ `kernel` 4.3k 行 + 65 枚 Mesa 补丁 | **TurnipMetal 精简近 14 倍**，单人/双 Agent 可完全读懂与排障 |
| **运行时环境变量开关** | **503 处 `getenv()`** + 按进程名特判 `nm_v2_is_window_server_proc()` | **0 处 `getenv()`**，零按应用特判 | **TurnipMetal 可靠性结构更干净**，无状态组合爆炸 |
| **Adreno 840 (SM8850P) 适配成本** | 上游**无任何 Gen8/A840 支持**；Codex 私有分叉 `5620c19` 改了 133 文件 / 8,310 行 A840 代码，后续跟上游合入冲突极高 | 上游 Mesa `freedreno`/`turnip` 原生维护 Gen8（`a8xx`）；`ag-work/turnipmetal` 仅需改 `chipID = 0x44050a31` 等 54 行补丁即可编译并通过 `26C5035r` 契约 | **TurnipMetal 对 3 Pro (A840) 及未来芯片的扩展性远高于 NativeMetal** |
| **Metal 3 / Metal 4 能力** | `supportsMTL4*` / `supportsRaytracing` / `supportsFunctionPointers` / `supportsDynamicLibraries` 均返回 **`NO`**；无网格/瓦片/稀疏/Tensor | **完整 Metal 3 + Metal 4**：硬件光追（52.4 万面 BVH 24.6 ms）、网格着色器、瓦片/imageblock、稀疏资源、函数指针、动态库、ICB、MTLTensor/ML 编码器 | **TurnipMetal 领先 1–2 代** |
| **AI / 科学计算生态** | `bfloat16` 拒绝、`mlx.metallib` 编译超时、缺 Metal 4 Tensor | **MLX（Qwen3 0.6B 75 tok/s，286 GFLOPS）、PyTorch、llama.cpp、Core ML、Vision 全通** | **TurnipMetal 完胜** |
| **本机 OPD2513 当前就绪度** | **已接入 Codex 主线内核**（`NativeAdrenoABI` v2 / Method 21），离首启进桌面最近 | 已在 `ag-work/turnipmetal` 编译验签 1.2.0 产物并过 `26C5035r` 契约，但尚未接入 `IcelandGpuPower.cpp` 真机实测 | **NativeMetal 胜在“现在就能保首启”** |

---

## 3. “NativeMetal 上限更高”这句话究竟对在哪里、错在哪里？

### 对的地方（约 20%，真实存在但门槛极高）
1. **无 Vulkan 抽象层的理论 CPU 下限**：`NativeMetal` 直接 `Metal → metal-plan → PM4`，省掉了 `TurnipMetal` 内部调用 Turnip `vkCmd*` 的薄结构封装。在“单帧几千次微小 Draw Call”的 CPU 瓶颈游戏场景下，直出 PM4 确实有更低的理论 CPU 开销（`TurnipMetal` 官方架构文档自己也坦承这一点；但在常规桌面 26 pass / 67 draw 场景下差距仅约 `0.07 ms/帧`，人体完全不可感知）。
2. **对 Apple 专有显示/内存原语的直控能力**：如 `XR10`、定制 `UBWC` 伴随缓冲与 DPU 直扫配合、`16 KiB/4 KiB` 混合页表，直写 PM4 不受 Vulkan 规范表达力限制。
3. **无 `libLLVM` 依赖**：不依赖重型 LLVM 交叉构建链，产物是单个 15 MB bundle。

### 错的地方（约 80%，对 3 Pro 团队极其致命）
1. **混淆了旧版 `AdrenoMetal`（`metal2vulkan`）与新版 `TurnipMetal`**：以为 2 Pro 还在走 4 层转译 + SPIR-V，实际上 TurnipMetal 早已重写为直编 `AIR → NIR → IR3` + 直调 Mesa Turnip，实测桌面滚动 115 fps、提交等待 32 µs，反而快于此前实测的 NativeMetal A830 移植版（67 µs）。
2. **低估了自写 Gen8/A840 硬件层 + 自写无 LLVM AIR 解析器的长期维护黑洞**：
   - Adreno 840（Gen8，3 slice，UBWC 6.0，硬件光追单元）与 Adreno 740（Gen7）在描述符、GMEM 分块、VSC、LRZ、缓存一致性上差异巨大。上游 `UniXNU/NativeMetal` 主力仍在维护 A740/A750，**3 Pro 围绕 NativeMetal 做主力，等于单枪匹马长期维护一套 33.7 万行驱动的私有 Gen8 分叉**；
   - 自写 `bitcode_reader.cpp` 每次苹果升级 macOS / Xcode AIR 版本（例如 `bfloat16` type code 23、新 Metal 4 intrinsics）都得手工追着补，而上游 LLVM 21+ 直接原生解析；
   - 补齐 Metal 4、硬件光追、网格着色器、瓦片着色器、MLX/PyTorch 所需工程量是**人年级**的，且 Mesa 社区的每一次 Gen8 优化与勘误修复都无法自动继承。
3. **单文件 5.5 万行 + 503 个开关的结构性可靠性隐患**：同样一份代码里充斥大量针对具体框架/进程名的开关与补丁，长期可靠性反而弱于“职责单一、内核统一管生命周期与 7 ms 单队列卡死恢复、用户态仅 2.4 万行”的 `TurnipMetal`。

---

## 4. 给一加平板 3 Pro（OPD2513）的明确架构决策建议

**维持“双栈共存、分阶段切换”，不要把 3 Pro 长期赌在 NativeMetal 私有分叉上：**

1. **阶段 1（当下 → 首次真机进桌面）**：**继续用 Codex 已经接好的 `NativeAdrenoMetal`** 跑通首启、WindowServer 与基础系统稳定，**绝不为了换图形栈拖慢首启**。
2. **阶段 2（进桌面后 P1 核心冲刺）**：**立刻把 `ag-work` v7 已编好的 `TurnipMetal` 1.2.0 (`13d1782c`) 通过 `gpu-backend=turnip` + `IcelandBootGuard` 2 次失败自动回退接入真机对比**，并参考同为 Adreno 840 的 `AetherMetal` 与 Mesa Gen8 补齐 OPD2513 UBWC 6.0 / GMEM 实测验收。
3. **阶段 3（商业级正式发布）**：一旦 `TurnipMetal` 1.2.0 在 3 Pro 真机上通过 360 项一致性、桌面 120/144 Hz 流畅度、MLX/PyTorch 与长稳压测，**切换 `TurnipMetal` 为 3 Pro 默认主力图形栈**，让 3 Pro 直接站上“Metal 4 + 硬件光追 + MLX/PyTorch + 99.87% 着色器覆盖 + 紧跟 2 Pro 与 Mesa 上游迭代”的高起点；同时保留 `NativeAdrenoMetal` 作为 `gpu-backend=native` 离线/无外置编译器回退方案。
