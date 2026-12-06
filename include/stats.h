/*
 * stats.h — deadline-miss / jitter accounting (pure logic).
 *
 * Every sensor thread measures how late it woke up relative to its
 * ideal periodic deadline and reports that lateness ("jitter") with
 * each sample.  The monitor folds the values into one of these
 * accumulators per sensor, so at any moment PulseGuard can state —
 * with numbers, not adjectives — whether its real-time deadlines are
 * being met, including while fault injection is hammering the CPU.
 *
 * No QNX headers; host-testable (tests/host_smoke.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PG_STATS_H
#define PG_STATS_H

#include <stdint.h>
#include <stddef.h>

/* Jitter histogram buckets, upper bounds in nanoseconds:
 *   [0] < 10 us    [1] < 50 us    [2] < 100 us
 *   [3] < 500 us   [4] < 1 ms     [5] >= 1 ms                     */
#define PG_JITTER_BUCKETS 6

typedef struct {
    uint64_t count;                     /* samples folded in        */
    int64_t  sum_ns;                    /* for the mean             */
    int64_t  max_ns;                    /* worst lateness seen      */
    uint64_t misses;                    /* samples beyond threshold */
    uint64_t buckets[PG_JITTER_BUCKETS];
} pg_jitter_stats_t;

void pg_jitter_reset(pg_jitter_stats_t *s);

/* Fold one lateness sample in.  `miss_threshold_ns` is the deadline
 * budget (PulseGuard uses 10% of the sensor's period): a sample that
 * arrives later than that counts as a deadline miss. */
void pg_jitter_add(pg_jitter_stats_t *s, int64_t jitter_ns,
                   int64_t miss_threshold_ns);

/* Mean lateness in ns (0 when count == 0). */
int64_t pg_jitter_mean_ns(const pg_jitter_stats_t *s);

/* Format a one-line summary, e.g.:
 *   "HR   n=1204 mean=9us max=183us misses=0 buckets(us)[<10:900 <50:250 <100:40 <500:12 <1ms:2 >=1ms:0]"
 * Returns the number of characters written (excluding the NUL), or a
 * negative value if the buffer was too small. */
int pg_jitter_format(const pg_jitter_stats_t *s, const char *name,
                     char *buf, size_t buflen);

#endif /* PG_STATS_H */
