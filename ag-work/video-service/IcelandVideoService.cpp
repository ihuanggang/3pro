// SPDX-License-Identifier: BSD-2-Clause-Patent
// VideoToolbox Plug-In Factory allowing VTDecoderXPCService (sandboxed apps: Safari, WebKit,
// QuickTime, Chrome, Apple TV) on macOS 27.3 (26C5035r) to select UniXNU-iceland's SM8850P
// Iris VPU 4.0 paravirtualized hardware decoders (VtHost.cpp).
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CMFormatDescription.h>
#include <VideoToolbox/VTErrors.h>
#include "IcelandVideoCaps.h"

typedef CFTypeRef VTVideoDecoderRef;

extern "C" {
extern const CFStringRef kVTVideoDecoderSpecification_DecoderID;
OSStatus VTSelectAndCreateVideoDecoderInstance(CMVideoCodecType codecType,
                                               CFAllocatorRef allocator,
                                               CFDictionaryRef specification,
                                               VTVideoDecoderRef *decoderOut);

__attribute__((visibility("default")))
OSStatus IcelandVideoServiceCreateInstance(CMVideoCodecType codecType,
                                           CFAllocatorRef allocator,
                                           VTVideoDecoderRef *decoderOut)
{
    if (!decoderOut) return kVTParameterErr;
    const iceland::video::CodecCaps *codec = iceland::video::findByFourcc(static_cast<uint32_t>(codecType));
    if (!codec) return kVTCouldNotFindVideoDecoderErr;

    // VideoToolbox registers VtHost.cpp's decoders under "paravirtualized:<CMClassImplementationID>".
    CFStringRef decoderId = CFStringCreateWithFormat(allocator, nullptr, CFSTR("paravirtualized:%s"), codec->hostVtId);
    if (!decoderId) return kVTAllocationFailedErr;

    const void *key = kVTVideoDecoderSpecification_DecoderID;
    const void *val = decoderId;
    CFDictionaryRef spec = CFDictionaryCreate(allocator, &key, &val, 1,
                                              &kCFTypeDictionaryKeyCallBacks,
                                              &kCFTypeDictionaryValueCallBacks);
    CFRelease(decoderId);
    if (!spec) return kVTAllocationFailedErr;

    // VtHost.cpp registers 'hvc1' in decs while accepting both 'hvc1' and 'hev1' in +dec;
    // normalize 'hev1' to 'hvc1' for registry selection.
    const CMVideoCodecType lookupCodec = static_cast<CMVideoCodecType>(codec->fourcc);
    const OSStatus status = VTSelectAndCreateVideoDecoderInstance(lookupCodec, allocator, spec, decoderOut);
    CFRelease(spec);
    return status;
}
}
