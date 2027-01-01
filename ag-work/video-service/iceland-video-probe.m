// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 Iris VPU 4.0 & VideoToolbox Hardware Decode Probe CLI.
#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <Security/Security.h>
#import <VideoToolbox/VideoToolbox.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>

static void checkBundleSigning(NSString *path) {
    struct stat st;
    if (stat(path.fileSystemRepresentation, &st) != 0) {
        printf("  plugin: ABSENT (%s)\n", path.UTF8String);
        return;
    }
    SecStaticCodeRef code = NULL;
    CFErrorRef errRef = NULL;
    OSStatus os = SecStaticCodeCreateWithPath((__bridge CFURLRef)[NSURL fileURLWithPath:path], kSecCSDefaultFlags, &code);
    if (os == errSecSuccess) {
        os = SecStaticCodeCheckValidityWithErrors(code, kSecCSStrictValidate | kSecCSCheckNestedCode, NULL, &errRef);
    }
    NSError *err = CFBridgingRelease(errRef);
    printf("  plugin: status=%d path=%s detail=%s\n", (int)os, path.UTF8String,
           err ? err.localizedDescription.UTF8String : "OK");
    if (code) CFRelease(code);
}

static void checkParavirtService(void) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault,
        IOServiceMatching("AppleVideoToolboxParavirtualizationDriver"));
    printf("  iokit AppleVideoToolboxParavirtualizationDriver: %s\n", svc ? "PRESENT" : "ABSENT");
    if (svc) IOObjectRelease(svc);

    int pv = -1;
    size_t sz = sizeof(pv);
    if (sysctlbyname("kern.vt_paravirt", &pv, &sz, NULL, 0) == 0) {
        printf("  sysctl kern.vt_paravirt=%d\n", pv);
    } else {
        printf("  sysctl kern.vt_paravirt=(unavailable)\n");
    }
}

static void checkCodecs(void) {
    static const struct { const char *name; CMVideoCodecType fourcc; } list[] = {
        { "avc1 (H.264)", kCMVideoCodecType_H264 },
        { "hvc1 (HEVC)",  kCMVideoCodecType_HEVC },
        { "vp09 (VP9)",   kCMVideoCodecType_VP9 },
        { "av01 (AV1)",   kCMVideoCodecType_AV1 },
    };
    for (unsigned i = 0; i < sizeof(list) / sizeof(list[0]); ++i) {
        const Boolean hw = VTIsHardwareDecodeSupported(list[i].fourcc);
        printf("  VTIsHardwareDecodeSupported %-14s -> %s\n", list[i].name, hw ? "YES" : "NO");
    }
}

static void listDecoders(void) {
    typedef OSStatus (*CopyDecoderListFn)(CFDictionaryRef, CFArrayRef *);
    CopyDecoderListFn fn = (CopyDecoderListFn)dlsym(RTLD_DEFAULT, "VTCopyVideoDecoderList");
    if (!fn) {
        printf("  VTCopyVideoDecoderList: private symbol unavailable\n");
        return;
    }
    CFArrayRef decoders = NULL;
    OSStatus os = fn(NULL, &decoders);
    if (os != noErr || !decoders) {
        printf("  VTCopyVideoDecoderList failed: %d\n", (int)os);
        return;
    }
    NSArray *arr = CFBridgingRelease(decoders);
    printf("  VTCopyVideoDecoderList total=%lu (showing iris/paravirt/iceland entries):\n", (unsigned long)arr.count);
    for (NSDictionary *d in arr) {
        NSString *cid = d[@"CMClassImplementationID"] ?: @"";
        NSString *name = d[@"CMClassImplementationName"] ?: @"";
        if ([cid containsString:@"iris"] || [cid containsString:@"paravirtualized"] ||
            [cid containsString:@"iceland"] || [cid containsString:@"unixnu"]) {
            printf("    id=%s name=\"%s\" rating=%d hw=%d\n",
                   cid.UTF8String, name.UTF8String,
                   [d[@"VTRating"] intValue], [d[@"VTIsHardwareAccelerated"] intValue]);
        }
    }
}

static int testH264Session(void) {
    // Minimal Baseline 1280x720 H.264 SPS + PPS for VTDecompressionSession creation check.
    static const uint8_t sps[] = {
        0x67, 0x42, 0xc0, 0x1f, 0xd9, 0x00, 0x50, 0x05, 0xbb, 0x01, 0x10, 0x00, 0x00, 0x03, 0x00, 0x10,
        0x00, 0x00, 0x03, 0x03, 0xc0, 0xf1, 0x83, 0x19, 0x60
    };
    static const uint8_t pps[] = { 0x68, 0xce, 0x38, 0x80 };
    const uint8_t *ptrs[2] = { sps, pps };
    const size_t sizes[2] = { sizeof(sps), sizeof(pps) };
    CMVideoFormatDescriptionRef fmt = NULL;
    OSStatus os = CMVideoFormatDescriptionCreateFromH264ParameterSets(
        kCFAllocatorDefault, 2, ptrs, sizes, 4, &fmt);
    if (os != noErr || !fmt) {
        printf("  h264 session: format desc failed (%d)\n", (int)os);
        return 1;
    }

    NSDictionary *spec = @{
        (__bridge NSString *)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @YES,
    };
    VTDecompressionSessionRef sess = NULL;
    os = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt, (__bridge CFDictionaryRef)spec, NULL, NULL, &sess);
    CFRelease(fmt);
    if (os != noErr || !sess) {
        printf("  h264 session: VTDecompressionSessionCreate failed (%d)\n", (int)os);
        return 1;
    }
    CFBooleanRef usingHw = NULL;
    OSStatus pos = VTSessionCopyProperty(sess, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
                                         kCFAllocatorDefault, &usingHw);
    const bool isHw = (pos == noErr && usingHw == kCFBooleanTrue);
    if (usingHw) CFRelease(usingHw);
    VTDecompressionSessionInvalidate(sess);
    CFRelease(sess);
    printf("  h264 session: CREATED (UsingHardwareAcceleratedVideoDecoder=%s)\n", isHw ? "YES" : "NO");
    return isHw ? 0 : 1;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        bool doDecodeTest = false;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--decode-test") == 0) doDecodeTest = true;
            else {
                fprintf(stderr, "usage: iceland-video-probe [--decode-test]\n");
                return 2;
            }
        }
        printf("=== OPD2513 Iris VPU 4.0 / VideoToolbox Probe ===\n");
        checkParavirtService();
        checkBundleSigning(@"/System/Library/Video/Plug-Ins/IcelandVideoService.bundle");
        checkCodecs();
        listDecoders();
        if (doDecodeTest) return testH264Session();
        return 0;
    }
}
