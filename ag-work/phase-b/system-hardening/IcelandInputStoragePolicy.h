// SPDX-License-Identifier: BSD-2-Clause-Patent
// Phase B2 — Input, Storage (UFS), and Display Mode-Change Hardening Policy Kit (OPD2513)
// Ports 6 production fixes from onepluspad-2pro-macos v1.2.0:
//   1. cd0f0109 — Independent per-button 32 ms debounce (screenshot chord no longer resets first key)
//   2. f505b9c7 — Keyboard key-release no longer boosts clocks (except modifier-up for Cmd-Tab)
//   3. 703cf3ef — UFS storage boost raises Prime cluster ONLY once Prime submits a command
//   4. f2091122 — Single-reset UFS recovery barrier (prevents sleep-deferred + wake double reset)
//   5. 346c7e3f — Display swap timeline holds post-mode-change frame until shown (no black-bar tear)
//   6. 2dda2577 — Truthful panel refresh rate reporting (reverts asked mode on wake refusal)
//
// Strictly freestanding, zero heap allocations.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

namespace iceland::hardening {

// ============================================================================
// 1. Independent Per-Button Debounce (commit cd0f0109)
// ============================================================================
inline constexpr uint8_t  kKeyPower      = 1u << 0;
inline constexpr uint8_t  kKeyVolUp      = 1u << 1;
inline constexpr uint8_t  kKeyVolDown    = 1u << 2;
inline constexpr uint8_t  kKeysAll       = kKeyPower | kKeyVolUp | kKeyVolDown;
inline constexpr uint64_t kDebounceMs    = 32u;

struct PerKeyDebounce {
    uint8_t  candidate = 0u;
    uint8_t  stable    = 0u;
    uint8_t  armed     = 0u;   // bit set only once a key has debounced UP (ignores stuck-at-boot key)
    bool     primed    = false;
    uint64_t since[3]{};       // independent timestamp per physical key

    constexpr uint8_t update(bool valid, uint8_t keys, uint64_t ms) {
        if (!valid) return static_cast<uint8_t>(stable & armed);
        keys &= kKeysAll;
        for (unsigned i = 0; i < 3u; ++i) {
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            if (!primed || (((keys ^ candidate) & bit) != 0u) || ms < since[i]) {
                since[i] = ms;
            } else if (ms - since[i] >= kDebounceMs) {
                stable = static_cast<uint8_t>((stable & ~bit) | (keys & bit));
                if ((keys & bit) == 0u) armed |= bit;
            }
        }
        candidate = keys;
        primed    = true;
        return static_cast<uint8_t>(stable & armed);
    }

    constexpr bool busy() const { return candidate != 0u || stable != 0u || armed != kKeysAll; }
};

// ============================================================================
// 2. Keyboard Key-Release Boost Filter (commit f505b9c7)
// ============================================================================
// Standard HID keyboard report: reportId = 5, byte 1 = modifiers, bytes 2..7 = keycodes.
// Boosts CPU/GPU/Display only when any key/modifier is down, OR when releasing a modifier
// (so Cmd-Tab app switching stays snappy on Cmd-up without double-boosting every keystroke).
constexpr bool shouldBoostKeyboardReport(const uint8_t *report, size_t length, uint8_t prevModifiers) {
    if (!report || length <= 1u) return false;
    for (size_t i = 1u; i < length; ++i) {
        if (report[i] != 0u) return true;
    }
    return report[0] == 5u && prevModifiers != 0u;
}

// ============================================================================
// 3. Prime-Only UFS Storage Boost on Submit (commit 703cf3ef)
// ============================================================================
inline constexpr uint32_t kStorageBoostPerfKhz  = 2400000u;
inline constexpr uint32_t kStorageBoostPrimeKhz = 2438400u;

struct StorageClusterBoost {
    bool     storageBusy  = false;  // Perf cluster (domain 0) holds boot CPU taking UFS IRQ
    bool     storagePrime = false;  // Prime cluster (domain 1) actually submitted a command
    uint32_t perfRaises   = 0u;
    uint32_t primeRaises  = 0u;

    constexpr void setStorageHold(bool busy, bool governorActive) {
        if (!busy) {
            storagePrime = false;
        }
        storageBusy = busy;
        if (busy && governorActive) {
            ++perfRaises;
        }
    }

    constexpr void onSubmitFromCluster(uint8_t clusterDomain, bool governorActive) {
        if (clusterDomain == 0u || !storageBusy || storagePrime) return;
        storagePrime = true;
        if (governorActive) {
            ++primeRaises;
        }
    }

    constexpr uint32_t floorKhz(uint8_t clusterDomain) const {
        if (!storageBusy) return 0u;
        if (clusterDomain == 0u) return kStorageBoostPerfKhz;
        return storagePrime ? kStorageBoostPrimeKhz : 0u;
    }
};

// ============================================================================
// 4. Single-Reset UFS Recovery Barrier (commit f2091122)
// ============================================================================
// Guarantees at most ONE controller reset per recovery episode, even when a
// sleep-deferred recovery thread-call races with the wake recovery handler.
struct UfsRecoveryGate {
    bool     down       = false;
    bool     recovering = false;
    bool     resetDue   = false;
    bool     sleeping   = false;
    uint32_t recoveries = 0u;

    constexpr bool startRecovery() {
        if (down || recovering) return false;
        recovering = true;
        resetDue   = true;
        ++recoveries;
        return true;
    }

    // Must be called under host controller lock.
    // Returns true ONCE per recovery (caller owns reset + finishRecovery);
    // returns false for any racing caller (which simply observes !down after lock).
    constexpr bool takeResetLocked() {
        if (sleeping || !resetDue) return false;
        resetDue = false;
        return true;
    }

    constexpr void finishRecovery(bool ok) {
        recovering = false;
        resetDue   = false;
        if (!ok) down = true;
    }
};

// ============================================================================
// 5. Display Mode-Change Frame Integrity Timeline (commit 346c7e3f)
// ============================================================================
inline constexpr uint32_t kSwapWaitBufferReleased = 0u;
inline constexpr uint32_t kSwapWaitCompleted      = 1u;
inline constexpr uint32_t kSwapWaitAllCompleted   = 2u;

struct ModeChangeSwapTimeline {
    uint32_t submittedSwapID = 0u;
    uint32_t finishedSwapID  = 0u;
    uint32_t shownSwapID     = 0u;
    uint32_t forgottenSwapID = 0u;
    bool     hasSubmitted    = false;
    bool     hasFinished     = false;
    bool     forgotten       = false;  // client ran swap_wait(0, AllCompleted) before mode change

    static constexpr bool seqAfter(uint32_t a, uint32_t b) {
        return static_cast<int32_t>(a - b) > 0;
    }

    constexpr void noteSubmit(uint32_t swapID) {
        submittedSwapID = swapID;
        hasSubmitted    = true;
    }

    constexpr void noteWaitForAll(uint32_t swapID, uint32_t waitMode) {
        if (swapID != 0u || waitMode != kSwapWaitAllCompleted) return;
        forgotten       = true;
        forgottenSwapID = hasSubmitted ? submittedSwapID : 0u;
    }

    // True while WindowServer has forgotten buffer ownership: submit must wait until shown.
    constexpr bool holdsSubmitUntilShown(uint32_t swapID, bool hasMainFrame) const {
        return forgotten && swapID != 0u && hasMainFrame;
    }

    constexpr void noteFinished(uint32_t swapID, bool shown) {
        if (shown) {
            shownSwapID = swapID;
            if (forgotten && (forgottenSwapID == 0u || seqAfter(swapID, forgottenSwapID))) {
                forgotten = false;
            }
        }
        if (!hasFinished || seqAfter(swapID, finishedSwapID)) {
            finishedSwapID = swapID;
            hasFinished    = true;
        }
    }

    // Mode 0 (buffer released) MUST keep the currently displayed swap held until another frame replaces it!
    constexpr bool isBufferReleased(uint32_t swapID) const {
        if (swapID == 0u || !hasFinished) return false;
        if (seqAfter(swapID, finishedSwapID)) return false;
        return swapID != shownSwapID;
    }
};

// ============================================================================
// 6. Truthful Panel Refresh Rate State (commit 2dda2577)
// ============================================================================
struct TruthfulPanelMode {
    uint32_t activeMode = 0u;  // Mode currently running on panel
    uint32_t askedMode  = 0u;  // Mode panel runs in or will apply on wake
    bool     panelPaused = false;

    template <typename ApplyFn>
    constexpr bool requestMode(uint32_t targetMode, ApplyFn &&applyFn) {
        askedMode = targetMode;
        if (panelPaused) return true;  // deferred until wake
        return applyAsked(applyFn);
    }

    // Called immediately on request (when awake) or on panel wake (before WindowServer queries mode).
    // If hardware refuses targetMode, askedMode reverts to activeMode so macOS never sees a lie.
    template <typename ApplyFn>
    constexpr bool applyAsked(ApplyFn &&applyFn) {
        if (askedMode == activeMode) return true;
        if (applyFn(activeMode, askedMode)) {
            activeMode = askedMode;
            return true;
        }
        askedMode = activeMode;
        return false;
    }

    constexpr uint32_t modeReportedToMacOS() const { return askedMode; }
};

}  // namespace iceland::hardening
