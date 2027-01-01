// SPDX-License-Identifier: BSD-2-Clause-Patent
// CLI companion for IcelandPen.app: inspect status & manually override NT36536 stylus scan type.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <libproc.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "PenSession.h"

#define APP_DOMAIN CFSTR("org.unixnu.iceland.pen")

static int cfToInt(CFTypeRef value, int missing) {
    int v = missing;
    if (value && CFGetTypeID(value) == CFNumberGetTypeID()) CFNumberGetValue(value, kCFNumberIntType, &v);
    if (value && CFGetTypeID(value) == CFBooleanGetTypeID()) v = CFBooleanGetValue(value) ? 1 : 0;
    return v;
}

static int readPropInt(io_service_t svc, CFStringRef primary, CFStringRef fallback) {
    if (!svc) return -1;
    CFTypeRef v = IORegistryEntryCreateCFProperty(svc, primary, kCFAllocatorDefault, 0);
    if (!v && fallback) v = IORegistryEntryCreateCFProperty(svc, fallback, kCFAllocatorDefault, 0);
    const int out = cfToInt(v, -1);
    if (v) CFRelease(v);
    return out;
}

static int readPrefInt(CFStringRef key, int missing) {
    CFTypeRef v = CFPreferencesCopyAppValue(key, APP_DOMAIN);
    const int out = cfToInt(v, missing);
    if (v) CFRelease(v);
    return out;
}

static io_service_t findService(const char *const *names, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(names[i]));
        if (s) return s;
    }
    return IO_OBJECT_NULL;
}

static bool isPenDocked(void) {
    static const char *const kChargers[] = { "IcelandPenCharger", "ErhaiPenCharger" };
    io_service_t chg = findService(kChargers, 2);
    if (!chg) return false;
    CFDictionaryRef st = IORegistryEntryCreateCFProperty(chg, CFSTR("PenCharger"), kCFAllocatorDefault, 0);
    const bool attached = (st && CFGetTypeID(st) == CFDictionaryGetTypeID() &&
                           cfToInt(CFDictionaryGetValue(st, CFSTR("Attached")), 0) == 1);
    if (st) CFRelease(st);
    IOObjectRelease(chg);
    return attached;
}

static const char *dictText(CFDictionaryRef st, CFStringRef key, char *out, size_t size) {
    CFStringRef s = CFDictionaryGetValue(st, key);
    if (!s || CFGetTypeID(s) != CFStringGetTypeID() ||
        !CFStringGetCString(s, out, (CFIndex)size, kCFStringEncodingUTF8) || !out[0])
        return "none";
    return out;
}

static void printStatus(io_service_t touch) {
    static const char *const radio[] = {"not used yet", "resetting", "unsupported", "unauthorized", "off", "on"};
    CFDictionaryRef st = CFPreferencesCopyAppValue(CFSTR("State"), APP_DOMAIN);
    char a[256], b[256], pname[2 * MAXCOMLEN + 1] = "";
    if (st && CFGetTypeID(st) == CFDictionaryGetTypeID()) {
        const unsigned pwr = (unsigned)cfToInt(CFDictionaryGetValue(st, CFSTR("Radio")), 0);
        proc_name(cfToInt(CFDictionaryGetValue(st, CFSTR("Process")), 0), pname, sizeof(pname));
        printf("app        %s\n", strcmp(pname, "IcelandPen") == 0 ? "running" : "not running (showing last state)");
        printf("bluetooth  %s\n", pwr < 6 ? radio[pwr] : "unknown");
        printf("pen        %s: %s\n", dictText(st, CFSTR("Name"), a, sizeof(a)), dictText(st, CFSTR("Stage"), b, sizeof(b)));
        printf("firmware   %s, scan type %d\n", dictText(st, CFSTR("Firmware"), a, sizeof(a)), readPrefInt(CFSTR("PenType"), 0));
        printf("commands   %d ack; last error: %s\n",
               cfToInt(CFDictionaryGetValue(st, CFSTR("Acknowledged")), 0),
               dictText(st, CFSTR("Error"), a, sizeof(a)));
    } else {
        puts("app        has not run for this user");
    }
    if (st) CFRelease(st);
    printf("tablet     pen %s\n", isPenDocked() ? "docked (scan off)" : "undocked");
    const int choice = readPrefInt(CFSTR("ScanType"), -1);
    const int curType = readPropInt(touch, CFSTR("IcelandPenType"), CFSTR("ErhaiPenType"));
    const int inUse = readPropInt(touch, CFSTR("IcelandPenInUse"), CFSTR("ErhaiPenInUse"));
    printf("scan       type=%d in_use=%d source=%s\n", curType, inUse, choice < 0 ? "auto(pen)" : "iceland-pen");
}

static int applyChoice(io_service_t touch, int choice) {
    CFNumberRef val = (choice < 0) ? NULL : CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &choice);
    CFPreferencesSetAppValue(CFSTR("ScanType"), val, APP_DOMAIN);
    if (val) CFRelease(val);
    CFPreferencesAppSynchronize(APP_DOMAIN);

    const bool docked = isPenDocked();
    const int type = iceland_pen_scan_type(docked, choice, readPrefInt(CFSTR("PenType"), 0));
    val = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &type);
    kern_return_t rc = IORegistryEntrySetCFProperty(touch, CFSTR("IcelandPenType"), val);
    (void)IORegistryEntrySetCFProperty(touch, CFSTR("ErhaiPenType"), val);
    CFRelease(val);
    if (rc != KERN_SUCCESS) {
        fprintf(stderr, "iceland-pen: touch controller refused IcelandPenType (0x%x)\n", rc);
        return 1;
    }
    if (docked) puts("Pen is docked; scan type will apply once lifted.");
    else if (choice < 0 && !type) puts("Waiting for pen firmware version over BLE.");
    else printf("Applied NT36536 pen scan type %d.\n", type);
    return 0;
}

int main(int argc, char **argv) {
    const char *verb = argc > 1 ? argv[1] : "";
    int choice = -1;
    if (argc == 3 && strcmp(verb, "on") == 0 && argv[2][0] >= '1' && argv[2][0] <= '6' && argv[2][1] == '\0') {
        choice = argv[2][0] - '0';
    } else if (argc != 2 || (strcmp(verb, "status") != 0 && strcmp(verb, "on") != 0 && strcmp(verb, "off") != 0)) {
        fprintf(stderr, "usage: iceland-pen status | on [1-6] | off\n");
        return 2;
    }
    static const char *const kTouchNames[] = { "IcelandTouchHID", "IcelandTouchProbe", "ErhaiTouchHID" };
    io_service_t touch = findService(kTouchNames, 3);
    if (strcmp(verb, "status") == 0) {
        printStatus(touch);
        if (touch) IOObjectRelease(touch);
        return 0;
    }
    if (!touch) {
        fprintf(stderr, "iceland-pen: touch controller service unavailable\n");
        return 1;
    }
    if (strcmp(verb, "off") == 0) choice = 0;
    const int rc = applyChoice(touch, choice);
    IOObjectRelease(touch);
    return rc;
}
