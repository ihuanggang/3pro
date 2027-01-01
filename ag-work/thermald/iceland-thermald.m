// SPDX-License-Identifier: BSD-2-Clause-Patent
// iceland-thermald: root LaunchDaemon bridging OPD2513 SM8850P live IORegistry thermal telemetry
// (IOPMPowerSource: CpuMTempDeciC, CpuPTempDeciC, GpuTempDeciC, Temperature) to macOS's
// "com.apple.system.thermalpressurelevel" notify(3) token, with decoupled delivery state,
// set-before-post ordering, rate-limited retry, and per-source freshness/provenance gating.
#import <Foundation/Foundation.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <notify.h>
#include <os/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ThermalPolicy.h"

static os_log_t gLog = NULL;
static int gNotifyToken = NOTIFY_TOKEN_INVALID;
static iceland_thermal_state_t gState;
static bool gStderr = false;
static bool gJson = false;

static uint64_t nowMs(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000ULL;
}

static bool readDictInt32(NSDictionary *d, NSString *key, int32_t *out) {
    id v = d[key];
    if (![v isKindOfClass:[NSNumber class]]) return false;
    *out = (int32_t)[(NSNumber *)v intValue];
    return true;
}

static bool readDictU64(NSDictionary *d, NSString *key, uint64_t *out) {
    id v = d[key];
    if (![v isKindOfClass:[NSNumber class]]) return false;
    long long n = [(NSNumber *)v longLongValue];
    if (n < 0) return false;
    *out = (uint64_t)n;
    return true;
}

static bool readDictBool(NSDictionary *d, NSString *key, bool defVal) {
    id v = d[key];
    if (![v isKindOfClass:[NSNumber class]]) return defVal;
    return [(NSNumber *)v boolValue] ? true : false;
}

static bool channelFreshAndDirect(NSDictionary *d, NSString *tsKey, NSString *ageKey,
                                  NSString *fallbackKey, uint64_t kernelNowMs, uint64_t maxAgeMs,
                                  bool *hasExplicitProvenance) {
    if (readDictBool(d, fallbackKey, false)) {
        if (hasExplicitProvenance) *hasExplicitProvenance = true;
        return false;
    }
    uint64_t ageMs = 0u;
    if (readDictU64(d, ageKey, &ageMs)) {
        if (hasExplicitProvenance) *hasExplicitProvenance = true;
        return ageMs <= maxAgeMs;
    }
    uint64_t tsMs = 0u;
    if (kernelNowMs && readDictU64(d, tsKey, &tsMs)) {
        if (hasExplicitProvenance) *hasExplicitProvenance = true;
        return tsMs > 0u && kernelNowMs >= tsMs && (kernelNowMs - tsMs) <= maxAgeMs;
    }
    return true;
}

static bool readTelemetrySample(iceland_thermal_sample_t *out, bool *explicitProvenance) {
    out->cpu_m_deci        = ICELAND_TEMP_INVALID;
    out->cpu_p_deci        = ICELAND_TEMP_INVALID;
    out->gpu_deci          = ICELAND_TEMP_INVALID;
    out->batt_deci         = ICELAND_TEMP_INVALID;
    out->fresh_direct_mask = 0u;
    out->now_ms            = nowMs();
    if (explicitProvenance) *explicitProvenance = false;

    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOPMPowerSource"));
    if (!svc) svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSmartBattery"));
    if (!svc) return false;

    CFMutableDictionaryRef props = NULL;
    kern_return_t kr = IORegistryEntryCreateCFProperties(svc, &props, kCFAllocatorDefault, 0);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS || !props) return false;

    NSDictionary *d = (__bridge_transfer NSDictionary *)props;
    uint64_t kNowMs = 0u;
    (void)readDictU64(d, @"IcelandThermalNowMs", &kNowMs);

    int32_t v = ICELAND_TEMP_INVALID;
    if (readDictInt32(d, @"CpuMTempDeciC", &v) && iceland_temp_sane(v)) {
        out->cpu_m_deci = v;
        if (channelFreshAndDirect(d, @"CpuMTempTimestampMs", @"CpuMTempAgeMs", @"CpuMTempIsFallback",
                                  kNowMs, ICELAND_THERM_DIE_MAX_AGE_MS, explicitProvenance)) {
            out->fresh_direct_mask |= ICELAND_THERM_SRC_CPU_M;
        }
    }
    if (readDictInt32(d, @"CpuPTempDeciC", &v) && iceland_temp_sane(v)) {
        out->cpu_p_deci = v;
        if (channelFreshAndDirect(d, @"CpuPTempTimestampMs", @"CpuPTempAgeMs", @"CpuPTempIsFallback",
                                  kNowMs, ICELAND_THERM_DIE_MAX_AGE_MS, explicitProvenance)) {
            out->fresh_direct_mask |= ICELAND_THERM_SRC_CPU_P;
        }
    }
    if (readDictInt32(d, @"GpuTempDeciC", &v) && iceland_temp_sane(v)) {
        out->gpu_deci = v;
        if (channelFreshAndDirect(d, @"GpuTempTimestampMs", @"GpuTempAgeMs", @"GpuTempIsFallback",
                                  kNowMs, ICELAND_THERM_DIE_MAX_AGE_MS, explicitProvenance)) {
            out->fresh_direct_mask |= ICELAND_THERM_SRC_GPU;
        }
    }
    int32_t battCenti = ICELAND_TEMP_INVALID * 10;
    if (readDictInt32(d, @"Temperature", &battCenti) && battCenti > -4000 && battCenti < 15000) {
        out->batt_deci = battCenti / 10;
        if (channelFreshAndDirect(d, @"BatteryTempTimestampMs", @"BatteryTempAgeMs", @"BatteryTempIsFallback",
                                  kNowMs, ICELAND_THERM_BATT_MAX_AGE_MS, explicitProvenance)) {
            out->fresh_direct_mask |= ICELAND_THERM_SRC_BATT;
        }
    }
    return true;
}

static void pollAndPublish(bool dryRun) {
    iceland_thermal_sample_t sample;
    bool explicitProv = false;
    bool servicePresent = readTelemetrySample(&sample, &explicitProv);
    uint32_t level = ICELAND_TPL_NOMINAL;
    // Always feed sample into state machine (even when service is absent) so invalid_streak tracks loss.
    iceland_thermal_status_t st = iceland_thermal_evaluate(&gState, &sample, &level);

    if (st == ICELAND_THERM_PUBLISH && !dryRun && gNotifyToken != NOTIFY_TOKEN_INVALID) {
        const uint32_t sRc = notify_set_state(gNotifyToken, (uint64_t)level);
        const bool setOk = (sRc == NOTIFY_STATUS_OK);
        uint32_t pRc = NOTIFY_STATUS_FAILED;
        bool postOk = false;
        // Never call notify_post if notify_set_state failed.
        if (setOk) {
            pRc = notify_post(ICELAND_THERMAL_NOTIFY_NAME);
            postOk = (pRc == NOTIFY_STATUS_OK);
        }
        iceland_thermal_commit_delivery(&gState, level, setOk, postOk, sample.now_ms);
        if (setOk && postOk) {
            if (gLog) {
                os_log(gLog, "thermal pressure -> %u (%s) mask=0x%x cpuM=%d cpuP=%d gpu=%d batt=%d",
                       level, iceland_tpl_name(level), sample.fresh_direct_mask,
                       sample.cpu_m_deci, sample.cpu_p_deci, sample.gpu_deci, sample.batt_deci);
            }
            if (gStderr) {
                fprintf(stderr, "iceland-thermald: pressure=%u(%s) mask=0x%x d0=%.1fC d1=%.1fC gpu=%.1fC batt=%.1fC\n",
                        level, iceland_tpl_name(level), sample.fresh_direct_mask,
                        sample.cpu_m_deci / 10.0, sample.cpu_p_deci / 10.0,
                        sample.gpu_deci / 10.0, sample.batt_deci / 10.0);
            }
        } else if (gLog) {
            os_log_error(gLog, "notify delivery failed set=%u post=%u failures=%u",
                         sRc, pRc, gState.delivery_failures);
        }
    }

    if (dryRun) {
        bool lpm = [NSProcessInfo processInfo].lowPowerModeEnabled;
        if (gJson) {
            printf("{\"device\":\"OPD2513\",\"service_present\":%s,\"telemetry_complete\":%s,"
                   "\"provenance_explicit\":%s,\"fresh_direct_mask\":%u,\"policy_status\":\"%s\","
                   "\"pressure_level\":%u,\"pressure_name\":\"%s\",\"low_power_mode\":%s,"
                   "\"cpu_m_deci_c\":%d,\"cpu_p_deci_c\":%d,\"gpu_deci_c\":%d,\"batt_deci_c\":%d}\n",
                   servicePresent ? "true" : "false",
                   gState.telemetry_complete ? "true" : "false",
                   explicitProv ? "true" : "false",
                   sample.fresh_direct_mask,
                   iceland_therm_status_name(st),
                   level,
                   gState.telemetry_complete ? iceland_tpl_name(level) : "unknown",
                   lpm ? "true" : "false",
                   sample.cpu_m_deci, sample.cpu_p_deci, sample.gpu_deci, sample.batt_deci);
        } else {
            printf("iceland-thermald: service=%s complete=%s status=%s mask=0x%x level=%u(%s) lpm=%s "
                   "cpuM=%.1fC cpuP=%.1fC gpu=%.1fC batt=%.1fC\n",
                   servicePresent ? "ok" : "missing",
                   gState.telemetry_complete ? "yes" : "no",
                   iceland_therm_status_name(st),
                   sample.fresh_direct_mask,
                   level,
                   gState.telemetry_complete ? iceland_tpl_name(level) : "unknown",
                   lpm ? "on" : "off",
                   sample.cpu_m_deci / 10.0, sample.cpu_p_deci / 10.0,
                   sample.gpu_deci / 10.0, sample.batt_deci / 10.0);
        }
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        bool doOnce = false;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--once") == 0) doOnce = true;
            else if (strcmp(argv[i], "--stderr") == 0) gStderr = true;
            else if (strcmp(argv[i], "--json") == 0) { gJson = true; doOnce = true; }
            else {
                fprintf(stderr, "usage: iceland-thermald [--once] [--json] [--stderr]\n");
                return 2;
            }
        }

        iceland_thermal_init(&gState);
        gLog = os_log_create("org.unixnu.iceland.thermald", "daemon");

        if (doOnce) {
            pollAndPublish(true);
            return 0;
        }

        uint32_t rc = notify_register_check(ICELAND_THERMAL_NOTIFY_NAME, &gNotifyToken);
        if (rc != NOTIFY_STATUS_OK || gNotifyToken == NOTIFY_TOKEN_INVALID) {
            if (gLog) os_log_error(gLog, "notify_register_check failed: %u", rc);
            return 1;
        }

        [[NSNotificationCenter defaultCenter]
            addObserverForName:NSProcessInfoPowerStateDidChangeNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification *note) {
                        (void)note;
                        BOOL lpm = [NSProcessInfo processInfo].lowPowerModeEnabled;
                        if (gLog) os_log(gLog, "LowPowerMode changed -> %d", lpm ? 1 : 0);
                        if (gStderr) fprintf(stderr, "iceland-thermald: LowPowerMode=%d\n", lpm ? 1 : 0);
                    }];

        pollAndPublish(false);
        dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC),
                                  2 * NSEC_PER_SEC, 500 * NSEC_PER_MSEC);
        dispatch_source_set_event_handler(timer, ^{
            @autoreleasepool {
                pollAndPublish(false);
            }
        });
        dispatch_resume(timer);

        CFRunLoopRun();
        notify_cancel(gNotifyToken);
    }
    return 0;
}
