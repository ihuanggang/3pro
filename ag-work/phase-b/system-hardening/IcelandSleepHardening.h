// SPDX-License-Identifier: BSD-2-Clause-Patent
// Phase B2 — Deep-Sleep Hardening Policy Kit for OnePlus Pad 3 Pro (OPD2513 / SM8850P)
// Ports 5 production deep-sleep reliability fixes from onepluspad-2pro-macos v1.2.0:
//   1. 0ce6e8e9 — Empty USB-C port DRP role toggling no longer wakes tablet (requires ATTACHED|DEBOUNCED|VBUS)
//   2. 22037e08 — Keyboard cover battery reports no longer wake tablet (UART repeat-edge [34..110 ms] filter)
//   3. 294ca6c0 — Back-to-back sleep within 240 s of wake still feeds Gunyah WDT (no stale cached bool)
//   4. b6ccceb6 — IPCC doorbell drained & EOI'd inside takePending + clock-bounded power-key release wait
//   5. 664600c3 — System sleep unconditionally powers display down in 3 ordered stages with full rollback
//
// Strictly freestanding, zero heap allocations, deterministic state machines.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

namespace iceland::sleep {

// ============================================================================
// 1. USB-C Power Wake Filter (commit 0ce6e8e9)
// ============================================================================
inline constexpr uint8_t kTypecAttached  = 0x01u;  // TYPE_C_MISC_STATUS: CC attached
inline constexpr uint8_t kTypecDebounced = 0x08u;  // TCCDEBOUNCE_DONE: partner stayed
inline constexpr uint8_t kTypecVbus      = 0x20u;  // VBUS present
inline constexpr uint8_t kTypecSource    = 0x40u;  // Port supplies power (host/dock)
inline constexpr uint8_t kTypecPartnerMask = kTypecAttached | kTypecDebounced | kTypecVbus;

struct TypecPowerState {
    bool powerIn  = false;  // Charger attached & delivering VBUS (e.g. 0x29)
    bool powerOut = false;  // Dock/peripheral attached & supplied by tablet (e.g. 0x69)

    static constexpr TypecPowerState decode(uint8_t typecMisc) {
        const bool powered = (typecMisc & kTypecPartnerMask) == kTypecPartnerMask;
        const bool source  = (typecMisc & kTypecSource) != 0u;
        return TypecPowerState{powered && !source, powered && source};
    }

    // Wakes only when charging begins OR a supplied dock is disconnected.
    constexpr bool updateAndShouldWake(uint8_t typecMisc) {
        const TypecPowerState next = decode(typecMisc);
        const bool wake = (!powerIn && next.powerIn) || (powerOut && !next.powerOut);
        powerIn  = next.powerIn;
        powerOut = next.powerOut;
        return wake;
    }
};

// ============================================================================
// 2. Keyboard Cover UART Key vs Battery-Report Filter (commit 22037e08)
// ============================================================================
// Cover firmware sends a key press/release twice spaced by ~55 ms, whereas a
// battery report is sent once and lets go of the UART line ~13 ms later.
inline constexpr uint64_t kCoverReleaseMs    = 13u;
inline constexpr uint64_t kCoverRepeatMs     = 55u;
inline constexpr uint64_t kCoverMinKeyGapMs  = (kCoverReleaseMs + kCoverRepeatMs) / 2u;  // 34 ms
inline constexpr uint64_t kCoverMaxKeyGapMs  = 2u * kCoverRepeatMs;                      // 110 ms

struct CoverKeyWakeFilter {
    bool     enabled       = false;
    bool     hasFirstEdge  = false;
    uint64_t firstEdgeMs   = 0u;

    constexpr void arm(bool kbdWakeEnabled) {
        enabled      = kbdWakeEnabled;
        hasFirstEdge = false;
        firstEdgeMs  = 0u;
    }

    // hallOpen: true when cover is physically open (keys touch screen when closed).
    // Returns true only on a confirmed key repeat edge [34..110 ms] while cover is open.
    constexpr bool onUartEdge(bool hallOpen, uint64_t nowMs) {
        if (!enabled || !hallOpen) return false;
        if (!hasFirstEdge || nowMs < firstEdgeMs) {
            firstEdgeMs  = nowMs;
            hasFirstEdge = true;
            return false;
        }
        const uint64_t since = nowMs - firstEdgeMs;
        if (since > kCoverMaxKeyGapMs) {
            firstEdgeMs = nowMs;
            return false;
        }
        return since >= kCoverMinKeyGapMs;
    }
};

// ============================================================================
// 3. Back-to-Back Sleep Gunyah Watchdog Controller (commit 294ca6c0)
// ============================================================================
inline constexpr uint32_t kWdtHolderBootGuard  = 1u << 0;
inline constexpr uint32_t kWdtHolderResetAfter = 1u << 1;
inline constexpr uint32_t kWdtHolderSleep      = 1u << 2;

struct SleepWatchdogController {
    uint32_t holdersMask      = 0u;
    bool     wakeTimerArmed   = false;
    uint64_t wakeTimerDueMs   = 0u;
    uint64_t wakeWindowMs     = 240000u;  // 240 s post-wake watch past IOPMrootDomain 180 s panic

    constexpr bool isWatchdogEnabled() const { return holdersMask != 0u; }

    constexpr void hold(uint32_t holderBit) { holdersMask |= holderBit; }
    constexpr void release(uint32_t holderBit) { holdersMask &= ~holderBit; }

    // Called at sleep entry: MUST cancel the previous wake's 240 s release timer BEFORE
    // taking kWdtHolderSleep, so a stale timer callback cannot drop the hold mid-suspend.
    constexpr void armForSleep(bool sleepWdtEnabled) {
        wakeTimerArmed = false;
        wakeTimerDueMs = 0u;
        if (sleepWdtEnabled) {
            hold(kWdtHolderSleep);
        }
    }

    // Queried directly from authoritative holder mask (no separate cached boolean).
    constexpr bool shouldFeedInS2idle() const { return isWatchdogEnabled(); }

    // Called upon wake: schedules release of kWdtHolderSleep after 240 s if WDT is active.
    constexpr void armPostWakeWindow(uint64_t nowMs) {
        if (!isWatchdogEnabled()) return;
        wakeTimerArmed = true;
        wakeTimerDueMs = nowMs + wakeWindowMs;
    }

    // Timer tick callback: releases ONLY kWdtHolderSleep once deadline is reached.
    constexpr void onWakeTimerTick(uint64_t nowMs) {
        if (!wakeTimerArmed) return;
        if (nowMs < wakeTimerDueMs) return;
        wakeTimerArmed = false;
        release(kWdtHolderSleep);
    }
};

// ============================================================================
// 4. IPCC Doorbell EOI & Clock-Bounded Power-Key Release Wait (commit b6ccceb6)
// ============================================================================
inline constexpr uint32_t kIntidVtimer  = 27u;
inline constexpr uint32_t kIntidIpcc    = 261u;  // SPI 229: ADSP/AOP doorbell (never wakes system)
inline constexpr uint32_t kIntidPdcSpmi = 512u;  // PMIC arbiter level line (example platform INTID)

struct PendingIrqDecision {
    bool acknowledge   = false;
    bool drainIpcc     = false;
    bool sendEoi       = false;
    bool wakesSystem   = false;
};

constexpr bool isIrqLeftOpen(uint32_t intid, uint32_t spmiIntid, bool spmiWakeArmed) {
    return intid == spmiIntid && spmiWakeArmed;
}

// Unified handler shared by BOTH s2idle_loop AND wait_power_release so a doorbell
// ringing while the power key is held is always drained + EOI'd and never wedges GIC.
constexpr PendingIrqDecision evaluatePendingIrq(
    uint32_t intid,
    uint32_t spmiIntid,
    bool spmiWakeArmed,
    uint32_t hallIntid,
    bool hallWakeArmed,
    uint32_t kbdIntid,
    bool kbdWakeArmed,
    bool ipccMapped)
{
    PendingIrqDecision d{};
    if (intid >= 1020u) return d;  // spurious 1020..1023

    const bool isIpi = (intid < 16u);
    const bool isVtimer = (intid == kIntidVtimer);
    const bool isIpcc = (intid == kIntidIpcc && ipccMapped);
    const bool isSpmi = (intid == spmiIntid && spmiWakeArmed);
    const bool isHall = (intid == hallIntid && hallWakeArmed);
    const bool isKbd  = (intid == kbdIntid  && kbdWakeArmed);

    if (!isIpi && !isVtimer && !isIpcc && !isSpmi && !isHall && !isKbd) {
        // Unclaimed peripheral SPI: leave pending in GIC for driver after wake.
        d.wakesSystem = true;
        return d;
    }

    d.acknowledge = true;
    d.drainIpcc   = isIpcc;
    d.sendEoi     = !isIrqLeftOpen(intid, spmiIntid, spmiWakeArmed);
    d.wakesSystem = isSpmi || isHall || isKbd;  // Vtimer, IPI, and IPCC never wake s2idle
    return d;
}

// Clock-bounded wait until power key is released (prevents rapid WFI exits on pending
// peripheral interrupts from cutting the release wait short).
struct PowerKeyReleaseWait {
    uint64_t deadlineMs = 0u;

    constexpr void begin(uint64_t nowMs, uint64_t maxWaitMs = 3000u) {
        deadlineMs = nowMs + maxWaitMs;
    }

    constexpr bool shouldKeepWaiting(uint64_t nowMs, bool powerKeyPressed) const {
        return powerKeyPressed && nowMs < deadlineMs;
    }
};

// ============================================================================
// 5. Unconditional Display Power-Down on System Sleep (commit 664600c3)
// ============================================================================
enum class DisplayColdStage : uint8_t {
    Running  = 0,  // DPU + DSI link + panel active
    HostsOff = 1,  // Timing engines halted
    PanelOff = 2,  // Display-off / sleep-in / reset / bias / VDDIO off
    LinkOff  = 3,  // DSI link clocks, PLL, and PHYs disabled
    MdssOff  = 4,  // VBIF halted, DPU/MDSS clocks & GDSC & DISPCC PLLs off (safe for CX/MMCX collapse)
};

struct DisplaySleepOutcome {
    DisplayColdStage stageReached = DisplayColdStage::Running;
    bool             sleepAllowed = false;
    bool             rolledBack   = false;
    uint8_t          unwindSteps  = 0u;
};

// Runs 3-stage unconditional power-down (Panel -> Link -> MDSS). On any stage failure,
// unwinds in strict reverse order so hardware is never left half-down, and vetoes sleep.
template <typename DownFn, typename UpFn>
constexpr DisplaySleepOutcome runUnconditionalDisplaySleep(DownFn &&stageDown, UpFn &&stageUp) {
    DisplaySleepOutcome out{};
    constexpr DisplayColdStage kOrder[4] = {
        DisplayColdStage::HostsOff,
        DisplayColdStage::PanelOff,
        DisplayColdStage::LinkOff,
        DisplayColdStage::MdssOff,
    };

    int completed = -1;
    for (int i = 0; i < 4; ++i) {
        if (!stageDown(kOrder[i])) {
            out.rolledBack = (completed >= 0);
            for (int r = completed; r >= 0; --r) {
                stageUp(kOrder[r]);
                ++out.unwindSteps;
            }
            out.stageReached = DisplayColdStage::Running;
            out.sleepAllowed = false;
            return out;
        }
        completed = i;
        out.stageReached = kOrder[i];
    }
    out.sleepAllowed = true;
    return out;
}

// GPU PreSleep rail gate: drops CX/MX/DDR votes ONLY when every display released its DRAM bandwidth need.
constexpr bool gpuCanDropRailsInPreSleep(bool displaySleepSucceeded, uint32_t displayDramNeedKbps) {
    return displaySleepSucceeded && displayDramNeedKbps == 0u;
}

}  // namespace iceland::sleep
