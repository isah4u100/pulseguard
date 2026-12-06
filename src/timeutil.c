/*
 * timeutil.c — monotonic time: ClockCycles() on QNX, POSIX fallback.
 *
 * SPDX-License-Identifier: MIT
 */
#define _POSIX_C_SOURCE 200809L

#include "timeutil.h"

#ifdef __QNX__

#include <sys/neutrino.h>       /* ClockCycles() — header-only intrinsic */
#include <sys/syspage.h>        /* SYSPAGE_ENTRY(qtime)->cycles_per_sec */

uint64_t pg_now_cycles(void)
{
    return ClockCycles();
}

uint64_t pg_now_ns(void)
{
    /* cycles_per_sec is a boot-time constant.  The lazy initialisation
     * below is benign under races: every thread would write the same
     * value. */
    static uint64_t cycles_per_sec = 0;

    if (cycles_per_sec == 0) {
        cycles_per_sec = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    }
    /* 128-bit intermediate: cycles * 1e9 overflows 64 bits quickly. */
    return (uint64_t)((unsigned __int128)ClockCycles() * 1000000000ull
                      / cycles_per_sec);
}

#else  /* host fallback for the pure-logic smoke test */

#include <time.h>

uint64_t pg_now_cycles(void)
{
    return pg_now_ns();         /* no cycle counter off-target */
}

uint64_t pg_now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

#endif /* __QNX__ */
