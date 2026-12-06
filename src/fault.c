/*
 * fault.c — the fault-injection hog (priority 5, the lowest in the
 * system — deliberately).
 *
 * Fault injection exists to answer the only question that matters for
 * a medical monitor: "your numbers look fine when nothing is wrong —
 * what happens when the machine is *busy*?"  When injection is on,
 * this thread does what a runaway logger, a stuck compression job or
 * a misbehaving UI would do: it burns CPU continuously, churning a
 * working set large enough to thrash the caches shared with everyone
 * else.
 *
 * On a general-purpose OS this is where alarms go to die: the load is
 * "fairly" shared, so the alarm path gets its timeslice eventually.
 * On QNX with fixed-priority preemptive scheduling the experiment has
 * a foregone conclusion — the hog, at priority 5, is preempted
 * instantly by the sensors (22–24), the watchdog (26) and the monitor
 * (30) every single time they become ready.  It runs only in the time
 * nobody else wants.  Watch the jitter column in the timing report
 * while this thread pegs the CPU: that flat line *is* the product.
 *
 * Control path: the hog cannot MsgReceive() while spinning, so its
 * on/off switch is a shared flag (g_fault_on / g_fault_until_ns in
 * pulseguard.h) written by the monitor thread when it processes a
 * PG_CMD_INJECT_* command, or by main() for --inject-fault.  This is
 * the one place PulseGuard uses shared memory instead of a message,
 * chosen consciously and documented here; every other interaction in
 * the system is message passing.
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef __QNX__

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

#include "pulseguard.h"
#include "timeutil.h"

/* Working set for the cache-thrashing churn: 256 KiB, larger than L1
 * and enough to pressure L2 on the small cores QEMU typically gets. */
#define PG_HOG_BUFFER_BYTES (256 * 1024)

static volatile unsigned char hog_buffer[PG_HOG_BUFFER_BYTES];

/* Sleep helper (nanosleep: POSIX, no QNX-only dependency). */
static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* One burst of pointless, cache-hostile work (~tens of ms).  The
 * result is accumulated into a volatile sink so the compiler cannot
 * optimise the loop away. */
static void hog_burst(void)
{
    static volatile unsigned long sink = 0;
    unsigned long acc = sink;
    size_t i;

    for (i = 0; i < PG_HOG_BUFFER_BYTES; i += 64) {
        acc = acc * 1664525ul + hog_buffer[i] + (unsigned long)i;
        hog_buffer[i] = (unsigned char)(acc >> 13);
    }
    sink = acc;
}

void *pg_fault_thread(void *arg)
{
    int announced = 0;

    (void)arg;

    printf("fault: hog thread parked at priority %d "
           "(enable via /dev/pulseguard or --inject-fault)\n",
           PG_PRIO_FAULT);
    fflush(stdout);

    for (;;) {
        if (!g_fault_on) {
            announced = 0;
            sleep_ms(50);       /* parked: near-zero cost while off */
            continue;
        }
        if (!announced) {
            announced = 1;
            printf("fault: HOG RUNNING — CPU saturated at priority %d; "
                   "watch the jitter report\n", PG_PRIO_FAULT);
            fflush(stdout);
        }
        hog_burst();
        /* Timed runs end themselves even if nobody sends INJECT_OFF;
         * the monitor performs the same check on its 1 s tick and
         * owns the "official" state — clearing the flag here too
         * keeps the hog from outliving its welcome by up to a tick. */
        if (g_fault_until_ns != 0 && pg_now_ns() >= g_fault_until_ns) {
            g_fault_on = 0;
            g_fault_until_ns = 0;
        }
        /* Note: no yield, no sleep.  Preemption by every real thread
         * in the system is the entire point. */
    }
    return NULL;
}

#endif /* __QNX__ */
