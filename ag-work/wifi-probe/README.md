# OPD2513 WCN7860 Wi-Fi 2.4/5/6 GHz 验收探针（`ag-work/wifi-probe`）

面向 OPD2513 `WCN7860`（`en0`）的轻量无线验收 CLI（默认隐私脱敏，不输出任何 SSID/BSSID）：
- `iceland-wifi-probe status [en0]`：检查 BSD `en0` UP/RUNNING/IPv4/IPv6 与 `CoreWLAN` 开关、频段（2.4/5/6 GHz）、信道、RSSI 分级、噪声与协商速率（Mbps）；
- `iceland-wifi-probe scan [en0]`：按 2.4 / 5 / 6 GHz 分频段统计可见 AP 数量，用于快速验证 5 GHz / 6 GHz 扫频与射频通路。

- **复现构建**：`bash /mnt/d/myprojects/3pro/ag-work/wifi-probe/build_wifi_probe_wsl.sh`
- **已签名产物**：`/usr/local/bin/iceland-wifi-probe`（56,864 B，13×4K 页，CDHash `e9da8e3342f882152f62cc5101b13aca95f04bc9`）
