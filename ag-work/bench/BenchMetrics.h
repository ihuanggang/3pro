/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C11 statistical & power-telemetry math for OPD2513 commercial QA benchmark (iceland-bench). */
#ifndef ICELAND_BENCH_METRICS_H
#define ICELAND_BENCH_METRICS_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t n;
    double min_v;
    double p50;
    double p95;
    double p99;
    double max_v;
    double mean;
} IcelandDist;

static inline int64_t iceland_battery_milli_c(int64_t raw_centi_c) {
    return (int64_t)(int32_t)raw_centi_c * 10;
}

static inline int64_t iceland_power_mw(int64_t voltage_mv, int64_t current_ma) {
    return (voltage_mv * current_ma) / 1000;
}

static int iceland_bench_cmp_double(const void *a, const void *b) {
    const double da = *(const double *)a;
    const double db = *(const double *)b;
    return (da > db) - (da < db);
}

static inline void iceland_compute_dist(double *vals, size_t n, IcelandDist *out) {
    memset(out, 0, sizeof(*out));
    out->n = n;
    if (!n || !vals) return;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) sum += vals[i];
    qsort(vals, n, sizeof(double), iceland_bench_cmp_double);
    out->min_v = vals[0];
    out->max_v = vals[n - 1];
    out->mean  = sum / (double)n;
    out->p50   = vals[(size_t)((double)(n - 1) * 0.50)];
    out->p95   = vals[(size_t)((double)(n - 1) * 0.95)];
    out->p99   = vals[(size_t)((double)(n - 1) * 0.99)];
}

static inline size_t iceland_count_long_frames(const double *intervals_ms, size_t n, double nominal_hz) {
    if (!intervals_ms || !n) return 0;
    const double hz = nominal_hz > 1.0 ? nominal_hz : 120.0;
    const double threshold_ms = 2000.0 / hz; /* strictly > 2 refresh periods = jank */
    size_t bad = 0;
    for (size_t i = 0; i < n; ++i) {
        if (intervals_ms[i] > threshold_ms) ++bad;
    }
    return bad;
}

#ifdef __cplusplus
}
#endif

#endif /* ICELAND_BENCH_METRICS_H */
