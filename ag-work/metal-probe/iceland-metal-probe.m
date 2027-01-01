// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 Commercial-Grade Metal Verification & NativeMetal vs TurnipMetal A/B Benchmark Tool.
// Incorporates reliability stress tests from onepluspad-2pro-macos userland/metal-probe
// (surface-sync, tg-barrier, pass-hazard, gpu-hang) plus standardized JSON A/B benchmarking.
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <Security/Security.h>
#include <errno.h>
#include <math.h>
#include <objc/runtime.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *cstr(NSString *s) { return s.UTF8String ?: "(null)"; }

static uint64_t nowNs(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static NSString *ioStrProp(io_service_t svc, CFStringRef key) {
    id v = CFBridgingRelease(IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0));
    return [v isKindOfClass:[NSString class]] ? v : nil;
}

static uint32_t ioDataU32(io_service_t svc, CFStringRef key) {
    id v = CFBridgingRelease(IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0));
    if ([v isKindOfClass:[NSData class]] && [(NSData *)v length] >= 4) {
        uint32_t out = 0;
        memcpy(&out, [(NSData *)v bytes], 4);
        return out;
    }
    return 0;
}

static void validateCodePath(const char *label, NSString *path) {
    struct stat st;
    if (stat(path.fileSystemRepresentation, &st) != 0) {
        printf("  bundle[%s]: absent (%s)\n", label, path.UTF8String);
        return;
    }
    SecStaticCodeRef code = NULL;
    CFErrorRef errRef = NULL;
    OSStatus os = SecStaticCodeCreateWithPath((__bridge CFURLRef)[NSURL fileURLWithPath:path], kSecCSDefaultFlags, &code);
    if (os == errSecSuccess) {
        os = SecStaticCodeCheckValidityWithErrors(code, kSecCSStrictValidate | kSecCSCheckNestedCode, NULL, &errRef);
    }
    NSError *err = CFBridgingRelease(errRef);
    printf("  bundle[%s]: status=%d path=%s detail=%s\n",
           label, (int)os, path.UTF8String, err ? cstr(err.localizedDescription) : "OK");
    if (code) CFRelease(code);
}

static int cmdDiscover(void) {
    printf("=== OPD2513 Metal Discovery & Signing Check ===\n");
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AGXAccelerator"));
    if (!svc) svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOAccelerator"));
    if (svc) {
        uint64_t regId = 0;
        IORegistryEntryGetRegistryEntryID(svc, &regId);
        printf("  accelerator: reg=0x%llx plugin=%s class=%s vendor=0x%04x device=0x%08x\n",
               (unsigned long long)regId,
               cstr(ioStrProp(svc, CFSTR("MetalPluginName"))),
               cstr(ioStrProp(svc, CFSTR("MetalPluginClassName"))),
               ioDataU32(svc, CFSTR("vendor-id")),
               ioDataU32(svc, CFSTR("device-id")));
        IOObjectRelease(svc);
    } else {
        printf("  accelerator: NOT FOUND\n");
    }

    validateCodePath("NativeAdrenoMetal", @"/System/Library/Extensions/NativeAdrenoMetal.bundle");
    validateCodePath("TurnipMetal", @"/System/Library/Extensions/TurnipMetal.bundle");

    NSArray<id<MTLDevice>> *devs = MTLCopyAllDevices();
    printf("  MTLCopyAllDevices count=%lu\n", (unsigned long)devs.count);
    for (id<MTLDevice> d in devs) {
        printf("  device: name=\"%s\" class=%s reg=0x%llx maxWorkingSet=%lluMiB maxTGMem=%luB\n",
               cstr(d.name), object_getClassName(d), (unsigned long long)d.registryID,
               (unsigned long long)(d.recommendedMaxWorkingSetSize >> 20),
               (unsigned long)d.maxThreadgroupMemoryLength);
        printf("    caps: metal3=%d raytracing=%d dynlib=%d fnptr=%d bc=%d unified=%d\n",
               [d supportsFamily:MTLGPUFamilyMetal3] ? 1 : 0,
               d.supportsRaytracing ? 1 : 0,
               d.supportsDynamicLibraries ? 1 : 0,
               d.supportsFunctionPointers ? 1 : 0,
               d.supportsBCTextureCompression ? 1 : 0,
               d.hasUnifiedMemory ? 1 : 0);
    }
    return devs.count > 0 ? 0 : 1;
}

static uint32_t syncSource(uint32_t x, uint32_t y, uint32_t round) {
    uint32_t v = x * 0x9E3779B1u ^ y * 0x85EBCA77u ^ (round + 1u) * 0xC2B2AE3Du;
    v ^= v >> 15;
    return v * 0x2C1B3C6Du;
}
static uint32_t syncTarget(uint32_t s, uint32_t round) { return s * 0x27D4EB2Fu + round; }

static int cmdSurfaceSync(void) {
    enum { Width = 512, Height = 512, Rounds = 8 };
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) { fprintf(stderr, "surface-sync: no Metal device\n"); return 1; }
    NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
        "kernel void step(texture2d<uint, access::read> s [[texture(0)]], texture2d<uint, access::write> d [[texture(1)]],\n"
        "                 constant uint &round [[buffer(0)]], uint2 gid [[thread_position_in_grid]]) {\n"
        "    d.write(uint4(s.read(gid).x * 0x27D4EB2Fu + round, 0u, 0u, 0u), gid);\n"
        "}\n";
    NSError *err = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:src options:nil error:&err];
    id<MTLComputePipelineState> pso = lib ? [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"step"] error:&err] : nil;
    if (!pso) { fprintf(stderr, "surface-sync: compile error=%s\n", cstr(err.description)); return 1; }

    NSDictionary *props = @{
        (id)kIOSurfaceWidth: @(Width),
        (id)kIOSurfaceHeight: @(Height),
        (id)kIOSurfaceBytesPerElement: @4,
        (id)kIOSurfaceBytesPerRow: @(Width * 4),
        (id)kIOSurfacePixelFormat: @((uint32_t)0x42475241u), // 'BGRA'
    };
    IOSurfaceRef s0 = IOSurfaceCreate((__bridge CFDictionaryRef)props);
    IOSurfaceRef s1 = IOSurfaceCreate((__bridge CFDictionaryRef)props);
    if (!s0 || !s1) { if (s0) CFRelease(s0); if (s1) CFRelease(s1); return 1; }

    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Uint width:Width height:Height mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tIn = [device newTextureWithDescriptor:td iosurface:s0 plane:0];
    td.usage = MTLTextureUsageShaderWrite;
    id<MTLTexture> tOut = [device newTextureWithDescriptor:td iosurface:s1 plane:0];
    if (!tIn || !tOut) { CFRelease(s0); CFRelease(s1); return 1; }

    id<MTLCommandQueue> q = [device newCommandQueue];
    const size_t inRow = IOSurfaceGetBytesPerRow(s0) / 4;
    const size_t outRow = IOSurfaceGetBytesPerRow(s1) / 4;
    unsigned badRounds = 0;

    for (uint32_t r = 0; r < Rounds; ++r) {
        IOSurfaceLock(s0, 0, NULL);
        uint32_t *inPtr = (uint32_t *)IOSurfaceGetBaseAddress(s0);
        volatile uint32_t sink = 0;
        for (uint32_t y = 0; y < Height; ++y)
            for (uint32_t x = 0; x < Width; ++x) sink += inPtr[y * inRow + x];
        for (uint32_t y = 0; y < Height; ++y)
            for (uint32_t x = 0; x < Width; ++x) inPtr[y * inRow + x] = syncSource(x, y, r);
        IOSurfaceUnlock(s0, 0, NULL);
        (void)sink;

        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:pso];
        [enc setTexture:tIn atIndex:0];
        [enc setTexture:tOut atIndex:1];
        [enc setBytes:&r length:sizeof(r) atIndex:0];
        [enc dispatchThreads:MTLSizeMake(Width, Height, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];

        unsigned staleSrc = 0, staleDst = 0, other = 0;
        IOSurfaceLock(s1, kIOSurfaceLockReadOnly, NULL);
        const uint32_t *outPtr = (const uint32_t *)IOSurfaceGetBaseAddress(s1);
        for (uint32_t y = 0; y < Height; ++y) {
            for (uint32_t x = 0; x < Width; ++x) {
                const uint32_t got = outPtr[y * outRow + x];
                const uint32_t want = syncTarget(syncSource(x, y, r), r);
                if (got == want) continue;
                const uint32_t prev = r ? syncSource(x, y, r - 1) : 0;
                if (got == syncTarget(prev, r)) ++staleSrc;
                else if (r && got == syncTarget(prev, r - 1)) ++staleDst;
                else ++other;
            }
        }
        IOSurfaceUnlock(s1, kIOSurfaceLockReadOnly, NULL);
        if (cb.status != MTLCommandBufferStatusCompleted || staleSrc || staleDst || other) ++badRounds;
        printf("  surface-sync round=%u status=%ld stale_src=%u stale_dst=%u other=%u\n",
               r, (long)cb.status, staleSrc, staleDst, other);
    }
    CFRelease(s0);
    CFRelease(s1);
    printf("RESULT surface-sync: %s (bad_rounds=%u/%u)\n", badRounds ? "FAIL" : "PASS", badRounds, (unsigned)Rounds);
    return badRounds ? 1 : 0;
}

typedef struct { uint32_t w, h, count, stride, phase, pad[3]; } TgParams;
static float tgStoreVal(uint32_t g, uint32_t t) { return (float)((g * 131u + t * 7u + 3u) & 0xFFFFu); }

static int cmdTgBarrier(void) {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return 1;
    NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
        "struct P { uint w, h, count, stride, phase, pad0, pad1, pad2; };\n"
        "kernel void step(device float *out [[buffer(0)]], constant P &p [[buffer(1)]],\n"
        "                 threadgroup float4 *sub [[threadgroup(0)]], ushort idx [[thread_index_in_threadgroup]],\n"
        "                 uint2 tg [[threadgroup_position_in_grid]], uint2 groups [[threadgroups_per_grid]]) {\n"
        "    uint group = tg.y * groups.x + tg.x;\n"
        "    if (idx <= p.count) {\n"
        "        float v = float((group * 131u + uint(idx) * 7u + 3u) & 0xFFFFu);\n"
        "        sub[idx] = float4(v, v + 1.0f, v + 2.0f, v + 3.0f);\n"
        "    }\n"
        "    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
        "    int start = int((uint(idx) * p.stride + p.phase) % (p.count + 1u));\n"
        "    float4 acc = float4(0.0f);\n"
        "    for (int k = 0; k < 4; ++k) acc = fma(sub[clamp(start + k, 0, int(p.count))], float4(float(k + 1)), acc);\n"
        "    out[group * p.w * p.h + uint(idx)] = acc.x + acc.y + acc.z + acc.w;\n"
        "}\n";
    NSError *err = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:src options:nil error:&err];
    id<MTLComputePipelineState> pso = lib ? [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"step"] error:&err] : nil;
    if (!pso) { fprintf(stderr, "tg-barrier: compile error=%s\n", cstr(err.description)); return 1; }

    static const uint32_t shapes[][2] = {{32,1},{64,1},{128,1},{256,1},{512,1},{1024,1},{16,16},{32,8},{32,32}};
    enum { GX = 32, GY = 4, Runs = 3 };
    id<MTLCommandQueue> q = [device newCommandQueue];
    unsigned badCases = 0, totalCases = 0;
    for (size_t s = 0; s < sizeof(shapes) / sizeof(shapes[0]); ++s) {
        const uint32_t w = shapes[s][0], h = shapes[s][1], threads = w * h;
        if (threads > pso.maxTotalThreadsPerThreadgroup) continue;
        TgParams p = { w, h, threads - 1u - (threads >= 64 ? threads / 8u : 0u), 7u, 5u, {0,0,0} };
        const NSUInteger words = (NSUInteger)GX * GY * threads;
        id<MTLBuffer> out = [device newBufferWithLength:words * 4 options:MTLResourceStorageModeShared];
        unsigned bad = 0;
        for (int run = 0; run < Runs; ++run) {
            memset(out.contents, 0xFF, words * 4);
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso];
            [enc setBuffer:out offset:0 atIndex:0];
            [enc setBytes:&p length:sizeof(p) atIndex:1];
            [enc setThreadgroupMemoryLength:(threads * 16u) atIndex:0];
            [enc dispatchThreadgroups:MTLSizeMake(GX, GY, 1) threadsPerThreadgroup:MTLSizeMake(w, h, 1)];
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted) { ++bad; continue; }
            const float *got = (const float *)out.contents;
            for (uint32_t g = 0; g < GX * GY; ++g) {
                for (uint32_t t = 0; t < threads; ++t) {
                    const int start = (int)((t * p.stride + p.phase) % (p.count + 1u));
                    float want = 0.0f;
                    for (int k = 0; k < 4; ++k) {
                        int slot = start + k;
                        if (slot > (int)p.count) slot = (int)p.count;
                        want += (float)(k + 1) * (4.0f * tgStoreVal(g, (uint32_t)slot) + 6.0f);
                    }
                    if (got[g * threads + t] != want) ++bad;
                }
            }
        }
        ++totalCases;
        if (bad) ++badCases;
        printf("  tg-barrier shape=%ux%u bad=%u\n", w, h, bad);
    }
    printf("RESULT tg-barrier: %s (bad_cases=%u/%u)\n", badCases ? "FAIL" : "PASS", badCases, totalCases);
    return badCases ? 1 : 0;
}

static uint32_t hazardTexel(uint32_t x, uint32_t y, uint32_t r) {
    return ((x * 3u + y * 5u + r * 17u) & 255u) |
           (((x ^ y ^ r) & 255u) << 8) |
           (((y * 7u + r) & 255u) << 16) |
           (255u << 24);
}

static int cmdPassHazard(void) {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return 1;
    NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
        "static float4 pat(uint2 p, uint r) {\n"
        "    return float4(float((p.x*3u + p.y*5u + r*17u) & 255u), float((p.x ^ p.y ^ r) & 255u),\n"
        "                  float((p.y*7u + r) & 255u), 255.0f) / 255.0f;\n"
        "}\n"
        "static uint pack4(float4 v) { uint4 c = uint4(rint(saturate(v)*255.0f)); return c.x | (c.y<<8) | (c.z<<16) | (c.w<<24); }\n"
        "kernel void fill(texture2d<float, access::write> t [[texture(0)]], constant uint &r [[buffer(0)]], uint2 g [[thread_position_in_grid]]) { t.write(pat(g, r), g); }\n"
        "kernel void fetch(texture2d<float, access::read> t [[texture(0)]], device uint *out [[buffer(0)]], uint2 g [[thread_position_in_grid]]) { out[g.y*t.get_width()+g.x] = pack4(t.read(g)); }\n"
        "kernel void take(texture2d<float> t [[texture(0)]], device uint *out [[buffer(0)]], uint2 g [[thread_position_in_grid]]) {\n"
        "    constexpr sampler s(filter::nearest, coord::pixel, address::clamp_to_edge);\n"
        "    out[g.y*t.get_width()+g.x] = pack4(t.sample(s, float2(g)+0.5f, level(0.0f)));\n"
        "}\n"
        "struct V { float4 p [[position]]; };\n"
        "vertex V cover(uint i [[vertex_id]]) { float2 q = float2((i<<1)&2, i&2); V v; v.p = float4(q*2.0f-1.0f, 0.0f, 1.0f); return v; }\n"
        "fragment float4 paint(V v [[stage_in]], constant uint &r [[buffer(0)]]) { return pat(uint2(v.p.xy), r); }\n";
    NSError *err = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:src options:nil error:&err];
    id<MTLComputePipelineState> pFill = lib ? [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"fill"] error:&err] : nil;
    id<MTLComputePipelineState> pFetch = pFill ? [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"fetch"] error:&err] : nil;
    id<MTLComputePipelineState> pTake = pFetch ? [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"take"] error:&err] : nil;
    MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
    rd.vertexFunction = [lib newFunctionWithName:@"cover"];
    rd.fragmentFunction = [lib newFunctionWithName:@"paint"];
    rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    id<MTLRenderPipelineState> pPaint = pTake ? [device newRenderPipelineStateWithDescriptor:rd error:&err] : nil;
    if (!pPaint) { fprintf(stderr, "pass-hazard: compile error=%s\n", cstr(err.description)); return 1; }

    enum { Side = 512, Rounds = 4 };
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:Side height:Side mipmapped:NO];
    td.storageMode = MTLStorageModePrivate;
    td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
    id<MTLTexture> tex = [device newTextureWithDescriptor:td];
    id<MTLBuffer> out = [device newBufferWithLength:Side * Side * 4 options:MTLResourceStorageModeShared];
    id<MTLCommandQueue> q = [device newCommandQueue];
    static const char *const names[4] = {"compute-encoder-read", "compute-dispatch-read", "compute-encoder-sample", "render-compute-read"};
    unsigned badCases = 0;

    for (int c = 0; c < 4; ++c) {
        unsigned bad = 0;
        for (uint32_t round = 0; round < Rounds; ++round) {
            const uint32_t r = round + 1u + (uint32_t)c * 8u;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> enc = nil;
            if (c == 3) {
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                rp.colorAttachments[0].texture = tex;
                rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
                rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> renc = [cb renderCommandEncoderWithDescriptor:rp];
                [renc setRenderPipelineState:pPaint];
                [renc setFragmentBytes:&r length:sizeof(r) atIndex:0];
                [renc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                [renc endEncoding];
            } else {
                enc = [cb computeCommandEncoder];
                [enc setComputePipelineState:pFill];
                [enc setTexture:tex atIndex:0];
                [enc setBytes:&r length:sizeof(r) atIndex:0];
                [enc dispatchThreads:MTLSizeMake(Side, Side, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
                if (c != 1) { [enc endEncoding]; enc = nil; }
            }
            if (!enc) enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:(c == 2 ? pTake : pFetch)];
            [enc setTexture:tex atIndex:0];
            [enc setBuffer:out offset:0 atIndex:0];
            [enc dispatchThreads:MTLSizeMake(Side, Side, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted) { ++bad; continue; }
            const uint32_t *got = (const uint32_t *)out.contents;
            for (uint32_t y = 0; y < Side; ++y)
                for (uint32_t x = 0; x < Side; ++x)
                    if (got[y * Side + x] != hazardTexel(x, y, r)) ++bad;
        }
        if (bad) ++badCases;
        printf("  pass-hazard case=%s bad=%u\n", names[c], bad);
    }
    printf("RESULT pass-hazard: %s (bad_cases=%u/4)\n", badCases ? "FAIL" : "PASS", badCases);
    return badCases ? 1 : 0;
}

static int cmdGpuHang(void) {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return 1;
    NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
        "kernel void spin(device atomic_uint *flag [[buffer(0)]], device uint *out [[buffer(1)]]) {\n"
        "    uint n = 0;\n"
        "    while (atomic_load_explicit(flag, memory_order_relaxed) == 0u) n++;\n"
        "    out[0] = n;\n"
        "}\n"
        "kernel void fill(device uint *out [[buffer(0)]], uint i [[thread_position_in_grid]]) { out[i] = i * 3u + 1u; }\n";
    NSError *err = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:src options:nil error:&err];
    id<MTLComputePipelineState> spin = lib ? [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"spin"] error:&err] : nil;
    id<MTLComputePipelineState> fill = spin ? [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"fill"] error:&err] : nil;
    if (!fill) return 1;

    enum { Count = 1024 };
    id<MTLBuffer> flag = [device newBufferWithLength:4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> out = [device newBufferWithLength:Count * 4 options:MTLResourceStorageModeShared];
    memset(flag.contents, 0, 4);
    id<MTLCommandQueue> q = [device newCommandQueue];

    id<MTLCommandBuffer> hung = [q commandBuffer];
    id<MTLComputeCommandEncoder> enc = [hung computeCommandEncoder];
    [enc setComputePipelineState:spin];
    [enc setBuffer:flag offset:0 atIndex:0];
    [enc setBuffer:out offset:0 atIndex:1];
    [enc dispatchThreads:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [enc endEncoding];
    const uint64_t t0 = nowNs();
    [hung commit];
    [hung waitUntilCompleted];
    printf("  gpu-hang hung status=%ld elapsed_ms=%llu\n", (long)hung.status, (unsigned long long)((nowNs() - t0) / 1000000ULL));

    for (int attempt = 1; attempt <= 3; ++attempt) {
        memset(out.contents, 0, Count * 4);
        id<MTLCommandBuffer> cb = [q commandBuffer];
        enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:fill];
        [enc setBuffer:out offset:0 atIndex:0];
        [enc dispatchThreads:MTLSizeMake(Count, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        const uint32_t *w = (const uint32_t *)out.contents;
        unsigned good = 0;
        for (unsigned i = 0; i < Count; ++i) good += (w[i] == i * 3u + 1u);
        printf("  gpu-hang recovery attempt=%d status=%ld good=%u/%u\n", attempt, (long)cb.status, good, (unsigned)Count);
        if (cb.status == MTLCommandBufferStatusCompleted && good == Count) {
            printf("RESULT gpu-hang: PASS\n");
            return 0;
        }
    }
    printf("RESULT gpu-hang: FAIL\n");
    return 1;
}

static int cmdBench(void) {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) { fprintf(stderr, "bench: no Metal device\n"); return 1; }

    NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
        "kernel void fma_bench(device float4 *out [[buffer(0)]], uint i [[thread_position_in_grid]]) {\n"
        "    float4 a = float4(1.0001f + float(i & 255u) * 1e-4f);\n"
        "    float4 b = float4(0.9997f, 1.0003f, 0.9999f, 1.0002f);\n"
        "    float4 c = float4(0.0001f);\n"
        "    for (uint k = 0; k < 64u; ++k) {\n"
        "        a = fma(a, b, c); c = fma(c, b, a);\n"
        "        a = fma(a, b, c); c = fma(c, b, a);\n"
        "    }\n"
        "    out[i] = a + c;\n"
        "}\n"
        "kernel void bw_copy(device const uint4 *src [[buffer(0)]], device uint4 *dst [[buffer(1)]], uint i [[thread_position_in_grid]]) {\n"
        "    dst[i] = src[i];\n"
        "}\n"
        "struct V { float4 p [[position]]; };\n"
        "vertex V tri(uint i [[vertex_id]]) { float2 q = float2((i<<1)&2, i&2); V v; v.p = float4(q*2.0f-1.0f, 0.0f, 1.0f); return v; }\n"
        "fragment float4 grad(V v [[stage_in]], constant float &t [[buffer(0)]]) {\n"
        "    return float4(fract(v.p.x * 0.001f + t), fract(v.p.y * 0.001f), 0.5f, 1.0f);\n"
        "}\n";

    NSError *err = nil;
    const uint64_t tc0 = nowNs();
    id<MTLLibrary> lib = [device newLibraryWithSource:src options:nil error:&err];
    id<MTLComputePipelineState> pFma = lib ? [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"fma_bench"] error:&err] : nil;
    id<MTLComputePipelineState> pCopy = pFma ? [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"bw_copy"] error:&err] : nil;
    MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
    rd.vertexFunction = [lib newFunctionWithName:@"tri"];
    rd.fragmentFunction = [lib newFunctionWithName:@"grad"];
    rd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    id<MTLRenderPipelineState> pRen = pCopy ? [device newRenderPipelineStateWithDescriptor:rd error:&err] : nil;
    const double compileMs = (double)(nowNs() - tc0) / 1e6;
    if (!pRen) { fprintf(stderr, "bench: compile error=%s\n", cstr(err.description)); return 1; }

    id<MTLCommandQueue> q = [device newCommandQueue];

    // 1. Compute FP32 ALU GFLOPS (262144 threads * 64 iters * 4 fma * 4 lanes * 2 ops = 536,870,912 FLOPs/run)
    enum { AluThreads = 262144, AluRuns = 8 };
    id<MTLBuffer> aluOut = [device newBufferWithLength:AluThreads * 16 options:MTLResourceStorageModePrivate];
    for (int w = 0; w < 2; ++w) {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
        [e setComputePipelineState:pFma];
        [e setBuffer:aluOut offset:0 atIndex:0];
        [e dispatchThreads:MTLSizeMake(AluThreads, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
        [e endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
    const uint64_t ta0 = nowNs();
    for (int r = 0; r < AluRuns; ++r) {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
        [e setComputePipelineState:pFma];
        [e setBuffer:aluOut offset:0 atIndex:0];
        [e dispatchThreads:MTLSizeMake(AluThreads, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
        [e endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
    const double aluSec = (double)(nowNs() - ta0) / 1e9;
    const double aluGflops = (aluSec > 0.0) ? (((double)AluThreads * 64.0 * 4.0 * 4.0 * 2.0 * AluRuns) / (aluSec * 1e9)) : 0.0;

    // 2. Shared Buffer Copy Bandwidth (32 MiB read + 32 MiB write = 64 MiB/run)
    enum { CopyElems = 2u * 1024u * 1024u, CopyRuns = 8 }; // 2M * 16B = 32 MiB
    id<MTLBuffer> bSrc = [device newBufferWithLength:CopyElems * 16 options:MTLResourceStorageModeShared];
    id<MTLBuffer> bDst = [device newBufferWithLength:CopyElems * 16 options:MTLResourceStorageModeShared];
    memset(bSrc.contents, 0x5A, CopyElems * 16);
    const uint64_t tb0 = nowNs();
    for (int r = 0; r < CopyRuns; ++r) {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
        [e setComputePipelineState:pCopy];
        [e setBuffer:bSrc offset:0 atIndex:0];
        [e setBuffer:bDst offset:0 atIndex:1];
        [e dispatchThreads:MTLSizeMake(CopyElems, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
        [e endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
    const double bwSec = (double)(nowNs() - tb0) / 1e9;
    const double sharedBwGbps = (bwSec > 0.0) ? (((double)CopyElems * 32.0 * CopyRuns) / (bwSec * 1e9)) : 0.0;

    // 3. Blit Texture-to-Texture Bandwidth (1024x1024 RGBA8 = 4 MiB read + 4 MiB write)
    MTLTextureDescriptor *btd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:1024 height:1024 mipmapped:NO];
    btd.storageMode = MTLStorageModePrivate;
    btd.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    id<MTLTexture> bt0 = [device newTextureWithDescriptor:btd];
    id<MTLTexture> bt1 = [device newTextureWithDescriptor:btd];
    enum { BlitRuns = 20 };
    const uint64_t tbl0 = nowNs();
    for (int r = 0; r < BlitRuns; ++r) {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
        [be copyFromTexture:bt0 toTexture:bt1];
        [be endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
    const double blitSec = (double)(nowNs() - tbl0) / 1e9;
    const double blitBwGbps = (blitSec > 0.0) ? ((8.0 * 1024.0 * 1024.0 * BlitRuns) / (blitSec * 1e9)) : 0.0;

    // 4. 1080p Render Fillrate (MPix/s)
    MTLTextureDescriptor *rtd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:1920 height:1080 mipmapped:NO];
    rtd.storageMode = MTLStorageModePrivate;
    rtd.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> rt = [device newTextureWithDescriptor:rtd];
    enum { RenRuns = 20 };
    const uint64_t tr0 = nowNs();
    for (int r = 0; r < RenRuns; ++r) {
        float phase = (float)r * 0.05f;
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = rt;
        rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
        [re setRenderPipelineState:pRen];
        [re setFragmentBytes:&phase length:sizeof(phase) atIndex:0];
        [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [re endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
    const double renSec = (double)(nowNs() - tr0) / 1e9;
    const double renderMpixS = (renSec > 0.0) ? ((1920.0 * 1080.0 * RenRuns) / (renSec * 1e6)) : 0.0;

    // 5. Submit round-trip latency (us)
    enum { PingRuns = 40 };
    const uint64_t tp0 = nowNs();
    for (int r = 0; r < PingRuns; ++r) {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        [cb commit];
        [cb waitUntilCompleted];
    }
    const double submitUs = (double)(nowNs() - tp0) / (1e3 * PingRuns);

    printf("{\n"
           "  \"device_name\": \"%s\",\n"
           "  \"device_class\": \"%s\",\n"
           "  \"metal3\": %s,\n"
           "  \"raytracing\": %s,\n"
           "  \"shader_compile_ms\": %.2f,\n"
           "  \"alu_gflops\": %.2f,\n"
           "  \"shared_bw_gbps\": %.2f,\n"
           "  \"blit_bw_gbps\": %.2f,\n"
           "  \"render_mpix_s\": %.2f,\n"
           "  \"submit_roundtrip_us\": %.1f\n"
           "}\n",
           cstr(device.name), object_getClassName(device),
           [device supportsFamily:MTLGPUFamilyMetal3] ? "true" : "false",
           device.supportsRaytracing ? "true" : "false",
           compileMs, aluGflops, sharedBwGbps, blitBwGbps, renderMpixS, submitUs);
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        const char *cmd = (argc >= 2) ? argv[1] : "all";
        if (strcmp(cmd, "discover") == 0) return cmdDiscover();
        if (strcmp(cmd, "surface-sync") == 0) return cmdSurfaceSync();
        if (strcmp(cmd, "tg-barrier") == 0) return cmdTgBarrier();
        if (strcmp(cmd, "pass-hazard") == 0) return cmdPassHazard();
        if (strcmp(cmd, "gpu-hang") == 0) return cmdGpuHang();
        if (strcmp(cmd, "bench") == 0) return cmdBench();
        if (strcmp(cmd, "all") == 0) {
            int rc = 0;
            rc |= cmdDiscover();
            rc |= cmdSurfaceSync();
            rc |= cmdTgBarrier();
            rc |= cmdPassHazard();
            rc |= cmdBench();
            return rc ? 1 : 0;
        }
        fprintf(stderr, "usage: iceland-metal-probe [all|discover|surface-sync|tg-barrier|pass-hazard|gpu-hang|bench]\n");
        return 2;
    }
}
