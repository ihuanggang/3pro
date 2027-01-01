# OPD2513 主动手写笔套件与 NT36536 笔协议内核桥接（`ag-work/stylus`）

经实机 `inputs/live.dts` 与 `UniXNU-iceland/package/touch/IcelandTouchBoard.h` 核实，OnePlus Pad 3 Pro（OPD2513）与 OnePlus Pad 2 Pro 共用**完全相同的 Novatek `NT36536` 级联触控芯片**（`event_buf = 0x130900`、`host_cmd = 0x130950`、面板逻辑坐标 `24000 × 33920`），以及相同的一加 / OPPO 主动笔 BLE GATT 协议（`18092DBC-2A69-11EC-8D3D-0242AC130003`）。

本目录同时交付**用户态完整伴侣应用 + CLI** 与 **可直接接入 `UniXNU-iceland/package/touch/` 的零依赖 NT36536 内核笔帧解码头文件**。

## 已验证产物（WSL2 `~/unixnu-opd2513/ag-work/stylus/install/`）

复现构建：
```bash
bash /mnt/d/myprojects/3pro/ag-work/stylus/build_stylus_wsl.sh
```

| 目标路径 | Identifier | 大小 | 4K 页 | SHA-256 | CDHash (40-hex) | 权限 |
|---|---|---:|---:|---|---|---|
| `/Applications/IcelandPen.app` | `org.unixnu.iceland.pen` | 76,848 B | 18 | `a08a4e8e57eef44c3cd49672157d31ed2dfa8aaea98038d5cc03aff6b510bf62` | `7b1f3244e6a4e786e3d3d4e63927c88ffc2b1f9a` | `com.apple.private.tcc.allow` (`["kTCCServiceBluetoothAlways"]`) |
| `/usr/local/bin/iceland-pen` | `org.unixnu.iceland.pen.cli` | 41,168 B | 9 | `f015ee49fb77473cc3e67d7e1e243b81f534b6c44569be46a59544814348e3a1` | `7272ee3a61792863ef8a6882def23f3b11d47c7a` | — |
| `/Library/LaunchAgents/org.unixnu.iceland.pen.plist` | LaunchAgent (`Aqua`) | — | — | — | — | — |

## 核心特性与联动

1. **自动 BLE 发现与 120 Hz 链路激活**：识别 `OnePlus Pencil` / `OnePlus Stylo` / `OPPO Pencil` / `realme Pencil`，按固件前缀（`4857` / `4D45` / `4D45.03` / `5357.01` / `4D45.04` / `4D45.05`）自动映射 NT36536 扫描模式 `1..6`，写入 `IcelandPenType` 与 `IcelandPenInUse`（同时兼容旧名 `ErhaiPenType`/`ErhaiPenInUse`）。
2. **与 `iceland-panel-rate` 自动联动**：当手写笔在手（`IcelandPenInUse = true`）时，`iceland-panel-rate` 自动临时将 144 Hz 屏幕降至 120 Hz，避免 144 Hz 扫描干扰 NT36536 笔接收；放下或吸附充电后自动恢复用户原刷新率。
3. **外接显示器光标拉回**：监听 `NSEventMaskTabletProximity`，笔尖靠近时若光标在外接屏，自动归位至内屏。
4. **给 Codex 的 NT36536 内核接线规格（[Nvt36536PenBridge.h](Nvt36536PenBridge.h)）**：
   - `UniXNU-iceland/package/touch/IcelandNvtProtocol.c` 当前从 `0x130900` 读取 `65` 字节（10 指触控）；启用手写笔时仅需在笔扫描开启状态读 `120` 字节，直接调用 `iceland::stylus::decodePen(raw, 120, sample)` 解出偏移 `65..78` 的 14 字节笔帧（含校验和、16384 / 4096 级压感、悬停距离、倾角 X/Y、侧键与橡皮擦），配合 `mapPen`、`PenRange`（100 ms 离屏看门狗）、`PenTracker` 和无浮点 `unitFloatBits` 派发 HID Tablet 事件；
   - 切换扫描类型时调用 `sendScanModeCommand(penType, ...)` 向 `event_buf + 0x50`（`0x130950`）发送 `{0x7f, sub}`（`0x11/0x10/0x12/0x13/0x15/0x18/0x19`）；
   - OPD2513 磁吸无线笔充芯片为 `live.dts` L26533 的 `oplus,wls-tx-mt5806`（I2C `@0x2b`，`wls_int_gpio = 0xa9`），待后续无线充驱动发布 `IcelandPenCharger`（`PenCharger.Attached`）后，本应用将自动实现吸附停扫、取笔唤醒。

## 真机验收命令

```bash
iceland-pen status
iceland-pen on 3   # 手动指定 OnePlus Pencil Pro (4D45.03) 扫描模式
iceland-pen off
```
