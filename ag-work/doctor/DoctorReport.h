// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure scoring & exit-code policy for iceland-doctor (OPD2513 12-subsystem acceptance runner).
#ifndef ICELAND_DOCTOR_REPORT_H
#define ICELAND_DOCTOR_REPORT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ICELAND_DOC_P0 = 0, // Core boot / desktop blocker
    ICELAND_DOC_P1 = 1, // Daily-driver usability
    ICELAND_DOC_P2 = 2, // Commercial tablet polish
} iceland_doc_prio_t;

typedef enum {
    ICELAND_DOC_PASS = 0,
    ICELAND_DOC_WARN = 1,
    ICELAND_DOC_FAIL = 2,
} iceland_doc_state_t;

typedef struct {
    const char *id;
    iceland_doc_prio_t prio;
    iceland_doc_state_t state;
    char detail[128];
} iceland_doc_item_t;

typedef struct {
    uint32_t total;
    uint32_t pass;
    uint32_t warn;
    uint32_t fail;
    uint32_t p0_fail;
    uint32_t p1_issues;
    int      exit_code; // 0 = P0+P1 clean, 1 = P0 fail, 2 = P1 warn/fail
} iceland_doc_summary_t;

static inline iceland_doc_summary_t iceland_doc_summarize(const iceland_doc_item_t *items, size_t n) {
    iceland_doc_summary_t s = {0, 0, 0, 0, 0, 0, 0};
    s.total = (uint32_t)n;
    for (size_t i = 0; i < n; ++i) {
        if (items[i].state == ICELAND_DOC_PASS) {
            ++s.pass;
        } else if (items[i].state == ICELAND_DOC_WARN) {
            ++s.warn;
            if (items[i].prio == ICELAND_DOC_P1) ++s.p1_issues;
            if (items[i].prio == ICELAND_DOC_P0) ++s.p1_issues;
        } else {
            ++s.fail;
            if (items[i].prio == ICELAND_DOC_P0) ++s.p0_fail;
            else if (items[i].prio == ICELAND_DOC_P1) ++s.p1_issues;
        }
    }
    if (s.p0_fail > 0u) s.exit_code = 1;
    else if (s.p1_issues > 0u) s.exit_code = 2;
    else s.exit_code = 0;
    return s;
}

static inline const char *iceland_doc_state_str(iceland_doc_state_t st) {
    switch (st) {
    case ICELAND_DOC_PASS: return "PASS";
    case ICELAND_DOC_WARN: return "WARN";
    default:               return "FAIL";
    }
}

static inline const char *iceland_doc_prio_str(iceland_doc_prio_t p) {
    switch (p) {
    case ICELAND_DOC_P0: return "P0";
    case ICELAND_DOC_P1: return "P1";
    default:             return "P2";
    }
}

#ifdef __cplusplus
}
#endif

#endif // ICELAND_DOCTOR_REPORT_H
