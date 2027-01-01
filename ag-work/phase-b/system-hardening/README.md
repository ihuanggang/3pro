# Phase B2 — System Hardening Kits (Sleep, Input, UFS, Display, Wi-Fi, BT, Keystore)

Ports **16 high-value commercial reliability fixes** from `yzddmr6/onepluspad-2pro-macos` v1.2.0 into freestanding, zero-heap, ASan+UBSan-verified C++20 headers ready for direct Codex adoption in `UniXNU-iceland` / `UniXNU`.

## Complete Commit-to-Target Map

| Header | Upstream SHA | Bug Fixed | OPD2513 Integration Target |
|---|---|---|---|
| `IcelandSleepHardening.h` | `0ce6e8e9` | Empty USB-C port DRP toggling wakes tablet after 10 s | `UniXNU-iceland/package/power/IcelandSleep.cpp` (`TypecPowerState`) |
| `IcelandSleepHardening.h` | `22037e08` | Cover battery report wakes sleeping tablet every 1% | `IcelandSleep.cpp` + PDC keyboard wake (`CoverKeyWakeFilter`) |
| `IcelandSleepHardening.h` | `294ca6c0` | Second sleep within 240 s of wake triggers 32 s Gunyah WDT reset | `IcelandSleep.cpp` + `iceland-shutdown-watchdog.patch` (`SleepWatchdogController`) |
| `IcelandSleepHardening.h` | `b6ccceb6` | IPCC doorbell while holding power key wedges CPU 0 GIC interrupts | `IcelandSleep.cpp` (`evaluatePendingIrq` + `PowerKeyReleaseWait`) |
| `IcelandSleepHardening.h` | `664600c3` | System sleep leaving display powered causes blank/corrupt wake on CX collapse | `IcelandDpuDirect.cpp` + `IcelandGpuPower.cpp` (`runUnconditionalDisplaySleep`) |
| `IcelandInputStoragePolicy.h` | `cd0f0109` | Screenshot chord resets first button's 32 ms debounce | `IcelandButtonsProbe.cpp` (`PerKeyDebounce`) |
| `IcelandInputStoragePolicy.h` | `f505b9c7` | Key-release double-boosts CPU/GPU/Display clocks | Keyboard cover HID report path (`shouldBoostKeyboardReport`) |
| `IcelandInputStoragePolicy.h` | `703cf3ef` | Background Perf UFS I/O wakes/boosts Prime cluster needlessly | UFS + `IcelandCpuPeltGovernor.h` (`StorageClusterBoost`) |
| `IcelandInputStoragePolicy.h` | `f2091122` | Deferred sleep recovery + wake recovery double-reset leaves UFS IRQ masked | `UniXNU/drivers/Ufs/` (`UfsRecoveryGate`) |
| `IcelandInputStoragePolicy.h` | `346c7e3f` | Refresh-rate mode change flashes black bars / torn frames | `NativeGopDisplay` swap timeline (`ModeChangeSwapTimeline`) |
| `IcelandInputStoragePolicy.h` | `2dda2577` | Failed wake-time refresh change desyncs macOS reported rate | `IcelandDpuDirect.cpp` + `NativeGopDisplay` (`TruthfulPanelMode`) |
| `IcelandNetKeystorePolicy.h` | `3b176168` | Concurrent `airportd` scan readers collide (`-3902` / truncated list) | Wi-Fi Apple80211 scan list (`PerThreadScanRegistry`) |
| `IcelandNetKeystorePolicy.h` | `84dc5c51` | Timed-out firmware name scan counted as valid empty scan | Wi-Fi name-scan state (`NameScanState`) |
| `IcelandNetKeystorePolicy.h` | `cbb71e97` | AP reconfigured from WPA2/3 to Open cannot be joined (stale RSN IE) | Wi-Fi WMI beacon merge (`mergeScanBeaconSecurity`) |
| `IcelandNetKeystorePolicy.h` | `9eb8d9f9` | Refused HCI LE Set Random Address still used by next LE Scan | Bluetooth HCI shim (`BtRandomAddrTracker`) |
| `IcelandNetKeystorePolicy.h` | `a040eef8` | Passwordless local account never fires `first_unlock` (breaks widgets/Music/Siri) + salt-cached wake fast-reject | `UniXNU/drivers/AppleKeyStoreState/` (`DeviceKeybagUnlockPolicy`) |

## Verification Status
- Host ASan+UBSan suite: `ag-work/phase-b/system-hardening/tests/test_phase_b_hardening.cpp` (compiled `-std=c++20 -O1 -fsanitize=address,undefined -Wall -Wextra -Werror`).
- **Hardware tested**: `false` (offline policy verification complete; ready for Codex kernel/driver integration).
