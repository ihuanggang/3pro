// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 Boot Health Confirmation & Dual-Graphics Failback CLI / LaunchDaemon.
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#include <errno.h>
#include <fcntl.h>
#include <os/log.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "IcelandBootGuard.h"

#define DEFAULT_DEV_STORE  "/dev/iceland_bootguard"
#define DEFAULT_FILE_STORE "/var/db/iceland-boot-guard.bin"

struct StoreCtx {
    int fd;
    bool isDevice;
};

static int storeRead(void *vctx, unsigned slot, iceland_bg_u8 record[ICELAND_BG_RECORD_BYTES]) {
    struct StoreCtx *ctx = (struct StoreCtx *)vctx;
    if (!ctx || ctx->fd < 0 || slot >= ICELAND_BG_SLOTS) return -1;
    const off_t off = (off_t)slot * (off_t)ICELAND_BG_SLOT_BYTES;
    uint8_t page[ICELAND_BG_SLOT_BYTES];
    const ssize_t n = pread(ctx->fd, page, sizeof(page), off);
    if (n != (ssize_t)sizeof(page)) return -1;
    memcpy(record, page, ICELAND_BG_RECORD_BYTES);
    return 0;
}

static int storeWrite(void *vctx, unsigned slot, const iceland_bg_u8 record[ICELAND_BG_RECORD_BYTES]) {
    struct StoreCtx *ctx = (struct StoreCtx *)vctx;
    if (!ctx || ctx->fd < 0 || slot >= ICELAND_BG_SLOTS) return -1;
    const off_t off = (off_t)slot * (off_t)ICELAND_BG_SLOT_BYTES;
    uint8_t page[ICELAND_BG_SLOT_BYTES];
    memset(page, 0, sizeof(page));
    memcpy(page, record, ICELAND_BG_RECORD_BYTES);
    const ssize_t n = pwrite(ctx->fd, page, sizeof(page), off);
    if (n != (ssize_t)sizeof(page)) return -1;
#ifdef F_FULLFSYNC
    if (!ctx->isDevice && fcntl(ctx->fd, F_FULLFSYNC) != 0) return -1;
#endif
    if (fsync(ctx->fd) != 0) return -1;
    return 0;
}

static bool openStore(const char *path, bool writeMode, struct StoreCtx *ctx) {
    struct stat st;
    const bool exists = (stat(path, &st) == 0);
    ctx->isDevice = exists && (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode));
    if (!writeMode) {
        /* Read-only status inspection: never create, mutate, or extend any file or device. */
        ctx->fd = open(path, O_RDONLY | O_CLOEXEC);
        return ctx->fd >= 0;
    }
    int flags = O_RDWR | O_CLOEXEC;
    if (!ctx->isDevice) flags |= O_CREAT;
    ctx->fd = open(path, flags, 0600);
    if (ctx->fd < 0) return false;
    if (!ctx->isDevice) {
        const off_t want = (off_t)(ICELAND_BG_SLOTS * ICELAND_BG_SLOT_BYTES);
        if (fstat(ctx->fd, &st) == 0 && st.st_size < want) {
            if (ftruncate(ctx->fd, want) != 0) {
                close(ctx->fd);
                ctx->fd = -1;
                return false;
            }
        }
    }
    return true;
}

static uint64_t uptimeSeconds(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000000ULL;
}

static iceland_bg_u8 detectActiveGpuBackend(bool *hasAccelerator) {
    if (hasAccelerator) *hasAccelerator = false;
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AGXAccelerator"));
    if (!svc) svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOAccelerator"));
    if (!svc) return ICELAND_BG_GPU_NATIVE;
    if (hasAccelerator) *hasAccelerator = true;
    iceland_bg_u8 backend = ICELAND_BG_GPU_NATIVE;
    CFTypeRef val = IORegistryEntryCreateCFProperty(svc, CFSTR("MetalPluginName"), kCFAllocatorDefault, 0);
    if (val) {
        if (CFGetTypeID(val) == CFStringGetTypeID() &&
            CFStringCompare((CFStringRef)val, CFSTR("TurnipMetal"), 0) == kCFCompareEqualTo) {
            backend = ICELAND_BG_GPU_TURNIP;
        }
        CFRelease(val);
    }
    IOObjectRelease(svc);
    return backend;
}

static bool graphicalSessionReady(void) {
    uint32_t displayCount = 0;
    if (CGGetOnlineDisplayList(0, NULL, &displayCount) == kCGErrorSuccess && displayCount > 0) {
        return true;
    }
    CFDictionaryRef sess = CGSessionCopyCurrentDictionary();
    if (sess) {
        CFRelease(sess);
        return true;
    }
    return false;
}

static void printStatus(const struct iceland_bg_io *io, const char *path) {
    struct iceland_bg_state st;
    iceland_bg_load(io, &st);
    const enum iceland_bg_decision next = iceland_bg_decide(&st.g);
    bool hasAccel = false;
    const iceland_bg_u8 liveGpu = detectActiveGpuBackend(&hasAccel);
    printf("store=%s slot=%d seq=%u decision=%s\n", path, st.slot, st.sequence, iceland_bg_decision_name(next));
    printf("counters: uefi=%u macos_native=%u macos_turnip=%u recovery=%u\n",
           st.g.uefi_launcher, st.g.macos_native, st.g.macos_turnip, st.g.recovery_ram);
    printf("gpu: requested=%s last_confirmed=%s live=%s(accel=%d) flags=0x%02x active_slot=%u\n",
           st.g.requested_gpu == ICELAND_BG_GPU_TURNIP ? "turnip" : "native",
           st.g.last_confirmed_gpu == ICELAND_BG_GPU_TURNIP ? "turnip" : "native",
           liveGpu == ICELAND_BG_GPU_TURNIP ? "turnip" : "native",
           hasAccel ? 1 : 0, st.g.flags, st.g.active_slot);
}

int main(int argc, char **argv) {
    @autoreleasepool {
        os_log_t log = os_log_create("org.unixnu.iceland.boot-confirm", "guard");
        const char *storePath = NULL;
        const char *mode = "confirm";
        unsigned graceSeconds = 25;
        bool allowHeadless = false;

        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--status") == 0) mode = "status";
            else if (strcmp(argv[i], "--confirm") == 0) mode = "confirm";
            else if (strcmp(argv[i], "--arm-turnip") == 0) mode = "arm-turnip";
            else if (strcmp(argv[i], "--arm-native") == 0) mode = "arm-native";
            else if (strcmp(argv[i], "--request-recovery") == 0) mode = "recovery";
            else if (strcmp(argv[i], "--allow-headless") == 0) allowHeadless = true;
            else if (strcmp(argv[i], "--store") == 0 && i + 1 < argc) storePath = argv[++i];
            else if (strcmp(argv[i], "--grace") == 0 && i + 1 < argc) graceSeconds = (unsigned)strtoul(argv[++i], NULL, 10);
            else {
                fprintf(stderr, "usage: iceland-boot-confirm [--confirm|--status|--arm-turnip|--arm-native|--request-recovery] [--store PATH] [--grace SEC] [--allow-headless]\n");
                return 2;
            }
        }

        if (!storePath) {
            storePath = (access(DEFAULT_DEV_STORE, R_OK | W_OK) == 0) ? DEFAULT_DEV_STORE : DEFAULT_FILE_STORE;
        }

        const bool writeMode = (strcmp(mode, "status") != 0);
        struct StoreCtx ctx = { -1, false };
        if (!openStore(storePath, writeMode, &ctx)) {
            os_log_error(log, "cannot open boot guard store %{public}s: %{errno}d", storePath, errno);
            fprintf(stderr, "iceland-boot-confirm: cannot open %s (%s)\n", storePath, strerror(errno));
            return 1;
        }
        const struct iceland_bg_io io = { storeRead, writeMode ? storeWrite : NULL, &ctx };

        int rc = 0;
        if (strcmp(mode, "status") == 0) {
            printStatus(&io, storePath);
        } else if (strcmp(mode, "arm-turnip") == 0) {
            rc = iceland_bg_arm_gpu(&io, ICELAND_BG_GPU_TURNIP) == 0 ? 0 : 1;
            printStatus(&io, storePath);
        } else if (strcmp(mode, "arm-native") == 0) {
            rc = iceland_bg_arm_gpu(&io, ICELAND_BG_GPU_NATIVE) == 0 ? 0 : 1;
            printStatus(&io, storePath);
        } else if (strcmp(mode, "recovery") == 0) {
            rc = iceland_bg_request_recovery(&io) == 0 ? 0 : 1;
            printStatus(&io, storePath);
        } else {
            while (uptimeSeconds() < graceSeconds) {
                sleep(1);
            }
            bool hasAccel = false;
            iceland_bg_u8 liveGpu = ICELAND_BG_GPU_NATIVE;
            for (unsigned wait = 0; wait < 45; ++wait) {
                liveGpu = detectActiveGpuBackend(&hasAccel);
                if (allowHeadless || (hasAccel && graphicalSessionReady())) break;
                sleep(1);
            }
            if (!allowHeadless && !(hasAccel && graphicalSessionReady())) {
                os_log_error(log, "boot not confirmed: accel=%d gui=%d (leaving failure counter armed)",
                             hasAccel ? 1 : 0, graphicalSessionReady() ? 1 : 0);
                close(ctx.fd);
                return 3;
            }
            rc = iceland_bg_confirm_macos(&io, liveGpu) == 0 ? 0 : 1;
            os_log(log, "boot confirmed on %{public}s (gpu=%{public}s, rc=%d)",
                   storePath, liveGpu == ICELAND_BG_GPU_TURNIP ? "turnip" : "native", rc);
        }

        close(ctx.fd);
        return rc;
    }
}
