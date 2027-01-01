# OPD2513 Metal Reliability Verifier & NativeMetal vs TurnipMetal A/B Benchmark (`ag-work/metal-probe`)

面向 `NativeAdrenoMetal` 与 `TurnipMetal` 双图形栈的标准化验收与对比工具，融合 2 Pro 的 4 项核心可靠性压力测试 + 标准化 JSON 性能基准：

- `iceland-metal-probe discover`：检查 `AGXAccelerator` IORegistry 属性、严格校验两个 `.bundle` 嵌套签名、`MTLCopyAllDevices` 与 Metal 3 / 光追 / 动态库能力；
- `iceland-metal-probe surface-sync`：512×512 CPU↔GPU IOSurface 8 轮缓存一致性压力测试（精准区分 stale source / stale target）；
- `iceland-metal-probe tg-barrier`：32..1024 线程组 9 种形状共享内存与 `threadgroup_barrier` 校验；
- `iceland-metal-probe pass-hazard`：4 类多 Pass 纹理写后读冒险（Compute→Compute、同 Encoder 连续 Dispatch、Compute→Sample、Render→Compute）；
- `iceland-metal-probe gpu-hang`：主动触发死循环 Shader，验收看门狗重启 GPU 后同一设备可恢复执行；
- `iceland-metal-probe bench`：输出 JSON（冷编译毫秒、FP32 ALU GFLOPS、32 MiB 共享缓冲区拷贝 GB/s、1024² Blit GB/s、1080p 渲染填充率 MPix/s、提交往返延迟 µs）；
- `iceland-metal-probe all`：一键跑完除 `gpu-hang` 外的全部检测与基准。

- **复现构建**：`bash /mnt/d/myprojects/3pro/ag-work/metal-probe/build_metal_probe_wsl.sh`
- **已签名产物**：`/usr/local/bin/iceland-metal-probe`（75,504 B，17×4K 页，CDHash `77233af96ebfebfd7dbcb61ec9abb9e3f00d4b85`）
