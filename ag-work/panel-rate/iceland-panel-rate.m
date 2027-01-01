// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 Dynamic Refresh Rate Agent (60/90/120/144 Hz + LPM/Pen/Adaptive Idle).
// Ported from onepluspad-2pro-macos userland/panel-rate and enhanced with LPM 60 Hz & opt-in HID idle drop.
#import <ColorSync/ColorSync.h>
#import <CoreFoundation/CoreFoundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/IOMessage.h>
#include <os/log.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "PanelRatePolicy.h"

#define SEEN_KEY          CFSTR("DisplaysSeen")
#define ICELAND_PEN_KEY   CFSTR("IcelandPenInUse")
#define LEGACY_PEN_KEY    CFSTR("ErhaiPenInUse")

static os_log_t gLog;
static double gPreferredHz = 120.0;
static bool gTempOverride = false;
static bool gAdaptiveIdle = false;
static double gIdleThresholdSec = 8.0;
static io_service_t gTouchService = IO_OBJECT_NULL;
static io_object_t gTouchInterest = IO_OBJECT_NULL;
static CFRunLoopTimerRef gSettleTimer = NULL;

static int cmpCFString(const void *a, const void *b) {
    return (int)CFStringCompare(*(const CFStringRef *)a, *(const CFStringRef *)b, 0);
}

static CFStringRef copyDisplayTopology(CGDirectDisplayID *builtinPanel) {
    CGDirectDisplayID ids[16];
    CFStringRef names[16];
    uint32_t count = 0, n = 0;
    *builtinPanel = 0;
    if (CGGetOnlineDisplayList(16, ids, &count) != kCGErrorSuccess) return NULL;
    for (uint32_t i = 0; i < count; ++i) {
        if (CGDisplayIsBuiltin(ids[i])) *builtinPanel = ids[i];
        CFUUIDRef uuid = CGDisplayCreateUUIDFromDisplayID(ids[i]);
        if (!uuid) continue;
        names[n++] = CFUUIDCreateString(NULL, uuid);
        CFRelease(uuid);
    }
    qsort(names, n, sizeof(names[0]), cmpCFString);
    CFMutableStringRef out = CFStringCreateMutable(NULL, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if (i) CFStringAppend(out, CFSTR("|"));
        CFStringAppend(out, names[i]);
        CFRelease(names[i]);
    }
    return out;
}

static bool setDisplayRefreshRate(CGDirectDisplayID panel, CGDisplayModeRef now, double targetHz, CGConfigureOption opt) {
    if (iceland_pr_rate_matches(CGDisplayModeGetRefreshRate(now), targetHz)) return true;
    const void *key = kCGDisplayShowDuplicateLowResolutionModes;
    const void *yes = kCFBooleanTrue;
    CFDictionaryRef options = CFDictionaryCreate(NULL, &key, &yes, 1,
                                                 &kCFTypeDictionaryKeyCallBacks,
                                                 &kCFTypeDictionaryValueCallBacks);
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(panel, options);
    CFRelease(options);
    if (!modes) return false;

    bool done = false;
    const size_t w = CGDisplayModeGetWidth(now);
    const size_t h = CGDisplayModeGetHeight(now);
    const size_t pw = CGDisplayModeGetPixelWidth(now);
    const size_t ph = CGDisplayModeGetPixelHeight(now);
    const CFIndex n = CFArrayGetCount(modes);
    for (CFIndex i = 0; i < n && !done; ++i) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        if (!iceland_pr_rate_matches(CGDisplayModeGetRefreshRate(m), targetHz)) continue;
        if (CGDisplayModeGetWidth(m) != w || CGDisplayModeGetHeight(m) != h ||
            CGDisplayModeGetPixelWidth(m) != pw || CGDisplayModeGetPixelHeight(m) != ph)
            continue;
        CGDisplayConfigRef cfg = NULL;
        if (CGBeginDisplayConfiguration(&cfg) != kCGErrorSuccess) continue;
        if (CGConfigureDisplayWithDisplayMode(cfg, panel, m, NULL) != kCGErrorSuccess) {
            CGCancelDisplayConfiguration(cfg);
        } else {
            done = (CGCompleteDisplayConfiguration(cfg, opt) == kCGErrorSuccess);
        }
    }
    CFRelease(modes);
    return done;
}

static bool readPenInUse(void) {
    if (!gTouchService) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(gTouchService, ICELAND_PEN_KEY, kCFAllocatorDefault, 0);
    if (!v) v = IORegistryEntryCreateCFProperty(gTouchService, LEGACY_PEN_KEY, kCFAllocatorDefault, 0);
    const bool active = (v == kCFBooleanTrue);
    if (v) CFRelease(v);
    return active;
}

static bool readLowPowerMode(void) {
    return [[NSProcessInfo processInfo] isLowPowerModeEnabled] ? true : false;
}

static double readHidIdleSeconds(void) {
    return CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateCombinedSessionState, kCGAnyInputEventType);
}

static void reconcile(const char *trigger) {
    CGDirectDisplayID panel = 0;
    CFStringRef topology = copyDisplayTopology(&panel);
    CGDisplayModeRef now = (topology && panel) ? CGDisplayCopyDisplayMode(panel) : NULL;
    if (!now) {
        if (topology) CFRelease(topology);
        return;
    }

    CFPropertyListRef oldSeen = CFPreferencesCopyAppValue(SEEN_KEY, kCFPreferencesCurrentApplication);
    CFMutableArrayRef seen = (oldSeen && CFGetTypeID(oldSeen) == CFArrayGetTypeID())
        ? CFArrayCreateMutableCopy(NULL, 0, (CFArrayRef)oldSeen)
        : CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    const bool topologySeen = CFArrayContainsValue(seen, CFRangeMake(0, CFArrayGetCount(seen)), topology);

    const IcelandPanelRateFacts facts = {
        .current_hz = CGDisplayModeGetRefreshRate(now),
        .preferred_hz = gPreferredHz,
        .topology_seen = topologySeen,
        .pen_in_use = readPenInUse(),
        .low_power_mode = readLowPowerMode(),
        .adaptive_idle_enabled = gAdaptiveIdle,
        .idle_seconds = gAdaptiveIdle ? readHidIdleSeconds() : 0.0,
        .idle_drop_threshold_sec = gIdleThresholdSec,
        .temporarily_overridden = gTempOverride,
    };
    const IcelandPanelRateDecision dec = iceland_pr_decide(&facts);

    switch (dec.action) {
        case ICELAND_PR_SET_TEMP:
            if (setDisplayRefreshRate(panel, now, dec.target_hz, kCGConfigureForAppOnly)) {
                gTempOverride = true;
                os_log(gLog, "trigger=%{public}s temp-rate %.0f->%.0f Hz (pen=%d lpm=%d idle=%.1fs)",
                       trigger, facts.current_hz, dec.target_hz,
                       facts.pen_in_use, facts.low_power_mode, facts.idle_seconds);
            }
            break;
        case ICELAND_PR_RESTORE_PERMANENT:
            gTempOverride = false;
            CGRestorePermanentDisplayConfiguration();
            os_log(gLog, "trigger=%{public}s restored permanent display configuration", trigger);
            break;
        case ICELAND_PR_SET_PERMANENT:
            if (setDisplayRefreshRate(panel, now, dec.target_hz, kCGConfigurePermanently)) {
                if (dec.record_topology) {
                    CFArrayAppendValue(seen, topology);
                    CFPreferencesSetAppValue(SEEN_KEY, seen, kCFPreferencesCurrentApplication);
                    CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication);
                }
                os_log(gLog, "trigger=%{public}s default permanent rate %.0f->%.0f Hz",
                       trigger, facts.current_hz, dec.target_hz);
            }
            break;
        case ICELAND_PR_KEEP:
        default:
            if (dec.record_topology && !topologySeen) {
                CFArrayAppendValue(seen, topology);
                CFPreferencesSetAppValue(SEEN_KEY, seen, kCFPreferencesCurrentApplication);
                CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication);
            }
            if (dec.update_preferred) gPreferredHz = dec.target_hz;
            break;
    }

    CFRelease(seen);
    if (oldSeen) CFRelease(oldSeen);
    CGDisplayModeRelease(now);
    CFRelease(topology);
}

static void onSettledTimer(CFRunLoopTimerRef timer, void *ctx) {
    (void)timer; (void)ctx;
    reconcile("settled");
}

static void onDisplayChanged(CGDirectDisplayID display, CGDisplayChangeSummaryFlags flags, void *ctx) {
    (void)display; (void)flags; (void)ctx;
    if (gSettleTimer) CFRunLoopTimerSetNextFireDate(gSettleTimer, CFAbsoluteTimeGetCurrent() + 1.0);
}

static void onTouchMessage(void *ctx, io_service_t service, natural_t type, void *arg) {
    (void)ctx; (void)service; (void)arg;
    if (type == kIOMessageServicePropertyChange) reconcile("pen-state");
}

static void onIdlePollTimer(CFRunLoopTimerRef timer, void *ctx) {
    (void)timer; (void)ctx;
    reconcile("idle-poll");
}

static io_service_t findTouchService(void) {
    const char *names[] = { "IcelandTouchHID", "IcelandTouchProbe", "ErhaiTouchHID" };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(names[i]));
        if (s) return s;
    }
    return IO_OBJECT_NULL;
}

static int runProbe(void) {
    CGDirectDisplayID panel = 0;
    CFStringRef topo = copyDisplayTopology(&panel);
    if (!panel) {
        puts("panel=none");
        if (topo) CFRelease(topo);
        return 1;
    }
    CGDisplayModeRef now = CGDisplayCopyDisplayMode(panel);
    const double curHz = now ? CGDisplayModeGetRefreshRate(now) : 0.0;
    printf("panel=0x%x current_hz=%.1f lpm=%d pen=%d adaptive=%d idle_sec=%.1f\n",
           panel, curHz, readLowPowerMode() ? 1 : 0, readPenInUse() ? 1 : 0,
           gAdaptiveIdle ? 1 : 0, readHidIdleSeconds());
    if (now) {
        const void *key = kCGDisplayShowDuplicateLowResolutionModes;
        const void *yes = kCFBooleanTrue;
        CFDictionaryRef opts = CFDictionaryCreate(NULL, &key, &yes, 1,
                                                  &kCFTypeDictionaryKeyCallBacks,
                                                  &kCFTypeDictionaryValueCallBacks);
        CFArrayRef modes = CGDisplayCopyAllDisplayModes(panel, opts);
        CFRelease(opts);
        if (modes) {
            const size_t pw = CGDisplayModeGetPixelWidth(now), ph = CGDisplayModeGetPixelHeight(now);
            const size_t w = CGDisplayModeGetWidth(now);
            printf("available_hz:");
            for (CFIndex i = 0; i < CFArrayGetCount(modes); ++i) {
                CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
                if (CGDisplayModeGetWidth(m) == w && CGDisplayModeGetPixelWidth(m) == pw && CGDisplayModeGetPixelHeight(m) == ph) {
                    printf(" %.0f", CGDisplayModeGetRefreshRate(m));
                }
            }
            puts("");
            CFRelease(modes);
        }
        CGDisplayModeRelease(now);
    }
    if (topo) CFRelease(topo);
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        bool doProbe = false;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--probe") == 0) doProbe = true;
            else if (strcmp(argv[i], "--adaptive") == 0) gAdaptiveIdle = true;
            else if (strcmp(argv[i], "--idle-sec") == 0 && i + 1 < argc) gIdleThresholdSec = strtod(argv[++i], NULL);
            else {
                fprintf(stderr, "usage: iceland-panel-rate [--probe] [--adaptive] [--idle-sec SEC]\n");
                return 2;
            }
        }

        gLog = os_log_create("org.unixnu.iceland.panel-rate", "agent");
        gTouchService = findTouchService();
        if (doProbe) return runProbe();

        gSettleTimer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 1.0, 1e10, 0, 0, onSettledTimer, NULL);
        CFRunLoopAddTimer(CFRunLoopGetMain(), gSettleTimer, kCFRunLoopDefaultMode);
        if (CGDisplayRegisterReconfigurationCallback(onDisplayChanged, NULL) != kCGErrorSuccess) return 1;

        IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
        if (port) {
            if (gTouchService) {
                IOServiceAddInterestNotification(port, gTouchService, kIOGeneralInterest, onTouchMessage, NULL, &gTouchInterest);
            }
            CFRunLoopAddSource(CFRunLoopGetMain(), IONotificationPortGetRunLoopSource(port), kCFRunLoopDefaultMode);
        }

        [[NSNotificationCenter defaultCenter]
            addObserverForName:NSProcessInfoPowerStateDidChangeNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification *note) {
                        (void)note;
                        reconcile("lpm-changed");
                    }];

        if (gAdaptiveIdle) {
            CFRunLoopTimerRef idleTimer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 2.0, 1.0, 0, 0, onIdlePollTimer, NULL);
            CFRunLoopAddTimer(CFRunLoopGetMain(), idleTimer, kCFRunLoopDefaultMode);
        }

        os_log(gLog, "started (default=%.0fHz adaptive=%d idle_sec=%.1f)", gPreferredHz, gAdaptiveIdle ? 1 : 0, gIdleThresholdSec);
        CFRunLoopRun();
        return 0;
    }
}
