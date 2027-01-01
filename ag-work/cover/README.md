# OPD2513 Smart Keyboard Cover Companion (`ag-work/cover`)

移植 `onepluspad-2pro-macos` v1.2.0 `userland/cover`（含 `e54a3d16`：`state==3` 充电判定、抑制非充电 `0%` 虚假电池、蓝牙 VID/PID `0x22d9/0x3869` 改名去重）并适配 OnePlus Pad 3 Pro（OPD2513）：
- 监听 `IcelandPogoKeyboard` / `IcelandPogoCover` / `ErhaiKeyboard` IORegistry 服务；
- 键盘盖贴合后自动发起 BLE 发现与回连（匹配名称或硬件 VID/PID），实现拔下键盘盖后继续蓝牙无线打字；
- 贴合时通过 `IOPSCreatePowerSource` 将键盘盖电量与充电状态写入 macOS 原生电池小组件，蓝牙直连已上报时自动去重。

- **复现构建**：`bash /mnt/d/myprojects/3pro/ag-work/cover/build_cover_wsl.sh`
- **已签名产物**：`/usr/local/libexec/iceland-cover`（59,648 B，14×4K 页，CDHash `e3913cf831f8ac012feb6994bd1f5e8463262679`）+ `org.unixnu.iceland.cover.plist`
- **权限**：`com.apple.private.tcc.allow` (`["kTCCServiceBluetoothAlways"]`)、`com.apple.private.iokit.powersource-control`
