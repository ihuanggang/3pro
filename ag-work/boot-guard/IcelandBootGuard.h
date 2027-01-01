/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * OPD2513 Dual-Slot Power-Loss-Atomic Boot Failback Guard.
 *
 * Adapted and extended from onepluspad-2pro-macos boot/guard/boot_guard.h for
 * OnePlus Pad 3 Pro (OPD2513 / SM8850P) with dual graphics-stack automatic fallback:
 *   - Two alternating 4 KiB slots (offsets 0 and 4096) written with FUA.
 *   - 64-byte little-endian record protected by magic ("IBGD"), version, monotonic
 *     sequence number, and IEEE 802.3 CRC-32 over bytes 0..59.
 *   - Four consecutive unconfirmed boot counters:
 *       * uefi_launcher : >= 2 -> fallback to Android
 *       * macos_native  : >= 2 -> fallback to Independent Recovery / Android
 *       * macos_turnip  : >= 2 -> auto-demote TurnipMetal back to NativeAdrenoMetal
 *       * recovery_ram  : >= 2 -> fallback to Android
 *   - Freestanding C11 / C++17 (no libc/OS headers) so UEFI, XNU, Linux recovery,
 *     macOS userland LaunchDaemon, and host tests share byte-identical logic.
 */
#ifndef ICELAND_BOOT_GUARD_H
#define ICELAND_BOOT_GUARD_H

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __UINT8_TYPE__
typedef __UINT8_TYPE__  iceland_bg_u8;
typedef __UINT32_TYPE__ iceland_bg_u32;
typedef __INT32_TYPE__  iceland_bg_s32;
#else
typedef unsigned char iceland_bg_u8;
typedef unsigned int  iceland_bg_u32;
typedef int           iceland_bg_s32;
#endif

#define ICELAND_BG_SLOT_BYTES       4096u
#define ICELAND_BG_SLOTS            2u
#define ICELAND_BG_RECORD_BYTES     64u
#define ICELAND_BG_RECORD_BODY      60u
#define ICELAND_BG_MAGIC            0x44474249u /* "IBGD" */
#define ICELAND_BG_VERSION          1u
#define ICELAND_BG_MAX_ATTEMPTS     2u
#define ICELAND_BG_CAP              255u

enum iceland_bg_gpu_backend {
    ICELAND_BG_GPU_NATIVE = 0u,
    ICELAND_BG_GPU_TURNIP = 1u,
};

enum iceland_bg_slot_id {
    ICELAND_BG_SLOT_UNKNOWN = 0u,
    ICELAND_BG_SLOT_A       = 1u,
    ICELAND_BG_SLOT_B       = 2u,
};

enum iceland_bg_flags {
    ICELAND_BG_FLAG_FORCE_ANDROID  = 1u << 0,
    ICELAND_BG_FLAG_FORCE_RECOVERY = 1u << 1,
    ICELAND_BG_FLAG_TURNIP_TRIPPED = 1u << 2,
    /* Single-OS / non-Android-fallback mode: launcher/recovery exhaustion stops at verified independent recovery. */
    ICELAND_BG_FLAG_SINGLE_OS_ONLY = 1u << 3,
};

enum iceland_bg_decision {
    ICELAND_BOOT_MACOS_NATIVE          = 0,
    ICELAND_BOOT_MACOS_TURNIP          = 1,
    ICELAND_BOOT_MACOS_NATIVE_FALLBACK = 2, /* TurnipMetal tripped -> safe NativeAdrenoMetal */
    ICELAND_BOOT_FALLBACK_RECOVERY     = 3, /* Native macOS tripped -> independent recovery */
    ICELAND_BOOT_FALLBACK_ANDROID      = 4, /* Launcher/Recovery tripped or forced Android */
};

struct iceland_boot_guard {
    iceland_bg_u8 uefi_launcher;
    iceland_bg_u8 macos_native;
    iceland_bg_u8 macos_turnip;
    iceland_bg_u8 recovery_ram;
    iceland_bg_u8 requested_gpu;
    iceland_bg_u8 active_slot;
    iceland_bg_u8 last_confirmed_gpu;
    iceland_bg_u8 flags;
};

struct iceland_bg_io {
    int (*read)(void *ctx, unsigned slot, iceland_bg_u8 record[ICELAND_BG_RECORD_BYTES]);
    int (*write)(void *ctx, unsigned slot, const iceland_bg_u8 record[ICELAND_BG_RECORD_BYTES]);
    void *ctx;
};

struct iceland_bg_state {
    struct iceland_boot_guard g;
    iceland_bg_u32            sequence;
    int                       slot; /* -1 when neither slot is valid */
};

static inline void iceland_bg_zero(struct iceland_boot_guard *g) {
    g->uefi_launcher = 0u;
    g->macos_native = 0u;
    g->macos_turnip = 0u;
    g->recovery_ram = 0u;
    g->requested_gpu = ICELAND_BG_GPU_NATIVE;
    g->active_slot = ICELAND_BG_SLOT_UNKNOWN;
    g->last_confirmed_gpu = ICELAND_BG_GPU_NATIVE;
    g->flags = 0u;
}

static inline iceland_bg_u8 iceland_bg_inc(iceland_bg_u8 v) {
    return v < ICELAND_BG_CAP ? (iceland_bg_u8)(v + 1u) : (iceland_bg_u8)ICELAND_BG_CAP;
}

static inline iceland_bg_u32 iceland_bg_crc32(const iceland_bg_u8 *data, unsigned length) {
    iceland_bg_u32 crc = ~0u;
    unsigned i, bit;
    for (i = 0u; i < length; ++i) {
        crc ^= data[i];
        for (bit = 0u; bit < 8u; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static inline void iceland_bg_put32(iceland_bg_u8 *p, iceland_bg_u32 v) {
    p[0] = (iceland_bg_u8)v;
    p[1] = (iceland_bg_u8)(v >> 8);
    p[2] = (iceland_bg_u8)(v >> 16);
    p[3] = (iceland_bg_u8)(v >> 24);
}

static inline iceland_bg_u32 iceland_bg_get32(const iceland_bg_u8 *p) {
    return (iceland_bg_u32)p[0] | ((iceland_bg_u32)p[1] << 8) |
           ((iceland_bg_u32)p[2] << 16) | ((iceland_bg_u32)p[3] << 24);
}

static inline void iceland_bg_encode(
    const struct iceland_boot_guard *g,
    iceland_bg_u32 sequence,
    iceland_bg_u8 record[ICELAND_BG_RECORD_BYTES])
{
    unsigned i;
    for (i = 0u; i < ICELAND_BG_RECORD_BYTES; ++i) record[i] = 0u;
    iceland_bg_put32(record, ICELAND_BG_MAGIC);
    iceland_bg_put32(record + 4u, ICELAND_BG_VERSION);
    iceland_bg_put32(record + 8u, sequence);
    record[12] = g->uefi_launcher;
    record[13] = g->macos_native;
    record[14] = g->macos_turnip;
    record[15] = g->recovery_ram;
    record[16] = g->requested_gpu;
    record[17] = g->active_slot;
    record[18] = g->last_confirmed_gpu;
    record[19] = g->flags;
    iceland_bg_put32(record + ICELAND_BG_RECORD_BODY, iceland_bg_crc32(record, ICELAND_BG_RECORD_BODY));
}

static inline int iceland_bg_decode(
    const iceland_bg_u8 record[ICELAND_BG_RECORD_BYTES],
    struct iceland_boot_guard *g,
    iceland_bg_u32 *sequence)
{
    if (iceland_bg_get32(record) != ICELAND_BG_MAGIC ||
        iceland_bg_get32(record + 4u) != ICELAND_BG_VERSION ||
        iceland_bg_get32(record + ICELAND_BG_RECORD_BODY) != iceland_bg_crc32(record, ICELAND_BG_RECORD_BODY))
        return 0;
    if (record[16] > ICELAND_BG_GPU_TURNIP || record[17] > ICELAND_BG_SLOT_B || record[18] > ICELAND_BG_GPU_TURNIP)
        return 0;
    *sequence = iceland_bg_get32(record + 8u);
    g->uefi_launcher = record[12];
    g->macos_native = record[13];
    g->macos_turnip = record[14];
    g->recovery_ram = record[15];
    g->requested_gpu = record[16];
    g->active_slot = record[17];
    g->last_confirmed_gpu = record[18];
    g->flags = record[19];
    return 1;
}

static inline int iceland_bg_equal(const struct iceland_boot_guard *a, const struct iceland_boot_guard *b) {
    return a->uefi_launcher == b->uefi_launcher &&
           a->macos_native == b->macos_native &&
           a->macos_turnip == b->macos_turnip &&
           a->recovery_ram == b->recovery_ram &&
           a->requested_gpu == b->requested_gpu &&
           a->active_slot == b->active_slot &&
           a->last_confirmed_gpu == b->last_confirmed_gpu &&
           a->flags == b->flags;
}

static inline void iceland_bg_load(const struct iceland_bg_io *io, struct iceland_bg_state *st) {
    iceland_bg_u8 record[ICELAND_BG_RECORD_BYTES];
    struct iceland_boot_guard g;
    iceland_bg_u32 sequence = 0u;
    unsigned slot;

    iceland_bg_zero(&st->g);
    st->sequence = 0u;
    st->slot = -1;
    for (slot = 0u; io && io->read && slot < ICELAND_BG_SLOTS; ++slot) {
        if (io->read(io->ctx, slot, record) != 0 || !iceland_bg_decode(record, &g, &sequence))
            continue;
        if (st->slot < 0 || (iceland_bg_s32)(sequence - st->sequence) > 0) {
            st->g = g;
            st->sequence = sequence;
            st->slot = (int)slot;
        }
    }
}

static inline int iceland_bg_store(
    const struct iceland_bg_io *io,
    struct iceland_bg_state *st,
    const struct iceland_boot_guard *g)
{
    iceland_bg_u8 record[ICELAND_BG_RECORD_BYTES];
    unsigned slot = st->slot == 0 ? 1u : 0u;
    if (!io || !io->write) return -1;
    if (st->slot >= 0 && iceland_bg_equal(&st->g, g)) return 0;
    iceland_bg_encode(g, st->sequence + 1u, record);
    if (io->write(io->ctx, slot, record) != 0) return -1;
    st->g = *g;
    st->sequence += 1u;
    st->slot = (int)slot;
    return 0;
}

/* Pure boot target decision with multi-tier automatic failback. */
static inline enum iceland_bg_decision iceland_bg_decide(const struct iceland_boot_guard *g) {
    if (!g) return ICELAND_BOOT_FALLBACK_RECOVERY;
    const int single_os = (g->flags & ICELAND_BG_FLAG_SINGLE_OS_ONLY) != 0;
    const enum iceland_bg_decision hard_stop =
        single_os ? ICELAND_BOOT_FALLBACK_RECOVERY : ICELAND_BOOT_FALLBACK_ANDROID;
    if ((g->flags & ICELAND_BG_FLAG_FORCE_ANDROID) && !single_os) return ICELAND_BOOT_FALLBACK_ANDROID;
    if (g->uefi_launcher >= ICELAND_BG_MAX_ATTEMPTS) return hard_stop;
    if (g->recovery_ram >= ICELAND_BG_MAX_ATTEMPTS) return hard_stop;
    if (g->flags & ICELAND_BG_FLAG_FORCE_RECOVERY) return ICELAND_BOOT_FALLBACK_RECOVERY;
    if (g->macos_native >= ICELAND_BG_MAX_ATTEMPTS) return ICELAND_BOOT_FALLBACK_RECOVERY;
    if (g->requested_gpu == ICELAND_BG_GPU_TURNIP) {
        if (g->macos_turnip >= ICELAND_BG_MAX_ATTEMPTS || (g->flags & ICELAND_BG_FLAG_TURNIP_TRIPPED))
            return ICELAND_BOOT_MACOS_NATIVE_FALLBACK;
        return ICELAND_BOOT_MACOS_TURNIP;
    }
    return ICELAND_BOOT_MACOS_NATIVE;
}

/* Called by UEFI launcher before starting the chosen target; persists incremented counter atomically. */
static inline enum iceland_bg_decision iceland_bg_begin_boot(const struct iceland_bg_io *io) {
    struct iceland_bg_state st;
    struct iceland_boot_guard g;
    enum iceland_bg_decision d;

    iceland_bg_load(io, &st);
    g = st.g;
    d = iceland_bg_decide(&g);
    switch (d) {
        case ICELAND_BOOT_MACOS_TURNIP:
            g.uefi_launcher = 0u;
            g.macos_turnip = iceland_bg_inc(g.macos_turnip);
            break;
        case ICELAND_BOOT_MACOS_NATIVE_FALLBACK:
            g.uefi_launcher = 0u;
            g.flags = (iceland_bg_u8)(g.flags | ICELAND_BG_FLAG_TURNIP_TRIPPED);
            g.macos_native = iceland_bg_inc(g.macos_native);
            break;
        case ICELAND_BOOT_MACOS_NATIVE:
            g.uefi_launcher = 0u;
            g.macos_native = iceland_bg_inc(g.macos_native);
            break;
        case ICELAND_BOOT_FALLBACK_RECOVERY:
            g.uefi_launcher = 0u;
            g.flags = (iceland_bg_u8)(g.flags & ~ICELAND_BG_FLAG_FORCE_RECOVERY);
            g.recovery_ram = iceland_bg_inc(g.recovery_ram);
            break;
        case ICELAND_BOOT_FALLBACK_ANDROID:
        default:
            g.uefi_launcher = 0u;
            g.flags = (iceland_bg_u8)(g.flags & ~ICELAND_BG_FLAG_FORCE_ANDROID);
            break;
    }
    (void)iceland_bg_store(io, &st, &g);
    return d;
}

/* Called by macOS LaunchDaemon once graphical desktop / uptime grace is healthy. */
static inline int iceland_bg_confirm_macos(const struct iceland_bg_io *io, iceland_bg_u8 active_gpu) {
    struct iceland_bg_state st;
    struct iceland_boot_guard g;
    iceland_bg_load(io, &st);
    g = st.g;
    g.uefi_launcher = 0u;
    g.macos_native = 0u;
    g.macos_turnip = 0u;
    g.recovery_ram = 0u;
    g.last_confirmed_gpu = (active_gpu == ICELAND_BG_GPU_TURNIP) ? ICELAND_BG_GPU_TURNIP : ICELAND_BG_GPU_NATIVE;
    g.flags = (iceland_bg_u8)(g.flags & ~(ICELAND_BG_FLAG_FORCE_ANDROID | ICELAND_BG_FLAG_FORCE_RECOVERY));
    if (active_gpu == ICELAND_BG_GPU_TURNIP) {
        g.flags = (iceland_bg_u8)(g.flags & ~ICELAND_BG_FLAG_TURNIP_TRIPPED);
    }
    return iceland_bg_store(io, &st, &g);
}

/* Arms TurnipMetal (or NativeAdrenoMetal) cleanly while resetting Turnip's failure trip flag. */
static inline int iceland_bg_arm_gpu(const struct iceland_bg_io *io, iceland_bg_u8 gpu) {
    struct iceland_bg_state st;
    struct iceland_boot_guard g;
    iceland_bg_load(io, &st);
    g = st.g;
    g.requested_gpu = (gpu == ICELAND_BG_GPU_TURNIP) ? ICELAND_BG_GPU_TURNIP : ICELAND_BG_GPU_NATIVE;
    g.macos_turnip = 0u;
    g.flags = (iceland_bg_u8)(g.flags & ~ICELAND_BG_FLAG_TURNIP_TRIPPED);
    return iceland_bg_store(io, &st, &g);
}

static inline int iceland_bg_request_recovery(const struct iceland_bg_io *io) {
    struct iceland_bg_state st;
    struct iceland_boot_guard g;
    iceland_bg_load(io, &st);
    g = st.g;
    g.recovery_ram = 0u;
    g.flags = (iceland_bg_u8)(g.flags | ICELAND_BG_FLAG_FORCE_RECOVERY);
    return iceland_bg_store(io, &st, &g);
}

static inline const char *iceland_bg_decision_name(enum iceland_bg_decision d) {
    switch (d) {
        case ICELAND_BOOT_MACOS_NATIVE: return "macos-native";
        case ICELAND_BOOT_MACOS_TURNIP: return "macos-turnip";
        case ICELAND_BOOT_MACOS_NATIVE_FALLBACK: return "macos-native-fallback";
        case ICELAND_BOOT_FALLBACK_RECOVERY: return "fallback-recovery";
        case ICELAND_BOOT_FALLBACK_ANDROID: return "fallback-android";
        default: return "unknown";
    }
}

#ifdef __cplusplus
}
#endif

#endif /* ICELAND_BOOT_GUARD_H */
