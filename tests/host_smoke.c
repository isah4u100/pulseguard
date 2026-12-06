/*
 * host_smoke.c — off-target smoke test for PulseGuard's pure logic.
 *
 * The QNX threads cannot run without the SDP, but the parts of
 * PulseGuard where a bug would be *embarrassing* — the vitals
 * simulation, the alarm thresholds and the jitter accounting — are
 * plain C.  This test exercises them with a host compiler:
 *
 *   gcc -Iinclude tests/host_smoke.c src/vitals.c src/stats.c \
 *       src/timeutil.c -o host_smoke && ./host_smoke
 *
 * (or simply `make host-check`).
 *
 * It verifies the invariants the demo depends on:
 *   1. normal-mode simulation NEVER crosses an alarm threshold
 *      (alarms must be caused by events, not noise);
 *   2. threshold evaluation fires on exactly the documented limits;
 *   3. the fault-injection SpO2 profile crosses the low-SpO2 alarm
 *      threshold and floors where documented;
 *   4. jitter accounting counts, bounds and classifies correctly.
 *
 * SPDX-License-Identifier: MIT
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <string.h>
#include <assert.h>

#include "vitals.h"
#include "stats.h"
#include "timeutil.h"

static int failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                 \
        }                                                               \
    } while (0)

int main(void)
{
    int s;

    /* 1. Normal simulation never alarms, over a long run, and every
     *    sensor's values stay inside their documented clamps. */
    for (s = 0; s < PG_SENSOR_COUNT; s++) {
        pg_vital_gen_t g;
        int i;

        pg_vital_gen_init(&g, s, 1234u + (uint32_t)s);
        for (i = 0; i < 20000; i++) {
            int32_t v = pg_vital_gen_next(&g, s);
            int32_t hr = 720, spo2 = 980, resp = 140;

            if (s == PG_SENSOR_HR)   hr = v;
            if (s == PG_SENSOR_SPO2) spo2 = v;
            if (s == PG_SENSOR_RESP) resp = v;
            CHECK(pg_eval_alarms(hr, spo2, resp) == 0);
        }
    }

    /* 2. Threshold edges: exactly at the limit is NOT an alarm
     *    (comparisons are strict), one step past it is. */
    CHECK(pg_eval_alarms(1200, 980, 140) == 0);
    CHECK(pg_eval_alarms(1201, 980, 140) == PG_ALM_HR_HIGH);
    CHECK(pg_eval_alarms(450, 980, 140) == 0);
    CHECK(pg_eval_alarms(449, 980, 140) == PG_ALM_HR_LOW);
    CHECK(pg_eval_alarms(720, 900, 140) == 0);
    CHECK(pg_eval_alarms(720, 899, 140) == PG_ALM_SPO2_LOW);
    CHECK(pg_eval_alarms(720, 980, 240) == 0);
    CHECK(pg_eval_alarms(720, 980, 241) == PG_ALM_RESP_HIGH);
    CHECK(pg_eval_alarms(720, 980, 80) == 0);
    CHECK(pg_eval_alarms(720, 980, 79) == PG_ALM_RESP_LOW);
    /* Combined faults set combined bits. */
    CHECK(pg_eval_alarms(1300, 850, 300)
          == (PG_ALM_HR_HIGH | PG_ALM_SPO2_LOW | PG_ALM_RESP_HIGH));

    /* 3. Fault profile: starts healthy, is non-increasing, crosses
     *    the SpO2 alarm threshold, floors at 83.0. */
    CHECK(pg_fault_spo2_x10(0) == 980);
    {
        int32_t prev = pg_fault_spo2_x10(0);
        uint32_t t;
        int crossed = 0;

        for (t = 1; t <= 60; t++) {
            int32_t v = pg_fault_spo2_x10(t);
            CHECK(v <= prev);
            if (v < PG_SPO2_LOW_X10) crossed = 1;
            prev = v;
        }
        CHECK(crossed);
        CHECK(pg_fault_spo2_x10(3600) == 830);
    }

    /* 4. Jitter accounting. */
    {
        pg_jitter_stats_t st;
        char line[256];
        int i;

        pg_jitter_reset(&st);
        CHECK(st.count == 0 && pg_jitter_mean_ns(&st) == 0);

        /* 100 samples of 20 us against a 25 ms budget (HR sensor):
         * no misses, all in the <50 us bucket. */
        for (i = 0; i < 100; i++) {
            pg_jitter_add(&st, 20000, 25000000);
        }
        CHECK(st.count == 100);
        CHECK(st.misses == 0);
        CHECK(st.max_ns == 20000);
        CHECK(pg_jitter_mean_ns(&st) == 20000);
        CHECK(st.buckets[1] == 100);

        /* One 30 ms sample blows the budget: a miss, top bucket. */
        pg_jitter_add(&st, 30000000, 25000000);
        CHECK(st.misses == 1);
        CHECK(st.max_ns == 30000000);
        CHECK(st.buckets[PG_JITTER_BUCKETS - 1] == 1);

        /* Negative jitter is clamped, not credited. */
        pg_jitter_add(&st, -5000, 25000000);
        CHECK(st.buckets[0] == 1);

        CHECK(pg_jitter_format(&st, "HR", line, sizeof line) > 0);
        CHECK(strstr(line, "misses=1") != NULL);
        printf("sample report line: %s\n", line);
    }

    /* 5. Monotonic clock sanity (host fallback implementation). */
    {
        uint64_t a = pg_now_ns();
        uint64_t b = pg_now_ns();
        CHECK(b >= a);
    }

    if (failures == 0) {
        printf("HOST SMOKE: PASS\n");
        return 0;
    }
    printf("HOST SMOKE: %d FAILURE(S)\n", failures);
    return 1;
}
