// SPDX-License-Identifier: BSD-2-Clause-Patent
// Ported from yzddmr6/onepluspad-2pro-macos v1.2.0 (userland/osk/erhai-osk.m) for OnePlus Pad 3 Pro (OPD2513 / iceland).
// Decides whether IcelandTouchKeyboard or macOS Accessibility Keyboard is active:
//   - On desktop: beside a physical keyboard (cover or USB/BT with bus transport), icon only; else auto on text-field tap.
//   - At LoginWindow / Lock Screen: always available; beside a connected keyboard, waits for any finger tap, with a
//     5-second liveness fallback to macOS Accessibility Keyboard if TouchKeyboard fails to show above the lock screen.
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <notify.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "OskPolicy.h"
#import "ScreenshotKeys.h"

_Static_assert(ICELAND_OSK_HID_PAGE_GENERIC_DESKTOP == kHIDPage_GenericDesktop &&
                   ICELAND_OSK_HID_USAGE_GD_KEYBOARD == kHIDUsage_GD_Keyboard,
               "OskPolicy.h HID keyboard usage constants must match IOHIDUsageTables.h");

#define APP_ID "org.unixnu.iceland.osk"
#define ICELAND_COVER_IN_USE_KEY "iceland-keyboard-in-use"
#define LEGACY_COVER_IN_USE_KEY "erhai-keyboard-in-use"
static const char *const kCoverServices[] = {
    "IcelandPogoKeyboard",
    "IcelandPogoCover",
    "iceland-keyboard",
    "ErhaiKeyboard",
    "sm8750-keyboard",
};
enum { kCoverServiceCount = sizeof(kCoverServices) / sizeof(kCoverServices[0]) };

#define UA_DOMAIN CFSTR("com.apple.universalaccess")
#define UA_CHANGED CFSTR("UniversalAccessDomainAssistiveControlSettingsDidChangeNotification")

typedef Boolean (*UABoolGetFn)(void);
typedef void (*UAVirtualKeyboardSetFn)(Boolean enabled,
                                       Boolean dwell,
                                       Boolean startStopAssistiveControl,
                                       Boolean startStopDwell);

typedef struct {
    bool ready;
    const char *library;
    UABoolGetFn isEnabled;
    UAVirtualKeyboardSetFn setEnabled;
    UABoolGetFn isRunning;
    UABoolGetFn switchControlEnabled;
    char error[160];
} UaBackend;

typedef struct {
    uint64_t regId;
    uint32_t vendorId;
    uint32_t productId;
    uint32_t primaryUsagePage;
    uint32_t primaryUsage;
    char ioClass[128];
    char transport[64];
    char product[128];
    char serial[16];
} ExternalKeyboard;

static os_log_t gLog;
static bool gStderr = false;
static bool gRunning = false;
static UaBackend gUa;
static enum IcelandOskState gSystemWanted = ICELAND_OSK_LEAVE;

static IONotificationPortRef gPort = NULL;
static io_iterator_t gCoverMatchIters[kCoverServiceCount];
static io_service_t gCoverService = 0;
static io_object_t gCoverInterest = 0;
static bool gCoverInUse = false, gCoverKnown = false;

static io_iterator_t gHidMatchIter = 0;
static io_iterator_t gHidTermIter = 0;
enum { kMaxExternalKeyboards = 32 };
static ExternalKeyboard gExternals[kMaxExternalKeyboards];
static unsigned gExternalCount = 0;
static uint64_t gTouchDevice = 0;
static int gModeToken = NOTIFY_TOKEN_INVALID, gSeenToken = NOTIFY_TOKEN_INVALID;
static uint64_t gMode = 0, gSeen = 0;
static bool gWaiting = false, gLockWord = false;
static enum IcelandOskAsked gAsked = ICELAND_OSK_NOTHING;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (gLog) os_log(gLog, "%{public}s", line);
    if (gStderr) fprintf(stderr, "iceland-osk: %s\n", line);
}

static bool loadUaBackend(void) {
    static const char *const kLibs[] = {
        "/System/Library/PrivateFrameworks/UniversalAccess.framework/Frameworks/UniversalAccessCore.framework/UniversalAccessCore",
        "/System/Library/PrivateFrameworks/UniversalAccess.framework/UniversalAccess",
        "/usr/lib/libUniversalAccess.dylib",
    };
    memset(&gUa, 0, sizeof(gUa));
    for (size_t i = 0; i < sizeof(kLibs) / sizeof(kLibs[0]); ++i) {
        void *handle = dlopen(kLibs[i], RTLD_LAZY | RTLD_LOCAL);
        if (!handle) continue;
        UABoolGetFn isEn = (UABoolGetFn)dlsym(handle, "UAVirtualKeyboardIsEnabled");
        UAVirtualKeyboardSetFn setEn = (UAVirtualKeyboardSetFn)dlsym(handle, "UAVirtualKeyboardSetEnabled");
        UABoolGetFn isRun = (UABoolGetFn)dlsym(handle, "_UniversalAccessAssistiveControlIsRunning");
        if (!isEn || !setEn || !isRun) continue;
        gUa.ready = true;
        gUa.library = kLibs[i];
        gUa.isEnabled = isEn;
        gUa.setEnabled = setEn;
        gUa.isRunning = isRun;
        gUa.switchControlEnabled = (UABoolGetFn)dlsym(handle, "UASwitchControlIsEnabled");
        return true;
    }
    snprintf(gUa.error, sizeof(gUa.error),
             "UniversalAccessCore symbols UAVirtualKeyboardIsEnabled/SetEnabled/_UniversalAccessAssistiveControlIsRunning unavailable");
    return false;
}

static bool atLoginWindow(void) { return geteuid() == 0; }

static bool screenLocked(void) {
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    return iceland_osk_is_locked(gLockWord, [session[@"CGSSessionScreenIsLocked"] boolValue]);
}

static bool readBoolProperty(io_service_t service, CFStringRef key, bool *out) {
    if (!service) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    bool ok = false;
    if (v) {
        if (CFGetTypeID(v) == CFBooleanGetTypeID()) {
            *out = CFBooleanGetValue((CFBooleanRef)v) != false;
            ok = true;
        } else if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongType, &n)) {
                *out = (n != 0);
                ok = true;
            }
        }
        CFRelease(v);
    }
    return ok;
}

static bool readUint32Property(io_service_t service, CFStringRef key, uint32_t *out) {
    if (!service) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    bool ok = false;
    if (v) {
        if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, &n) && n >= 0) {
                *out = (uint32_t)n;
                ok = true;
            }
        }
        CFRelease(v);
    }
    return ok;
}

static void readStringProperty(io_service_t service, CFStringRef key, bool searchParents, char *out, size_t cap) {
    if (!cap) return;
    out[0] = '\0';
    if (!service) return;
    CFTypeRef v = searchParents
        ? IORegistryEntrySearchCFProperty(service, kIOServicePlane, key, kCFAllocatorDefault,
                                          kIORegistryIterateRecursively | kIORegistryIterateParents)
        : IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    if (v) {
        if (CFGetTypeID(v) == CFStringGetTypeID()) {
            CFStringGetCString((CFStringRef)v, out, (CFIndex)cap, kCFStringEncodingUTF8);
        }
        CFRelease(v);
    }
}

static void hidInspectUsages(io_service_t service,
                             uint32_t *primaryPage,
                             uint32_t *primaryUsage,
                             bool *hasKeyboard) {
    *primaryPage = 0;
    *primaryUsage = 0;
    readUint32Property(service, CFSTR(kIOHIDPrimaryUsagePageKey), primaryPage);
    readUint32Property(service, CFSTR(kIOHIDPrimaryUsageKey), primaryUsage);
    if (!hasKeyboard) return;
    *hasKeyboard = (*primaryPage == kHIDPage_GenericDesktop && *primaryUsage == kHIDUsage_GD_Keyboard);
    if (*hasKeyboard) return;

    CFTypeRef pairs = IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDDeviceUsagePairsKey), kCFAllocatorDefault, 0);
    if (!pairs) return;
    if (CFGetTypeID(pairs) == CFArrayGetTypeID()) {
        CFArrayRef arr = (CFArrayRef)pairs;
        CFIndex count = CFArrayGetCount(arr);
        for (CFIndex i = 0; i < count; ++i) {
            CFTypeRef item = CFArrayGetValueAtIndex(arr, i);
            if (!item || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
            CFDictionaryRef dict = (CFDictionaryRef)item;
            CFTypeRef p = CFDictionaryGetValue(dict, CFSTR(kIOHIDDeviceUsagePageKey));
            CFTypeRef u = CFDictionaryGetValue(dict, CFSTR(kIOHIDDeviceUsageKey));
            long pv = -1, uv = -1;
            if (p && u &&
                CFGetTypeID(p) == CFNumberGetTypeID() &&
                CFGetTypeID(u) == CFNumberGetTypeID() &&
                CFNumberGetValue((CFNumberRef)p, kCFNumberLongType, &pv) &&
                CFNumberGetValue((CFNumberRef)u, kCFNumberLongType, &uv) &&
                pv == kHIDPage_GenericDesktop && uv == kHIDUsage_GD_Keyboard) {
                *hasKeyboard = true;
                break;
            }
        }
    }
    CFRelease(pairs);
}

static void inspectHidDevice(io_service_t service, ExternalKeyboard *info, bool *hasUsage, bool *isExternal) {
    memset(info, 0, sizeof(*info));
    IORegistryEntryGetRegistryEntryID(service, &info->regId);
    io_name_t cls = {};
    if (IOObjectGetClass(service, cls) == KERN_SUCCESS) {
        strlcpy(info->ioClass, cls, sizeof(info->ioClass));
    }
    readUint32Property(service, CFSTR(kIOHIDVendorIDKey), &info->vendorId);
    readUint32Property(service, CFSTR(kIOHIDProductIDKey), &info->productId);
    readStringProperty(service, CFSTR(kIOHIDTransportKey), true, info->transport, sizeof(info->transport));
    readStringProperty(service, CFSTR(kIOHIDProductKey), false, info->product, sizeof(info->product));
    readStringProperty(service, CFSTR(kIOHIDSerialNumberKey), false, info->serial, sizeof(info->serial));
    hidInspectUsages(service, &info->primaryUsagePage, &info->primaryUsage, hasUsage);
    bool builtIn = false;
    readBoolProperty(service, CFSTR(kIOHIDBuiltInKey), &builtIn);
    CFTypeRef descriptor = IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDReportDescriptorKey), kCFAllocatorDefault, 0);
    const bool typesLetters = descriptor && CFGetTypeID(descriptor) == CFDataGetTypeID() &&
        iceland_osk_types_letters(CFDataGetBytePtr(descriptor), (size_t)CFDataGetLength(descriptor));
    if (descriptor) CFRelease(descriptor);
    *isExternal = iceland_osk_is_external_keyboard(builtIn,
                                                   info->vendorId,
                                                   info->productId,
                                                   info->transport,
                                                   info->primaryUsagePage,
                                                   info->primaryUsage,
                                                   typesLetters,
                                                   gCoverService != 0);
}

static bool isTouchKeyboard(const ExternalKeyboard *info) {
    char user[16];
    snprintf(user, sizeof(user), "%u", getuid());
    return strcmp(info->product, TOUCH_KEYBOARD_PRODUCT) == 0 && strcmp(info->serial, user) == 0;
}

static bool addExternalKeyboard(const ExternalKeyboard *info) {
    for (unsigned i = 0; i < gExternalCount; ++i) {
        if (gExternals[i].regId == info->regId) return false;
    }
    if (gExternalCount >= kMaxExternalKeyboards) {
        note("external keyboard table full (%u), ignoring %#llx", gExternalCount, (unsigned long long)info->regId);
        return false;
    }
    gExternals[gExternalCount++] = *info;
    return true;
}

static bool removeExternalKeyboard(uint64_t regId, ExternalKeyboard *removed) {
    for (unsigned i = 0; i < gExternalCount; ++i) {
        if (gExternals[i].regId == regId) {
            if (removed) *removed = gExternals[i];
            gExternals[i] = gExternals[--gExternalCount];
            return true;
        }
    }
    return false;
}

static void refreshCoverInUse(void) {
    gCoverInUse = false;
    if (readBoolProperty(gCoverService, CFSTR(ICELAND_COVER_IN_USE_KEY), &gCoverInUse) ||
        readBoolProperty(gCoverService, CFSTR(LEGACY_COVER_IN_USE_KEY), &gCoverInUse)) {
        gCoverKnown = true;
    }
}

static IcelandOskFacts facts(void) {
    return (IcelandOskFacts){
        .switchControl = gUa.switchControlEnabled && gUa.switchControlEnabled(),
        .keyboard = gCoverInUse || gExternalCount > 0,
        .coverUnknown = !gCoverKnown,
        .loginOrLocked = atLoginWindow() || screenLocked(),
        .touchDevice = gTouchDevice != 0,
        .touchSeen = gMode && gSeen == gMode,
        .waiting = gWaiting,
        .asked = gAsked,
    };
}

static const char *stateName(enum IcelandOskState state) {
    return state == ICELAND_OSK_ON ? "on" : state == ICELAND_OSK_OFF ? "off" : "leave";
}

static const char *modeName(enum IcelandOskMode mode) {
    static const char *const names[] = {"away", "manual", "auto", "finger", "always"};
    return (unsigned)mode < 5u ? names[mode] : "away";
}

static void reconcile(const char *trigger);

static void waitForAnswers(int64_t seconds) {
    static unsigned turn;
    const unsigned mine = ++turn;
    gWaiting = true;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, seconds * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (mine != turn) return;
        gWaiting = false;
        gCoverKnown = true;
        reconcile("waited");
    });
}

static void setMode(enum IcelandOskMode mode) {
    if (gMode && (gMode & ICELAND_OSK_MODE_BITS) == mode) return;
    gMode = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) & ~(uint64_t)ICELAND_OSK_MODE_BITS) | mode;
    char name[80];
    snprintf(name, sizeof(name), ICELAND_OSK_MODE_FORMAT, getuid());
    notify_set_state(gModeToken, gMode);
    notify_post(name);
    note("touch keyboard %s", modeName(mode));
    if (gTouchDevice) waitForAnswers(5);
}

static void reconcile(const char *trigger) {
    gAsked = iceland_osk_still_asked(facts());
    setMode(iceland_osk_target(facts()).touch);
    if (!gUa.ready) return;
    const IcelandOskFacts now = facts();
    const IcelandOskTarget target = iceland_osk_target(now);
    const bool enabled = gUa.isEnabled();
    const bool running = gUa.isRunning();
    if (!iceland_osk_switches(&gSystemWanted, target.system, enabled, running)) return;
    gUa.setEnabled(target.system == ICELAND_OSK_ON, false, true, true);
    note("trigger=%s keyboard=%d login-or-locked=%d touch-keyboard=%d seen=%d waiting=%d -> system keyboard %s, enabled=%d->%d running=%d->%d",
         trigger, now.keyboard, now.loginOrLocked, now.touchDevice, now.touchSeen, now.waiting, stateName(target.system),
         enabled, gUa.isEnabled(), running, gUa.isRunning());
}

static void coverInterestCallback(void *ctx, io_service_t service, natural_t messageType, void *argument) {
    (void)ctx;
    (void)service;
    (void)argument;
    if (messageType == kIOMessageServiceIsTerminated) {
        note("cover service terminated");
        if (gCoverInterest) IOObjectRelease(gCoverInterest);
        if (gCoverService) IOObjectRelease(gCoverService);
        gCoverInterest = 0;
        gCoverService = 0;
        gCoverInUse = false;
        gCoverKnown = true;
        if (gRunning) reconcile("cover-terminated");
        return;
    }
    if (messageType == kIOMessageServicePropertyChange) {
        const bool prev = gCoverInUse;
        refreshCoverInUse();
        if (prev != gCoverInUse) {
            note("cover in-use=%d", gCoverInUse ? 1 : 0);
        }
        if (gRunning) reconcile("cover-property");
    }
}

static void uaChangedCallback(CFNotificationCenterRef center, void *observer, CFNotificationName name,
                              const void *object, CFDictionaryRef userInfo) {
    (void)center;
    (void)observer;
    (void)name;
    (void)object;
    CFNumberRef pid = userInfo ? CFDictionaryGetValue(userInfo, CFSTR("pid")) : NULL;
    int poster = 0;
    if (pid && CFGetTypeID(pid) == CFNumberGetTypeID() && CFNumberGetValue(pid, kCFNumberIntType, &poster) &&
        poster == getpid()) {
        return;
    }
    CFPreferencesAppSynchronize(UA_DOMAIN);
    if (gRunning) reconcile("ua-changed");
}

#define SCREEN_LOCKED CFSTR("com.apple.screenIsLocked")
#define SCREEN_UNLOCKED CFSTR("com.apple.screenIsUnlocked")

static void lockCallback(CFNotificationCenterRef center, void *observer, CFNotificationName name, const void *object,
                         CFDictionaryRef userInfo) {
    (void)center;
    (void)observer;
    (void)object;
    (void)userInfo;
    gLockWord = CFEqual(name, SCREEN_LOCKED);
    reconcile(gLockWord ? "locked" : "unlocked");
}

static void drainCoverIterator(io_iterator_t iterator, bool notifyReconcile) {
    bool foundNew = false;
    for (io_service_t s; (s = IOIteratorNext(iterator));) {
        if (gCoverService) {
            IOObjectRelease(s);
            continue;
        }
        gCoverService = s;
        IOServiceAddInterestNotification(gPort, s, kIOGeneralInterest, coverInterestCallback, NULL, &gCoverInterest);
        refreshCoverInUse();
        note("watching cover service (in-use=%d)", gCoverInUse ? 1 : 0);
        foundNew = true;
    }
    if (foundNew && notifyReconcile && gRunning) reconcile("cover-matched");
}

static void coverMatchedCallback(void *ctx, io_iterator_t iterator) {
    (void)ctx;
    drainCoverIterator(iterator, true);
}

static void drainHidMatched(io_iterator_t iterator, bool notifyReconcile) {
    bool changed = false;
    for (io_service_t s; (s = IOIteratorNext(iterator));) {
        ExternalKeyboard info;
        bool isExternal = false;
        inspectHidDevice(s, &info, NULL, &isExternal);
        IOObjectRelease(s);
        if (isTouchKeyboard(&info)) {
            gTouchDevice = info.regId;
            gMode = 0;  // a new TouchKeyboard process is asked anew so stale answers never count
            changed = true;
        }
        if (isExternal && addExternalKeyboard(&info)) {
            note("external keyboard added: reg=%#llx class=%s vid=%#06x pid=%#06x primary=%u/%u transport=%s product=%s (total=%u)",
                 (unsigned long long)info.regId, info.ioClass, info.vendorId, info.productId,
                 info.primaryUsagePage, info.primaryUsage,
                 info.transport[0] ? info.transport : "-", info.product[0] ? info.product : "-", gExternalCount);
            changed = true;
        }
    }
    if (changed && notifyReconcile && gRunning) reconcile("hid-added");
}

static void drainHidTerminated(io_iterator_t iterator, bool notifyReconcile) {
    bool changed = false;
    for (io_service_t s; (s = IOIteratorNext(iterator));) {
        uint64_t regId = 0;
        IORegistryEntryGetRegistryEntryID(s, &regId);
        IOObjectRelease(s);
        if (regId == gTouchDevice) {
            gTouchDevice = 0;
            gWaiting = false;
            changed = true;
        }
        ExternalKeyboard removed;
        if (removeExternalKeyboard(regId, &removed)) {
            note("external keyboard removed: reg=%#llx class=%s vid=%#06x pid=%#06x (total=%u)",
                 (unsigned long long)removed.regId, removed.ioClass, removed.vendorId, removed.productId, gExternalCount);
            changed = true;
        }
    }
    if (changed && notifyReconcile && gRunning) reconcile("hid-removed");
}

static void hidMatchedCallback(void *ctx, io_iterator_t iterator) {
    (void)ctx;
    drainHidMatched(iterator, true);
}

static void hidTerminatedCallback(void *ctx, io_iterator_t iterator) {
    (void)ctx;
    drainHidTerminated(iterator, true);
}

static void probe(void) {
    gCoverKnown = true;
    notify_get_state(gModeToken, &gMode);
    notify_get_state(gSeenToken, &gSeen);

    io_service_t cover = IO_OBJECT_NULL;
    for (unsigned i = 0; i < kCoverServiceCount && !cover; ++i) {
        cover = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching(kCoverServices[i]));
    }
    bool coverFound = false;
    if (cover) {
        coverFound = true;
        if (!readBoolProperty(cover, CFSTR(ICELAND_COVER_IN_USE_KEY), &gCoverInUse)) {
            readBoolProperty(cover, CFSTR(LEGACY_COVER_IN_USE_KEY), &gCoverInUse);
        }
        IOObjectRelease(cover);
    }

    printf("iceland-osk --probe\n");
    printf("  session: %s\n", atLoginWindow() ? "loginwindow" : "aqua");
    printf("  backend: %s\n", gUa.ready ? gUa.library : gUa.error);
    if (gUa.ready) {
        printf("  osk: enabled=%d running=%d switch-control=%d\n",
               gUa.isEnabled() ? 1 : 0,
               gUa.isRunning() ? 1 : 0,
               (gUa.switchControlEnabled && gUa.switchControlEnabled()) ? 1 : 0);
    }
    printf("  cover: %s in-use=%d\n", coverFound ? "found" : "absent", gCoverInUse ? 1 : 0);
    printf("  keyboard HID devices:\n");

    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOHIDDevice"), &it) == KERN_SUCCESS) {
        for (io_service_t s; (s = IOIteratorNext(it));) {
            ExternalKeyboard info;
            bool hasUsage = false, isExternal = false;
            inspectHidDevice(s, &info, &hasUsage, &isExternal);
            IOObjectRelease(s);
            if (isExternal) addExternalKeyboard(&info);
            if (isTouchKeyboard(&info)) gTouchDevice = info.regId;
            if (hasUsage) {
                printf("    reg=%#llx class=%s vid=%#06x pid=%#06x primary=%u/%u transport=%s product=\"%s\" external=%s\n",
                       (unsigned long long)info.regId, info.ioClass, info.vendorId, info.productId,
                       info.primaryUsagePage, info.primaryUsage,
                       info.transport[0] ? info.transport : "-", info.product[0] ? info.product : "-",
                       isExternal ? "yes" : "no");
            }
        }
        IOObjectRelease(it);
    }

    const IcelandOskFacts now = facts();
    const IcelandOskTarget target = iceland_osk_target(now);
    printf("  external-keyboards: %u\n", gExternalCount);
    printf("  login-or-locked=%d touch-keyboard=%d seen=%d\n", now.loginOrLocked, now.touchDevice, now.touchSeen);
    printf("  target: touch=%s system=%s\n", modeName(target.touch), stateName(target.system));
}

int main(int argc, char **argv) {
    @autoreleasepool {
        bool doProbe = false;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--probe") == 0) doProbe = true;
            else if (strcmp(argv[i], "--stderr") == 0) gStderr = true;
            else {
                fprintf(stderr, "usage: iceland-osk [--probe | --stderr]\n");
                return 2;
            }
        }

        gLog = os_log_create(APP_ID, "daemon");
        loadUaBackend();
        char name[80];
        snprintf(name, sizeof(name), ICELAND_OSK_MODE_FORMAT, getuid());
        notify_register_check(name, &gModeToken);
        snprintf(name, sizeof(name), ICELAND_OSK_SEEN_FORMAT, getuid());
        notify_register_dispatch(name, &gSeenToken, dispatch_get_main_queue(), ^(int token) {
            notify_get_state(token, &gSeen);
            gAsked = iceland_osk_heard(gAsked, gMode, gSeen);
            if (gRunning) reconcile("touch-keyboard-seen");
        });

        if (doProbe) {
            probe();
            return gUa.ready ? 0 : 1;
        }

        if (!gUa.ready) note("%s: IcelandTouchKeyboard has no substitute", gUa.error);

        gPort = IONotificationPortCreate(kIOMainPortDefault);
        if (!gPort) {
            note("IONotificationPortCreate failed");
            return 1;
        }
        IONotificationPortSetDispatchQueue(gPort, dispatch_get_main_queue());

        if (IOServiceAddMatchingNotification(gPort, kIOTerminatedNotification,
                                             IOServiceMatching("IOHIDDevice"),
                                             hidTerminatedCallback, NULL, &gHidTermIter) == KERN_SUCCESS) {
            for (io_service_t s; (s = IOIteratorNext(gHidTermIter));) IOObjectRelease(s);
        }
        for (unsigned i = 0; i < kCoverServiceCount; ++i) {
            if (IOServiceAddMatchingNotification(gPort, kIOFirstMatchNotification,
                                                 IOServiceNameMatching(kCoverServices[i]),
                                                 coverMatchedCallback, NULL, &gCoverMatchIters[i]) == KERN_SUCCESS) {
                drainCoverIterator(gCoverMatchIters[i], false);
            }
        }
        if (IOServiceAddMatchingNotification(gPort, kIOFirstMatchNotification,
                                             IOServiceMatching("IOHIDDevice"),
                                             hidMatchedCallback, NULL, &gHidMatchIter) == KERN_SUCCESS) {
            drainHidMatched(gHidMatchIter, false);
        }

        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), NULL, uaChangedCallback, UA_CHANGED,
                                        NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), NULL, lockCallback, SCREEN_LOCKED,
                                        NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), NULL, lockCallback, SCREEN_UNLOCKED,
                                        NULL, CFNotificationSuspensionBehaviorDeliverImmediately);

        watchScreenshotKeys(^{
            gAsked = gAsked == ICELAND_OSK_SYSTEM ? ICELAND_OSK_UP : ICELAND_OSK_SYSTEM;
            reconcile("screenshot-keys");
        });

        gRunning = true;
        const int64_t graceSeconds = gCoverService ? 5 : 2;
        note("started (session=%s cover=%s ext=%u touch-keyboard=%d locked=%d system-keyboard=%d)",
             atLoginWindow() ? "loginwindow" : "aqua", !gCoverKnown ? "unknown" : gCoverInUse ? "in-use" : "away",
             gExternalCount, gTouchDevice != 0, screenLocked(), gUa.ready && gUa.isEnabled());
        waitForAnswers(graceSeconds);
        reconcile("startup");
        CFRunLoopRun();
    }
    return 0;
}
