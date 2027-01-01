# OPD2513 热压力与低电量守护进程（`iceland-thermald`）

根权限 `LaunchDaemon`（`/usr/local/libexec/iceland-thermald` + `org.unixnu.iceland.thermald.plist`）：
- 读取主线 `IOPMPowerSource` 发布的实机 SM8850P 温度遥测（`CpuMTempDeciC`、`CpuPTempDeciC`、`GpuTempDeciC`、`Temperature`）；
- 通过纯 C 滞回状态机 [ThermalPolicy.h](ThermalPolicy.h)（与 `IcelandThermalLevel.cpp` 完全一致的芯片 `90/105/112 °C` 与电池 `41/45/51 °C` 阶梯滞回，永不发布导致意外强制休眠的 `Sleeping` 档）同步到 `com.apple.system.thermalpressurelevel`；
- **v7 审计加固（对应 Codex `ag-v6/thermal` 复核）**：
  - 彻底解耦观察滞回状态与 `notifyd` 送达确认状态；`notify_set_state` 失败即终止本轮、绝不调用 `notify_post`；部分成功触发强制对账并启用 1 s → 30 s 指数退避重试；
  - 实施四通道 `fresh_direct_mask` 新鲜直读门控（服务消失、样本过期、或 `battery=2` 30 °C 后备值均标为 `unknown`，永不降级或误发 `nominal`；若存在已验证的直读高温源，仍可故障安全向上报警）；
- 支持 `--once` / `--json` 单次诊断输出（明确区分 `service_present`、`telemetry_complete`、`provenance_explicit` 与 `policy_status`）。
- **已签名产物**：`/usr/local/libexec/iceland-thermald`（58,640 B，13×4K 页，CDHash `10312b38fbd95e216a13d6b0dc1b59c88a6bd61a`）。
