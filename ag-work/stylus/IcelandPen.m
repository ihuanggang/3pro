// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 Active Stylus Companion App (IcelandPen.app).
// Connects to OnePlus / OPPO Pencil over BLE GATT, activates 120 Hz screen link, coordinates
// NT36536 scan type + iceland-panel-rate 120 Hz cap, and keeps cursor on built-in display.
#import <AppKit/AppKit.h>
#import <CoreBluetooth/CoreBluetooth.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <os/log.h>
#include <unistd.h>
#include "PenSession.h"

static const NSTimeInterval kScanSeconds = 30.72;

static __kindof CBAttribute *findAttr(NSArray<CBAttribute *> *attributes, const char *uuid) {
    CBUUID *wanted = [CBUUID UUIDWithString:@(uuid)];
    for (CBAttribute *a in attributes)
        if ([a.UUID isEqual:wanted]) return a;
    return nil;
}

static io_service_t findMatchingService(const char *const *names, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(names[i]));
        if (s) return s;
    }
    return IO_OBJECT_NULL;
}

static io_service_t findTouchService(void) {
    static const char *const kTouchNames[] = { "IcelandTouchHID", "IcelandTouchProbe", "ErhaiTouchHID" };
    return findMatchingService(kTouchNames, sizeof(kTouchNames) / sizeof(kTouchNames[0]));
}

static io_service_t findChargerService(void) {
    static const char *const kChargerNames[] = { "IcelandPenCharger", "ErhaiPenCharger" };
    return findMatchingService(kChargerNames, sizeof(kChargerNames) / sizeof(kChargerNames[0]));
}

static void warpCursorToBuiltinPanel(void) {
    CGDirectDisplayID ids[8];
    uint32_t n = 0;
    CGEventRef now = CGEventCreate(NULL);
    if (now) {
        CGGetDisplaysWithPoint(CGEventGetLocation(now), 1, ids, &n);
        CFRelease(now);
        if (n && CGDisplayIsBuiltin(ids[0])) return;
    }
    if (CGGetActiveDisplayList(8, ids, &n) != kCGErrorSuccess) return;
    for (uint32_t i = 0; i < n; ++i) {
        if (!CGDisplayIsBuiltin(ids[i])) continue;
        const CGRect panel = CGDisplayBounds(ids[i]);
        CGWarpMouseCursorPosition(CGPointMake(CGRectGetMidX(panel), CGRectGetMidY(panel)));
        CGAssociateMouseAndMouseCursorPosition(true);
        break;
    }
}

@interface IcelandPenApp : NSObject <NSApplicationDelegate, CBCentralManagerDelegate, CBPeripheralDelegate>
- (void)dockChanged;
@end

static void onChargerMessage(void *ctx, io_service_t service, natural_t type, void *arg) {
    (void)service; (void)arg;
    if (type == kIOMessageServicePropertyChange) [(__bridge IcelandPenApp *)ctx dockChanged];
}

@implementation IcelandPenApp {
    os_log_t _log;
    IcelandPenSession _session;
    CBCentralManager *_central;
    CBPeripheral *_peer;
    CBCharacteristic *_version;
    CBCharacteristic *_commands;
    NSTimer *_scanEnd;
    NSString *_stage;
    NSString *_failure;
    unsigned _acknowledged;
    io_service_t _charger;
    io_object_t _interest;
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
    (void)note;
    _log = os_log_create("org.unixnu.iceland.pen", "app");
    _stage = @"no pen yet";
    _charger = findChargerService();
    if (_charger) {
        IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
        if (port) {
            IONotificationPortSetDispatchQueue(port, dispatch_get_main_queue());
            IOServiceAddInterestNotification(port, _charger, kIOGeneralInterest, onChargerMessage, (__bridge void *)self, &_interest);
        }
    }
    [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceDidWakeNotification
                                                                object:nil
                                                                 queue:nil
                                                            usingBlock:^(NSNotification *n) {
                                                                (void)n;
                                                                [self applyAndSend:iceland_pen_activate(&self->_session)];
                                                            }];
    [NSEvent addGlobalMonitorForEventsMatchingMask:NSEventMaskTabletProximity handler:^(NSEvent *event) {
        if (event.enteringProximity) warpCursorToBuiltinPanel();
    }];
    _session.type = (int)[NSUserDefaults.standardUserDefaults integerForKey:@"PenType"];
    if (self.remembered) [self useBluetooth];
    [self dockChanged];
    [self applyAndSend:(IcelandPenFrames){0, {{0, {0}}}}];
    [self record:nil error:nil];
    os_log(_log, "started OPD2513 stylus companion");
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)visible {
    (void)app; (void)visible;
    [self useBluetooth];
    [self scan];
    return NO;
}

- (NSUUID *)remembered {
    NSString *text = [NSUserDefaults.standardUserDefaults stringForKey:@"Pen"];
    return text ? [[NSUUID alloc] initWithUUIDString:text] : nil;
}

- (void)record:(NSString *)now error:(NSError *)error {
    if (now) _stage = now;
    if (error) _failure = error.localizedDescription;
    [NSUserDefaults.standardUserDefaults setObject:@{
        @"Process": @(getpid()),
        @"Radio": @(_central ? _central.state : 0),
        @"Stage": _stage ?: @"",
        @"Name": _peer.name ?: @"",
        @"Firmware": @(_session.firmware),
        @"Acknowledged": @(_acknowledged),
        @"Error": _failure ?: @"",
    } forKey:@"State"];
}

- (void)applyAndSend:(IcelandPenFrames)out {
    NSNumber *choice = [NSUserDefaults.standardUserDefaults objectForKey:@"ScanType"];
    const int type = iceland_pen_scan_type(_session.docked, choice ? choice.intValue : -1, _session.type);
    const bool inUse = iceland_pen_in_use(&_session, type);
    io_service_t touch = findTouchService();
    if (touch) {
        // Set both OPD2513 and legacy property names so iceland-panel-rate & touch drivers stay in sync.
        IORegistryEntrySetCFProperty(touch, CFSTR("IcelandPenType"), (__bridge CFNumberRef)@(type));
        IORegistryEntrySetCFProperty(touch, CFSTR("IcelandPenInUse"), inUse ? kCFBooleanTrue : kCFBooleanFalse);
        IORegistryEntrySetCFProperty(touch, CFSTR("ErhaiPenType"), (__bridge CFNumberRef)@(type));
        IORegistryEntrySetCFProperty(touch, CFSTR("ErhaiPenInUse"), inUse ? kCFBooleanTrue : kCFBooleanFalse);
        IOObjectRelease(touch);
    }
    if (_peer && _commands) {
        for (unsigned i = 0; i < out.count; ++i) {
            [_peer writeValue:[NSData dataWithBytes:out.frame[i].bytes length:out.frame[i].size]
            forCharacteristic:_commands
                         type:CBCharacteristicWriteWithResponse];
        }
    }
}

- (void)dockChanged {
    if (!_charger) return;
    NSDictionary *state = CFBridgingRelease(IORegistryEntryCreateCFProperty(_charger, CFSTR("PenCharger"), kCFAllocatorDefault, 0));
    const bool docked = [state[@"Attached"] boolValue];
    if (docked == _session.docked) return;
    [self applyAndSend:iceland_pen_dock(&_session, docked)];
    if (docked) [self useBluetooth];
    else if (!_session.linked) [self seek];
}

- (void)useBluetooth {
    if (!_central) _central = [[CBCentralManager alloc] initWithDelegate:self queue:nil];
}

- (void)seek {
    if (_central.state != CBManagerStatePoweredOn) return;
    CBPeripheral *known = [_central retrieveConnectedPeripheralsWithServices:@[[CBUUID UUIDWithString:@kIcelandPenService]]].firstObject;
    if (!known && self.remembered) known = [_central retrievePeripheralsWithIdentifiers:@[self.remembered]].firstObject;
    if (known) [self connect:known];
    [self scan];
}

- (void)scan {
    if (_central.state != CBManagerStatePoweredOn || _session.docked) return;
    [_central scanForPeripheralsWithServices:nil options:nil];
    [_scanEnd invalidate];
    _scanEnd = [NSTimer scheduledTimerWithTimeInterval:kScanSeconds repeats:NO block:^(NSTimer *t) {
        (void)t;
        [self->_central stopScan];
    }];
    if (!_peer) [self record:@"looking for a pen" error:nil];
}

- (void)connect:(CBPeripheral *)p {
    if (_peer && _peer != p) [_central cancelPeripheralConnection:_peer];
    _peer = p;
    if (iceland_pen_unlink(&_session)) [self applyAndSend:(IcelandPenFrames){0, {{0, {0}}}}];
    [_central connectPeripheral:p options:nil];
    [self record:@"waiting for the pen to answer" error:nil];
}

- (void)centralManagerDidUpdateState:(CBCentralManager *)manager {
    if (manager.state != CBManagerStatePoweredOn) {
        _peer = nil;
        if (iceland_pen_unlink(&_session)) [self applyAndSend:(IcelandPenFrames){0, {{0, {0}}}}];
    }
    [self record:(manager.state == CBManagerStatePoweredOn ? @"no pen yet" : @"Bluetooth is not available") error:nil];
    [self seek];
}

- (void)centralManager:(CBCentralManager *)manager
 didDiscoverPeripheral:(CBPeripheral *)p
     advertisementData:(NSDictionary<NSString *, id> *)data
                  RSSI:(NSNumber *)rssi {
    (void)manager; (void)rssi;
    NSString *name = data[CBAdvertisementDataLocalNameKey] ?: p.name;
    if (iceland_pen_is_candidate(name.UTF8String)) [self connect:p];
}

- (void)centralManager:(CBCentralManager *)manager didConnectPeripheral:(CBPeripheral *)p {
    if (p != _peer) return;
    [manager stopScan];
    _version = _commands = nil;
    p.delegate = self;
    [p discoverServices:nil];
    [self record:@"connected, reading services" error:nil];
}

- (void)centralManager:(CBCentralManager *)manager didFailToConnectPeripheral:(CBPeripheral *)p error:(NSError *)error {
    (void)manager;
    if (p == _peer) [self record:@"could not connect" error:error];
}

- (void)centralManager:(CBCentralManager *)manager didDisconnectPeripheral:(CBPeripheral *)p error:(NSError *)error {
    (void)manager;
    if (p != _peer) return;
    if (_session.linked) [self connect:p];
    [self record:nil error:error];
}

- (void)peripheral:(CBPeripheral *)p didDiscoverServices:(NSError *)error {
    CBService *pen = findAttr(p.services, kIcelandPenService);
    CBService *info = findAttr(p.services, kIcelandPenDeviceInformation);
    if (pen) {
        [p discoverCharacteristics:nil forService:(info ?: pen)];
        return;
    }
    [self record:@"no pen command service; forget pen in Bluetooth settings and lift again" error:error];
    [_central cancelPeripheralConnection:p];
}

- (void)peripheral:(CBPeripheral *)p didDiscoverCharacteristicsForService:(CBService *)service error:(NSError *)error {
    CBService *pen = findAttr(p.services, kIcelandPenService);
    if (service != pen) {
        _version = findAttr(service.characteristics, kIcelandPenFirmwareRevision);
        [p discoverCharacteristics:nil forService:pen];
        return;
    }
    _commands = findAttr(service.characteristics, kIcelandPenCommands);
    [self record:(_commands ? @"asking for pen reports" : @"pen has no command characteristic") error:error];
    if (_commands) [p setNotifyValue:YES forCharacteristic:_commands];
}

- (void)peripheral:(CBPeripheral *)p didUpdateNotificationStateForCharacteristic:(CBCharacteristic *)c error:(NSError *)error {
    (void)c;
    NSUserDefaults *store = NSUserDefaults.standardUserDefaults;
    iceland_pen_linked(&_session, [p.identifier isEqual:self.remembered] ? (int)[store integerForKey:@"PenType"] : 0);
    [store setObject:p.identifier.UUIDString forKey:@"Pen"];
    [store setInteger:_session.type forKey:@"PenType"];
    [self record:@"ready" error:error];
    if (_version) [p readValueForCharacteristic:_version];
    else [self applyAndSend:iceland_pen_firmware_read(&_session, NULL)];
}

- (void)peripheral:(CBPeripheral *)p didUpdateValueForCharacteristic:(CBCharacteristic *)c error:(NSError *)error {
    (void)p;
    if (c == _version) {
        NSString *text = c.value ? [[NSString alloc] initWithData:c.value encoding:NSUTF8StringEncoding] : nil;
        [self applyAndSend:iceland_pen_firmware_read(&_session, text.UTF8String)];
    } else if (c.value) {
        iceland_pen_received(&_session, (const uint8_t *)c.value.bytes, c.value.length);
        [self applyAndSend:(IcelandPenFrames){0, {{0, {0}}}}];
    }
    [NSUserDefaults.standardUserDefaults setInteger:_session.type forKey:@"PenType"];
    [self record:nil error:error];
}

- (void)peripheral:(CBPeripheral *)p didWriteValueForCharacteristic:(CBCharacteristic *)c error:(NSError *)error {
    (void)p; (void)c;
    if (!error) ++_acknowledged;
    [self record:nil error:error];
}
@end

int main(void) {
    @autoreleasepool {
        static IcelandPenApp *app;
        app = [IcelandPenApp new];
        NSApplication.sharedApplication.delegate = app;
        [NSApp run];
    }
}
