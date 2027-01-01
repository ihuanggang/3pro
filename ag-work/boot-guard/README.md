# OPD2513 Dual-Slot Boot Failback Guard (`ag-work/boot-guard`)

双槽 4 KiB 掉电原子启动失败回退保护器，共享单一零依赖头文件 `IcelandBootGuard.h`（UEFI / XNU / Linux 独立恢复 / macOS 用户态字节级一致），提供**多级自动回退**：

1. `TurnipMetal` 连续 2 次未确认进入桌面 -> 自动降级回安全默认 `NativeAdrenoMetal`（并置 `TURNIP_TRIPPED`，防止循环卡死）；
2. `NativeAdrenoMetal` 连续 2 次未确认 -> 自动切入独立 RAM 恢复环境；
3. UEFI 启动器或独立恢复连续 2 次未确认 -> 自动回退原厂 Android。

- **复现构建**：`bash /mnt/d/myprojects/3pro/ag-work/boot-guard/build_boot_guard_wsl.sh`
- **已签名产物**：`/usr/local/libexec/iceland-boot-confirm`（41,680 B，9×4K 页，CDHash `8d42fc106c29fbb301495cde04697859dec5b055`）+ `org.unixnu.iceland.boot-confirm.plist`
- **已吸收 Codex `ag-intake` 审计加固**：`--status` 严格只读打开（`O_RDONLY`，绝不创建或扩展短文件）；`storeWrite` 强制校验 `F_FULLFSYNC` 与 `fsync` 返回值；新增 `ICELAND_BG_FLAG_SINGLE_OS_ONLY` 单系统模式，耗尽后停在已验证独立恢复环境而不假设 Android / B 槽可启动。
- **常用命令**：
  - `iceland-boot-confirm --status`
  - `iceland-boot-confirm --arm-turnip` / `--arm-native` / `--request-recovery`
  - `iceland-boot-confirm --confirm --grace 25`（LaunchDaemon 自动执行，校验 `AGXAccelerator` 与图形会话就绪后才清零计数）
