/*
 * vitals.c — simulated vital signs + alarm evaluation (pure logic).
 *
 * SPDX-License-Identifier: MIT
 */
#include "vitals.h"

/* Baselines the random walk is pulled toward (value_x10). */
static const int32_t kBaseline[PG_SENSOR_COUNT] = {
    720,    /* HR:   72.0 bpm  */
    980,    /* SpO2: 98.0 %    */
    140     /* RESP: 14.0 /min */
};

/* Hard clamps for normal-mode simulation: the walk can never leave
 * these ranges, and every range sits strictly inside the alarm
 * thresholds — see the note in vitals.h. */
static const int32_t kClampLo[PG_SENSOR_COUNT] = { 500, 955, 100 };
static const int32_t kClampHi[PG_SENSOR_COUNT] = { 1100, 995, 200 };

/* Per-step random-walk amplitude (value_x10). */
static const int32_t kStep[PG_SENSOR_COUNT] = { 14, 4, 6 };

/* xorshift32: tiny, deterministic, good enough for a simulation. */
static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

void pg_vital_gen_init(pg_vital_gen_t *g, int sensor, uint32_t seed)
{
    if (seed == 0) {
        seed = 0x9e3779b9u;             /* xorshift must not start at 0 */
    }
    g->rng_state = seed;
    g->value_x10 = kBaseline[sensor];
    g->tick = 0;
}

int32_t pg_vital_gen_next(pg_vital_gen_t *g, int sensor)
{
    int32_t span = 2 * kStep[sensor] + 1;
    int32_t step = (int32_t)(xorshift32(&g->rng_state) % (uint32_t)span)
                   - kStep[sensor];
    int32_t pull = (kBaseline[sensor] - g->value_x10) / 16;

    g->value_x10 += step + pull;
    if (g->value_x10 < kClampLo[sensor]) g->value_x10 = kClampLo[sensor];
    if (g->value_x10 > kClampHi[sensor]) g->value_x10 = kClampHi[sensor];
    g->tick++;
    return g->value_x10;
}

unsigned pg_eval_alarms(int32_t hr_x10, int32_t spo2_x10, int32_t resp_x10)
{
    unsigned alarms = 0;

    if (hr_x10   > PG_HR_HIGH_X10)   alarms |= PG_ALM_HR_HIGH;
    if (hr_x10   < PG_HR_LOW_X10)    alarms |= PG_ALM_HR_LOW;
    if (spo2_x10 < PG_SPO2_LOW_X10)  alarms |= PG_ALM_SPO2_LOW;
    if (resp_x10 > PG_RESP_HIGH_X10) alarms |= PG_ALM_RESP_HIGH;
    if (resp_x10 < PG_RESP_LOW_X10)  alarms |= PG_ALM_RESP_LOW;
    return alarms;
}

int32_t pg_fault_spo2_x10(uint32_t seconds_on)
{
    /* Fall 1.2 %/s from 98.0 %, floor at 83.0 %.  Crosses the 90 %
     * alarm threshold after ~7 seconds of injection — long enough to
     * watch the load build first, short enough for a 3-minute video. */
    int32_t v = 980 - (int32_t)seconds_on * 12;
    if (v < 830) v = 830;
    return v;
}

const char *pg_sensor_name(int sensor)
{
    switch (sensor) {
    case PG_SENSOR_HR:   return "HR";
    case PG_SENSOR_SPO2: return "SpO2";
    case PG_SENSOR_RESP: return "RESP";
    default:             return "?";
    }
}

const char *pg_sensor_unit(int sensor)
{
    switch (sensor) {
    case PG_SENSOR_HR:   return "bpm";
    case PG_SENSOR_SPO2: return "%";
    case PG_SENSOR_RESP: return "/min";
    default:             return "";
    }
}

int pg_sensor_period_ms(int sensor)
{
    switch (sensor) {
    case PG_SENSOR_HR:   return PG_PERIOD_HR_MS;
    case PG_SENSOR_SPO2: return PG_PERIOD_SPO2_MS;
    case PG_SENSOR_RESP: return PG_PERIOD_RESP_MS;
    default:             return 1000;
    }
}

int pg_sensor_priority(int sensor)
{
    switch (sensor) {
    case PG_SENSOR_HR:   return PG_PRIO_SENSOR_HR;
    case PG_SENSOR_SPO2: return PG_PRIO_SENSOR_SPO2;
    case PG_SENSOR_RESP: return PG_PRIO_SENSOR_RESP;
    default:             return 10;
    }
}
