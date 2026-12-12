/* C-ABI smoke test: links the C++ solver shared library purely through the
 * extern "C" interface declared in solver/solver.h (included as C). */
#include <stdio.h>
#include <stdlib.h>
#include "solver.h"

int main(void) {
    double K = 100.0;
    double thresholds[4] = {0.4, 0.6, 0.7, 0.4};
    double targets[2] = {1.1, 0.5};
    int levels[3] = {1024, 512, 256};
    const char* err = NULL;

    BladderFullResult* h = bladder_simulate(
        K, thresholds, 4, 0.01, targets, 2, levels, 3, 256, &err);
    if (!h) {
        printf("NULL handle, err=%s\n", err ? err : "(none)");
        return 1;
    }
    if (bladder_error(h)[0] != '\0') {
        printf("solver error: %s\n", bladder_error(h));
        bladder_free_result(h);
        return 1;
    }

    int ne = bladder_event_count(h);
    printf("events=%d\n", ne);
    for (int e = 0; e < ne; ++e) {
        printf("  round %d straps:", e + 1);
        for (int i = 0; i < bladder_event_strap_count(h, e); ++i)
            printf(" %d", bladder_event_strap(h, e, i));
        printf(" V=%.6f p %.4f -> %.4f\n", bladder_event_V(h, e),
               bladder_event_p_before(h, e), bladder_event_p_after(h, e));
    }
    int nt = bladder_target_count(h);
    for (int i = 0; i < nt; ++i) {
        printf("  target V=%.4f p=%.4f intact:",
               bladder_target_V(h, i), bladder_target_pressure(h, i));
        for (int j = 0; j < bladder_target_intact_count(h, i); ++j)
            printf(" %d", bladder_target_intact(h, i, j));
        printf("\n");
    }
    printf("convergence rows=%d peak=%zu bytes (32 MiB = %u)\n",
           bladder_convergence_rows(h), bladder_peak_memory_bytes(h),
           32u * 1024u * 1024u);
    bladder_free_result(h);
    return 0;
}
