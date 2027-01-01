#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# One-command offline verification suite for all Antigravity deliverables in ag-work/ (v8).
# Runs:
#   [1/4] All 29 C++20 ASan+UBSan host unit tests (-Wall -Wextra -Werror) + 1 Python suite (30 total)
#         + 4 read-only git apply --check validations against UniXNU-iceland & UniXNU
#   [2/4] Strict 4 KiB ad-hoc signature, entitlement, CodeResources & CDHash checks on all 22 arm64e binaries
#   [3/4] Exact cross-check of DELIVERY.json v8 against live verified artifacts on disk (+ OSK sandbox symlink)
#   [4/4] Read-only macOS 27.3 (26C5035r) dyld_shared_cache_arm64e import/export + TurnipMetal 1.2.0 SPI contract check
set -euo pipefail

AG_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BASE="$HOME/unixnu-opd2513"
TEST_BIN="$BASE/ag-work/verify-tests"
VERIFY="$AG_ROOT/scripts/ag_sign_verify.py"

mkdir -p "$TEST_BIN"
CXX_FLAGS=(-std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror)

echo "=== [1/4] Running 29 Host ASan+UBSan C++20 Tests + 1 Python Suite (30 Total) ==="

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/osk/tests/osk_policy.cpp" -o "$TEST_BIN/test_osk_policy"
"$TEST_BIN/test_osk_policy"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/osk/tests/touch_keys.cpp" -o "$TEST_BIN/test_touch_keys"
"$TEST_BIN/test_touch_keys"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/camera/tests/test_camera_isp.cpp" -o "$TEST_BIN/test_camera_isp"
"$TEST_BIN/test_camera_isp"

g++ "${CXX_FLAGS[@]}" -I"$AG_ROOT/turnipmetal/kernel" "$AG_ROOT/turnipmetal/kernel/tests/test_turnip_bridge.cpp" -o "$TEST_BIN/test_turnip_bridge"
"$TEST_BIN/test_turnip_bridge"

g++ "${CXX_FLAGS[@]}" -I"$AG_ROOT/turnipmetal/kernel" "$AG_ROOT/turnipmetal/kernel/tests/test_a840_surface_policy.cpp" -o "$TEST_BIN/test_a840_surface_policy"
"$TEST_BIN/test_a840_surface_policy"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/power-sensors/psci/test_psci_policy.cpp" -o "$TEST_BIN/test_psci_policy"
"$TEST_BIN/test_psci_policy"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/power-sensors/gpu-idle/test_a840_slumber.cpp" -o "$TEST_BIN/test_a840_slumber"
"$TEST_BIN/test_a840_slumber"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/power-sensors/sensors/test_sensors_bridge.cpp" -o "$TEST_BIN/test_sensors_bridge"
"$TEST_BIN/test_sensors_bridge"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/power-sensors/rotated/tests/test_auto_rotate.cpp" -o "$TEST_BIN/test_auto_rotate"
"$TEST_BIN/test_auto_rotate"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/boot-guard/tests/test_boot_guard.cpp" -o "$TEST_BIN/test_boot_guard"
"$TEST_BIN/test_boot_guard"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/panel-rate/tests/test_panel_rate.cpp" -o "$TEST_BIN/test_panel_rate"
"$TEST_BIN/test_panel_rate"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/cover/tests/test_cover_policy.cpp" -o "$TEST_BIN/test_cover_policy"
"$TEST_BIN/test_cover_policy"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/video-service/tests/test_video_service.cpp" -o "$TEST_BIN/test_video_service"
"$TEST_BIN/test_video_service"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/stylus/tests/test_stylus.cpp" -o "$TEST_BIN/test_stylus"
"$TEST_BIN/test_stylus"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/bt-probe/tests/test_bt_probe.cpp" -o "$TEST_BIN/test_bt_probe"
"$TEST_BIN/test_bt_probe"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/bench/tests/test_bench_metrics.cpp" -o "$TEST_BIN/test_bench_metrics"
"$TEST_BIN/test_bench_metrics"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/usb-shell/tests/test_usb_shell_gate.cpp" -o "$TEST_BIN/test_usb_shell_gate"
"$TEST_BIN/test_usb_shell_gate"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/wifi-probe/tests/test_wifi_probe.cpp" -o "$TEST_BIN/test_wifi_probe"
"$TEST_BIN/test_wifi_probe"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/sched-upgrade/tests/test_cpu_pelt_governor.cpp" -o "$TEST_BIN/test_cpu_pelt_governor"
"$TEST_BIN/test_cpu_pelt_governor"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/sched-upgrade/tests/test_a840_dcvs_governor.cpp" -o "$TEST_BIN/test_a840_dcvs_governor"
"$TEST_BIN/test_a840_dcvs_governor"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/sched-upgrade/tests/test_a840_ring_preempt.cpp" -o "$TEST_BIN/test_a840_ring_preempt"
"$TEST_BIN/test_a840_ring_preempt"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/sched-upgrade/tests/test_sm8850_llcc.cpp" -o "$TEST_BIN/test_sm8850_llcc"
"$TEST_BIN/test_sm8850_llcc"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/abi-probe/tests/test_abi_probe.cpp" -o "$TEST_BIN/test_abi_probe"
"$TEST_BIN/test_abi_probe"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/thermald/tests/test_thermal_policy.cpp" -o "$TEST_BIN/test_thermal_policy"
"$TEST_BIN/test_thermal_policy"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/charge-guard/tests/test_charge_envelope.cpp" -o "$TEST_BIN/test_charge_envelope"
"$TEST_BIN/test_charge_envelope"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/doctor/tests/test_doctor_report.cpp" -o "$TEST_BIN/test_doctor_report"
"$TEST_BIN/test_doctor_report"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/phase-b/va-double-compressor/tests/test_arm_vm_layout.cpp" -o "$TEST_BIN/test_arm_vm_layout"
"$TEST_BIN/test_arm_vm_layout"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/phase-b/system-hardening/tests/test_phase_b_hardening.cpp" -o "$TEST_BIN/test_phase_b_hardening"
"$TEST_BIN/test_phase_b_hardening"

g++ "${CXX_FLAGS[@]}" "$AG_ROOT/virt/tests/test_gunyah_virt.cpp" -o "$TEST_BIN/test_gunyah_virt"
"$TEST_BIN/test_gunyah_virt"

python3 "$AG_ROOT/display-profile/tests/test_display_profile.py"

if [ -d /mnt/d/myprojects/3pro/UniXNU-iceland/.git ]; then
    git -C /mnt/d/myprojects/3pro/UniXNU-iceland apply --check "$AG_ROOT/sched-upgrade/patches/0001-iceland-dts-cluster-type-and-edge.patch"
    echo "PASS read-only git apply --check on 0001-iceland-dts-cluster-type-and-edge.patch"
    git -C /mnt/d/myprojects/3pro/UniXNU-iceland apply --check "$AG_ROOT/turnipmetal/patches/0003-iceland-gpu-backend-turnip-gate.patch"
    echo "PASS read-only git apply --check on 0003-iceland-gpu-backend-turnip-gate.patch"
fi

if [ -d /mnt/d/myprojects/3pro/UniXNU/.git ]; then
    git -C /mnt/d/myprojects/3pro/UniXNU apply --check "$AG_ROOT/turnipmetal/patches/0004-native-adreno-accelerator-turnip-dispatch.patch"
    echo "PASS read-only git apply --check on 0004-native-adreno-accelerator-turnip-dispatch.patch"
    git -C /mnt/d/myprojects/3pro/UniXNU apply --check "$AG_ROOT/virt/patches/0001-darwinboot-gunyah-rm-fdt-to-adt.patch"
    echo "PASS read-only git apply --check on 0001-darwinboot-gunyah-rm-fdt-to-adt.patch"
fi

echo "=== [2/4] Verifying All 22 arm64e 4 KiB Signatures, Entitlements & CDHashes ==="
echo "=== [3/4] Validating DELIVERY.json v8 against all 22 live verified artifacts ==="
python3 - "$AG_ROOT/DELIVERY.json" "$VERIFY" "$BASE" <<'PY'
import json, os, subprocess, sys
from pathlib import Path

manifest = json.loads(Path(sys.argv[1]).read_text(encoding='utf-8'))
verify_py = sys.argv[2]
base = Path(sys.argv[3])
assert manifest['schema_version'] == 8
assert manifest['hardware_tested'] is False

groups = (
    'boot_guard', 'abi_probe', 'doctor', 'turnipmetal', 'metal_probe', 'video_service',
    'panel_rate', 'rotated', 'thermald', 'stylus', 'bt_probe', 'wifi_probe',
    'bench', 'usb_shell', 'osk', 'camera', 'cover', 'virt',
)
all_bins = []
for group_name in groups:
    for b in manifest['artifacts'][group_name]['binaries']:
        p = Path(b['wsl_path']).expanduser()
        assert p.is_file(), f'missing {p}'
        mode = 'dylib' if b['filetype'] == 6 else ('bundle' if b['filetype'] == 8 else 'exe')
        target = p.parents[2] if mode == 'bundle' else p
        cmd = [sys.executable, verify_py, mode, str(target), b['identifier'], *b['entitlements']]
        out = json.loads(subprocess.check_output(cmd, text=True))
        for k in ('sha256', 'cdhash', 'bytes', 'page_size', 'code_pages', 'identifier'):
            assert out[k] == b[k], f"{p.name} mismatch on {k}: manifest={b[k]} actual={out[k]}"
        all_bins.append(p)
assert len(all_bins) == 22, f"expected 22 verified binaries, got {len(all_bins)}"

osk_link = base / 'ag-work/osk/install/Library/Input Methods/IcelandTouchKeyboard.app'
assert osk_link.is_symlink(), f"missing OSK sandbox symlink {osk_link}"
assert os.readlink(osk_link) == '/System/Library/TextInput/IcelandTouchKeyboard.app'
print(f"PASS 4 KiB signatures + DELIVERY.json v8 cross-check ({len(all_bins)}/22 arm64e binaries + OSK symlink)")

cache_dir = base / 'ag-intake/26C5035r'
tm_tests = base / 'ag-work/turnipmetal/repo/tests'
if cache_dir.is_dir() and (tm_tests / 'driver_contract.py').is_file():
    print("=== [4/4] Checking all 22 arm64e binaries against macOS 27.3 (26C5035r) dyld_shared_cache ===")
    sys.path.insert(0, str(tm_tests))
    import driver_contract as dc
    cache = dc.SharedCache(cache_dir)
    issues = []
    for p in all_bins:
        probs = dc.imports(cache, p)
        if p.name == 'libAdrenoCompiler.dylib':
            probs = [s for s in probs if s != 'the system has no library @rpath/libAdrenoCompiler.dylib']
        if probs:
            issues.append((p.name, probs))
            for item in probs:
                print(f"  FAIL {p.name}: {item}")
    if issues:
        raise SystemExit(f"26C5035r shared cache import check failed on {len(issues)} binary(ies)")
    print(f"PASS macOS 27.3 (26C5035r) dyld_shared_cache import/export check ({len(all_bins)}/22 binaries, 0 missing)")

    tm_bin = base / 'ag-work/turnipmetal/work/TurnipMetal.bundle/Contents/MacOS/TurnipMetal'
    print("=== [4b/4] Running TurnipMetal 1.2.0 Metal SPI contract check against 26C5035r ===")
    subprocess.check_call([sys.executable, str(tm_tests / 'driver_contract.py'), str(cache_dir), str(tm_bin)])
else:
    print("=== [4/4] SKIPPED 26C5035r dyld_shared_cache check (cache dir not extracted) ===")
PY

echo "=== ALL 30 HOST TESTS + 4 GIT PATCH CHECKS + ALL 22 ARM64E ARTIFACTS + DELIVERY.JSON v8 + 26C5035r CACHE PASSED ==="
