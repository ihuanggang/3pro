// SPDX-License-Identifier: BSD-2-Clause-Patent
// Phase C — SM8850P Gunyah 1.0 Hypervisor & Resource Manager (RM) Wire ABI for OPD2513
// Grounded in:
//   - OPD2513 live.dts lines 44166-44186 (/hypervisor/qcom,resource-manager-rpc):
//       qcom,vmid = <0x03>, qcom,free-irq-start = <0x3c0>,
//       interrupts = <0 0x3c0 1  0 0x3c1 1> (SPI 960/961 -> GIC INTID 992/993),
//       tx/rx-message-size = <0xf0> (240 B), tx/rx-queue-depth = <8>, full-duplex
//   - linux-sm8750 drivers/virt/gunyah/{rsc_mgr,rsc_mgr_rpc}.c & onepluspad-2pro-macos a54d7fa5
//
// Strictly freestanding, zero heap allocations.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

namespace iceland::gunyah {

// OPD2513 SM8850P Gunyah firmware constants (verified from inputs/live.dts L44166-44186)
inline constexpr uint16_t kOpd2513HostVmid        = 0x0003u;
inline constexpr uint32_t kOpd2513FreeIrqStartSpi = 0x3c0u;   // SPI 960
inline constexpr uint32_t kOpd2513RmTxSpi         = 0x3c0u;   // SPI 960 -> INTID 992
inline constexpr uint32_t kOpd2513RmRxSpi         = 0x3c1u;   // SPI 961 -> INTID 993
inline constexpr uint32_t kOpd2513RmTxIntid       = kOpd2513RmTxSpi + 32u;
inline constexpr uint32_t kOpd2513RmRxIntid       = kOpd2513RmRxSpi + 32u;
inline constexpr uint32_t kOpd2513QueueDepth      = 8u;
inline constexpr size_t   kGunyahRmChosenBytes    = 40u;      // 16 B reg + 24 B interrupts

// UserClient service & memory contract
inline constexpr const char *kGunyahServiceName   = "IcelandGunyah";
inline constexpr const char *kHypervisorEntitlement = "com.apple.security.hypervisor";
inline constexpr uint64_t kVmRamChunkBytes        = 2ull << 20;   // 2 MiB stage-2 block granularity
inline constexpr uint64_t kVmMinRunBytes          = 64ull << 10;  // 64 KiB smallest contiguous run
inline constexpr uint64_t kVmPageBytes            = 4096ull;      // OPD2513 macOS 27.3 4 KiB page
inline constexpr uint32_t kVmRamLabel             = 0x52414du;    // "RAM"

// SMCCC fast 64-bit vendor hypervisor calls
enum Call : uint64_t {
    kHypIdentify = 0xc6008000ull,
    kBellSend    = 0xc6008012ull,
    kMsgqSend    = 0xc600801bull,
    kMsgqRecv    = 0xc600801cull,
    kVcpuRun     = 0xc6008065ull,
};

inline constexpr uint64_t kOk             = 0ull;
inline constexpr uint64_t kRetry          = ~1ull;
inline constexpr uint64_t kMsgqEmpty      = 60ull;
inline constexpr uint64_t kMsgqPush       = 1ull;
inline constexpr uint64_t kApiVersionMask = 0x3fffull;
inline constexpr uint64_t kApiVersion     = 1ull;

enum VcpuState : uint64_t {
    kReady                  = 0ull,
    kExpectsWakeup          = 1ull,
    kPoweredOff             = 2ull,
    kBlocked                = 3ull,
    kMmioRead               = 4ull,
    kMmioWrite              = 5ull,
    kExpectsWakeupOrTimeout = 8ull,
    kSystemReset            = 0x100ull,
};

enum Message : uint32_t {
    kMemLend           = 0x51000012u,
    kMemShare          = 0x51000013u,
    kMemReclaim        = 0x51000015u,
    kMemAppend         = 0x51000018u,
    kVmAllocVmid       = 0x56000001u,
    kVmDeallocVmid     = 0x56000002u,
    kVmStart           = 0x56000004u,
    kVmStop            = 0x56000005u,
    kVmReset           = 0x56000006u,
    kVmConfigImage     = 0x56000009u,
    kVmInit            = 0x5600000bu,
    kVmGetHypResources = 0x56000020u,
    kVmGetVmid         = 0x56000024u,
    kNotifyVmExited    = 0x56100001u,
    kNotifyVmStatus    = 0x56100008u,
};

enum VmStatus : uint8_t {
    kNoState    = 0u,
    kVmReady    = 2u,
    kRunning    = 3u,
    kLoad       = 5u,
    kInitFailed = 8u,
    kExited     = 9u,
    kReset      = 11u,
    kResetFailed = 12u,
};

enum ExitType : uint16_t {
    kExitPlatformOff   = 1u,
    kExitPlatformReset = 2u,
    kExitSystemReset2  = 3u,
};

enum ResourceType : uint8_t {
    kBellTx = 0u,
    kVcpu   = 4u,
};

inline constexpr uint32_t kAclX          = 1u;
inline constexpr uint32_t kAclW          = 2u;
inline constexpr uint32_t kAclR          = 4u;
inline constexpr uint32_t kMaxMemEntries = 512u;
inline constexpr uint32_t kNoMemHandle   = ~0u;

struct __attribute__((packed)) RpcHeader {
    uint8_t  api;
    uint8_t  type;
    uint16_t seq;
    uint32_t message;
};

inline constexpr uint8_t  kRpcApi            = 0x21u;  // version 1, two 32-bit header words
inline constexpr uint8_t  kTypeContinuation  = 0u;
inline constexpr uint8_t  kTypeRequest       = 1u;
inline constexpr uint8_t  kTypeReply         = 2u;
inline constexpr uint8_t  kTypeNotification  = 3u;
inline constexpr size_t   kMessageBytes      = 240u;   // matches OPD2513 qcom,tx/rx-message-size = <0xf0>
inline constexpr size_t   kPayloadBytes      = kMessageBytes - sizeof(RpcHeader);
inline constexpr unsigned kMaxFragments      = 62u;
inline constexpr size_t   kMaxRequest        = kMaxFragments * kPayloadBytes;
inline constexpr size_t   kMaxReceived       = 64u * kPayloadBytes;

struct __attribute__((packed)) MemEntry {
    uint64_t base;
    uint64_t bytes;
};

struct __attribute__((packed)) HypResource {
    uint8_t  type;
    uint8_t  reserved;
    uint16_t partnerVmid;
    uint32_t handle;
    uint32_t label;
    uint64_t cap;
    uint32_t virqHandle;
    uint32_t virq;
    uint64_t base;
    uint64_t size;
};

struct __attribute__((packed)) ConfigImage {
    uint16_t vmid;
    uint16_t auth;
    uint32_t handle;
    uint64_t imageOffset;
    uint64_t imageBytes;
    uint64_t dtbOffset;
    uint64_t dtbBytes;
};

struct __attribute__((packed)) StopRequest {
    uint16_t vmid;
    uint8_t  flags;
    uint8_t  reserved;
    uint32_t reason;
};

inline constexpr uint8_t  kStopForce       = 1u;
inline constexpr uint32_t kStopReasonForce = 3u;

static_assert(sizeof(RpcHeader) == 8u, "Gunyah RPC header must be 8 bytes");
static_assert(sizeof(MemEntry) == 16u, "Gunyah MemEntry must be 16 bytes");
static_assert(sizeof(HypResource) == 44u, "Gunyah HypResource must be 44 bytes");
static_assert(sizeof(ConfigImage) == 40u, "Gunyah ConfigImage must be 40 bytes");
static_assert(24u + 4u + kMaxMemEntries * sizeof(MemEntry) <= kMaxRequest, "512 MemEntries must fit kMaxRequest");

struct Words {
    uint8_t *at;
    size_t   bytes;
    void u32(uint32_t v) { put(&v, sizeof v); }
    void put(const void *p, size_t n) {
        __builtin_memcpy(at + bytes, p, n);
        bytes += n;
    }
};

// Encodes MEM_LEND (host == nullptr) or MEM_SHARE (host != nullptr) parcel request.
inline size_t encodeMemory(
    uint8_t *out,
    uint32_t label,
    uint16_t guest,
    uint32_t guestRights,
    const uint16_t *host,
    const MemEntry *entries,
    uint32_t count,
    bool more)
{
    Words w{out, 0u};
    w.u32(more ? (2u << 16) : 0u);  // normal memory type + optional APPEND flag
    w.u32(label);
    w.u32(host ? 2u : 1u);
    w.u32(uint32_t(guest) | (guestRights << 16));
    if (host) w.u32(uint32_t(*host) | ((kAclR | kAclW | kAclX) << 16));
    w.u32(count);
    w.put(entries, count * sizeof *entries);
    w.u32(0u);  // zero memory attributes
    return w.bytes;
}

inline size_t encodeAppend(uint8_t *out, uint32_t handle, const MemEntry *entries, uint32_t count, bool last) {
    Words w{out, 0u};
    w.u32(handle);
    w.u32(last ? 1u : 0u);
    w.u32(count);
    w.put(entries, count * sizeof *entries);
    return w.bytes;
}

struct Fragmenter {
    const uint8_t *payload;
    size_t         left;
    RpcHeader      header;

    Fragmenter(uint32_t message, uint16_t seq, const void *request, size_t bytes)
        : payload(static_cast<const uint8_t *>(request)),
          left(bytes),
          header{kRpcApi,
                 uint8_t(kTypeRequest | ((bytes ? (bytes - 1u) / kPayloadBytes : 0u) << 2)),
                 seq,
                 message} {}

    size_t next(uint8_t *out, bool *last) {
        const size_t n = left < kPayloadBytes ? left : kPayloadBytes;
        __builtin_memcpy(out, &header, sizeof header);
        if (n) __builtin_memcpy(out + sizeof header, payload, n);
        payload += n;
        left -= n;
        *last = (left == 0u);
        header.type &= uint8_t(~3u);  // subsequent chunks are continuations
        return sizeof header + n;
    }
};

struct Assembler {
    uint8_t   payload[kMaxReceived]{};
    size_t    bytes    = 0u;
    RpcHeader first{};
    unsigned  expected = 0u;
    unsigned  received = 0u;
    bool      open     = false;
    bool      dropped  = false;
    RpcHeader lost{};

    enum class Event : uint8_t { none, complete, malformed };

    Event feed(const uint8_t *msg, size_t n) {
        RpcHeader h{};
        dropped = false;
        if (!msg || n < sizeof h || n > kMessageBytes) return Event::malformed;
        __builtin_memcpy(&h, msg, sizeof h);
        if (h.api != kRpcApi) return Event::malformed;
        const unsigned type = h.type & 3u;
        const unsigned fragments = h.type >> 2;
        if (type == kTypeContinuation) {
            if (!open) return Event::malformed;
            if (h.message != first.message || fragments != expected) {
                drop();
                return Event::malformed;
            }
            ++received;
        } else {
            if (open) drop();
            first    = h;
            expected = fragments;
            received = 0u;
            bytes    = 0u;
            open     = true;
        }
        const size_t chunk = n - sizeof h;
        if (chunk > sizeof payload - bytes) {
            drop();
            return Event::malformed;
        }
        if (chunk) __builtin_memcpy(payload + bytes, msg + sizeof h, chunk);
        bytes += chunk;
        if (received != expected) return Event::none;
        open = false;
        return Event::complete;
    }

    void drop() {
        open    = false;
        dropped = true;
        lost    = first;
    }

    bool droppedReplyTo(uint32_t message, uint16_t seq) const {
        return dropped && (lost.type & 3u) == kTypeReply && lost.message == message && lost.seq == seq;
    }

    unsigned type() const { return first.type & 3u; }
};

// Decodes the 40-byte /chosen/gunyah-resource-manager blob:
//   [0..7]   TX capability ID (64-bit big-endian from FDT reg)
//   [8..15]  RX capability ID (64-bit big-endian from FDT reg)
//   [16..27] TX interrupt <type(0=SPI) spi_num flags> (3x 32-bit BE)
//   [28..39] RX interrupt <type(0=SPI) spi_num flags> (3x 32-bit BE)
struct Queues {
    uint64_t tx      = 0u;
    uint64_t rx      = 0u;
    uint32_t txIntid = 0u;
    uint32_t rxIntid = 0u;

    static constexpr uint64_t big(const uint8_t *p, unsigned n) {
        uint64_t v = 0u;
        while (n--) v = (v << 8) | *p++;
        return v;
    }

    constexpr bool decode(const uint8_t *p, size_t n) {
        if (!p || n != kGunyahRmChosenBytes) return false;
        if (big(p + 16u, 4u) != 0u || big(p + 28u, 4u) != 0u) return false;  // both must be GIC SPIs
        const uint64_t txSpi = big(p + 20u, 4u);
        const uint64_t rxSpi = big(p + 32u, 4u);
        if (txSpi > 987u || rxSpi > 987u) return false;                      // GIC SPI INTID <= 1019
        tx      = big(p, 8u);
        rx      = big(p + 8u, 8u);
        txIntid = uint32_t(txSpi) + 32u;
        rxIntid = uint32_t(rxSpi) + 32u;
        return tx != 0u && rx != 0u && tx != rx && txIntid != rxIntid;
    }
};

struct IcelandGunyahEvent {
    uint64_t event;
    uint64_t address;
    uint64_t width;
    uint64_t value;
};

}  // namespace iceland::gunyah
