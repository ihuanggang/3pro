# OPD2513 Bluetooth LE / Classic / A2DP 验收探针（`ag-work/bt-probe`）

面向 WCN7850/WCN7860 蓝牙子系统的真机自动化验证工具：
- `iceland-bt-probe status`：控制器开关/地址、已配对设备与当前 CoreAudio A2DP 音频设备；
- `iceland-bt-probe le-scan [SEC] [--match NAME]`：BLE 广播扫描、按名连接、GATT 服务发现与 ATT MTU 读取；
- `iceland-bt-probe classic-scan [SEC]`：Classic 蓝牙设备查询（RSSI / COD / MAC）；
- `iceland-bt-probe a2dp-tone [SEC]`：向已连接蓝牙耳机输出 440 Hz 正弦波验证 A2DP 音频链路。

- **复现构建**：`bash /mnt/d/myprojects/3pro/ag-work/bt-probe/build_bt_probe_wsl.sh`
- **已签名产物**：`/usr/local/bin/iceland-bt-probe`（76,720 B，17×4K 页，CDHash `51601812bfc91f4ddf39f5e18b936ffb2fcaa253`）
- **权限**：`com.apple.private.security.no-container`、`com.apple.private.tcc.allow`（`["kTCCServiceBluetoothAlways"]`）
