/*
 * timeutil.h — monotonic time helpers.
 *
 * On QNX the timestamps come from ClockCycles(), the CPU cycle
 * counter, converted to nanoseconds with the cycles-per-second value
 * the kernel publishes in the system page (SYSPAGE_ENTRY(qtime)).
 * ClockCycles() is the cheapest clock on Neutrino — a single register
 * read on x86_64, no syscall — which is why real-time code prefers it
 * for latency instrumentation: measuring the alarm path must not
 * perturb the alarm path.
 *
 * On a host build (no __QNX__) the same interface is provided with
 * clock_gettime(CLOCK_MONOTONIC) so the pure-logic tests can link.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PG_TIMEUTIL_H
#define PG_TIMEUTIL_H

#include <stdint.h>

/* Monotonic time in nanoseconds.  Never goes backwards, unaffected by
 * wall-clock adjustments — the only safe base for deadline math. */
uint64_t pg_now_ns(void);

/* Raw cycle counter on QNX; nanoseconds on the host fallback. */
uint64_t pg_now_cycles(void);

#endif /* PG_TIMEUTIL_H */
