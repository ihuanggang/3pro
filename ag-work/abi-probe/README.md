# OPD2513 macOS 27.3（`26C5035r`）内核/用户态 ABI 核验工具（`iceland-abi-probe`）

面向首启真机桌面的一键 15 项 ABI 验收 CLI：
- **Darwin 26 / macOS 27.3 系统调用（9 项）**：`pipe2`（`O_CLOFORK`/`EINVAL`）、`dup3`、`fcntl(F_SETFD, FD_CLOFORK)`、`F_DUPFD_CLOFORK`、`guarded_open_np` 保 `CLOFORK`、`getumask`、`fchflagsat`、`fsctlat(FSOPT_RESOLVE_BENEATH)`、`guarded_ftruncate_np`。
- **OPD2513 硬件与内核契约（6 项）**：`vm16k_pagesize`（16 KiB 用户页视图）、`mmap_wx_16k`、`smp_8core`（SM8850P 6M+2P 全部在线）、`memsize_12g`、`timebase_monotonic`、`arm64e_pac_indirect`。

支持人类可读摘要与 `--json` 机器输出，全部 Darwin 26 新增符号均通过 `dlsym` 解析以保持零缺失链接。
