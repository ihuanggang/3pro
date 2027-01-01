// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../DoctorReport.h"

int main() {
    // 1. All P0+P1 PASS, P2 WARN -> exit 0 (commercial ready)
    iceland_doc_item_t a[4] = {
        {"smp", ICELAND_DOC_P0, ICELAND_DOC_PASS, ""},
        {"gpu", ICELAND_DOC_P0, ICELAND_DOC_PASS, ""},
        {"wifi", ICELAND_DOC_P1, ICELAND_DOC_PASS, ""},
        {"cam", ICELAND_DOC_P2, ICELAND_DOC_WARN, ""},
    };
    iceland_doc_summary_t s = iceland_doc_summarize(a, 4);
    assert(s.exit_code == 0 && s.pass == 3 && s.warn == 1 && s.fail == 0);

    // 2. P0 PASS, P1 WARN/FAIL -> exit 2 (degraded daily driver)
    a[2].state = ICELAND_DOC_FAIL;
    s = iceland_doc_summarize(a, 4);
    assert(s.exit_code == 2 && s.p0_fail == 0 && s.p1_issues == 1);

    // 3. Any P0 FAIL -> exit 1 (blocker)
    a[1].state = ICELAND_DOC_FAIL;
    s = iceland_doc_summarize(a, 4);
    assert(s.exit_code == 1 && s.p0_fail == 1);

    assert(strcmp(iceland_doc_prio_str(ICELAND_DOC_P0), "P0") == 0);
    assert(strcmp(iceland_doc_state_str(ICELAND_DOC_FAIL), "FAIL") == 0);

    printf("PASS OPD2513 Doctor Report Policy (P0 blocker / P1 degraded / P2 polish exit codes)\n");
    return 0;
}
