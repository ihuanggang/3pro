"""Exercise the actual driver decision blocks on a Linux host without XNU I/O."""
from pathlib import Path
import ctypes as C
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1] / "package"
cpu = (root / "power/IcelandCpuFreqProbe.cpp").read_text()
gpu = (root / "adreno840/IcelandGpuPower.cpp").read_text()
battery = (root / "power/IcelandBatteryProbe.cpp").read_text()


def section(text, start, end):
    left = text.index(start)
    return text[left:text.index(end, left)]


# Compile the same expressions as the drivers. Supply only the surrounding hardware state.
code = """
using uint32_t = unsigned;
using int32_t = int;
using uint64_t = unsigned long long;
""" + section(battery, "static uint64_t thermalSample(", "inline void put32") + """
extern "C" int sample_at(int raw, uint64_t start, uint64_t now) {
    return thermalReading(thermalSample(raw, start), now);
}
extern "C" unsigned cpu_step(unsigned d, unsigned old, int die, int battT,
                             unsigned pMode, bool thUnlock, bool held, bool allowClimb) {
    uint32_t thermalCap[2] = {old,old}, domTarget[2] = {32,32};
    uint32_t severeFloorLvl[2] = {24,24}, floorLvl[2] = {27,27}, lpmCapLvl[2] = {19,15};
    int temp[2] = {die,die};
    uint64_t hotHoldUntilNs[2] = {held,held}, tNs = 0;
""" + section(cpu, "constexpr int32_t  kHotDeci", "// Standard ARM SCMI") + section(
    cpu, "int32_t effEmerg ", "for (unsigned d = 0; d < scanDomains;"
) + section(cpu, "uint32_t cap = thermalCap[d];", "if (cap != thermalCap[d])") + """
    return cap;
}
extern "C" unsigned request(unsigned d, unsigned cur, unsigned want, unsigned effCap,
                            unsigned mode, bool gpuHeavy, unsigned hold) {
    uint32_t domCur[2] = {cur,cur}, downHold[2] = {hold,hold}, curUtil = 100;
    bool perfHigh = mode == 2, perfMax = mode == 3, lpmActive = mode == 0;
    bool bootBoost = false, inputBoost = false;
    unsigned iceland_thermal_unlock = 0;
    int gSocMaxTempDeci = 940;
""" + section(cpu[cpu.index("// Fallback if kernel telemetry"):],
              "if (__atomic_load_n(&iceland_thermal_unlock", "if (want != domCur[d])") + """
    return want;
}
extern "C" unsigned gpu_step(unsigned thermalTop, int gpuT, int cpuT, int battT,
                             unsigned pMode, bool thUnlock) {
    unsigned emergFloor = 11, warmFloor = 14, thermalFloor = 16, topMax = 18;
    int effGpuT = gpuT > -1000 ? gpuT : cpuT;
""" + section(gpu, "int32_t gEmerg =", "\n            }\n        }\n        const uint32_t perfMode") + """
    return thermalTop;
}
"""

with tempfile.TemporaryDirectory() as td:
    lib = Path(td) / "policy.so"
    subprocess.run([os.getenv("CXX", "g++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-nostdlib", "-fPIC", "-shared", "-O2", "-x", "c++", "-", "-o", lib],
                   input=code, text=True, check=True)
    policy = C.CDLL(str(lib))
    policy.sample_at.argtypes = [C.c_int, C.c_uint64, C.c_uint64]
    start = (1 << 32) - 100
    for raw, deci in [(315,315),(3150,315),(445,445),(4450,445),(-100,-100),
                      (0,-1000),(9001,-1000),(-4001,-1000)]:
        for age in [0, 15000, 20000, 20001, -1]:
            assert policy.sample_at(raw,start,start+age) == (deci if 0 <= age <= 20000 else -1000)
    assert battery.count('__atomic_store_n(&gThermalSample, 0ULL')==2
    for mode in range(4):
        for old in range(11,19):
            assert policy.gpu_step(old,500,-1000,380,mode,0)==11
    print('PASS 40 battery sample cases, timeout and channel reset hooks, 32 missing CPU telemetry cases')
    checks = 0
    for mode in range(4):
        for d in (0, 1):
            for old in range(1, 33):
                for ceiling in range(1, 33):
                    for heavy in (0, 1):
                        limit = min(ceiling, 20-d) if heavy and mode <= 1 else ceiling
                        for hold in (0, 40):
                            requested = policy.request(d, old, 32, ceiling, mode, heavy, hold)
                            assert 1 <= requested <= limit, (d, old, ceiling, mode, requested)
                            checks += 1
                for unlock in (0, 1):
                    for die in (-1000, 500, 1049):
                        for batt in (-1000, 395, 405, 425, 445):
                            level = policy.cpu_step(d, old, die, batt, mode, unlock, 0, 1)
                            assert 1 <= level <= old
                            if batt >= 445:
                                assert level <= (12, 10)[d]
                            if die == -1000 or batt == -1000:
                                assert level <= (19, 15)[d]
                            checks += 1
                    assert policy.cpu_step(d, old, 500, 380, mode, unlock, 1, 1) == old
                    assert policy.cpu_step(d, old, 500, 380, mode, unlock, 0, 0) == old
                    assert policy.cpu_step(d, old, 500, 380, mode, unlock, 0, 1) == min(32, old + (4 if unlock else 2))
                    checks += 3
        for old in range(11, 19):
            for unlock in (0, 1):
                for batt in (-1000, 395, 405, 425, 445):
                    for die in (-1000, 500, 1049):
                        level = policy.gpu_step(old, die, 500, batt, mode, unlock)
                        assert 11 <= level <= old
                        if die == -1000 or batt == -1000:
                            assert level == 11
                        checks += 1
                assert policy.gpu_step(old, 500, 500, 380, mode, unlock) == min(18, old+1)
                checks += 1
    assert policy.request(0, 24, 2, 32, 1, 0, 0) == 24
    assert policy.request(0, 24, 2, 32, 1, 0, 12) == 22
    # Even the extreme profile must respect normal thresholds without explicit unlock.
    assert policy.cpu_step(0,32,1020,380,3,0,0,1) < 32
    assert policy.gpu_step(18,1020,500,380,3,0) < 18
    backlight = (root/"power/IcelandBacklight.cpp").read_text()
    change = section(backlight,'dict->getObject("perf-mode")', 'dict->getObject("thermal-unlock")')
    assert 'iceland_dpu_dfps_set' not in change
    assert '__atomic_store_n(&iceland_thermal_unlock, 0u,' in change
    monitor = (root.parent/"tools/PadMonitor/main.m").read_text()
    assert 'writeRefreshRateHz' not in section(monitor, '- (void)applyPerfModeIndex:(NSInteger)idx {', '- (void)onWidgetModeChanged:')
    assert 'writeRefreshRateHz' not in section(monitor, '// 1) Plug / unplug', '// 2) Charge limit')
    print(f"PASS: {checks+8} host policy cases (CPU, GPU, battery, hold, recovery)")
