// SPDX-License-Identifier: BSD-2-Clause-Patent
// iceland-doctor: One-command non-destructive 12-subsystem commercial acceptance check for OPD2513.
#import <Foundation/Foundation.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOKitLib.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "DoctorReport.h"

static uint32_t countMatchingServices(const char *className) {
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching(className), &it) != KERN_SUCCESS) {
        return 0u;
    }
    uint32_t cnt = 0u;
    for (io_service_t s; (s = IOIteratorNext(it)) != 0;) {
        ++cnt;
        IOObjectRelease(s);
    }
    IOObjectRelease(it);
    return cnt;
}

static NSDictionary *copyServiceProps(const char *className) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(className));
    if (!s) return nil;
    CFMutableDictionaryRef p = NULL;
    kern_return_t kr = IORegistryEntryCreateCFProperties(s, &p, kCFAllocatorDefault, 0);
    IOObjectRelease(s);
    if (kr != KERN_SUCCESS || !p) return nil;
    return (__bridge_transfer NSDictionary *)p;
}

static void checkSmp(iceland_doc_item_t *it) {
    it->id = "smp_cpu";
    it->prio = ICELAND_DOC_P0;
    uint32_t ncpu = 0, act = 0;
    size_t l1 = sizeof(ncpu), l2 = sizeof(act);
    (void)sysctlbyname("hw.ncpu", &ncpu, &l1, NULL, 0);
    (void)sysctlbyname("hw.activecpu", &act, &l2, NULL, 0);
    snprintf(it->detail, sizeof(it->detail), "ncpu=%u active=%u (expect 8 SM8850P 6M+2P)", ncpu, act);
    if (ncpu == 8u && act == 8u) it->state = ICELAND_DOC_PASS;
    else if (act >= 2u) it->state = ICELAND_DOC_WARN;
    else it->state = ICELAND_DOC_FAIL;
}

static void checkMemoryVm16k(iceland_doc_item_t *it) {
    it->id = "memory_vm16k";
    it->prio = ICELAND_DOC_P0;
    uint64_t mem = 0;
    size_t len = sizeof(mem);
    (void)sysctlbyname("hw.memsize", &mem, &len, NULL, 0);
    long ps = sysconf(_SC_PAGESIZE);
    double gib = (double)mem / (1024.0 * 1024.0 * 1024.0);
    snprintf(it->detail, sizeof(it->detail), "mem=%.2fGiB pagesize=%ldB", gib, ps);
    if (mem >= (7ULL << 30) && ps == 16384L) it->state = ICELAND_DOC_PASS;
    else if (mem >= (4ULL << 30) && ps > 0) it->state = ICELAND_DOC_WARN;
    else it->state = ICELAND_DOC_FAIL;
}

static void checkStorage(iceland_doc_item_t *it) {
    it->id = "storage_ufs";
    it->prio = ICELAND_DOC_P0;
    struct statfs sf;
    if (statfs("/", &sf) != 0) {
        snprintf(it->detail, sizeof(it->detail), "statfs(/) failed");
        it->state = ICELAND_DOC_FAIL;
        return;
    }
    double totalG = (double)sf.f_blocks * (double)sf.f_bsize / (1024.0 * 1024.0 * 1024.0);
    double freeG  = (double)sf.f_bavail * (double)sf.f_bsize / (1024.0 * 1024.0 * 1024.0);
    snprintf(it->detail, sizeof(it->detail), "fs=%s total=%.1fGiB free=%.1fGiB", sf.f_fstypename, totalG, freeG);
    it->state = (totalG >= 8.0) ? ICELAND_DOC_PASS : ICELAND_DOC_WARN;
}

static void checkGpuMetal(iceland_doc_item_t *it) {
    it->id = "gpu_metal";
    it->prio = ICELAND_DOC_P0;
    NSDictionary *p = copyServiceProps("AGXAccelerator");
    if (!p) p = copyServiceProps("IOAccelerator");
    if (!p) {
        snprintf(it->detail, sizeof(it->detail), "no AGXAccelerator/IOAccelerator in IORegistry");
        it->state = ICELAND_DOC_FAIL;
        return;
    }
    NSString *plugin = [p[@"MetalPluginName"] isKindOfClass:[NSString class]] ? p[@"MetalPluginName"] : @"unknown";
    NSString *cls = [p[@"MetalPluginClassName"] isKindOfClass:[NSString class]] ? p[@"MetalPluginClassName"] : @"unknown";
    snprintf(it->detail, sizeof(it->detail), "plugin=%s class=%s", plugin.UTF8String, cls.UTF8String);
    it->state = ([plugin isEqualToString:@"TurnipMetal"] || [plugin isEqualToString:@"NativeAdrenoMetal"])
                    ? ICELAND_DOC_PASS : ICELAND_DOC_WARN;
}

static void checkDisplay(iceland_doc_item_t *it) {
    it->id = "display_panel";
    it->prio = ICELAND_DOC_P0;
    CGDirectDisplayID did = CGMainDisplayID();
    if (!did || !CGDisplayIsOnline(did)) {
        snprintf(it->detail, sizeof(it->detail), "main display offline");
        it->state = ICELAND_DOC_FAIL;
        return;
    }
    size_t w = CGDisplayPixelsWide(did), h = CGDisplayPixelsHigh(did);
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(did);
    double hz = mode ? CGDisplayModeGetRefreshRate(mode) : 0.0;
    if (mode) CGDisplayModeRelease(mode);
    snprintf(it->detail, sizeof(it->detail), "%zux%zu @ %.1fHz", w, h, hz);
    it->state = (w > 0 && h > 0) ? ICELAND_DOC_PASS : ICELAND_DOC_FAIL;
}

static void checkBatteryThermal(iceland_doc_item_t *it) {
    it->id = "battery_thermal";
    it->prio = ICELAND_DOC_P1;
    NSDictionary *p = copyServiceProps("IOPMPowerSource");
    if (!p) p = copyServiceProps("AppleSmartBattery");
    if (!p) {
        snprintf(it->detail, sizeof(it->detail), "no IOPMPowerSource");
        it->state = ICELAND_DOC_FAIL;
        return;
    }
    int soc = [p[@"CurrentCapacity"] intValue];
    int mv  = [p[@"Voltage"] intValue];
    int cpuM = [p[@"CpuMMHz"] intValue];
    int cpuP = [p[@"CpuPMHz"] intValue];
    int gpu  = [p[@"GpuMHz"] intValue];
    snprintf(it->detail, sizeof(it->detail), "soc=%d%% vbat=%dmV cpuM=%dMHz cpuP=%dMHz gpu=%dMHz",
             soc, mv, cpuM, cpuP, gpu);
    it->state = (mv > 2800 || soc > 0) ? ICELAND_DOC_PASS : ICELAND_DOC_WARN;
}

static void checkWifiEn0(iceland_doc_item_t *it) {
    it->id = "wifi_en0";
    it->prio = ICELAND_DOC_P1;
    struct ifaddrs *ifap = NULL;
    if (getifaddrs(&ifap) != 0 || !ifap) {
        snprintf(it->detail, sizeof(it->detail), "getifaddrs failed");
        it->state = ICELAND_DOC_FAIL;
        return;
    }
    bool found = false, up = false, running = false, hasIp = false;
    for (struct ifaddrs *ifa = ifap; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_name || strcmp(ifa->ifa_name, "en0") != 0) continue;
        found = true;
        if (ifa->ifa_flags & IFF_UP) up = true;
        if (ifa->ifa_flags & IFF_RUNNING) running = true;
        if (ifa->ifa_addr && (ifa->ifa_addr->sa_family == AF_INET || ifa->ifa_addr->sa_family == AF_INET6)) {
            hasIp = true;
        }
    }
    freeifaddrs(ifap);
    snprintf(it->detail, sizeof(it->detail), "en0=%s up=%d running=%d ip=%d",
             found ? "present" : "missing", up ? 1 : 0, running ? 1 : 0, hasIp ? 1 : 0);
    if (found && up && running) it->state = ICELAND_DOC_PASS;
    else if (found) it->state = ICELAND_DOC_WARN;
    else it->state = ICELAND_DOC_FAIL;
}

static void checkAudio(iceland_doc_item_t *it) {
    it->id = "audio_output";
    it->prio = ICELAND_DOC_P1;
    AudioDeviceID dev = kAudioObjectUnknown;
    UInt32 sz = sizeof(dev);
    AudioObjectPropertyAddress addr = {
        kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    OSStatus st = AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, NULL, &sz, &dev);
    if (st != noErr || dev == kAudioObjectUnknown) {
        snprintf(it->detail, sizeof(it->detail), "no default CoreAudio output (st=%d)", (int)st);
        it->state = ICELAND_DOC_FAIL;
        return;
    }
    snprintf(it->detail, sizeof(it->detail), "default output AudioDeviceID=%u", (unsigned)dev);
    it->state = ICELAND_DOC_PASS;
}

static void checkVideoIris(iceland_doc_item_t *it) {
    it->id = "video_iris_vpu";
    it->prio = ICELAND_DOC_P1;
    NSDictionary *p = copyServiceProps("IOPMPowerSource");
    int ready = p ? [p[@"VpuReady"] intValue] : 0;
    int mhz   = p ? [p[@"VpuMHz"] intValue] : 0;
    struct stat st;
    bool pluginInstalled = (stat("/System/Library/Video/Plug-Ins/IcelandVideoService.bundle", &st) == 0);
    snprintf(it->detail, sizeof(it->detail), "vpu_ready=%d vpu_mhz=%d vt_plugin=%s",
             ready, mhz, pluginInstalled ? "installed" : "absent");
    if (ready != 0) it->state = ICELAND_DOC_PASS;
    else if (pluginInstalled) it->state = ICELAND_DOC_WARN;
    else it->state = ICELAND_DOC_WARN;
}

static void checkHidTouch(iceland_doc_item_t *it) {
    it->id = "hid_touch_pogo";
    it->prio = ICELAND_DOC_P1;
    uint32_t hids = countMatchingServices("IOHIDDevice");
    uint32_t pogo = countMatchingServices("IcelandPogoKeyboard") + countMatchingServices("IcelandPogoCover");
    snprintf(it->detail, sizeof(it->detail), "IOHIDDevice=%u pogo=%u", hids, pogo);
    it->state = (hids > 0u) ? ICELAND_DOC_PASS : ICELAND_DOC_FAIL;
}

static void checkBluetooth(iceland_doc_item_t *it) {
    it->id = "bluetooth_wcn7860";
    it->prio = ICELAND_DOC_P2;
    struct stat st;
    bool uart = (stat("/dev/cu.BLTH", &st) == 0);
    uint32_t hci = countMatchingServices("IOBluetoothHostController");
    snprintf(it->detail, sizeof(it->detail), "cu.BLTH=%d hci=%u", uart ? 1 : 0, hci);
    it->state = (uart || hci > 0u) ? ICELAND_DOC_PASS : ICELAND_DOC_WARN;
}

static void checkCamera(iceland_doc_item_t *it) {
    it->id = "camera_cmio";
    it->prio = ICELAND_DOC_P2;
    uint32_t drv = countMatchingServices("IcelandCamera");
    struct stat st;
    bool ext = (stat("/usr/local/libexec/IcelandCameraExtension.systemextension", &st) == 0);
    snprintf(it->detail, sizeof(it->detail), "IcelandCamera=%u cmio_ext=%s", drv, ext ? "installed" : "absent");
    if (drv > 0u && ext) it->state = ICELAND_DOC_PASS;
    else if (drv > 0u || ext) it->state = ICELAND_DOC_WARN;
    else it->state = ICELAND_DOC_WARN;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        bool json = false;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--json") == 0) json = true;
            else {
                fprintf(stderr, "usage: iceland-doctor [--json]\n");
                return 3;
            }
        }

        iceland_doc_item_t items[12];
        memset(items, 0, sizeof(items));
        checkSmp(&items[0]);
        checkMemoryVm16k(&items[1]);
        checkStorage(&items[2]);
        checkGpuMetal(&items[3]);
        checkDisplay(&items[4]);
        checkBatteryThermal(&items[5]);
        checkWifiEn0(&items[6]);
        checkAudio(&items[7]);
        checkVideoIris(&items[8]);
        checkHidTouch(&items[9]);
        checkBluetooth(&items[10]);
        checkCamera(&items[11]);

        iceland_doc_summary_t sum = iceland_doc_summarize(items, 12);
        if (json) {
            printf("{\"device\":\"OPD2513\",\"total\":%u,\"pass\":%u,\"warn\":%u,\"fail\":%u,"
                   "\"p0_fail\":%u,\"p1_issues\":%u,\"exit_code\":%d,\"checks\":[",
                   sum.total, sum.pass, sum.warn, sum.fail, sum.p0_fail, sum.p1_issues, sum.exit_code);
            for (size_t i = 0; i < 12; ++i) {
                printf("%s{\"id\":\"%s\",\"priority\":\"%s\",\"status\":\"%s\",\"detail\":\"%s\"}",
                       i ? "," : "", items[i].id, iceland_doc_prio_str(items[i].prio),
                       iceland_doc_state_str(items[i].state), items[i].detail);
            }
            printf("]}\n");
        } else {
            printf("OnePlus Pad 3 Pro (OPD2513) Commercial Readiness Doctor\n");
            printf("------------------------------------------------------------------------\n");
            for (size_t i = 0; i < 12; ++i) {
                printf("[%s] [%s] %-18s %s\n",
                       iceland_doc_state_str(items[i].state),
                       iceland_doc_prio_str(items[i].prio),
                       items[i].id, items[i].detail);
            }
            printf("------------------------------------------------------------------------\n");
            printf("RESULT: %u/%u PASS, %u WARN, %u FAIL (P0_fail=%u, P1_issues=%u, exit=%d)\n",
                   sum.pass, sum.total, sum.warn, sum.fail, sum.p0_fail, sum.p1_issues, sum.exit_code);
        }
        return sum.exit_code;
    }
}
