// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 WCN7850 Bluetooth LE, Classic Inquiry & CoreAudio A2DP Verification CLI.
#import <CoreAudio/CoreAudio.h>
#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>
#import <IOBluetooth/IOBluetooth.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "BtProbePolicy.h"

extern int IOBluetoothPreferenceGetControllerPowerState(void);

static void pumpRunLoop(double seconds) {
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while ([until timeIntervalSinceNow] > 0) {
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    }
}

@interface IcelandBtDelegate : NSObject <CBCentralManagerDelegate, CBPeripheralDelegate, IOBluetoothDeviceInquiryDelegate>
@property(nonatomic, strong) NSMutableSet<NSUUID *> *leSeen;
@property(nonatomic, assign) NSUInteger leReports;
@property(nonatomic, copy) NSString *leMatch;
@property(nonatomic, strong) CBPeripheral *leTarget;
@property(nonatomic, assign) BOOL leConnected;
@property(nonatomic, assign) NSUInteger leServicesDone;
@property(nonatomic, strong) NSMutableSet<NSString *> *classicSeen;
@property(nonatomic, assign) BOOL classicComplete;
@property(nonatomic, assign) IOReturn classicError;
@end

@implementation IcelandBtDelegate
- (instancetype)init {
    if ((self = [super init])) {
        _leSeen = [NSMutableSet set];
        _classicSeen = [NSMutableSet set];
    }
    return self;
}

- (void)centralManagerDidUpdateState:(CBCentralManager *)central {
    printf("  ble state=%ld\n", (long)central.state);
}

- (void)centralManager:(CBCentralManager *)central
 didDiscoverPeripheral:(CBPeripheral *)peripheral
     advertisementData:(NSDictionary<NSString *, id> *)adv
                  RSSI:(NSNumber *)rssi {
    ++self.leReports;
    if (peripheral.identifier) [self.leSeen addObject:peripheral.identifier];
    if (!self.leMatch || self.leTarget) return;
    NSString *name = peripheral.name ?: @"";
    NSString *advName = [adv[CBAdvertisementDataLocalNameKey] isKindOfClass:[NSString class]]
                            ? (NSString *)adv[CBAdvertisementDataLocalNameKey] : @"";
    NSString *uuid = peripheral.identifier ? peripheral.identifier.UUIDString : @"";
    if ([name rangeOfString:self.leMatch options:NSCaseInsensitiveSearch].location == NSNotFound &&
        [advName rangeOfString:self.leMatch options:NSCaseInsensitiveSearch].location == NSNotFound &&
        [uuid rangeOfString:self.leMatch options:NSCaseInsensitiveSearch].location == NSNotFound) {
        return;
    }
    self.leTarget = peripheral;
    peripheral.delegate = self;
    [central stopScan];
    printf("  ble matched name=\"%s\" adv=\"%s\" uuid=%s rssi=%d\n",
           name.UTF8String, advName.UTF8String, uuid.UTF8String, rssi ? rssi.intValue : 0);
    [central connectPeripheral:peripheral options:nil];
}

- (void)centralManager:(CBCentralManager *)central didConnectPeripheral:(CBPeripheral *)peripheral {
    (void)central;
    self.leConnected = YES;
    printf("  ble connected uuid=%s mtu_no_rsp=%lu mtu_with_rsp=%lu\n",
           peripheral.identifier.UUIDString.UTF8String,
           (unsigned long)[peripheral maximumWriteValueLengthForType:CBCharacteristicWriteWithoutResponse],
           (unsigned long)[peripheral maximumWriteValueLengthForType:CBCharacteristicWriteWithResponse]);
    [peripheral discoverServices:nil];
}

- (void)peripheral:(CBPeripheral *)peripheral didDiscoverServices:(NSError *)error {
    if (error) {
        printf("  ble discoverServices error=%s\n", error.localizedDescription.UTF8String);
        return;
    }
    self.leServicesDone = peripheral.services.count;
    printf("  ble services=%lu\n", (unsigned long)peripheral.services.count);
    for (CBService *s in peripheral.services) {
        printf("    service %s\n", s.UUID.UUIDString.UTF8String);
    }
}

- (void)deviceInquiryDeviceFound:(IOBluetoothDeviceInquiry *)sender device:(IOBluetoothDevice *)device {
    (void)sender;
    NSString *addr = device.addressString ?: @"";
    char norm[18] = {0};
    if (iceland_bt_normalize_mac(addr.UTF8String, norm)) addr = @(norm);
    if (![self.classicSeen containsObject:addr]) {
        [self.classicSeen addObject:addr];
        printf("  classic device addr=%s name=\"%s\" cod=0x%06x rssi=%d\n",
               addr.UTF8String, (device.name ?: @"(unnamed)").UTF8String,
               (unsigned)device.classOfDevice, (int)device.rawRSSI);
    }
}

- (void)deviceInquiryComplete:(IOBluetoothDeviceInquiry *)sender error:(IOReturn)error aborted:(BOOL)aborted {
    (void)sender; (void)aborted;
    self.classicError = error;
    self.classicComplete = YES;
}
@end

static AudioDeviceID findBluetoothOutputDevice(char outName[128]) {
    outName[0] = '\0';
    AudioObjectPropertyAddress addr = {
        kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
    };
    UInt32 sz = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, NULL, &sz) != noErr || sz == 0)
        return kAudioObjectUnknown;
    UInt32 n = sz / (UInt32)sizeof(AudioDeviceID);
    AudioDeviceID *devs = (AudioDeviceID *)calloc(n, sizeof(AudioDeviceID));
    if (!devs) return kAudioObjectUnknown;
    AudioDeviceID found = kAudioObjectUnknown;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, NULL, &sz, devs) == noErr) {
        for (UInt32 i = 0; i < n; ++i) {
            UInt32 transport = 0;
            UInt32 tsz = sizeof(transport);
            AudioObjectPropertyAddress taddr = {
                kAudioDevicePropertyTransportType, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
            };
            if (AudioObjectGetPropertyData(devs[i], &taddr, 0, NULL, &tsz, &transport) != noErr) continue;
            if (!iceland_bt_is_audio_transport(transport)) continue;
            AudioObjectPropertyAddress saddr = {
                kAudioDevicePropertyStreamConfiguration, kAudioDevicePropertyScopeOutput, kAudioObjectPropertyElementMain
            };
            UInt32 ssz = 0;
            if (AudioObjectGetPropertyDataSize(devs[i], &saddr, 0, NULL, &ssz) != noErr || ssz < sizeof(AudioBufferList))
                continue;
            AudioBufferList *abl = (AudioBufferList *)malloc(ssz);
            bool hasOut = false;
            if (abl && AudioObjectGetPropertyData(devs[i], &saddr, 0, NULL, &ssz, abl) == noErr) {
                for (UInt32 b = 0; b < abl->mNumberBuffers; ++b)
                    if (abl->mBuffers[b].mNumberChannels > 0) hasOut = true;
            }
            free(abl);
            if (!hasOut) continue;
            found = devs[i];
            CFStringRef name = NULL;
            UInt32 nsz = sizeof(name);
            AudioObjectPropertyAddress naddr = {
                kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
            };
            if (AudioObjectGetPropertyData(devs[i], &naddr, 0, NULL, &nsz, &name) == noErr && name) {
                CFStringGetCString(name, outName, 128, kCFStringEncodingUTF8);
                CFRelease(name);
            }
            break;
        }
    }
    free(devs);
    return found;
}

typedef struct {
    double phase;
    double step;
} ToneCtx;

static OSStatus toneIOProc(AudioObjectID inDevice, const AudioTimeStamp *inNow,
                           const AudioBufferList *inInputData, const AudioTimeStamp *inInputTime,
                           AudioBufferList *outOutputData, const AudioTimeStamp *inOutputTime,
                           void *inClientData) {
    (void)inDevice; (void)inNow; (void)inInputData; (void)inInputTime; (void)inOutputTime;
    ToneCtx *ctx = (ToneCtx *)inClientData;
    for (UInt32 b = 0; b < outOutputData->mNumberBuffers; ++b) {
        AudioBuffer *buf = &outOutputData->mBuffers[b];
        float *samples = (float *)buf->mData;
        UInt32 ch = buf->mNumberChannels ? buf->mNumberChannels : 1;
        UInt32 frames = buf->mDataByteSize / (sizeof(float) * ch);
        for (UInt32 f = 0; f < frames; ++f) {
            float v = (float)(0.20 * sin(ctx->phase));
            ctx->phase += ctx->step;
            if (ctx->phase >= 6.283185307179586) ctx->phase -= 6.283185307179586;
            for (UInt32 c = 0; c < ch; ++c) samples[f * ch + c] = v;
        }
    }
    return noErr;
}

static int cmdStatus(void) {
    printf("=== OPD2513 Bluetooth Status ===\n");
    printf("  controller_power=%d\n", IOBluetoothPreferenceGetControllerPowerState());
    IOBluetoothHostController *hc = [IOBluetoothHostController defaultController];
    if (hc) {
        char norm[18] = {0};
        NSString *addr = hc.addressAsString ?: @"";
        if (iceland_bt_normalize_mac(addr.UTF8String, norm)) addr = @(norm);
        printf("  controller address=%s name=\"%s\" power=%d\n",
               addr.UTF8String, (hc.nameAsString ?: @"").UTF8String, (int)hc.powerState);
    } else {
        printf("  controller=NONE\n");
    }
    NSArray *paired = [IOBluetoothDevice pairedDevices];
    printf("  paired_devices=%lu\n", (unsigned long)paired.count);
    for (IOBluetoothDevice *d in paired) {
        printf("    addr=%s name=\"%s\" connected=%d\n",
               (d.addressString ?: @"").UTF8String, (d.name ?: @"").UTF8String, d.isConnected ? 1 : 0);
    }
    char a2dpName[128];
    AudioDeviceID a2dp = findBluetoothOutputDevice(a2dpName);
    printf("  a2dp_output=%s (id=%u)\n", a2dp != kAudioObjectUnknown ? a2dpName : "none", (unsigned)a2dp);
    return hc ? 0 : 1;
}

static int cmdLeScan(double secs, NSString *match) {
    printf("=== OPD2513 BLE Scan (%.1fs) ===\n", secs);
    IcelandBtDelegate *del = [IcelandBtDelegate new];
    del.leMatch = match;
    CBCentralManager *cm = [[CBCentralManager alloc] initWithDelegate:del queue:nil];
    pumpRunLoop(1.0);
    if (cm.state != CBManagerStatePoweredOn) {
        printf("RESULT ble-scan: FAIL (state=%ld)\n", (long)cm.state);
        return 1;
    }
    [cm scanForPeripheralsWithServices:nil options:@{CBCentralManagerScanOptionAllowDuplicatesKey: @YES}];
    pumpRunLoop(secs);
    [cm stopScan];
    printf("RESULT ble-scan: unique=%lu reports=%lu connected=%d services=%lu\n",
           (unsigned long)del.leSeen.count, (unsigned long)del.leReports,
           del.leConnected ? 1 : 0, (unsigned long)del.leServicesDone);
    if (del.leTarget) [cm cancelPeripheralConnection:del.leTarget];
    return (match ? del.leConnected : del.leSeen.count > 0) ? 0 : 1;
}

static int cmdClassicScan(double secs) {
    printf("=== OPD2513 Classic BT Inquiry (%.0fs) ===\n", secs);
    IcelandBtDelegate *del = [IcelandBtDelegate new];
    IOBluetoothDeviceInquiry *inq = [IOBluetoothDeviceInquiry inquiryWithDelegate:del];
    inq.inquiryLength = (uint8_t)(secs < 3.0 ? 3 : (secs > 20.0 ? 20 : (int)secs));
    IOReturn rc = [inq start];
    if (rc != kIOReturnSuccess) {
        printf("RESULT classic-scan: FAIL start=0x%x\n", (unsigned)rc);
        return 1;
    }
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:(secs + 4.0)];
    while (!del.classicComplete && [deadline timeIntervalSinceNow] > 0) pumpRunLoop(0.2);
    [inq stop];
    printf("RESULT classic-scan: found=%lu complete=%d err=0x%x\n",
           (unsigned long)del.classicSeen.count, del.classicComplete ? 1 : 0, (unsigned)del.classicError);
    return (del.classicComplete && del.classicError == kIOReturnSuccess) ? 0 : 1;
}

static int cmdA2dpTone(double secs) {
    char name[128];
    AudioDeviceID dev = findBluetoothOutputDevice(name);
    if (dev == kAudioObjectUnknown) {
        printf("RESULT a2dp-tone: FAIL (no Bluetooth audio output device)\n");
        return 1;
    }
    Float64 rate = 48000.0;
    UInt32 rsz = sizeof(rate);
    AudioObjectPropertyAddress raddr = {
        kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
    };
    (void)AudioObjectGetPropertyData(dev, &raddr, 0, NULL, &rsz, &rate);
    ToneCtx ctx = { 0.0, 6.283185307179586 * 440.0 / (rate > 8000.0 ? rate : 48000.0) };
    AudioDeviceIOProcID procId = NULL;
    OSStatus os = AudioDeviceCreateIOProcID(dev, toneIOProc, &ctx, &procId);
    if (os != noErr) { printf("RESULT a2dp-tone: FAIL create=%d\n", (int)os); return 1; }
    os = AudioDeviceStart(dev, procId);
    if (os != noErr) {
        AudioDeviceDestroyIOProcID(dev, procId);
        printf("RESULT a2dp-tone: FAIL start=%d\n", (int)os);
        return 1;
    }
    printf("  playing 440 Hz tone on \"%s\" (%.0f Hz) for %.1fs...\n", name, rate, secs);
    usleep((useconds_t)(secs * 1e6));
    AudioDeviceStop(dev, procId);
    AudioDeviceDestroyIOProcID(dev, procId);
    printf("RESULT a2dp-tone: PASS\n");
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        const char *cmd = (argc >= 2) ? argv[1] : "status";
        if (strcmp(cmd, "status") == 0) return cmdStatus();
        if (strcmp(cmd, "le-scan") == 0) {
            double secs = 5.0;
            NSString *match = nil;
            for (int i = 2; i < argc; ++i) {
                if (strcmp(argv[i], "--match") == 0 && i + 1 < argc) match = @(argv[++i]);
                else secs = strtod(argv[i], NULL);
            }
            return cmdLeScan(secs > 0.5 ? secs : 5.0, match);
        }
        if (strcmp(cmd, "classic-scan") == 0) {
            double secs = (argc >= 3) ? strtod(argv[2], NULL) : 8.0;
            return cmdClassicScan(secs);
        }
        if (strcmp(cmd, "a2dp-tone") == 0) {
            double secs = (argc >= 3) ? strtod(argv[2], NULL) : 2.0;
            return cmdA2dpTone(secs > 0.2 ? secs : 2.0);
        }
        fprintf(stderr, "usage: iceland-bt-probe [status | le-scan [SEC] [--match NAME] | classic-scan [SEC] | a2dp-tone [SEC]]\n");
        return 2;
    }
}
