// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Called on the radio worker only. One accepted warm-up request per boot.
// The settings daemon owns all subsequent scans, associations and reconnects.
struct IcelandBootScan {
    uint64_t next, end;
    unsigned attempts;
    bool done;
    void start(uint64_t now) { next = now + 2000; end = now + 15000; attempts = 0; done = false; }
    bool due(uint64_t now) {
        if (now >= end) done = true;
        return !done && now >= next;
    }
    bool ready(uint64_t now, bool idle, bool stoppedOrJoined, bool busy, bool bothBands) {
        if (!due(now)) return false;
        if (stoppedOrJoined || bothBands) done = true;
        next = now + 500;
        return !done && idle && !busy;
    }
    void submitted(uint64_t now, int rc) {
        ++attempts;
        done = rc == 0 || attempts >= 3;
        next = now + 1000ULL * attempts;
    }
};
