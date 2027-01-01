# OPD2513 紧急 macOS USB 救援终端（`ag-work/usb-shell`）

移植自 2 Pro `userland/usb-shell/sm8750-usb-shell.c`：
- 仅在 `kern.bootargs` 显式包含 `iceland-usb-shell=1`（或 `sm8750-usb-shell=1`）时工作，普通生产启动立即退出码 `0`（配合 `SuccessfulExit=false`，零常驻、零轮询、零 CPU 占用）；
- 严格使用 `select()`（规避 XNU `cdevsw` `poll()` 返回 `POLLNVAL` 死循环），且仅对 PTY master 置 `O_NONBLOCK`（规避 `TTYHOG` AB-BA 死锁并防止 USB 设备非阻塞丢字节）。

- **复现构建**：`bash /mnt/d/myprojects/3pro/ag-work/usb-shell/build_usb_shell_wsl.sh`
- **已签名产物**：`/usr/local/libexec/iceland-usb-shell`（40,384 B，9×4K 页，CDHash `87ca479e192dd4b55b111a96074dea98f1da2932`）+ `org.unixnu.iceland.usb-shell.plist`
