# 独立代码审查记录 #2（2026-12-31）：`IcelandBootBSwitch` 256 GB/槽位缺陷与 `ram-usb` 复核

本文件由 Antigravity 在只读隔离模式下生成，供 Codex 在 P0 独立恢复与双系统切换阶段参考。

---

## 1. 高危发现：`UniXNU-iceland/package/power/IcelandBootBSwitch.c` 存在两处 12G+256G / A 槽硬编码缺陷

### 缺陷 1（确认）：`SDA_TOTAL_SECS` 硬编码为 512 GB 容量，在 256 GB 机型读取备份 GPT 越界报错
- **代码位置**：`UniXNU-iceland/package/power/IcelandBootBSwitch.c` L37、L141
  ```c
  #define SDA_TOTAL_SECS      124444672ULL   // 124,444,672 * 4096 = 509.7 GB (512 GB 机型)
  ...
  uint64_t abs_lba = (sec_idx < 8ULL) ? sec_idx : (SDA_TOTAL_SECS - 8ULL + (sec_idx - 8ULL));
  ```
- **实机事实**（已由 `preparation/experimental/ram-ufs/identity/README.md` 核实）：
  本机 12 GB + 256 GB OPD2513 的 UFS LUN 0 总扇区数为 **`61,853,696`**（`253.35 GB`），而非 `124,444,672`。
- **实际影响**：任何读取 `/dev/iceland_sdagpt` 后 32 KiB（备份 GPT，`sec_idx = 8..15`）的操作都会向 LUN 0 发起 `LBA 124444664..124444671` 越界读，直接返回 `EIO`。
- **建议修复**：
  读取 LBA 1（Primary GPT Header），校验签名 `"EFI PART"` 后解析 offset `32` 处的 `alternate_lba`（小端 `uint64_t`），确认 `alternate_lba >= 7` 后以 `(alternate_lba + 1ULL - 8ULL) + (sec_idx - 8ULL)` 计算备份 GPT LBA（或直接查询 `native_ufs` LUN 0 动态总块数），即可自动兼容 256 GB / 512 GB / 1 TB 全系容量。

### 缺陷 2（确认）：`IcelandBootBSwitch.c` 与 `PadSwitchAndroid` 硬编码 LUN 4 `boot_b`，与本机 A 槽现状冲突
- **代码位置**：
  - `UniXNU-iceland/package/power/IcelandBootBSwitch.c` L4、L73：`opd_ufs_bootb_init()` 写死校验 LUN 4 `boot_b`（注释写 `LBA 379830..404405`）；
  - `UniXNU-iceland/tools/PadSwitchAndroid/main.m` L156、L252、L284：硬编码 `/dev/iceland_bootb` 与 `/usr/local/bin/unixnu-switch-bootb`。
- **实机事实**：本机当前运行在 **A 槽（`boot_a` / `recovery_a`）**。若后续正式部署继续沿用 A 槽或支持 A/B 动态槽位，直接运行现行 `PadSwitchAndroid` 会检查/擦写非激活槽 `boot_b`，无法切回当前激活槽的 Android，甚至产生误导性“已是原厂 Android”提示。
- **建议修复**：由 UEFI / DT `androidboot.slot_suffix`（或 LUN 4 GPT 活动标志）在内核动态解析当前激活的 `boot_a` / `boot_b`，并对外暴露槽位无关的活跃引导分区设备（或在 `status` 中显式报告 `ACTIVE_SLOT=a|b` 并拒绝写错槽位）。

---

## 2. 复核 `preparation/experimental/ram-usb/`（候选包 `c45b9b9d`）

- **审查对象**：`launch.c`、`init.c`、`test_init.py`、`boot-review/README.md`、`README.md`
- **总体评价**：**工程纪律非常高**——ARM64 启动交接边界检查、双轮模块 SHA-256 校验、固定白名单 syscall、Unicorn 指令级模拟 + PTY 端到端故障注入均非常扎实。
- **重点核验点**：
  1. `init.c` L105 `mknodat(..., "/dev/ttyGS0", 0020600, m << 8)`：Linux `new_decode_dev` 对 `minor == 0` 且 `major <= 4095` 编码准确；且 `boot-review/README.md` L10 已实证本机原厂内核未启用 `CONFIG_DEVTMPFS`，不会因 `/dev/ttyGS0` 预存在触发 `-EEXIST`。
  2. `init.c` L110 `t.control = 0x8b0 | 0x1002`：对应 `CLOCAL|CREAD|CS8|B115200`（八进制 `010002 == 0x1002`），AArch64 `termios` 36 字节 ABI 正确。
  3. **一处小加固建议**（`init.c` L159–162）：当 150 s 看护期超时 `PID 1` 发送 `SIGKILL` (`S(129, child, 9, 0)`) 终止子进程后，建议补一个短循环 `wait4` (`S(260, child, &status, 1)`) 确认子进程彻底退出并释放 `/dev/ttyGS0` 引用计数，再写 `G "/UDC" = "\n"` 解绑 UDC，可避免极端情况下 `f_acm` / `dwc3` 解绑竞态。
  4. **`ram-ufs/modules/results.log` 注意点**：`ufs-qcom.ko` 拉入了 `ufs-oplus-dbg.ko` 及 5 项 Oplus 调度模块（`oplus_bsp_sched_assist` / `frame_boost` / `task_overload` / `sched-walt` / `cpufreq_bouncing`），且 `results.log` 已诚实标注 `LIMIT EFI partition enumeration and vendor SCSI operations outside user-space read list`。后续进入只读扇区身份识别实测时，建议继续保持严格不挂载任何块分区、不触发 `ufs_oplus_ioctl` 写路径的纪律。
