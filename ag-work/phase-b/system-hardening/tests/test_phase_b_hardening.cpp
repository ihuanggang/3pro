// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan verification for all 16 Phase B2 system hardening fixes
// (Sleep x5, Input/UFS/Display x6, Wi-Fi/BT/Keystore x5).
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../IcelandSleepHardening.h"
#include "../IcelandInputStoragePolicy.h"
#include "../IcelandNetKeystorePolicy.h"

// ----------------------------------------------------------------------------
// 1. Deep-Sleep Hardening Tests (0ce6e8e9, 22037e08, 294ca6c0, b6ccceb6, 664600c3)
// ----------------------------------------------------------------------------
static void testSleepHardening() {
    using namespace iceland::sleep;

    // 1a. 0ce6e8e9: Empty USB-C port DRP toggling must NEVER wake
    const uint8_t emptyPortSeq[] = {0x41u, 0x01u, 0x60u, 0x20u, 0x21u, 0x40u, 0x61u, 0x00u};
    TypecPowerState usb = TypecPowerState::decode(emptyPortSeq[0]);
    assert(!usb.powerIn && !usb.powerOut);
    for (unsigned i = 0; i < 16u; ++i) {
        assert(!usb.updateAndShouldWake(emptyPortSeq[i % 8u]));
    }
    // Plugging charger (0x29 = ATTACHED|DEBOUNCED|VBUS) wakes once
    assert(usb.updateAndShouldWake(0x29u));
    assert(usb.powerIn && !usb.powerOut);
    assert(!usb.updateAndShouldWake(0x29u));  // steady charger does not re-wake
    // Supplied dock (0x69 = ATTACHED|DEBOUNCED|VBUS|SOURCE): unplugging wakes
    TypecPowerState dock = TypecPowerState::decode(0x69u);
    assert(!dock.powerIn && dock.powerOut);
    assert(dock.updateAndShouldWake(0x00u));
    assert(!dock.powerOut);

    // 1b. 22037e08: Cover battery report (1 edge + 13 ms line release) must NOT wake; key repeat (55 ms) MUST wake
    CoverKeyWakeFilter kbd{};
    kbd.arm(true);
    assert(!kbd.onUartEdge(true, 1000u));   // battery report frame edge
    assert(!kbd.onUartEdge(true, 1013u));   // 13 ms line release -> NOT a key
    assert(!kbd.onUartEdge(true, 2000u));   // next battery report 1 s later -> resets window, no wake
    assert(!kbd.onUartEdge(true, 2013u));   // release -> no wake
    assert(!kbd.onUartEdge(true, 5000u));   // real key frame #1
    assert(kbd.onUartEdge(true, 5055u));    // real key frame #2 (+55 ms in [34..110]) -> WAKE!
    // Closed cover never wakes even on 55 ms repeat
    kbd.arm(true);
    assert(!kbd.onUartEdge(false, 6000u));
    assert(!kbd.onUartEdge(false, 6055u));
    // Key immediately following battery report still wakes via its second frame
    kbd.arm(true);
    assert(!kbd.onUartEdge(true, 7000u));   // battery report
    assert(!kbd.onUartEdge(true, 7020u));   // key frame #1 (+20 ms < 34 ms)
    assert(kbd.onUartEdge(true, 7075u));    // key frame #2 (+75 ms in [34..110]) -> WAKE!

    // 1c. 294ca6c0: Back-to-back sleep within 240 s of wake must cancel stale wake timer & keep WDT fed
    SleepWatchdogController wdt{};
    wdt.hold(kWdtHolderBootGuard);
    wdt.armForSleep(true);
    assert(wdt.shouldFeedInS2idle());
    wdt.armPostWakeWindow(10000u);          // schedules timer at t = 250000 ms
    assert(wdt.wakeTimerArmed);
    // Enter second sleep at t = 200000 ms (before 240 s expires)
    wdt.armForSleep(true);
    assert(!wdt.wakeTimerArmed);            // stale wake timer MUST be cancelled!
    wdt.onWakeTimerTick(300000u);           // late tick is a no-op
    assert((wdt.holdersMask & kWdtHolderSleep) != 0u);
    assert(wdt.shouldFeedInS2idle());
    // Even if sleepWdt=0, BootGuard holder still requires s2idle feeds!
    wdt.release(kWdtHolderSleep);
    wdt.armForSleep(false);
    assert(wdt.shouldFeedInS2idle());

    // 1d. b6ccceb6: IPCC doorbell drained & EOI'd in takePending; only armed SPMI stays open
    const PendingIrqDecision ipcc = evaluatePendingIrq(kIntidIpcc, kIntidPdcSpmi, true, 513u, true, 514u, true, true);
    assert(ipcc.acknowledge && ipcc.drainIpcc && ipcc.sendEoi && !ipcc.wakesSystem);
    const PendingIrqDecision spmiArmed = evaluatePendingIrq(kIntidPdcSpmi, kIntidPdcSpmi, true, 513u, true, 514u, true, true);
    assert(spmiArmed.acknowledge && !spmiArmed.sendEoi && spmiArmed.wakesSystem);
    const PendingIrqDecision spmiDisarmed = evaluatePendingIrq(kIntidPdcSpmi, kIntidPdcSpmi, false, 513u, true, 514u, true, true);
    assert(!spmiDisarmed.acknowledge && spmiDisarmed.wakesSystem);
    PowerKeyReleaseWait pkWait{};
    pkWait.begin(1000u, 3000u);
    for (int wfi = 0; wfi < 500; ++wfi) {   // 500 rapid WFI exits in 100 ms still keep waiting!
        assert(pkWait.shouldKeepWaiting(1100u, true));
    }
    assert(!pkWait.shouldKeepWaiting(1100u, false));  // released -> stop immediately
    assert(!pkWait.shouldKeepWaiting(4000u, true));   // timeout reached -> stop

    // 1e. 664600c3: Unconditional 3-stage display power-down & strict reverse rollback on failure
    int downCount = 0, upCount = 0;
    const DisplaySleepOutcome okOut = runUnconditionalDisplaySleep(
        [&](DisplayColdStage) { ++downCount; return true; },
        [&](DisplayColdStage) { ++upCount; });
    assert(okOut.sleepAllowed && okOut.stageReached == DisplayColdStage::MdssOff && downCount == 4 && upCount == 0);
    assert(gpuCanDropRailsInPreSleep(okOut.sleepAllowed, 0u));
    assert(!gpuCanDropRailsInPreSleep(okOut.sleepAllowed, 1200000u));  // display still needs DRAM

    DisplayColdStage unwindLog[4]{};
    unsigned unwindIdx = 0u;
    const DisplaySleepOutcome failOut = runUnconditionalDisplaySleep(
        [](DisplayColdStage s) { return s != DisplayColdStage::LinkOff; },
        [&](DisplayColdStage s) { unwindLog[unwindIdx++] = s; });
    assert(!failOut.sleepAllowed && failOut.rolledBack && failOut.unwindSteps == 2u);
    assert(unwindLog[0] == DisplayColdStage::PanelOff && unwindLog[1] == DisplayColdStage::HostsOff);
    assert(!gpuCanDropRailsInPreSleep(failOut.sleepAllowed, 0u));
}

// ----------------------------------------------------------------------------
// 2. Input, UFS & Display Mode-Change Tests (cd0f0109, f505b9c7, 703cf3ef, f2091122, 346c7e3f, 2dda2577)
// ----------------------------------------------------------------------------
static void testInputStorageDisplayHardening() {
    using namespace iceland::hardening;

    // 2a. cd0f0109: Per-button debounce — releasing Power mid-chord must NOT reset VolUp's timer!
    PerKeyDebounce db{};
    assert(db.update(true, 0u, 100u) == 0u);
    assert(db.update(true, 0u, 132u) == 0u);  // all 3 keys armed
    assert(!db.busy());
    // Press Power at t=1000, press VolUp at t=1020, release Power at t=1040 -> VolUp MUST settle at t=1052!
    assert(db.update(true, kKeyPower, 1000u) == 0u);
    assert(db.update(true, kKeyPower | kKeyVolUp, 1020u) == 0u);
    assert(db.update(true, kKeyPower | kKeyVolUp, 1032u) == kKeyPower);  // Power settled at 1032
    assert(db.update(true, kKeyVolUp, 1040u) == kKeyPower);              // Power changing, VolUp untouched!
    assert(db.update(true, kKeyVolUp, 1052u) == (kKeyPower | kKeyVolUp)); // VolUp settled at 1020+32=1052!
    assert(db.update(true, kKeyVolUp, 1072u) == kKeyVolUp);               // Power released at 1040+32=1072!

    // 2b. f505b9c7: Key release does not boost except modifier-up (Cmd-Tab)
    const uint8_t keyDown[8]   = {5u, 0x00u, 0x04u, 0, 0, 0, 0, 0};
    const uint8_t keyUp[8]     = {5u, 0x00u, 0x00u, 0, 0, 0, 0, 0};
    const uint8_t mediaUp[4]   = {2u, 0x00u, 0x00u, 0x00u};
    assert(shouldBoostKeyboardReport(keyDown, sizeof keyDown, 0x00u));
    assert(!shouldBoostKeyboardReport(keyUp, sizeof keyUp, 0x00u));    // normal key-up -> NO boost
    assert(shouldBoostKeyboardReport(keyUp, sizeof keyUp, 0x08u));     // Cmd-up (prevModifiers=0x08) -> BOOST!
    assert(!shouldBoostKeyboardReport(mediaUp, sizeof mediaUp, 0x08u)); // non-keyboard reportId=2 -> NO boost

    // 2c. 703cf3ef: Storage boost raises Perf only until Prime submits; resets cleanly on release
    StorageClusterBoost sb{};
    sb.setStorageHold(true, true);
    assert(sb.floorKhz(0u) == kStorageBoostPerfKhz && sb.floorKhz(1u) == 0u);
    assert(sb.perfRaises == 1u && sb.primeRaises == 0u);
    sb.onSubmitFromCluster(0u, true);  // Perf submit does not touch Prime
    assert(sb.floorKhz(1u) == 0u && sb.primeRaises == 0u);
    sb.onSubmitFromCluster(1u, true);  // First Prime submit boosts Prime once
    assert(sb.floorKhz(1u) == kStorageBoostPrimeKhz && sb.primeRaises == 1u);
    sb.onSubmitFromCluster(1u, true);  // Second Prime submit is idempotent
    assert(sb.primeRaises == 1u);
    sb.setStorageHold(false, true);
    assert(sb.floorKhz(0u) == 0u && sb.floorKhz(1u) == 0u);
    sb.setStorageHold(true, true);     // Prime flag does not carry over to next hold
    assert(sb.floorKhz(0u) == kStorageBoostPerfKhz && sb.floorKhz(1u) == 0u);

    // 2d. f2091122: Single reset per UFS recovery episode
    UfsRecoveryGate ufs{};
    assert(!ufs.takeResetLocked());
    assert(ufs.startRecovery());
    assert(!ufs.startRecovery());      // duplicate join returns false
    ufs.sleeping = true;
    assert(!ufs.takeResetLocked());    // deferred while sleeping!
    ufs.sleeping = false;
    assert(ufs.takeResetLocked());     // wake handler wins the single reset
    assert(!ufs.takeResetLocked());    // racing thread-call does NOT issue second reset!
    ufs.finishRecovery(true);
    assert(!ufs.recovering && !ufs.down);

    // 2e. 346c7e3f: Mode-change swap timeline prevents overwriting displayed frame
    ModeChangeSwapTimeline tl{};
    tl.noteSubmit(10u);
    tl.noteFinished(10u, true);
    assert(!tl.isBufferReleased(10u));  // swap 10 is currently on screen -> NOT released!
    tl.noteWaitForAll(0u, kSwapWaitAllCompleted);
    assert(tl.forgotten);
    tl.noteSubmit(11u);
    assert(tl.holdsSubmitUntilShown(11u, true));   // MUST hold submit until swap 11 is shown
    assert(!tl.holdsSubmitUntilShown(11u, false)); // cursor-only swap without main frame is not held
    tl.noteFinished(11u, true);
    assert(!tl.forgotten);
    assert(tl.isBufferReleased(10u));   // swap 10 replaced by 11 -> now released!
    assert(!tl.isBufferReleased(11u));  // swap 11 on screen -> held!

    // 2f. 2dda2577: Truthful panel refresh rate reverts askedMode when wake-time change fails
    TruthfulPanelMode pm{};
    pm.activeMode = 1u;  // 120 Hz
    pm.askedMode  = 1u;
    pm.panelPaused = true;
    assert(pm.requestMode(2u, [](uint32_t, uint32_t) { return true; }));  // ask 144 Hz while asleep
    assert(pm.modeReportedToMacOS() == 2u);
    pm.panelPaused = false;
    assert(!pm.applyAsked([](uint32_t, uint32_t) { return false; }));     // panel refuses 144 Hz on wake
    assert(pm.modeReportedToMacOS() == 1u);                               // macOS truthfully told 120 Hz!
    assert(pm.requestMode(2u, [](uint32_t, uint32_t) { return true; }));  // retry succeeds
    assert(pm.modeReportedToMacOS() == 2u && pm.activeMode == 2u);
}

// ----------------------------------------------------------------------------
// 3. Wi-Fi, Bluetooth & Keystore Tests (3b176168, 84dc5c51, cbb71e97, 9eb8d9f9, a040eef8)
// ----------------------------------------------------------------------------
static void testNetAndKeystoreHardening() {
    using namespace iceland::netsec;

    // 3a. 3b176168: Concurrent threads read scan list independently; replacement deferred while mid-list
    PerThreadScanRegistry scan{};
    assert(scan.publishNewList(3u, 100u, 500u));
    uint32_t servedA = 0u, servedB = 0u;
    assert(scan.nextForThread(1001u, 100u, &servedA) == 0u);  // Thread A reads item 0 (still inProgress)
    assert(scan.nextForThread(2002u, 110u, &servedB) == 0u);  // Thread B independently starts at item 0!
    assert(!scan.publishNewList(5u, 200u, 500u));             // Deferred because readers active (<500 ticks)
    assert(scan.pendingList && scan.listCount == 3u);
    assert(scan.nextForThread(1001u, 210u, &servedA) == 1u);
    assert(scan.nextForThread(1001u, 220u, &servedA) == 2u);
    assert(scan.nextForThread(1001u, 230u, &servedA) == UINT32_MAX && servedA == 3u);  // Thread A complete!
    // Thread B abandoned mid-list: once maxHoldTicks (500) elapses, list replacement succeeds!
    assert(scan.publishNewList(5u, 700u, 500u));
    assert(!scan.pendingList && scan.listCount == 5u);

    // 3b. 84dc5c51: Firmware-timed-out name scan NOT counted as ran
    NameScanState ns{};
    ns.onEvent(WmiScanEvType::Completed, WmiScanReason::TimedOut);
    assert(ns.done && ns.ran == 0u && ns.refused == 0u);
    ns.done = false;
    ns.onEvent(WmiScanEvType::Completed, WmiScanReason::Completed);
    assert(ns.done && ns.ran == 1u);

    // 3c. cbb71e97: Whole named beacon clears stale WPA2 security; probe/truncated/hidden do not
    BssSecurityState ap{true, false, 0x04u, 0x10u, 22u, 3u, 0x0011u};
    const BssSecurityState openSec{false, false, 0u, 0u, 0u, 0u, 0x0001u};
    mergeScanBeaconSecurity(ap, BeaconMergeInput{true, true, true, openSec});   // probe response -> keep WPA2
    assert(ap.hasRsn && ap.rsnLen == 22u);
    mergeScanBeaconSecurity(ap, BeaconMergeInput{true, false, false, openSec}); // truncated beacon -> keep WPA2
    assert(ap.hasRsn && ap.rsnLen == 22u);
    mergeScanBeaconSecurity(ap, BeaconMergeInput{false, false, true, openSec}); // hidden SSID -> keep WPA2
    assert(ap.hasRsn && ap.rsnLen == 22u);
    mergeScanBeaconSecurity(ap, BeaconMergeInput{true, false, true, openSec});  // whole named beacon -> CLEAR!
    assert(!ap.hasRsn && !ap.hasWpa1 && ap.akmMask == 0u && ap.rsnLen == 0u && ap.rsnxeLen == 0u);

    // 3d. 9eb8d9f9: BT random address commits only on status==0x00
    BtRandomAddrTracker bt{};
    assert(!bt.hasRandomAddress());
    bt.onTxSetRandomAddress();
    assert(bt.hasRandomAddress());             // pipelined while pending
    bt.onRxSetRandomAddressStatus(0x12u);      // controller refused!
    assert(!bt.hasRandomAddress());            // must NOT assume random address exists
    bt.onTxSetRandomAddress();
    bt.onRxSetRandomAddressStatus(0x00u);      // controller accepted!
    assert(bt.hasRandomAddress());
    bt.onTxSetRandomAddress();
    bt.onRxSetRandomAddressStatus(0x0cu);      // later change refused -> prior accepted stays valid!
    assert(bt.hasRandomAddress());
    bt.onHciReset();
    assert(!bt.hasRandomAddress());
    bt.onRxSetRandomAddressStatus(0x00u);      // stray post-reset completion ignored!
    assert(!bt.hasRandomAddress());

    // 3e. a040eef8: Passwordless account unlocks device keybag & fires first_unlock; salt caches nonempty reject
    DeviceKeybagUnlockPolicy ks{};
    uint8_t saltPass[32]{};
    uint8_t saltEmpty[32]{};
    for (size_t i = 0; i < 32u; ++i) {
        saltPass[i]  = static_cast<uint8_t>(0x10u + i);
        saltEmpty[i] = static_cast<uint8_t>(0x60u + i);
    }
    auto matchFn = [&](const uint8_t *pw, size_t len, const uint8_t salt[32]) -> bool {
        if (memcmp(salt, saltEmpty, 32u) == 0) return len == 0u;
        return len == 6u && memcmp(pw, "secret", 6u) == 0;
    };

    bool openedBag = false;
    // Passwordless account at boot: empty password matches shadow hash & fires first_unlock!
    assert(ks.unlock(reinterpret_cast<const uint8_t *>(""), 0u, true, saltEmpty, matchFn, &openedBag));
    assert(openedBag && !ks.locked && ks.firstUnlockNotices == 1u && ks.pbkdf2Calls == 1u);

    // Account sets password "secret" (new saltPass): lock -> empty fails -> "secret" caches saltPass
    ks.lockImmediate();
    assert(ks.locked);
    assert(!ks.unlock(nullptr, 0u, true, saltPass, matchFn, &openedBag));
    assert(ks.locked && !openedBag);
    assert(ks.unlock(reinterpret_cast<const uint8_t *>("secret"), 6u, true, saltPass, matchFn, &openedBag));
    assert(!ks.locked && openedBag && ks.firstUnlockNotices == 1u);  // first_unlock fires only once

    // Lock again -> loginwindow wakes and probes empty password -> 0 PBKDF2 calls via salt cache!
    ks.lockImmediate();
    const uint32_t pbBefore = ks.pbkdf2Calls;
    assert(!ks.unlock(nullptr, 0u, true, saltPass, matchFn, &openedBag));
    assert(ks.pbkdf2Calls == pbBefore);  // FAST-REJECT with ZERO PBKDF2!

    // Admin clears password (new saltEmpty) -> salt mismatch -> evaluates PBKDF2 & unlocks immediately!
    assert(ks.unlock(nullptr, 0u, true, saltEmpty, matchFn, &openedBag));
    assert(!ks.locked && openedBag && ks.pbkdf2Calls == pbBefore + 1u);
}

int main() {
    testSleepHardening();
    testInputStorageDisplayHardening();
    testNetAndKeystoreHardening();
    printf("PASS test_phase_b_hardening (16/16 v1.2.0 Sleep/Input/UFS/Display/Wi-Fi/BT/Keystore invariants verified)\n");
    return 0;
}
