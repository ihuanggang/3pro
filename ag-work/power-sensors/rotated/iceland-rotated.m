// SPDX-License-Identifier: BSD-2-Clause-Patent
// iceland-rotated: event-driven automatic display rotation LaunchAgent for OnePlus Pad 3 Pro (OPD2513).
// Ported from onepluspad-2pro-macos v1.2.0 (Sm8750Rotate + commit 87000cd7):
//   - Zero 250 ms polling timers: driven purely by IOKit kIOMessageServicePropertyChange on
//     IcelandSensors/Sm8750Sensors & Pogo keyboard cover, IODisplayWrangler kIOMessageDeviceHasPoweredOn
//     (with bounded 100 ms x 3 s post-wake retry while WindowServer brings the panel awake), and
//     kCGNotifyGUIConsoleSessionChanged.
//   - Uses MonitorPanel.framework dynamically with ObjC type-encoding validation before invoking
//     -[MPDisplay setOrientation:], reading back actual orientation via CGDisplayRotation().
//   - Reports confirmed orientation to touch, audio, and button drivers only after WindowServer confirms.
//   - Gated on boot-arg iceland-rotate=1..3 (or fallback sm8750-rotate=1..3; 0/absent exits cleanly).
#import <Foundation/Foundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <notify.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <os/log.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>

#include "AutoRotatePolicy.h"

#define APP_ID             "org.unixnu.iceland.rotated"
#define PREFS_NOTIFICATION APP_ID ".prefs"

static os_log_t gLog;
static int gStderr, gLevel, gTestEdges, gRunning;
static IcelandParAgent gAgent;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    char line[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (gLog) os_log(gLog, "%{public}s", line);
    if (gStderr) fprintf(stderr, "iceland-rotated: %s\n", line);
}

static uint64_t nowMs(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000ULL;
}

// ----------------------------------------------------------------------------- boot arguments
static char gBootArgs[2048];

static void readBootArgs(void) {
    size_t n = sizeof gBootArgs - 1;
    if (sysctlbyname("kern.bootargs", gBootArgs, &n, NULL, 0) != 0) n = 0;
    gBootArgs[n < sizeof gBootArgs ? n : sizeof gBootArgs - 1] = 0;
}

static const char *bootArgOne(const char *name, char *out, size_t cap) {
    const size_t len = strlen(name);
    for (const char *p = gBootArgs; *p;) {
        while (*p == ' ') ++p;
        const char *word = p;
        while (*p && *p != ' ') ++p;
        const size_t n = (size_t)(p - word);
        if (n == len && strncmp(word, name, len) == 0) {
            snprintf(out, cap, "1");
            return out;
        }
        if (n > len && strncmp(word, name, len) == 0 && word[len] == '=') {
            size_t v = n - len - 1;
            if (v >= cap) v = cap - 1;
            memcpy(out, word + len + 1, v);
            out[v] = 0;
            return out;
        }
    }
    return NULL;
}

static const char *bootArgDual(const char *primary, const char *fallback, char *out, size_t cap) {
    const char *r = bootArgOne(primary, out, cap);
    return r ? r : (fallback ? bootArgOne(fallback, out, cap) : NULL);
}

static long bootNumberDual(const char *primary, const char *fallback, long defVal, long lo, long hi) {
    char value[64];
    if (!bootArgDual(primary, fallback, value, sizeof value)) return defVal;
    char *end = NULL;
    const long n = strtol(value, &end, 0);
    if (end == value) return defVal;
    return n < lo ? lo : (n > hi ? hi : n);
}

static void configure(IcelandParConfig *c) {
    iceland_par_defaults(c);
    char map[64];
    if (bootArgDual("iceland-rotate-map", "sm8750-rotate-map", map, sizeof map)) {
        int d[4] = {0, 90, 180, 270}, k = 0;
        for (char *p = map, *end = NULL; k < 4; ++k, p = end + 1) {
            d[k] = (int)strtol(p, &end, 10);
            if (end == p || !iceland_par_valid_degrees(d[k]) || (k < 3 && *end != ',')) break;
        }
        if (k == 4) {
            for (int e = 0; e < 4; ++e) c->rot.degrees[e] = (uint16_t)d[e];
        } else {
            note("rotate-map=%s invalid: keeping default 0,90,180,270", map);
        }
    }
    c->rot.settle_ms       = (uint32_t)bootNumberDual("iceland-rotate-settle", "sm8750-rotate-settle",
                                                      c->rot.settle_ms, 0, 10000);
    c->rot.min_interval_ms = (uint32_t)bootNumberDual("iceland-rotate-interval", "sm8750-rotate-interval",
                                                      c->rot.min_interval_ms, 0, 60000);
    c->detach_hold_ms      = (uint32_t)bootNumberDual("iceland-rotate-detach", "sm8750-rotate-detach",
                                                      c->detach_hold_ms, 0, 60000);
    c->cover_lock          = (int)bootNumberDual("iceland-rotate-cover", "sm8750-rotate-cover",
                                                 ICELAND_LOCK_HOLD, ICELAND_LOCK_IGNORE, ICELAND_LOCK_HOLD);
    gTestEdges = gTestEdges || (int)bootNumberDual("iceland-rotate-test", "sm8750-rotate-test", 0, 0, 1);
}

// ----------------------------------------------------------------------------- display & session
static CGDirectDisplayID gDisplayOverride;

static CGDirectDisplayID panelDisplay(void) {
    if (gDisplayOverride) return gDisplayOverride;
    CGDirectDisplayID ids[8];
    uint32_t n = 0;
    if (CGGetOnlineDisplayList(8, ids, &n) != kCGErrorSuccess) n = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (CGDisplayIsBuiltin(ids[i])) return ids[i];
    }
    static int told;
    if (!told++) note("no built-in display among %u online displays: nothing is rotated", n);
    return kCGNullDirectDisplay;
}

static int degreesShown(CGDirectDisplayID d) {
    if (!d) return -1;
    const int deg = ((int)(CGDisplayRotation(d) + 0.5) % 360 + 360) % 360;
    return iceland_par_valid_degrees(deg) ? deg : -1;
}

static int onConsole(void) {
    CFDictionaryRef s = CGSessionCopyCurrentDictionary();
    static int told;
    if (!s) {
        if (!told++) note("no session dictionary (login window?): treating as on-console");
        return 1;
    }
    CFBooleanRef b = (CFBooleanRef)CFDictionaryGetValue(s, kCGSessionOnConsoleKey);
    const int on = b && CFGetTypeID(b) == CFBooleanGetTypeID() && CFBooleanGetValue(b);
    CFRelease(s);
    return on;
}

// ----------------------------------------------------------------------------- WindowServer rotation (MonitorPanel)
static struct {
    int ready;
    char why[200];
    Class mgr, display;
    SEL shared, withID, can, get, set, sensor;
} gMp;

static int typesAre(Method m, const char *want) {
    if (!m) return 0;
    const char *t = method_getTypeEncoding(m);
    char s[64];
    size_t k = 0;
    for (; t && *t && k + 1 < sizeof s; ++t) {
        if (*t < '0' || *t > '9') s[k++] = *t;
    }
    s[k] = 0;
    return strcmp(s, want) == 0;
}

static void backendInit(void) {
    if (!dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel", RTLD_LAZY)) {
        snprintf(gMp.why, sizeof gMp.why, "MonitorPanel failed to load (%s)", dlerror());
        return;
    }
    gMp.mgr     = objc_getClass("MPDisplayMgr");
    gMp.display = objc_getClass("MPDisplay");
    gMp.shared  = sel_registerName("sharedMgr");
    gMp.withID  = sel_registerName("displayWithID:");
    gMp.can     = sel_registerName("canChangeOrientation");
    gMp.get     = sel_registerName("orientation");
    gMp.set     = sel_registerName("setOrientation:");
    gMp.sensor  = sel_registerName("hasRotationSensor");
    const char *missing =
        !gMp.mgr ? "class MPDisplayMgr"
      : !gMp.display ? "class MPDisplay"
      : !typesAre(class_getClassMethod(gMp.mgr, gMp.shared), "@@:") ? "+[MPDisplayMgr sharedMgr]"
      : !typesAre(class_getInstanceMethod(gMp.mgr, gMp.withID), "@@:i") ? "-[MPDisplayMgr displayWithID:]"
      : !typesAre(class_getInstanceMethod(gMp.display, gMp.can), "B@:") ? "-[MPDisplay canChangeOrientation]"
      : !typesAre(class_getInstanceMethod(gMp.display, gMp.get), "i@:") ? "-[MPDisplay orientation]"
      : !typesAre(class_getInstanceMethod(gMp.display, gMp.set), "v@:i") ? "-[MPDisplay setOrientation:]"
      : NULL;
    if (missing) {
        snprintf(gMp.why, sizeof gMp.why, "MonitorPanel ABI mismatch (%s): rotation disabled", missing);
        return;
    }
    gMp.ready = 1;
    snprintf(gMp.why, sizeof gMp.why, "MonitorPanel MPDisplay -setOrientation:");
}

static id mpDisplay(CGDirectDisplayID d) {
    if (!gMp.ready) return nil;
    id mgr = ((id (*)(Class, SEL))objc_msgSend)(gMp.mgr, gMp.shared);
    return mgr ? ((id (*)(id, SEL, int))objc_msgSend)(mgr, gMp.withID, (int)d) : nil;
}

static int mpBool(id display, SEL sel, int fallback) {
    if (!display) return fallback;
    Method m = class_getInstanceMethod(object_getClass(display), sel);
    if (!m || !typesAre(m, "B@:")) return fallback;
    return ((BOOL (*)(id, SEL))objc_msgSend)(display, sel) ? 1 : 0;
}

static int applyRotation(CGDirectDisplayID d, int degrees, char *why, size_t cap) {
    if (!gMp.ready) {
        snprintf(why, cap, "%s", gMp.why);
        return 0;
    }
    id display = mpDisplay(d);
    if (!display) {
        snprintf(why, cap, "MonitorPanel has no display %#x", d);
        return 0;
    }
    if (!mpBool(display, gMp.can, 0)) {
        snprintf(why, cap, "display %#x reports canChangeOrientation=NO", d);
        return 0;
    }
    ((void (*)(id, SEL, int))objc_msgSend)(display, gMp.set, degrees);
    snprintf(why, cap, "asked");
    return 1;
}

// ----------------------------------------------------------------------------- IOKit service watchers
enum { kWatchSensors = 0, kWatchKeyboard, kWatchTouch, kWatchAudio, kWatchButtons, kWatchDisplay };

typedef struct {
    int kind;
    const char *service_name;
    bool named;
    io_service_t service;
    io_object_t interest;
    io_iterator_t matching;
} Watched;

static Watched gWatchers[] = {
    { kWatchSensors,  "IcelandSensors",       false, 0, 0, 0 },
    { kWatchSensors,  "Sm8750Sensors",        false, 0, 0, 0 },
    { kWatchKeyboard, "IcelandPogoKeyboard",  true,  0, 0, 0 },
    { kWatchKeyboard, "IcelandPogoCover",     true,  0, 0, 0 },
    { kWatchKeyboard, "iceland-keyboard",     true,  0, 0, 0 },
    { kWatchKeyboard, "ErhaiKeyboard",        true,  0, 0, 0 },
    { kWatchKeyboard, "sm8750-keyboard",      true,  0, 0, 0 },
    { kWatchTouch,    "IcelandTouch",         true,  0, 0, 0 },
    { kWatchTouch,    "NativeHidInput",       false, 0, 0, 0 },
    { kWatchTouch,    "ErhaiTouch",           true,  0, 0, 0 },
    { kWatchAudio,    "IcelandAudio",         false, 0, 0, 0 },
    { kWatchAudio,    "ErhaiAudio",           false, 0, 0, 0 },
    { kWatchButtons,  "IcelandButtons",       false, 0, 0, 0 },
    { kWatchButtons,  "ErhaiButtons",         false, 0, 0, 0 },
    { kWatchDisplay,  "IODisplayWrangler",    false, 0, 0, 0 },
};
static const size_t kNumWatchers = sizeof(gWatchers) / sizeof(gWatchers[0]);
static IONotificationPortRef gPort;
static uint64_t gWokeAt; // panel's last power-on (IODisplayWrangler kIOMessageDeviceHasPoweredOn)

static Watched *activeWatcher(int kind) {
    for (size_t i = 0; i < kNumWatchers; ++i) {
        if (gWatchers[i].kind == kind && gWatchers[i].service) return &gWatchers[i];
    }
    return NULL;
}

static int readNumber(io_service_t s, CFStringRef key, long *out) {
    if (!s) return 0;
    CFTypeRef v = IORegistryEntryCreateCFProperty(s, key, kCFAllocatorDefault, 0);
    int ok = 0;
    if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
        ok = CFNumberGetValue((CFNumberRef)v, kCFNumberLongType, out);
    } else if (v && CFGetTypeID(v) == CFBooleanGetTypeID()) {
        *out = CFBooleanGetValue((CFBooleanRef)v) ? 1L : 0L;
        ok = 1;
    }
    if (v) CFRelease(v);
    return ok;
}

static int readEdgeProp(io_service_t s, CFStringRef key) {
    if (!s) return ICELAND_EDGE_NONE;
    CFTypeRef v = IORegistryEntryCreateCFProperty(s, key, kCFAllocatorDefault, 0);
    int edge = ICELAND_EDGE_NONE;
    if (v && CFGetTypeID(v) == CFStringGetTypeID()) {
        char name[16];
        if (CFStringGetCString((CFStringRef)v, name, sizeof name, kCFStringEncodingUTF8)) {
            for (int e = ICELAND_EDGE_TOP; e <= ICELAND_EDGE_RIGHT; ++e) {
                if (strcmp(name, iceland_edge_name(e)) == 0) edge = e;
            }
        }
    } else if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
        long n = -1;
        if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongType, &n) &&
            n >= ICELAND_EDGE_TOP && n <= ICELAND_EDGE_RIGHT) {
            edge = (int)n;
        }
    }
    if (v) CFRelease(v);
    return edge;
}

static int readEdge(io_service_t s) {
    if (!s) return ICELAND_EDGE_NONE;
    long level = 0;
    if (readNumber(s, CFSTR("iceland-sensors"), &level) && level < 4) return ICELAND_EDGE_NONE;
    if (readNumber(s, CFSTR("sm8750-sensors"), &level) && level < 4) return ICELAND_EDGE_NONE;
    int e = readEdgeProp(s, CFSTR("iceland-sensors-edge"));
    if (e == ICELAND_EDGE_NONE) e = readEdgeProp(s, CFSTR("sm8750-sensors-edge"));
    return e;
}

static int readCover(void) {
    for (size_t i = 0; i < kNumWatchers; ++i) {
        if (gWatchers[i].kind != kWatchKeyboard || !gWatchers[i].service) continue;
        long v = 0;
        if (readNumber(gWatchers[i].service, CFSTR("iceland-keyboard-attached"), &v) ||
            readNumber(gWatchers[i].service, CFSTR("erhai-keyboard-attached"), &v) ||
            readNumber(gWatchers[i].service, CFSTR("KeyboardAttached"), &v)) {
            return v ? ICELAND_COVER_ATTACHED : ICELAND_COVER_DETACHED;
        }
    }
    return ICELAND_COVER_UNKNOWN;
}

static int pushTouch(int degrees) {
    static int failures, failedDegrees = -1;
    if (degrees != failedDegrees) failures = 0;
    Watched *w = activeWatcher(kWatchTouch);
    kern_return_t kr = KERN_FAILURE;
    if (w && w->service) {
        CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &degrees);
        if (n) {
            kr = IORegistryEntrySetCFProperty(w->service, CFSTR("iceland-touch-rotation"), n);
            if (kr != KERN_SUCCESS) {
                kr = IORegistryEntrySetCFProperty(w->service, CFSTR("erhai-touch-rotation"), n);
            }
            CFRelease(n);
        }
    }
    if (kr == KERN_SUCCESS) {
        note("touch (%s) told %d degrees: taken", w ? w->service_name : "?", degrees);
        failures = 0;
        return 1;
    }
    failedDegrees = degrees;
    if (++failures < 3) {
        note("touch told %d degrees: %s (%#x)", degrees, w ? "REFUSED" : "not found", kr);
        return 0;
    }
    if (failures == 3) note("touch refused %d degrees three times: pausing until next rotation", degrees);
    return 1;
}

static void syncAngle(Watched *w, CFStringRef propPrimary, CFStringRef propFallback, int shown) {
    if (!w || !w->service) return;
    long current = -1;
    if ((readNumber(w->service, propPrimary, &current) && current == shown) ||
        (propFallback && readNumber(w->service, propFallback, &current) && current == shown)) {
        return;
    }
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &shown);
    if (!n) return;
    kern_return_t kr = IORegistryEntrySetCFProperty(w->service, propPrimary, n);
    if (kr != KERN_SUCCESS && propFallback) {
        kr = IORegistryEntrySetCFProperty(w->service, propFallback, n);
    }
    CFRelease(n);
    note("%s told %d degrees: %s (%#x)", w->service_name, shown, kr == KERN_SUCCESS ? "taken" : "REFUSED", kr);
}

static void syncPanel(CGDirectDisplayID display, int shown) {
    if (!display || !CGDisplayIsBuiltin(display) || shown < 0 || !onConsole()) return;
    syncAngle(activeWatcher(kWatchAudio), CFSTR("iceland-speaker-rotation"), CFSTR("erhai-speaker-rotation"), shown);
    syncAngle(activeWatcher(kWatchButtons), CFSTR("iceland-buttons-rotation"), CFSTR("erhai-buttons-rotation"), shown);
}

// ----------------------------------------------------------------------------- event-driven policy loop
static CFRunLoopTimerRef gTimer;
static int gInPolicy, gAgain, gLastShown = -2, gLastWant = -2, gLastEdge = -2, gLastCover = -2;
static const char *gLastWhy;

static const char *coverName(int c) {
    return c == ICELAND_COVER_ATTACHED ? "attached"
         : c == ICELAND_COVER_DETACHED ? "detached"
         : "unknown";
}

static void schedule(uint64_t deadline) {
    if (!gTimer) return;
    const uint64_t now = nowMs();
    const double inSec = !deadline ? 1e9 : (deadline <= now ? 0.001 : (double)(deadline - now) / 1000.0);
    CFRunLoopTimerSetNextFireDate(gTimer, CFAbsoluteTimeGetCurrent() + inSec);
}

static void runPolicy(void) {
    if (gInPolicy) {
        gAgain = 1;
        return;
    }
    gInPolicy = 1;
    for (int pass = 0; pass < 6; ++pass) {
        gAgain = 0;
        const CGDirectDisplayID display = panelDisplay();
        const int shown = degreesShown(display);
        const uint64_t now = nowMs();
        if (shown != gLastShown) {
            note("display %#x shows %d degrees", display, shown);
            gLastShown = shown;
        }
        if (shown >= 0) iceland_par_observed(&gAgent, shown, now);
        if (gLevel >= 3) syncPanel(display, shown);
        const int can = (gLevel >= 2) && gMp.ready && display && !CGDisplayIsAsleep(display) && onConsole();
        const IcelandParDecision d = iceland_par_step(&gAgent, now, can);
        if (d.want != gLastWant || d.why != gLastWhy) {
            if (d.want >= 0) {
                note("wants %d degrees: %s%s", d.want, d.why, (d.apply < 0 && gLevel < 2) ? " (observing only)" : "");
            } else {
                note("%s", d.why);
            }
            gLastWant = d.want;
            gLastWhy  = d.why;
        }
        if (d.apply >= 0) {
            char why[240];
            const int ok = applyRotation(display, d.apply, why, sizeof why);
            note("rotate %d -> %d degrees: %s", shown, d.apply, why);
            iceland_par_applied(&gAgent, d.apply, ok, nowMs());
            continue;
        }
        if (d.touch >= 0) {
            iceland_par_touch_done(&gAgent, d.touch, gLevel >= 3 ? pushTouch(d.touch) : 1, nowMs());
            continue;
        }
        if (!gAgain) break;
    }
    gInPolicy = 0;
    const uint64_t now = nowMs();
    // Commit 87000cd7: panel power-on arrives before WindowServer marks the display awake;
    // retry a blocked rotation every 100 ms for up to 3 s after IODisplayWrangler power-on.
    const uint64_t wakeDeadline = (gAgent.blocked && gWokeAt && now < gWokeAt + 3000ULL)
                                      ? (now + 100ULL)
                                      : iceland_par_deadline(&gAgent, now);
    schedule(wakeDeadline);
}

static void readInputs(void) {
    const uint64_t now = nowMs();
    int edge = ICELAND_EDGE_NONE;
    Watched *sens = activeWatcher(kWatchSensors);
    if (gTestEdges) {
        CFPreferencesAppSynchronize(CFSTR(APP_ID));
        Boolean valid = false;
        const CFIndex e = CFPreferencesGetAppIntegerValue(CFSTR("TestEdge"), CFSTR(APP_ID), &valid);
        edge = (valid && e >= ICELAND_EDGE_TOP && e <= ICELAND_EDGE_RIGHT) ? (int)e : ICELAND_EDGE_NONE;
    } else if (sens && sens->service) {
        edge = readEdge(sens->service);
    }
    const int cover = readCover();
    if (edge != gLastEdge) {
        note("edge up: %s%s", iceland_edge_name(edge),
             gTestEdges ? " (test preference)" : (sens ? "" : " (no sensors service)"));
        gLastEdge = edge;
    }
    if (cover != gLastCover) {
        note("keyboard cover: %s", coverName(cover));
        gLastCover = cover;
    }
    iceland_par_cover(&gAgent, cover, now);
    iceland_par_edge(&gAgent, edge, now);
}

static void reloadPrefs(void) {
    CFPreferencesAppSynchronize(CFSTR(APP_ID));
    Boolean valid = false;
    const int locked = CFPreferencesGetAppBooleanValue(CFSTR("Locked"), CFSTR(APP_ID), &valid) && valid;
    if (locked != gAgent.locked) note("rotation lock %s", locked ? "on" : "off");
    iceland_par_lock(&gAgent, locked);
}

static void interestCallback(void *ctx, io_service_t service, natural_t type, void *argument) {
    (void)service;
    (void)argument;
    Watched *w = (Watched *)ctx;
    if (type == kIOMessageServiceIsTerminated) {
        note("%s terminated", w->service_name);
        if (w->interest) IOObjectRelease(w->interest);
        if (w->service)  IOObjectRelease(w->service);
        w->interest = 0;
        w->service  = 0;
    }
    if (w->kind == kWatchAudio || w->kind == kWatchButtons) return;
    if (w->kind == kWatchDisplay) {
        if (gRunning && type == kIOMessageDeviceHasPoweredOn) {
            gWokeAt = nowMs();
            readInputs();
            runPolicy();
        }
        return;
    }
    if (gRunning && (type == kIOMessageServicePropertyChange || type == kIOMessageServiceIsTerminated)) {
        readInputs();
        runPolicy();
    }
}

static void matchedCallback(void *ctx, io_iterator_t iterator) {
    Watched *w = (Watched *)ctx;
    for (io_service_t s; (s = IOIteratorNext(iterator));) {
        if (w->service) {
            IOObjectRelease(s);
            continue;
        }
        w->service = s;
        if (w->kind != kWatchTouch) {
            IOServiceAddInterestNotification(gPort, s, kIOGeneralInterest, interestCallback, w, &w->interest);
        }
        note("matched %s", w->service_name);
    }
    if (gRunning) {
        readInputs();
        runPolicy();
    }
}

static void watchService(Watched *w) {
    CFMutableDictionaryRef match = w->named ? IOServiceNameMatching(w->service_name)
                                            : IOServiceMatching(w->service_name);
    if (!match) return;
    if (IOServiceAddMatchingNotification(gPort, kIOFirstMatchNotification, match,
                                         matchedCallback, w, &w->matching) == KERN_SUCCESS) {
        for (io_service_t s; (s = IOIteratorNext(w->matching));) {
            if (w->service) {
                IOObjectRelease(s);
                continue;
            }
            w->service = s;
            if (w->kind != kWatchTouch) {
                IOServiceAddInterestNotification(gPort, s, kIOGeneralInterest, interestCallback, w, &w->interest);
            }
            note("matched %s", w->service_name);
        }
    }
}

static void reconfiguredCallback(CGDirectDisplayID display, CGDisplayChangeSummaryFlags flags, void *ctx) {
    (void)display;
    (void)ctx;
    if (!(flags & kCGDisplayBeginConfigurationFlag)) runPolicy();
}

// ----------------------------------------------------------------------------- CLI probe / set
static void probe(void) {
    CGDirectDisplayID ids[8];
    uint32_t n = 0;
    if (CGGetOnlineDisplayList(8, ids, &n) != kCGErrorSuccess) n = 0;
    printf("iceland-rotated --probe: level %d, test_edges %d\n", gLevel, gTestEdges);
    for (uint32_t i = 0; i < n; ++i) {
        const CGRect b = CGDisplayBounds(ids[i]);
        printf("  display %#x: vendor %#x model %#x%s, %.0fx%.0f, rot %.0f, %s\n",
               ids[i], CGDisplayVendorNumber(ids[i]), CGDisplayModelNumber(ids[i]),
               CGDisplayIsBuiltin(ids[i]) ? " (built-in)" : "",
               b.size.width, b.size.height, CGDisplayRotation(ids[i]),
               CGDisplayIsAsleep(ids[i]) ? "asleep" : "awake");
    }
    const CGDirectDisplayID d = panelDisplay();
    printf("  panel display: %#x | backend: %s\n", d, gMp.why);
    Watched *sens = activeWatcher(kWatchSensors);
    printf("  sensors: %s, edge=%s | cover=%s | onConsole=%d | locked=%d\n",
           sens ? sens->service_name : "none",
           sens ? iceland_edge_name(readEdge(sens->service)) : "none",
           coverName(readCover()), onConsole(), gAgent.locked);
}

static int setOnce(int degrees, int touch) {
    const CGDirectDisplayID d = panelDisplay();
    char why[240];
    const int before = degreesShown(d);
    if (!applyRotation(d, degrees, why, sizeof why)) {
        printf("iceland-rotated --set %d: display %#x at %d: NOT asked: %s\n", degrees, d, before, why);
        return 1;
    }
    int shown = degreesShown(d);
    for (int i = 0; i < 30 && shown != degrees; ++i) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
        shown = degreesShown(d);
    }
    printf("iceland-rotated --set %d: display %#x %d -> %d (%s)\n",
           degrees, d, before, shown, shown == degrees ? "confirmed" : "timeout");
    if (touch && shown >= 0) {
        pushTouch(shown);
        syncPanel(d, shown);
    }
    return shown == degrees ? 0 : 1;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        gLog = os_log_create(APP_ID, "agent");
        int doProbe = 0, setDeg = -1, touch = 0, level = -1;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--probe") == 0) doProbe = 1;
            else if (strcmp(argv[i], "--set") == 0 && i + 1 < argc) setDeg = atoi(argv[++i]);
            else if (strcmp(argv[i], "--touch") == 0) touch = 1;
            else if (strcmp(argv[i], "--level") == 0 && i + 1 < argc) level = atoi(argv[++i]);
            else if (strcmp(argv[i], "--display") == 0 && i + 1 < argc) gDisplayOverride = (CGDirectDisplayID)strtoul(argv[++i], NULL, 0);
            else if (strcmp(argv[i], "--test-edges") == 0) gTestEdges = 1;
            else if (strcmp(argv[i], "--stderr") == 0) gStderr = 1;
            else {
                fprintf(stderr, "usage: iceland-rotated [--probe | --set DEG [--touch]] [--level N] [--display ID] [--test-edges] [--stderr]\n");
                return 2;
            }
        }
        readBootArgs();
        gLevel = level >= 0 ? (level > 3 ? 3 : level)
                            : (int)bootNumberDual("iceland-rotate", "sm8750-rotate", 0, 0, 3);
        IcelandParConfig config;
        configure(&config);
        iceland_par_init(&gAgent, &config);
        backendInit();
        gPort = IONotificationPortCreate(kIOMainPortDefault);
        CFRunLoopAddSource(CFRunLoopGetMain(), IONotificationPortGetRunLoopSource(gPort), kCFRunLoopDefaultMode);
        for (size_t i = 0; i < kNumWatchers; ++i) watchService(&gWatchers[i]);
        reloadPrefs();

        if (doProbe) {
            probe();
            return 0;
        }
        if (setDeg >= 0) {
            if (!iceland_par_valid_degrees(setDeg)) {
                fprintf(stderr, "iceland-rotated: --set requires 0, 90, 180, or 270\n");
                return 2;
            }
            return setOnce(setDeg, touch);
        }
        if (!gLevel) {
            note("iceland-rotate is 0 or absent: exiting cleanly");
            return 0;
        }

        const CGDirectDisplayID d = panelDisplay();
        note("start (event-driven v1.2.0): level=%d map=%u/%u/%u/%u settle=%ums interval=%ums detach=%ums display=%#x rot=%d backend=%s",
             gLevel, (unsigned)config.rot.degrees[0], (unsigned)config.rot.degrees[1],
             (unsigned)config.rot.degrees[2], (unsigned)config.rot.degrees[3],
             config.rot.settle_ms, config.rot.min_interval_ms, config.detach_hold_ms,
             d, degreesShown(d), gMp.why);

        gTimer = CFRunLoopTimerCreateWithHandler(NULL, CFAbsoluteTimeGetCurrent() + 1e9, 1e9, 0, 0,
            ^(CFRunLoopTimerRef t) { (void)t; runPolicy(); });
        CFRunLoopAddTimer(CFRunLoopGetMain(), gTimer, kCFRunLoopDefaultMode);
        CGDisplayRegisterReconfigurationCallback(reconfiguredCallback, NULL);

        int consoleToken = 0;
        notify_register_dispatch(kCGNotifyGUIConsoleSessionChanged, &consoleToken, dispatch_get_main_queue(),
            ^(int t) { (void)t; if (gRunning) { readInputs(); runPolicy(); } });

        signal(SIGHUP, SIG_IGN);
        dispatch_source_t hup = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGHUP, 0, dispatch_get_main_queue());
        dispatch_source_set_event_handler(hup, ^{ reloadPrefs(); readInputs(); runPolicy(); });
        dispatch_resume(hup);

        int prefsToken = 0;
        notify_register_dispatch(PREFS_NOTIFICATION, &prefsToken, dispatch_get_main_queue(),
            ^(int t) { (void)t; reloadPrefs(); readInputs(); runPolicy(); });

        gRunning = 1;
        readInputs();
        runPolicy();
        CFRunLoopRun();
    }
    return 0;
}
