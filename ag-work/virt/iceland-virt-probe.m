// SPDX-License-Identifier: BSD-2-Clause-Patent
// iceland-virt-probe — Live Gunyah Hypervisor & Linux VM / Docker Readiness Probe for OPD2513 (SM8850P)
// Checks:
//   1. IODeviceTree:/chosen/gunyah-resource-manager (40-byte TX/RX cap IDs & SPI INTIDs from DarwinBoot)
//   2. Live IORegistry Gunyah driver service (IcelandGunyah / Sm8750Gunyah)
//   3. Host RAM, 4 KiB page size, vCPU count, vm.global_user_wire_limit, kern.hv_support, safe guest RAM budget
//
// Links ONLY standard macOS Foundation + IOKit (0 missing symbols in 26C5035r dyld_shared_cache).
// Safe read-only diagnostic tool; emits human-readable summary or --json for krunkit/lima/iceland-doctor.

#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>

static uint64_t readBe(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    while (n--) v = (v << 8) | *p++;
    return v;
}

static bool sysctlU64(const char *name, uint64_t *out) {
    size_t sz = sizeof(*out);
    uint64_t v = 0;
    if (sysctlbyname(name, &v, &sz, NULL, 0) == 0 && sz == sizeof(v)) {
        *out = v;
        return true;
    }
    uint32_t v32 = 0;
    sz = sizeof(v32);
    if (sysctlbyname(name, &v32, &sz, NULL, 0) == 0 && sz == sizeof(v32)) {
        *out = v32;
        return true;
    }
    return false;
}

static NSString *sysctlStr(const char *name) {
    char buf[256] = {};
    size_t sz = sizeof(buf) - 1;
    if (sysctlbyname(name, buf, &sz, NULL, 0) == 0 && sz > 0) {
        buf[sizeof(buf) - 1] = '\0';
        return [NSString stringWithUTF8String:buf];
    }
    return @"";
}

static bool serviceExists(const char *className) {
    CFMutableDictionaryRef match = IOServiceMatching(className);
    if (!match) return false;
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, match);
    if (svc != IO_OBJECT_NULL) {
        IOObjectRelease(svc);
        return true;
    }
    return false;
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        bool jsonMode = false;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--json") == 0) {
                jsonMode = true;
            } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
                printf("Usage: iceland-virt-probe [--json]\n");
                return 0;
            }
        }

        // 1. Inspect /chosen/gunyah-resource-manager from IODeviceTree
        bool chosenPresent = false;
        bool chosenValid = false;
        uint64_t txCap = 0, rxCap = 0;
        uint32_t txIntid = 0, rxIntid = 0;
        size_t chosenLen = 0;

        io_registry_entry_t chosen = IORegistryEntryFromPath(kIOMainPortDefault, "IODeviceTree:/chosen");
        if (chosen != IO_OBJECT_NULL) {
            CFTypeRef prop = IORegistryEntryCreateCFProperty(
                chosen, CFSTR("gunyah-resource-manager"), kCFAllocatorDefault, 0);
            if (prop) {
                if (CFGetTypeID(prop) == CFDataGetTypeID()) {
                    CFDataRef data = (CFDataRef)prop;
                    chosenPresent = true;
                    chosenLen = (size_t)CFDataGetLength(data);
                    if (chosenLen == 40u) {
                        const uint8_t *b = CFDataGetBytePtr(data);
                        if (readBe(b + 16, 4) == 0 && readBe(b + 28, 4) == 0) {
                            txCap = readBe(b, 8);
                            rxCap = readBe(b + 8, 8);
                            uint64_t txSpi = readBe(b + 20, 4);
                            uint64_t rxSpi = readBe(b + 32, 4);
                            if (txCap && rxCap && txCap != rxCap && txSpi <= 987 && rxSpi <= 987 && txSpi != rxSpi) {
                                txIntid = (uint32_t)txSpi + 32u;
                                rxIntid = (uint32_t)rxSpi + 32u;
                                chosenValid = true;
                            }
                        }
                    }
                }
                CFRelease(prop);
            }
            IOObjectRelease(chosen);
        }

        // 2. Check live Gunyah kernel driver service
        const bool hasIcelandGunyah = serviceExists("IcelandGunyah");
        const bool hasSm8750Gunyah  = serviceExists("Sm8750Gunyah");
        const bool driverLive       = hasIcelandGunyah || hasSm8750Gunyah;

        // 3. Read host VM / memory / hypervisor sysctls
        uint64_t memBytes = 0, pageSize = 0, ncpu = 0, hvSupport = 0, wireLimit = 0;
        (void)sysctlU64("hw.memsize", &memBytes);
        (void)sysctlU64("hw.pagesize", &pageSize);
        (void)sysctlU64("hw.ncpu", &ncpu);
        (void)sysctlU64("kern.hv_support", &hvSupport);
        (void)sysctlU64("vm.global_user_wire_limit", &wireLimit);
        NSString *osBuild = sysctlStr("kern.osversion");

        const uint64_t kHostReserve = 4ull << 30;
        const uint64_t kChunk       = 2ull << 20;
        uint64_t recRamBytes = 0;
        if (memBytes > kHostReserve) {
            uint64_t cap = memBytes - kHostReserve;
            if (wireLimit > 0 && (wireLimit / 2) < cap) cap = wireLimit / 2;
            recRamBytes = cap & ~(kChunk - 1);
        }

        const bool readyForLinuxVm = chosenValid && driverLive && recRamBytes >= (512ull << 20);
        NSString *status = readyForLinuxVm
            ? @"ready"
            : (chosenValid ? @"awaiting_gunyah_driver" : @"awaiting_darwinboot_fdt_passthrough");

        if (jsonMode) {
            NSDictionary *report = @{
                @"status": status,
                @"ready_for_linux_vm": @(readyForLinuxVm),
                @"os_build": osBuild ?: @"",
                @"chosen_rm_present": @(chosenPresent),
                @"chosen_rm_valid": @(chosenValid),
                @"chosen_rm_bytes": @(chosenLen),
                @"rm_tx_cap": [NSString stringWithFormat:@"0x%016llx", (unsigned long long)txCap],
                @"rm_rx_cap": [NSString stringWithFormat:@"0x%016llx", (unsigned long long)rxCap],
                @"rm_tx_intid": @(txIntid),
                @"rm_rx_intid": @(rxIntid),
                @"driver_iceland_gunyah": @(hasIcelandGunyah),
                @"driver_sm8750_gunyah": @(hasSm8750Gunyah),
                @"kern_hv_support": @(hvSupport),
                @"host_mem_bytes": @(memBytes),
                @"host_page_size": @(pageSize),
                @"host_ncpu": @(ncpu),
                @"user_wire_limit_bytes": @(wireLimit),
                @"recommended_guest_ram_bytes": @(recRamBytes),
            };
            NSError *err = nil;
            NSData *json = [NSJSONSerialization dataWithJSONObject:report
                                                           options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys
                                                             error:&err];
            if (!json) {
                fprintf(stderr, "iceland-virt-probe: JSON error: %s\n", err.localizedDescription.UTF8String);
                return 2;
            }
            fwrite(json.bytes, 1, json.length, stdout);
            fputc('\n', stdout);
        } else {
            printf("iceland-virt-probe (OPD2513 SM8850P Gunyah 1.0)\n");
            printf("  status              : %s\n", status.UTF8String);
            printf("  os_build            : %s\n", osBuild.UTF8String);
            printf("  chosen RM property  : %s (%zu B)%s\n",
                   chosenPresent ? "present" : "missing", chosenLen,
                   chosenValid ? " [valid]" : "");
            if (chosenValid) {
                printf("  RM TX/RX caps       : 0x%016llx / 0x%016llx\n",
                       (unsigned long long)txCap, (unsigned long long)rxCap);
                printf("  RM TX/RX INTIDs     : %u / %u\n", txIntid, rxIntid);
            }
            printf("  Gunyah IOKit driver : %s\n",
                   hasIcelandGunyah ? "IcelandGunyah" : (hasSm8750Gunyah ? "Sm8750Gunyah" : "not loaded"));
            printf("  host RAM / pagesize : %.2f GiB / %llu B (%llu CPUs)\n",
                   (double)memBytes / (double)(1ull << 30),
                   (unsigned long long)pageSize,
                   (unsigned long long)ncpu);
            printf("  user_wire_limit     : %.2f GiB\n", (double)wireLimit / (double)(1ull << 30));
            printf("  recommended VM RAM  : %.2f GiB\n", (double)recRamBytes / (double)(1ull << 30));
            printf("  kern.hv_support     : %llu (EL2 held by Gunyah -> use Gunyah backend)\n",
                   (unsigned long long)hvSupport);
        }
        return readyForLinuxVm ? 0 : 1;
    }
}
