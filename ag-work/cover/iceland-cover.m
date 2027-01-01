// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 Smart Keyboard Cover BLE Auto-Pair & Native macOS Batteries Widget Daemon.
// Ported from onepluspad-2pro-macos v1.2.0 userland/cover (incl. e54a3d16) and adapted for OnePlus Pad 3 Pro (OPD2513).
#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/ps/IOPowerSources.h>
#include <notify.h>
#include <os/log.h>

#include "CoverPolicy.h"

static const int64_t kScanSeconds = 31;
static NSString *const kKnownCover = @"cover";
static NSString *const kBatteryId  = @"org.unixnu.iceland.cover";

typedef struct OpaqueIOPSPowerSourceID *IOPSPowerSourceID;
extern IOReturn IOPSCreatePowerSource(IOPSPowerSourceID *source);
extern IOReturn IOPSSetPowerSourceDetails(IOPSPowerSourceID source, CFDictionaryRef details);
extern IOReturn IOPSReleasePowerSource(IOPSPowerSourceID source);
extern CFTypeRef IOPSCopyPowerSourcesByType(int type);

#define kIOPSAccessoryType          "Accessory Source"
#define kIOPSAccessoryCategoryKey   "Accessory Category"
#define kIOPSAccessoryIdentifierKey "Accessory Identifier"
#define kIOPSAccNotifyAttach        "com.apple.system.accpowersources.attach"
enum { kIOPSSourceForAccessories = 4 };

static bool isCoverName(NSString *name) {
    return name ? iceland_cover_name_matches(name.UTF8String) : false;
}

static bool isCoverHardware(NSDictionary *details) {
    NSNumber *vid = details[@kIOPSVendorIDKey];
    NSNumber *pid = details[@kIOPSProductIDKey];
    return vid && pid && iceland_cover_hardware_matches(vid.unsignedIntValue, pid.unsignedIntValue);
}

static bool listedOverBluetooth(void) {
    CFTypeRef info = IOPSCopyPowerSourcesByType(kIOPSSourceForAccessories);
    if (!info) return false;
    bool listed = false;
    for (id source in CFBridgingRelease(IOPSCopyPowerSourcesList(info))) {
        NSDictionary *details = (__bridge NSDictionary *)IOPSGetPowerSourceDescription(info, (__bridge CFTypeRef)source);
        listed |= (isCoverHardware(details) || isCoverName(details[@kIOPSNameKey])) &&
                  ![details[@kIOPSAccessoryIdentifierKey] isEqual:kBatteryId];
    }
    CFRelease(info);
    return listed;
}

@interface IcelandCoverDaemon : NSObject <CBCentralManagerDelegate>
- (void)found:(io_iterator_t)services;
- (void)keyboardChanged;
@end

static void onCoverAppeared(void *ctx, io_iterator_t services) {
    [(__bridge IcelandCoverDaemon *)ctx found:services];
}

static void onCoverMessage(void *ctx, io_service_t service, natural_t type, void *arg) {
    (void)service; (void)arg;
    if (type == kIOMessageServicePropertyChange || type == kIOMessageServiceIsTerminated) {
        [(__bridge IcelandCoverDaemon *)ctx keyboardChanged];
    }
}

@implementation IcelandCoverDaemon {
    os_log_t _log;
    CBCentralManager *_central;
    CBPeripheral *_peer;
    IONotificationPortRef _port;
    io_service_t _keyboard;
    io_object_t _interest;
    bool _attached;
    NSUInteger _lookGen;
    IOPSPowerSourceID _battery;
}

- (instancetype)init {
    self = [super init];
    if (!self) return nil;
    _log = os_log_create("org.unixnu.iceland.cover", "daemon");
    _port = IONotificationPortCreate(kIOMainPortDefault);
    IONotificationPortSetDispatchQueue(_port, dispatch_get_main_queue());

    const char *svcNames[] = { "IcelandPogoKeyboard", "IcelandPogoCover", "iceland-keyboard", "ErhaiKeyboard" };
    for (unsigned i = 0; i < sizeof(svcNames) / sizeof(svcNames[0]); ++i) {
        io_iterator_t it = IO_OBJECT_NULL;
        if (IOServiceAddMatchingNotification(_port, kIOFirstMatchNotification,
                                             IOServiceMatching(svcNames[i]),
                                             onCoverAppeared, (__bridge void *)self, &it) == KERN_SUCCESS) {
            [self found:it];
        }
    }

    int token = 0;
    notify_register_dispatch(kIOPSAccNotifyAttach, &token, dispatch_get_main_queue(), ^(int which) {
        (void)which;
        [self publishBattery];
    });
    os_log(_log, "started OPD2513 cover companion (v1.2.0 rules)");
    return self;
}

- (void)found:(io_iterator_t)services {
    for (io_service_t s; (s = IOIteratorNext(services));) {
        if (_keyboard) {
            IOObjectRelease(s);
            continue;
        }
        _keyboard = s;
        IOServiceAddInterestNotification(_port, s, kIOGeneralInterest, onCoverMessage, (__bridge void *)self, &_interest);
        [self keyboardChanged];
    }
}

- (NSNumber *)numProp:(CFStringRef)key {
    if (!_keyboard) return nil;
    id v = CFBridgingRelease(IORegistryEntryCreateCFProperty(_keyboard, key, kCFAllocatorDefault, 0));
    return [v isKindOfClass:[NSNumber class]] ? v : nil;
}

- (bool)readCharging {
    NSNumber *chgBool = [self numProp:CFSTR("CoverBatteryCharging")];
    if (chgBool) return chgBool.boolValue;
    // Compatibility with older kernel driver publishing raw 2-bit CoverBatteryCharge (3 == charging, 2 == full).
    NSNumber *chgCode = [self numProp:CFSTR("CoverBatteryCharge")];
    return chgCode && chgCode.intValue == 3;
}

- (void)publishBattery {
    NSNumber *pct = [self numProp:CFSTR("CoverBatteryPercent")];
    const bool charging = [self readCharging];
    const bool ok = iceland_cover_should_publish_serial_battery(
        listedOverBluetooth(), pct != nil, pct ? pct.intValue : -1, charging);
    if (!ok) {
        if (_battery) {
            IOPSReleasePowerSource(_battery);
            _battery = NULL;
        }
        return;
    }
    IOReturn rc = _battery ? kIOReturnSuccess : IOPSCreatePowerSource(&_battery);
    if (rc == kIOReturnSuccess) {
        rc = IOPSSetPowerSourceDetails(_battery, (__bridge CFDictionaryRef)@{
            @kIOPSNameKey: @"OnePlus Pad 3 Pro Keyboard",
            @kIOPSTypeKey: @kIOPSAccessoryType,
            @kIOPSAccessoryCategoryKey: @"Keyboard",
            @kIOPSAccessoryIdentifierKey: kBatteryId,
            @kIOPSTransportTypeKey: @kIOPSSerialTransportType,
            @kIOPSIsPresentKey: @YES,
            @kIOPSCurrentCapacityKey: pct,
            @kIOPSMaxCapacityKey: @100,
            @kIOPSPowerSourceStateKey: @kIOPSACPowerValue,
            @kIOPSIsChargingKey: @(charging),
        });
    }
    if (rc != kIOReturnSuccess) os_log_error(_log, "cover battery update failed: 0x%x", (unsigned)rc);
}

- (void)keyboardChanged {
    [self publishBattery];
    NSNumber *att = [self numProp:CFSTR("iceland-keyboard-attached")]
                 ?: [self numProp:CFSTR("erhai-keyboard-attached")];
    const bool now = att.boolValue;
    if (now == _attached) return;
    _attached = now;
    if (!_attached) return;
    if (!_central) _central = [[CBCentralManager alloc] initWithDelegate:self queue:nil];
    [self look];
}

- (void)afterScan:(dispatch_block_t)block {
    const NSUInteger gen = ++_lookGen;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kScanSeconds * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (gen == self->_lookGen) block();
    });
}

- (void)look {
    if (_central.state != CBManagerStatePoweredOn) return;
    [_central stopScan];
    NSString *known = [NSUserDefaults.standardUserDefaults stringForKey:kKnownCover];
    NSUUID *uuid = known ? [[NSUUID alloc] initWithUUIDString:known] : nil;
    CBPeripheral *p = uuid ? [_central retrievePeripheralsWithIdentifiers:@[uuid]].firstObject : nil;
    if (!p) { [self scan]; return; }
    [self connect:p];
    [self afterScan:^{
        if (self->_peer.state != CBPeripheralStateConnected) [self scan];
    }];
}

- (void)scan {
    [_central scanForPeripheralsWithServices:nil options:nil];
    [self afterScan:^{
        [self->_central stopScan];
    }];
}

- (void)connect:(CBPeripheral *)p {
    if (_peer && _peer != p) [_central cancelPeripheralConnection:_peer];
    _peer = p;
    [_central connectPeripheral:p options:nil];
}

- (void)centralManagerDidUpdateState:(CBCentralManager *)manager {
    (void)manager;
    if (_attached) [self look];
}

- (void)centralManager:(CBCentralManager *)manager
 didDiscoverPeripheral:(CBPeripheral *)p
     advertisementData:(NSDictionary<NSString *, id> *)data
                  RSSI:(NSNumber *)rssi {
    (void)rssi;
    NSString *name = data[CBAdvertisementDataLocalNameKey] ?: p.name;
    if (!isCoverName(name)) return;
    [manager stopScan];
    [self connect:p];
}

- (void)centralManager:(CBCentralManager *)manager didConnectPeripheral:(CBPeripheral *)p {
    (void)manager;
    [NSUserDefaults.standardUserDefaults setObject:p.identifier.UUIDString forKey:kKnownCover];
    os_log(_log, "BLE cover connected: %{public}@", p.identifier.UUIDString);
}

- (void)centralManager:(CBCentralManager *)manager didFailToConnectPeripheral:(CBPeripheral *)p error:(NSError *)error {
    (void)manager; (void)p;
    os_log_error(_log, "BLE cover connect failed: %{public}@", error.localizedDescription);
}
@end

int main(void) {
    @autoreleasepool {
        CFBridgingRetain([IcelandCoverDaemon new]);
        dispatch_main();
    }
}
