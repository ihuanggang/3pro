// SPDX-License-Identifier: BSD-2-Clause-Patent
// Phase B2 — Wi-Fi, Bluetooth, and Keystore Hardening Policy Kit (OPD2513 / WCN7860 / AppleKeyStore)
// Ports 5 production fixes from onepluspad-2pro-macos v1.2.0:
//   1. 3b176168 — Wi-Fi per-thread scan iterator & bounded list-replacement deferral (prevents -3902)
//   2. 84dc5c51 — Timed-out firmware name scan no longer counted as a valid empty scan
//   3. cbb71e97 — Whole named beacon of open AP clears stale WPA2/WPA3 security elements
//   4. 9eb8d9f9 — Bluetooth LE Set Random Address commits only on HCI Command Complete status==0
//   5. a040eef8 — Passwordless local account unlocks device keybag + salt-cached empty-password fast-reject
//
// Strictly freestanding, zero heap allocations.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

namespace iceland::netsec {

// ============================================================================
// 1. Wi-Fi Per-Thread Scan List Iterator (commit 3b176168)
// ============================================================================
struct PerThreadScanRegistry {
    static constexpr size_t kMaxReaders = 8u;

    struct Reader {
        uint64_t tid           = 0u;
        uint32_t cursor        = 0u;
        uint32_t recordsServed = 0u;
        uint64_t lastTick      = 0u;
        bool     inProgress    = false;
    };

    Reader   readers[kMaxReaders]{};
    uint32_t listCount       = 0u;
    uint32_t listGeneration  = 0u;
    bool     pendingList     = false;

    constexpr Reader *findOrAlloc(uint64_t tid, uint64_t nowTick) {
        Reader *freeSlot = nullptr;
        Reader *oldest   = &readers[0];
        for (size_t i = 0; i < kMaxReaders; ++i) {
            if (readers[i].tid == tid && tid != 0u) return &readers[i];
            if (!freeSlot && readers[i].tid == 0u) freeSlot = &readers[i];
            if (readers[i].lastTick < oldest->lastTick) oldest = &readers[i];
        }
        Reader *slot = freeSlot ? freeSlot : oldest;
        *slot = Reader{tid, 0u, 0u, nowTick, false};
        return slot;
    }

    // Returns true if any reader is mid-list and younger than maxHoldTicks (1 association tick).
    constexpr bool listHeldByActiveReader(uint64_t nowTick, uint64_t maxHoldTicks) const {
        for (size_t i = 0; i < kMaxReaders; ++i) {
            if (readers[i].tid != 0u && readers[i].inProgress &&
                nowTick >= readers[i].lastTick &&
                (nowTick - readers[i].lastTick) < maxHoldTicks) {
                return true;
            }
        }
        return false;
    }

    // Returns index to serve, or UINT32_MAX at end-of-results (resetting this thread's cursor).
    constexpr uint32_t nextForThread(uint64_t tid, uint64_t nowTick, uint32_t *outRecordsServed) {
        Reader *r = findOrAlloc(tid, nowTick);
        r->lastTick = nowTick;
        if (r->cursor >= listCount) {
            if (outRecordsServed) *outRecordsServed = r->recordsServed;
            r->cursor        = 0u;
            r->recordsServed = 0u;
            r->inProgress    = false;
            return UINT32_MAX;
        }
        const uint32_t idx = r->cursor++;
        ++r->recordsServed;
        r->inProgress = (r->cursor < listCount);
        if (outRecordsServed) *outRecordsServed = r->recordsServed;
        return idx;
    }

    // Attempts to replace the published scan list; defers if a thread is mid-read within maxHoldTicks.
    constexpr bool publishNewList(uint32_t newCount, uint64_t nowTick, uint64_t maxHoldTicks) {
        if (listHeldByActiveReader(nowTick, maxHoldTicks)) {
            pendingList = true;
            return false;
        }
        listCount   = newCount;
        ++listGeneration;
        pendingList = false;
        for (size_t i = 0; i < kMaxReaders; ++i) {
            readers[i].cursor        = 0u;
            readers[i].recordsServed = 0u;
            readers[i].inProgress    = false;
        }
        return true;
    }
};

// ============================================================================
// 2. Wi-Fi Timed-Out Name Scan Accounting (commit 84dc5c51)
// ============================================================================
enum class WmiScanEvType : uint32_t {
    Started   = 1u << 0,
    Completed = 1u << 1,
    Dequeued  = 1u << 2,
    StartFail = 1u << 3,
};

enum class WmiScanReason : uint32_t {
    Completed = 0u,
    Cancelled = 1u,
    Preempted = 2u,
    TimedOut  = 3u,
};

struct NameScanState {
    uint32_t ran     = 0u;
    uint32_t refused = 0u;
    bool     done    = false;

    constexpr void onEvent(WmiScanEvType evType, WmiScanReason reason) {
        if (evType == WmiScanEvType::StartFail) {
            ++refused;
            done = true;
        } else if (evType == WmiScanEvType::Completed) {
            if (reason == WmiScanReason::Completed) {
                ++ran;
            }
            done = true;
        } else if (evType == WmiScanEvType::Dequeued) {
            done = true;
        }
    }
};

// ============================================================================
// 3. Wi-Fi Open AP Clears Stale Security IE (commit cbb71e97)
// ============================================================================
struct BssSecurityState {
    bool     hasRsn        = false;
    bool     hasWpa1       = false;
    uint32_t akmMask       = 0u;
    uint32_t pairwiseMask  = 0u;
    uint8_t  rsnLen        = 0u;
    uint8_t  rsnxeLen      = 0u;
    uint16_t capability    = 0u;
};

struct BeaconMergeInput {
    bool             bothSameNamedSsid = false;
    bool             isProbeResponse   = false;
    bool             frameComplete     = false;  // IE parser ended exactly at frame length
    BssSecurityState parsed{};
};

// A whole, non-probe beacon carrying the same non-hidden SSID declares ALL security of that BSS:
// if the AP changed from WPA2/3 to Open, stale security fields MUST be cleared.
// Probe responses, hidden beacons, and truncated frames remain additive-only.
constexpr void mergeScanBeaconSecurity(BssSecurityState &existing, const BeaconMergeInput &in) {
    existing.capability = in.parsed.capability;
    const bool allSaid = in.bothSameNamedSsid && !in.isProbeResponse && in.frameComplete;
    if (allSaid || in.parsed.hasRsn || in.parsed.hasWpa1) {
        existing.hasRsn       = in.parsed.hasRsn;
        existing.hasWpa1      = in.parsed.hasWpa1;
        existing.akmMask      = in.parsed.akmMask;
        existing.pairwiseMask = in.parsed.pairwiseMask;
    }
    if (allSaid || in.parsed.rsnLen != 0u) {
        existing.rsnLen   = in.parsed.rsnLen;
        existing.rsnxeLen = in.parsed.rsnxeLen;
    }
}

// ============================================================================
// 4. Bluetooth LE Random Address Commit-on-Ack (commit 9eb8d9f9)
// ============================================================================
struct BtRandomAddrTracker {
    bool     randomAddressSet     = false;
    uint32_t randomAddressPending = 0u;

    constexpr void onHciReset() {
        randomAddressSet     = false;
        randomAddressPending = 0u;
    }

    constexpr void onTxSetRandomAddress() {
        ++randomAddressPending;
    }

    constexpr void onRxSetRandomAddressStatus(uint8_t hciStatus) {
        if (randomAddressPending == 0u) return;  // stray completion from before HCI Reset
        --randomAddressPending;
        if (hciStatus == 0x00u) {
            randomAddressSet = true;
        }
    }

    // True once accepted OR while an unanswered LE Set Random Address is pipelined ahead of LE Scan.
    constexpr bool hasRandomAddress() const {
        return randomAddressSet || randomAddressPending != 0u;
    }
};

// ============================================================================
// 5. Passwordless Device Keybag Unlock + Salt Fast-Reject (commit a040eef8)
// ============================================================================
struct DeviceKeybagUnlockPolicy {
    static constexpr size_t kSaltBytes = 32u;

    bool     locked              = true;
    bool     beenUnlocked        = false;
    bool     hasCachedNonempty   = false;
    uint8_t  nonemptySalt[kSaltBytes]{};
    uint32_t pbkdf2Calls         = 0u;
    uint32_t firstUnlockNotices  = 0u;
    uint32_t stateChangeNotices  = 0u;

    static constexpr bool saltEquals(const uint8_t a[kSaltBytes], const uint8_t b[kSaltBytes]) {
        for (size_t i = 0; i < kSaltBytes; ++i) {
            if (a[i] != b[i]) return false;
        }
        return true;
    }

    constexpr void lockImmediate() {
        if (!locked) {
            locked = true;
            ++stateChangeNotices;
        }
    }

    // passwordMatchesFn(password, len, salt) -> bool (represents PBKDF2-HMAC-SHA512 check).
    // - Empty password (len == 0) is rejected with 0 PBKDF2 calls if hashSalt matches nonemptySalt.
    // - Otherwise empty password IS checked against shadow hash, allowing passwordless accounts
    //   to unlock on boot & wake and fire first_unlock (unblocking passd, chronod, Music, Siri).
    // - When within grace period (!locked), empty password succeeds without opening a locked user bag.
    template <typename MatchFn>
    constexpr bool unlock(
        const uint8_t *password,
        size_t len,
        bool recordFound,
        const uint8_t hashSalt[kSaltBytes],
        MatchFn &&passwordMatchesFn,
        bool *outOpenedUserBag)
    {
        if (outOpenedUserBag) *outOpenedUserBag = false;

        bool matched = false;
        if (recordFound) {
            const bool saltKnownNonempty = hasCachedNonempty && saltEquals(nonemptySalt, hashSalt);
            if (!(len == 0u && saltKnownNonempty)) {
                ++pbkdf2Calls;
                matched = passwordMatchesFn(password, len, hashSalt);
                if (matched && len > 0u) {
                    for (size_t i = 0; i < kSaltBytes; ++i) nonemptySalt[i] = hashSalt[i];
                    hasCachedNonempty = true;
                }
            }
        }

        if (len > 0u && !matched) {
            return false;  // wrong non-empty password always refused
        }

        if (matched) {
            const bool first = !beenUnlocked;
            const bool wasLocked = locked;
            locked       = false;
            beenUnlocked = true;
            if (outOpenedUserBag) *outOpenedUserBag = true;
            if (wasLocked) ++stateChangeNotices;
            if (first) ++firstUnlockNotices;
            return true;
        }

        // Empty password that did NOT match shadow hash succeeds only while still within grace period (!locked).
        return !locked;
    }
};

}  // namespace iceland::netsec
