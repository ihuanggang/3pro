# OPD2513 商业级充电保护与 80% 桌面旁路模式策略（`ag-work/charge-guard`）

无堆、无浮点的独立内核策略头文件 [IcelandChargeEnvelope.h](IcelandChargeEnvelope.h)（配套宿主 `ASan+UBSan` 单测 [test_charge_envelope.cpp](tests/test_charge_envelope.cpp)），面向主线 `IcelandBatteryProbe.cpp` 与 `IcelandSuperVooc.cpp` 提供：

1. **80% 桌面供电养护模式（Bypass Hold）**：平板长期插 USB-C DP 当桌面主机使用时，充到 80% 自动暂停电芯充电改由电源直供，掉回 75%（5% 滞回）才恢复，支持单次满电 `oneShotFull`（充满或拔线自动清零）。
2. **6 区间 JEITA 温压流保护包络**：`< 5 °C` / `>= 45 °C` 立即硬停充；`38–44 °C` 降流并钳位 `4130 mV` CV；`21–38 °C` 区分双南芯 `SC8547D`（6.1 A / ~67 W）与单芯片（4.0 A / ~44 W）。
3. **安全联锁与 LCF 满电截止**：USB Host OTG 禁止电荷泵、VBAT `>= 4560 mV` OVP 立即断充、传感器异常失败闭合到安全 `5 V / 1 A` USB 档、连续 6 次低流高压触发 LCF 满电截止。
