// SPDX-License-Identifier: BSD-2-Clause-Patent
// Optional hardware button combo watcher for OPD2513 (IcelandButtons / ErhaiButtons).
#pragma once
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>

static void screenshotKeysMessage(void *block, io_service_t service, natural_t type, void *argument) {
    (void)service;
    (void)argument;
    if (type == kIOMessageServicePropertyChange) ((__bridge void (^)(void))block)();
}

static inline void watchScreenshotKeys(void (^block)(void)) {
    static const char *const kNames[] = {"IcelandButtons", "ErhaiButtons"};
    io_service_t buttons = 0;
    for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]) && !buttons; ++i) {
        buttons = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching(kNames[i]));
        if (!buttons) buttons = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(kNames[i]));
    }
    if (!buttons) return;
    IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
    if (!port) {
        IOObjectRelease(buttons);
        return;
    }
    IONotificationPortSetDispatchQueue(port, dispatch_get_main_queue());
    io_object_t interest = 0;
    IOServiceAddInterestNotification(port, buttons, kIOGeneralInterest, screenshotKeysMessage,
                                     (void *)CFBridgingRetain([block copy]), &interest);
    IOObjectRelease(buttons);
}
