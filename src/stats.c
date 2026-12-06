/*
 * stats.c — jitter / deadline-miss accounting (pure logic).
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>
#include "stats.h"

static const int64_t kBucketHiNs[PG_JITTER_BUCKETS - 1] = {
    10000,      /* 10 us  */
    50000,      /* 50 us  */
    100000,     /* 100 us */
    500000,     /* 500 us */
    1000000     /* 1 ms   */
};

void pg_jitter_reset(pg_jitter_stats_t *s)
{
    memset(s, 0, sizeof *s);
}

void pg_jitter_add(pg_jitter_stats_t *s, int64_t jitter_ns,
                   int64_t miss_threshold_ns)
{
    int b;

    if (jitter_ns < 0) {
        jitter_ns = 0;                  /* early is not "negative late" */
    }
    s->count++;
    s->sum_ns += jitter_ns;
    if (jitter_ns > s->max_ns) {
        s->max_ns = jitter_ns;
    }
    if (jitter_ns > miss_threshold_ns) {
        s->misses++;
    }
    for (b = 0; b < PG_JITTER_BUCKETS - 1; b++) {
        if (jitter_ns < kBucketHiNs[b]) {
            s->buckets[b]++;
            return;
        }
    }
    s->buckets[PG_JITTER_BUCKETS - 1]++;
}

int64_t pg_jitter_mean_ns(const pg_jitter_stats_t *s)
{
    if (s->count == 0) {
        return 0;
    }
    return s->sum_ns / (int64_t)s->count;
}

int pg_jitter_format(const pg_jitter_stats_t *s, const char *name,
                     char *buf, size_t buflen)
{
    int n;

    if (buflen == 0) {
        return -1;
    }
    n = snprintf(buf, buflen,
        "%-4s n=%llu mean=%lldus max=%lldus misses=%llu "
        "buckets(us)[<10:%llu <50:%llu <100:%llu <500:%llu <1ms:%llu >=1ms:%llu]",
        name,
        (unsigned long long)s->count,
        (long long)(pg_jitter_mean_ns(s) / 1000),
        (long long)(s->max_ns / 1000),
        (unsigned long long)s->misses,
        (unsigned long long)s->buckets[0],
        (unsigned long long)s->buckets[1],
        (unsigned long long)s->buckets[2],
        (unsigned long long)s->buckets[3],
        (unsigned long long)s->buckets[4],
        (unsigned long long)s->buckets[5]);
    if (n < 0 || (size_t)n >= buflen) {
        return -1;
    }
    return n;
}
