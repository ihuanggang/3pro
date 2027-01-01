// SPDX-License-Identifier: BSD-2-Clause-Patent
// System-wide CoreMediaIO camera extension for OnePlus Pad 3 Pro (OPD2513 / iceland).
// Bridges UniXNU-iceland's IcelandCameraUserClient (IcelandCameraABI == 1, selectors 0..4,
// read-only RAW10 ring memoryType 0) into macOS CoreMediaIO (FaceTime, Photo Booth, Safari, Chrome).
#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreMediaIO/CoreMediaIO.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <mach/mach_time.h>
#import <os/log.h>
#import <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "IcelandCameraRaw10Isp.h"

enum {
    kIcelandCamSelStart = 0,
    kIcelandCamSelStop  = 1,
    kIcelandCamSelWait  = 2,
    kIcelandCamSelInfo  = 3,
    kIcelandCamSelNote  = 4,
    kIcelandCamFps      = 30,
};

static os_log_t gCamLog;

static uint64_t icelandTicksToNs(uint64_t ticks) {
    static mach_timebase_info_data_t tb = {0, 0};
    static dispatch_once_t once;
    dispatch_once(&once, ^{ mach_timebase_info(&tb); });
    if (!tb.denom) return ticks;
    return (uint64_t)(((__uint128_t)ticks * tb.numer) / tb.denom);
}

static uint32_t readU32Prop(io_service_t svc, CFStringRef key, uint32_t def) {
    CFTypeRef v = IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0);
    uint32_t out = def;
    if (v) {
        if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, &n) && n >= 0) out = (uint32_t)n;
        }
        CFRelease(v);
    }
    return out;
}

@interface IcelandCamStreamSource : NSObject <CMIOExtensionStreamSource>
@property (nonatomic, strong, readonly) CMIOExtensionStream *stream;
@property (atomic, strong, readonly) NSArray<CMIOExtensionStreamFormat *> *formats;
- (instancetype)initWithDevice:(CMIOExtensionDevice *)device;
@end

@implementation IcelandCamStreamSource {
    NSArray<CMIOExtensionStreamFormat *> *_formats;
    NSUInteger _activeFormatIndex;
    dispatch_queue_t _workQueue;
    atomic_bool _streaming;
    atomic_uint _clientCount;
    io_connect_t _conn;
    mach_vm_address_t _ringAddr;
    mach_vm_size_t _ringLen;
    uint32_t _bufBytes;
    uint32_t _nBufs;
    bool _awbEnabled;
    uint32_t _denoiseLevel;
    struct IcelandCamAwb _awb;
    uint8_t *_dnTmpY;
    uint8_t *_dnTmpUV;
    uint8_t *_dnPrevY;
    uint8_t *_dnPrevUV;
    int _dnPrevValid;
    CVPixelBufferPoolRef _nv12Pool;
    CVPixelBufferPoolRef _bgraPool;
}

@synthesize stream = _stream;
@synthesize formats = _formats;

static CMIOExtensionStreamFormat *makeFormat(uint32_t w, uint32_t h, OSType pixFmt) {
    CMVideoFormatDescriptionRef desc = NULL;
    if (CMVideoFormatDescriptionCreate(kCFAllocatorDefault, pixFmt, (int32_t)w, (int32_t)h, NULL, &desc) != noErr || !desc) {
        return nil;
    }
    CMIOExtensionStreamFormat *fmt =
        [[CMIOExtensionStreamFormat alloc] initWithFormatDescription:desc
                                                    maxFrameDuration:CMTimeMake(1, kIcelandCamFps)
                                                    minFrameDuration:CMTimeMake(1, kIcelandCamFps)
                                                  validFrameDurations:nil];
    CFRelease(desc);
    return fmt;
}

static CVPixelBufferPoolRef makePool(uint32_t w, uint32_t h, OSType pixFmt) {
    NSDictionary *attrs = @{
        (id)kCVPixelBufferPixelFormatTypeKey: @(pixFmt),
        (id)kCVPixelBufferWidthKey: @(w),
        (id)kCVPixelBufferHeightKey: @(h),
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{},
    };
    NSDictionary *poolAttrs = @{(id)kCVPixelBufferPoolMinimumBufferCountKey: @8};
    CVPixelBufferPoolRef pool = NULL;
    CVPixelBufferPoolCreate(kCFAllocatorDefault, (__bridge CFDictionaryRef)poolAttrs, (__bridge CFDictionaryRef)attrs, &pool);
    return pool;
}

- (instancetype)initWithDevice:(CMIOExtensionDevice *)device {
    self = [super init];
    if (!self) return nil;
    (void)device;
    CMIOExtensionStreamFormat *fNv12 = makeFormat(kIcelandCamOutW, kIcelandCamOutH, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    CMIOExtensionStreamFormat *fBgra = makeFormat(kIcelandCamOutW, kIcelandCamOutH, kCVPixelFormatType_32BGRA);
    NSMutableArray *list = [NSMutableArray new];
    if (fNv12) [list addObject:fNv12];
    if (fBgra) [list addObject:fBgra];
    _formats = [list copy];
    _activeFormatIndex = 0;
    _workQueue = dispatch_queue_create("org.unixnu.iceland.camera.stream", DISPATCH_QUEUE_SERIAL);
    _awbEnabled = true;
    _awb = iceland_cam_awb_daylight();
    _nv12Pool = makePool(kIcelandCamOutW, kIcelandCamOutH, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    _bgraPool = makePool(kIcelandCamOutW, kIcelandCamOutH, kCVPixelFormatType_32BGRA);
    NSUUID *sid = [[NSUUID alloc] initWithUUIDString:@"6E82B4C2-3A11-4E57-A0B2-941D25130001"];
    _stream = [CMIOExtensionStream streamWithLocalizedName:@"Front Camera Stream"
                                                  streamID:sid
                                                 direction:CMIOExtensionStreamDirectionSource
                                                 clockType:CMIOExtensionStreamClockTypeHostTime
                                                    source:self];
    return self;
}

- (void)dealloc {
    free(_dnTmpY);
    free(_dnTmpUV);
    free(_dnPrevY);
    free(_dnPrevUV);
    if (_nv12Pool) CFRelease(_nv12Pool);
    if (_bgraPool) CFRelease(_bgraPool);
}

- (NSSet<CMIOExtensionProperty> *)availableProperties {
    return [NSSet setWithObjects:
            CMIOExtensionPropertyStreamActiveFormatIndex,
            CMIOExtensionPropertyStreamFrameDuration,
            nil];
}

- (nullable CMIOExtensionStreamProperties *)streamPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties
                                                                    error:(NSError * _Nullable * _Nullable)outError {
    (void)outError;
    CMIOExtensionStreamProperties *sp = [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyStreamActiveFormatIndex]) {
        sp.activeFormatIndex = @(_activeFormatIndex);
    }
    if ([properties containsObject:CMIOExtensionPropertyStreamFrameDuration]) {
        CMTime dur = CMTimeMake(1, kIcelandCamFps);
        sp.frameDuration = CFBridgingRelease(CMTimeCopyAsDictionary(dur, kCFAllocatorDefault));
    }
    return sp;
}

- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties *)streamProperties
                      error:(NSError * _Nullable * _Nullable)outError {
    (void)outError;
    if (streamProperties.activeFormatIndex) {
        NSUInteger idx = streamProperties.activeFormatIndex.unsignedIntegerValue;
        if (idx < _formats.count) _activeFormatIndex = idx;
    }
    return YES;
}

- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient *)client {
    (void)client;
    return YES;
}

- (BOOL)openKernelLocked {
    if (_conn) return YES;
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("IcelandCamera"));
    if (!svc) return NO;
    const uint32_t abi = readU32Prop(svc, CFSTR("IcelandCameraABI"), 0);
    _awbEnabled = readU32Prop(svc, CFSTR("IcelandCameraAWB"), 1) != 0;
    _denoiseLevel = readU32Prop(svc, CFSTR("IcelandCameraDenoise"), 0);
    _dnPrevValid = 0;
    if (abi != 1u) {
        os_log_error(gCamLog, "unsupported IcelandCameraABI=%u", abi);
        IOObjectRelease(svc);
        return NO;
    }
    io_connect_t conn = 0;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS || !conn) return NO;

    uint64_t info[8] = {};
    uint32_t infoCnt = 8;
    if (IOConnectCallScalarMethod(conn, kIcelandCamSelInfo, NULL, 0, info, &infoCnt) != KERN_SUCCESS || infoCnt < 6) {
        IOServiceClose(conn);
        return NO;
    }
    _bufBytes = (uint32_t)info[4];
    _nBufs = (uint32_t)info[5];
    if (!_bufBytes || _nBufs < 4u || _nBufs > 6u) {
        IOServiceClose(conn);
        return NO;
    }

    mach_vm_address_t addr = 0;
    mach_vm_size_t len = 0;
    kr = IOConnectMapMemory64(conn, 0, mach_task_self(), &addr, &len, kIOMapAnywhere | kIOMapReadOnly);
    if (kr != KERN_SUCCESS || !addr || len < (mach_vm_size_t)_bufBytes * _nBufs) {
        IOServiceClose(conn);
        return NO;
    }

    uint64_t startOut = 0;
    uint32_t startCnt = 1;
    kr = IOConnectCallScalarMethod(conn, kIcelandCamSelStart, NULL, 0, &startOut, &startCnt);
    if (kr != KERN_SUCCESS || startOut != 0) {
        IOConnectUnmapMemory64(conn, 0, mach_task_self(), addr);
        IOServiceClose(conn);
        return NO;
    }

    _conn = conn;
    _ringAddr = addr;
    _ringLen = len;
    return YES;
}

- (void)closeKernelLocked {
    if (!_conn) return;
    IOConnectCallScalarMethod(_conn, kIcelandCamSelStop, NULL, 0, NULL, NULL);
    if (_ringAddr) IOConnectUnmapMemory64(_conn, 0, mach_task_self(), _ringAddr);
    IOServiceClose(_conn);
    _conn = 0;
    _ringAddr = 0;
    _ringLen = 0;
}

- (void)pumpFrames {
    uint64_t lastSeq = 0;
    uint64_t served = 0;
    uint64_t torn = 0;
    while (atomic_load(&_streaming)) {
        uint64_t inArgs[2] = {lastSeq, 500};
        uint64_t out[8] = {};
        uint32_t outCnt = 8;
        kern_return_t kr = IOConnectCallScalarMethod(_conn, kIcelandCamSelWait, inArgs, 2, out, &outCnt);
        if (!atomic_load(&_streaming)) break;
        if (kr != KERN_SUCCESS || outCnt < 8) continue;

        const uint64_t seq = out[0];
        const uint32_t idx = (uint32_t)out[1];
        const uint32_t w = (uint32_t)out[2];
        const uint32_t h = (uint32_t)out[3];
        const uint32_t stride = (uint32_t)out[4];
        const uint64_t stampTicks = out[7];
        lastSeq = seq;
        if (idx >= _nBufs || w != kIcelandCamRawW || h != kIcelandCamRawH) continue;

        const uint8_t *raw = (const uint8_t *)(uintptr_t)_ringAddr + (size_t)idx * _bufBytes;
        const bool wantNv12 = (_activeFormatIndex == 0);
        CVPixelBufferPoolRef pool = wantNv12 ? _nv12Pool : _bgraPool;
        CVPixelBufferRef pb = NULL;
        if (!pool || CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb) != kCVReturnSuccess || !pb) {
            continue;
        }
        CVPixelBufferLockBaseAddress(pb, 0);
        bool ok = false;
        if (wantNv12) {
            uint8_t *yp = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
            uint32_t ys = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
            uint8_t *uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
            uint32_t uvs = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
            const size_t yBytes = (size_t)kIcelandCamOutW * kIcelandCamOutH;
            const size_t uvBytes = (size_t)kIcelandCamOutW * (kIcelandCamOutH / 2u);
            if (_denoiseLevel > 0u && !_dnTmpY) {
                _dnTmpY   = (uint8_t *)malloc(yBytes);
                _dnTmpUV  = (uint8_t *)malloc(uvBytes);
                _dnPrevY  = (uint8_t *)malloc(yBytes);
                _dnPrevUV = (uint8_t *)malloc(uvBytes);
            }
            if (_denoiseLevel > 0u && _dnTmpY && _dnTmpUV && _dnPrevY && _dnPrevUV) {
                ok = iceland_cam_debayer_nv12(raw, w, h, stride,
                                              _dnTmpY, kIcelandCamOutW,
                                              _dnTmpUV, kIcelandCamOutW, &_awb, _awbEnabled);
                if (ok) {
                    struct IcelandCamDenoiseJob djob = {0};
                    djob.tmpY = _dnTmpY;
                    djob.tmpUV = _dnTmpUV;
                    djob.prevY = _dnPrevY;
                    djob.prevUV = _dnPrevUV;
                    djob.dstY = yp;
                    djob.dstUV = uv;
                    djob.strideY = ys;
                    djob.strideUV = uvs;
                    djob.dstW = kIcelandCamOutW;
                    djob.dstH = kIcelandCamOutH;
                    djob.prevValid = _dnPrevValid;
                    iceland_cam_denoise_fill_params(&djob, _denoiseLevel);
                    iceland_cam_denoise_blocks(&djob, 0u, kIcelandCamOutH / 2u);
                    _dnPrevValid = 1;
                }
            } else {
                _dnPrevValid = 0;
                ok = iceland_cam_debayer_nv12(raw, w, h, stride, yp, ys, uv, uvs, &_awb, _awbEnabled);
            }
        } else {
            _dnPrevValid = 0;
            uint8_t *bgra = (uint8_t *)CVPixelBufferGetBaseAddress(pb);
            uint32_t bs = (uint32_t)CVPixelBufferGetBytesPerRow(pb);
            ok = iceland_cam_debayer_bgra(raw, w, h, stride, bgra, bs, &_awb, _awbEnabled);
        }
        CVPixelBufferUnlockBaseAddress(pb, 0);

        // Verify the ring did not lap this buffer while debayering (IcelandCameraSvc.h: N - 2 safe window).
        uint64_t infoNow[8] = {};
        uint32_t infoCnt = 8;
        if (ok && IOConnectCallScalarMethod(_conn, kIcelandCamSelInfo, NULL, 0, infoNow, &infoCnt) == KERN_SUCCESS && infoCnt >= 7) {
            const uint64_t newest = infoNow[6];
            if (newest >= seq && (newest - seq) >= (_nBufs - 2u)) {
                ++torn;
                ok = false;
            }
        }

        if (ok) {
            CMVideoFormatDescriptionRef fdesc = NULL;
            if (CMVideoFormatDescriptionCreateForImageBuffer(kCFAllocatorDefault, pb, &fdesc) == noErr && fdesc) {
                const uint64_t ns = icelandTicksToNs(stampTicks ? stampTicks : mach_absolute_time());
                CMSampleTimingInfo timing = {
                    .duration = CMTimeMake(1, kIcelandCamFps),
                    .presentationTimeStamp = CMTimeMake((int64_t)ns, 1000000000),
                    .decodeTimeStamp = kCMTimeInvalid,
                };
                CMSampleBufferRef sb = NULL;
                if (CMSampleBufferCreateReadyWithImageBuffer(kCFAllocatorDefault, pb, fdesc, &timing, &sb) == noErr && sb) {
                    [_stream sendSampleBuffer:sb discontinuity:CMIOExtensionStreamDiscontinuityFlagNone hostTimeInNanoseconds:ns];
                    CFRelease(sb);
                    ++served;
                }
                CFRelease(fdesc);
            }
        }
        CFRelease(pb);
    }
    uint64_t noteArgs[3] = {4, served, torn};
    if (_conn) IOConnectCallScalarMethod(_conn, kIcelandCamSelNote, noteArgs, 3, NULL, NULL);
}

- (BOOL)startStreamAndReturnError:(NSError * _Nullable * _Nullable)outError {
    if (atomic_fetch_add(&_clientCount, 1) > 0) return YES;
    __block BOOL opened = NO;
    dispatch_sync(_workQueue, ^{ opened = [self openKernelLocked]; });
    if (!opened) {
        atomic_fetch_sub(&_clientCount, 1);
        if (outError) {
            *outError = [NSError errorWithDomain:NSOSStatusErrorDomain code:kIOReturnNotReady userInfo:nil];
        }
        return NO;
    }
    atomic_store(&_streaming, true);
    dispatch_async(_workQueue, ^{ [self pumpFrames]; });
    return YES;
}

- (BOOL)stopStreamAndReturnError:(NSError * _Nullable * _Nullable)outError {
    (void)outError;
    if (atomic_fetch_sub(&_clientCount, 1) > 1) return YES;
    atomic_store(&_streaming, false);
    dispatch_sync(_workQueue, ^{ [self closeKernelLocked]; });
    return YES;
}

@end

@interface IcelandCamDeviceSource : NSObject <CMIOExtensionDeviceSource>
@property (nonatomic, strong, readonly) CMIOExtensionDevice *device;
- (instancetype)init;
@end

@implementation IcelandCamDeviceSource {
    CMIOExtensionDevice *_device;
    IcelandCamStreamSource *_streamSource;
}
@synthesize device = _device;

- (instancetype)init {
    self = [super init];
    if (!self) return nil;
    NSUUID *did = [[NSUUID alloc] initWithUUIDString:@"6E82B4C2-3A11-4E57-A0B2-941D25130000"];
    _device = [CMIOExtensionDevice deviceWithLocalizedName:@"OnePlus Pad 3 Pro Front Camera"
                                                  deviceID:did
                                            legacyDeviceID:nil
                                                    source:self];
    _streamSource = [[IcelandCamStreamSource alloc] initWithDevice:_device];
    [_device addStream:_streamSource.stream error:nil];
    return self;
}

- (NSSet<CMIOExtensionProperty> *)availableProperties {
    return [NSSet setWithObjects:CMIOExtensionPropertyDeviceModel, CMIOExtensionPropertyDeviceTransportType, nil];
}

- (nullable CMIOExtensionDeviceProperties *)devicePropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties
                                                                    error:(NSError * _Nullable * _Nullable)outError {
    (void)outError;
    CMIOExtensionDeviceProperties *dp = [CMIOExtensionDeviceProperties devicePropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyDeviceModel]) dp.model = @"OPD2513 SC820CS";
    if ([properties containsObject:CMIOExtensionPropertyDeviceTransportType]) dp.transportType = @((uint32_t)0x626c746eU); // 'bltn' (built-in)
    return dp;
}

- (BOOL)setDeviceProperties:(CMIOExtensionDeviceProperties *)deviceProperties
                      error:(NSError * _Nullable * _Nullable)outError {
    (void)deviceProperties;
    (void)outError;
    return YES;
}
@end

@interface IcelandCamProviderSource : NSObject <CMIOExtensionProviderSource>
@property (nonatomic, strong, readonly) CMIOExtensionProvider *provider;
- (instancetype)init;
@end

@implementation IcelandCamProviderSource {
    CMIOExtensionProvider *_provider;
    IcelandCamDeviceSource *_frontDevice;
}
@synthesize provider = _provider;

- (instancetype)init {
    self = [super init];
    if (!self) return nil;
    _provider = [CMIOExtensionProvider providerWithSource:self clientQueue:dispatch_get_main_queue()];
    _frontDevice = [[IcelandCamDeviceSource alloc] init];
    [_provider addDevice:_frontDevice.device error:nil];
    return self;
}

- (BOOL)connectClient:(CMIOExtensionClient *)client error:(NSError * _Nullable * _Nullable)outError {
    (void)client; (void)outError;
    return YES;
}
- (void)disconnectClient:(CMIOExtensionClient *)client { (void)client; }
- (NSSet<CMIOExtensionProperty> *)availableProperties {
    return [NSSet setWithObject:CMIOExtensionPropertyProviderManufacturer];
}
- (nullable CMIOExtensionProviderProperties *)providerPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties
                                                                        error:(NSError * _Nullable * _Nullable)outError {
    (void)outError;
    CMIOExtensionProviderProperties *pp = [CMIOExtensionProviderProperties providerPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyProviderManufacturer]) pp.manufacturer = @"UniXNU OPD2513";
    return pp;
}
- (BOOL)setProviderProperties:(CMIOExtensionProviderProperties *)providerProperties
                        error:(NSError * _Nullable * _Nullable)outError {
    (void)providerProperties; (void)outError;
    return YES;
}
@end

int main(int argc, const char *argv[]) {
    (void)argc; (void)argv;
    @autoreleasepool {
        gCamLog = os_log_create("org.unixnu.iceland.camera.extension", "cmio");
        IcelandCamProviderSource *src = [[IcelandCamProviderSource alloc] init];
        [CMIOExtensionProvider startServiceWithProvider:src.provider];
        CFRunLoopRun();
    }
    return 0;
}
