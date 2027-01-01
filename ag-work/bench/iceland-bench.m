// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 Commercial QA Benchmark Suite (iceland-bench):
//   - power [SEC]            : live battery voltage/current/wattage + temperature + thermalState + LPM
//   - cpu [THREADS] [SEC]    : synchronized multi-core throughput (SM8850P 2P+6M scaling)
//   - vsync [SEC]            : built-in display CVDisplayLink frame-pacing percentiles & jank %
//   - storage [MB] [PATH]    : F_NOCACHE + F_FULLFSYNC sequential write & read bandwidth (UFS 4.1)
//   - all                    : combined smoke + QA report
#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#include "BenchMetrics.h"

static double monoSec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int64_t ioIntProp(io_service_t svc, CFStringRef key, int64_t defVal) {
    CFTypeRef v = IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0);
    int64_t out = defVal;
    if (v) {
        if (CFGetTypeID(v) == CFNumberGetTypeID()) (void)CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, &out);
        else if (CFGetTypeID(v) == CFBooleanGetTypeID()) out = CFBooleanGetValue((CFBooleanRef)v) ? 1 : 0;
        CFRelease(v);
    }
    return out;
}

typedef struct {
    bool valid;
    int64_t voltageMv;
    int64_t currentMa;
    int64_t powerMw;
    int64_t tempMilliC;
    int64_t capacityPct;
    bool charging;
    bool external;
} PowerSample;

static PowerSample readPowerSample(void) {
    PowerSample s = {0};
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSmartBattery"));
    if (!svc) svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOPMPowerSource"));
    if (!svc) return s;
    s.valid = true;
    s.voltageMv = ioIntProp(svc, CFSTR("Voltage"), 0);
    s.currentMa = ioIntProp(svc, CFSTR("InstantAmperage"), ioIntProp(svc, CFSTR("Amperage"), 0));
    s.powerMw = iceland_power_mw(s.voltageMv, s.currentMa);
    s.tempMilliC = iceland_battery_milli_c(ioIntProp(svc, CFSTR("Temperature"), 0));
    s.capacityPct = ioIntProp(svc, CFSTR("CurrentCapacity"), 0);
    s.charging = ioIntProp(svc, CFSTR("IsCharging"), 0) != 0;
    s.external = ioIntProp(svc, CFSTR("ExternalConnected"), 0) != 0;
    IOObjectRelease(svc);
    return s;
}

static int cmdPower(double secs) {
    const unsigned samples = (unsigned)(secs * 2.0) < 1u ? 1u : (unsigned)(secs * 2.0);
    double *mwVals = (double *)calloc(samples, sizeof(double));
    if (!mwVals) return 1;
    unsigned validCount = 0;
    PowerSample last = {0};
    for (unsigned i = 0; i < samples; ++i) {
        PowerSample s = readPowerSample();
        if (s.valid) {
            last = s;
            mwVals[validCount++] = (double)s.powerMw;
        }
        if (i + 1 < samples) usleep(500000);
    }
    IcelandDist d;
    iceland_compute_dist(mwVals, validCount, &d);
    free(mwVals);
    NSProcessInfo *pi = [NSProcessInfo processInfo];
    printf("{\"bench\":\"power\",\"samples\":%u,\"capacity_pct\":%lld,\"voltage_mv\":%lld,"
           "\"current_ma\":%lld,\"temp_c\":%.2f,\"charging\":%s,\"external\":%s,"
           "\"lpm\":%s,\"thermal_state\":%ld,"
           "\"power_mw\":{\"min\":%.1f,\"p50\":%.1f,\"max\":%.1f,\"mean\":%.1f}}\n",
           validCount, (long long)last.capacityPct, (long long)last.voltageMv,
           (long long)last.currentMa, (double)last.tempMilliC / 1000.0,
           last.charging ? "true" : "false", last.external ? "true" : "false",
           pi.isLowPowerModeEnabled ? "true" : "false", (long)pi.thermalState,
           d.min_v, d.p50, d.max_v, d.mean);
    return validCount > 0 ? 0 : 1;
}

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    unsigned ready, target;
    int go;
    double deadline;
} CpuStart;

typedef struct {
    CpuStart *st;
    uint64_t blocks;
    uint64_t sink;
} CpuWorker;

static void *cpuWorkerMain(void *arg) {
    CpuWorker *w = (CpuWorker *)arg;
    pthread_mutex_lock(&w->st->mu);
    ++w->st->ready;
    pthread_cond_broadcast(&w->st->cv);
    while (!w->st->go) pthread_cond_wait(&w->st->cv, &w->st->mu);
    pthread_mutex_unlock(&w->st->mu);

    uint64_t x = 0x9e3779b97f4a7c15ULL ^ (uintptr_t)w;
    do {
        for (unsigned i = 0; i < 65536u; ++i) {
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            x *= 2685821657736338717ULL;
        }
        ++w->blocks;
    } while (monoSec() < w->st->deadline);
    w->sink = x;
    return NULL;
}

static int cmdCpu(unsigned threads, double secs) {
    if (threads < 1u) threads = 1u;
    if (threads > 16u) threads = 16u;
    CpuStart st = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, threads, 0, 0.0 };
    CpuWorker workers[16] = {0};
    pthread_t tids[16];
    PowerSample before = readPowerSample();
    for (unsigned i = 0; i < threads; ++i) {
        workers[i].st = &st;
        pthread_create(&tids[i], NULL, cpuWorkerMain, &workers[i]);
    }
    pthread_mutex_lock(&st.mu);
    while (st.ready < threads) pthread_cond_wait(&st.cv, &st.mu);
    const double t0 = monoSec();
    st.deadline = t0 + secs;
    st.go = 1;
    pthread_cond_broadcast(&st.cv);
    pthread_mutex_unlock(&st.mu);

    uint64_t totalBlocks = 0, checksum = 0;
    for (unsigned i = 0; i < threads; ++i) {
        pthread_join(tids[i], NULL);
        totalBlocks += workers[i].blocks;
        checksum ^= workers[i].sink;
    }
    const double elapsed = monoSec() - t0;
    PowerSample after = readPowerSample();
    printf("{\"bench\":\"cpu\",\"threads\":%u,\"elapsed_s\":%.3f,\"blocks\":%llu,\"blocks_per_s\":%.1f,"
           "\"temp_before_c\":%.2f,\"temp_after_c\":%.2f,\"thermal_state\":%ld,\"checksum\":\"0x%016llx\"}\n",
           threads, elapsed, (unsigned long long)totalBlocks, elapsed > 0.0 ? (double)totalBlocks / elapsed : 0.0,
           (double)before.tempMilliC / 1000.0, (double)after.tempMilliC / 1000.0,
           (long)[NSProcessInfo processInfo].thermalState, (unsigned long long)checksum);
    return 0;
}

typedef struct {
    double *deltas;
    size_t count, cap;
    uint64_t lastHost;
    mach_timebase_info_data_t tb;
} VsyncCtx;

static CVReturn vsyncCallback(CVDisplayLinkRef link, const CVTimeStamp *inNow,
                              const CVTimeStamp *inOut, CVOptionFlags flagsIn,
                              CVOptionFlags *flagsOut, void *vctx) {
    (void)link; (void)inOut; (void)flagsIn; (void)flagsOut;
    VsyncCtx *c = (VsyncCtx *)vctx;
    const uint64_t now = inNow->hostTime;
    if (c->lastHost && now > c->lastHost && c->count < c->cap) {
        const double ms = ((double)(now - c->lastHost) * (double)c->tb.numer) / ((double)c->tb.denom * 1e6);
        c->deltas[c->count++] = ms;
    }
    c->lastHost = now;
    return kCVReturnSuccess;
}

static int cmdVsync(double secs) {
    CGDirectDisplayID ids[8];
    uint32_t count = 0;
    CGDirectDisplayID panel = 0;
    if (CGGetActiveDisplayList(8, ids, &count) == kCGErrorSuccess) {
        for (uint32_t i = 0; i < count; ++i) {
            if (CGDisplayIsBuiltin(ids[i])) { panel = ids[i]; break; }
        }
        if (!panel && count > 0) panel = ids[0];
    }
    if (!panel) { fprintf(stderr, "iceland-bench vsync: no active display\n"); return 1; }

    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(panel);
    const double nominalHz = mode ? CGDisplayModeGetRefreshRate(mode) : 120.0;
    if (mode) CGDisplayModeRelease(mode);

    VsyncCtx ctx = {0};
    mach_timebase_info(&ctx.tb);
    ctx.cap = (size_t)(secs * 300.0) + 64u;
    ctx.deltas = (double *)calloc(ctx.cap, sizeof(double));
    if (!ctx.deltas) return 1;

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CVDisplayLinkRef link = NULL;
    if (CVDisplayLinkCreateWithCGDisplay(panel, &link) != kCVReturnSuccess || !link) {
        free(ctx.deltas);
        fprintf(stderr, "iceland-bench vsync: CVDisplayLinkCreateWithCGDisplay failed\n");
        return 1;
    }
    CVDisplayLinkSetOutputCallback(link, vsyncCallback, &ctx);
    CVDisplayLinkStart(link);
    usleep((useconds_t)(secs * 1e6));
    CVDisplayLinkStop(link);
    CVDisplayLinkRelease(link);
#pragma clang diagnostic pop

    const size_t jank = iceland_count_long_frames(ctx.deltas, ctx.count, nominalHz > 1.0 ? nominalHz : 120.0);
    IcelandDist d;
    iceland_compute_dist(ctx.deltas, ctx.count, &d);
    free(ctx.deltas);

    const double avgFps = d.mean > 0.0 ? (1000.0 / d.mean) : 0.0;
    const double jankPct = d.n > 0 ? (100.0 * (double)jank / (double)d.n) : 0.0;
    printf("{\"bench\":\"vsync\",\"nominal_hz\":%.1f,\"frames\":%zu,\"avg_fps\":%.2f,"
           "\"jank_frames\":%zu,\"jank_pct\":%.2f,"
           "\"frame_ms\":{\"min\":%.3f,\"p50\":%.3f,\"p95\":%.3f,\"p99\":%.3f,\"max\":%.3f,\"mean\":%.3f}}\n",
           nominalHz, d.n, avgFps, jank, jankPct, d.min_v, d.p50, d.p95, d.p99, d.max_v, d.mean);
    return d.n > 0 ? 0 : 1;
}

static int cmdStorage(unsigned mb, const char *path) {
    if (mb < 4u) mb = 4u;
    if (mb > 512u) mb = 512u;
    const size_t chunk = 4u << 20;
    uint8_t *buf = NULL;
    if (posix_memalign((void **)&buf, 4096, chunk) != 0 || !buf) return 1;
    for (size_t i = 0; i < chunk; ++i) buf[i] = (uint8_t)(i * 131u + 7u);

    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) { free(buf); fprintf(stderr, "iceland-bench storage: open %s failed (%s)\n", path, strerror(errno)); return 1; }
#ifdef F_NOCACHE
    (void)fcntl(fd, F_NOCACHE, 1);
#endif
    const size_t totalBytes = (size_t)mb << 20;
    const double tw0 = monoSec();
    size_t written = 0;
    while (written < totalBytes) {
        const size_t todo = (totalBytes - written) < chunk ? (totalBytes - written) : chunk;
        const ssize_t n = write(fd, buf, todo);
        if (n <= 0) { close(fd); unlink(path); free(buf); return 1; }
        written += (size_t)n;
    }
#ifdef F_FULLFSYNC
    (void)fcntl(fd, F_FULLFSYNC);
#endif
    (void)fsync(fd);
    const double tw = monoSec() - tw0;

    if (lseek(fd, 0, SEEK_SET) != 0) { close(fd); unlink(path); free(buf); return 1; }
    const double tr0 = monoSec();
    size_t got = 0;
    while (got < totalBytes) {
        const size_t todo = (totalBytes - got) < chunk ? (totalBytes - got) : chunk;
        const ssize_t n = read(fd, buf, todo);
        if (n <= 0) { close(fd); unlink(path); free(buf); return 1; }
        got += (size_t)n;
    }
    const double tr = monoSec() - tr0;
    close(fd);
    unlink(path);
    free(buf);

    printf("{\"bench\":\"storage\",\"size_mb\":%u,\"write_mbps\":%.1f,\"read_mbps\":%.1f,"
           "\"write_s\":%.3f,\"read_s\":%.3f}\n",
           mb, tw > 0.0 ? (double)mb / tw : 0.0, tr > 0.0 ? (double)mb / tr : 0.0, tw, tr);
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        const char *cmd = (argc >= 2) ? argv[1] : "all";
        if (strcmp(cmd, "power") == 0) {
            return cmdPower(argc >= 3 ? strtod(argv[2], NULL) : 5.0);
        }
        if (strcmp(cmd, "cpu") == 0) {
            unsigned th = (argc >= 3) ? (unsigned)strtoul(argv[2], NULL, 10) : 8u;
            double secs = (argc >= 4) ? strtod(argv[3], NULL) : 3.0;
            return cmdCpu(th, secs > 0.2 ? secs : 3.0);
        }
        if (strcmp(cmd, "vsync") == 0) {
            return cmdVsync(argc >= 3 ? strtod(argv[2], NULL) : 5.0);
        }
        if (strcmp(cmd, "storage") == 0) {
            unsigned mb = (argc >= 3) ? (unsigned)strtoul(argv[2], NULL, 10) : 64u;
            const char *path = (argc >= 4) ? argv[3] : "/tmp/iceland-bench-io.tmp";
            return cmdStorage(mb, path);
        }
        if (strcmp(cmd, "all") == 0) {
            int rc = 0;
            rc |= cmdPower(3.0);
            rc |= cmdCpu(1, 2.0);
            rc |= cmdCpu(8, 2.0);
            rc |= cmdVsync(3.0);
            return rc ? 1 : 0;
        }
        fprintf(stderr, "usage: iceland-bench [all | power [SEC] | cpu [THREADS] [SEC] | vsync [SEC] | storage [MB] [PATH]]\n");
        return 2;
    }
}
