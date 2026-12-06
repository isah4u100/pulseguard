/*
 * vitals.h — simulated vital-sign generation and alarm evaluation.
 *
 * This is pure logic: no QNX headers, no I/O, no globals.  It compiles
 * with any hosted C compiler and is exercised by tests/host_smoke.c.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PG_VITALS_H
#define PG_VITALS_H

#include <stdint.h>
#include "pulseguard.h"         /* PG_SENSOR_* ids */

/* Alarm bits returned by pg_eval_alarms().  The STALE bits are not
 * produced by pg_eval_alarms() itself (it only sees values); the
 * monitor raises them when the watchdog reports a silent sensor. */
#define PG_ALM_HR_HIGH          (1u << 0)
#define PG_ALM_HR_LOW           (1u << 1)
#define PG_ALM_SPO2_LOW         (1u << 2)
#define PG_ALM_RESP_HIGH        (1u << 3)
#define PG_ALM_RESP_LOW         (1u << 4)
#define PG_ALM_STALE_HR         (1u << 5)
#define PG_ALM_STALE_SPO2       (1u << 6)
#define PG_ALM_STALE_RESP       (1u << 7)

/* Alarm thresholds, in value_x10 units (see pulseguard.h).  These are
 * the sort of limits a bedside monitor ships with by default:
 *   HR   alarm above 120.0 bpm or below 45.0 bpm
 *   SpO2 alarm below  90.0 %
 *   RESP alarm above  24.0 /min or below 8.0 /min                     */
#define PG_HR_HIGH_X10          1200
#define PG_HR_LOW_X10           450
#define PG_SPO2_LOW_X10         900
#define PG_RESP_HIGH_X10        240
#define PG_RESP_LOW_X10         80

/* Per-sensor random-walk generator state. */
typedef struct {
    uint32_t rng_state;         /* xorshift32 state (never 0) */
    int32_t  value_x10;         /* current simulated value    */
    uint32_t tick;              /* samples produced so far    */
} pg_vital_gen_t;

/* Initialise a generator for `sensor` with the given seed. */
void    pg_vital_gen_init(pg_vital_gen_t *g, int sensor, uint32_t seed);

/* Produce the next simulated sample for `sensor`.  The generator is a
 * bounded random walk pulled gently back toward the sensor's baseline,
 * so in normal operation the values wander realistically but never
 * cross an alarm threshold: alarms in PulseGuard are always caused by
 * an *event* (fault-injection desaturation, a manual override via
 * /dev/pulseguard, or a stale sensor), never by simulation noise.
 * That property is deliberate — it keeps the demo honest. */
int32_t pg_vital_gen_next(pg_vital_gen_t *g, int sensor);

/* Evaluate the threshold alarms for one set of effective values.
 * Returns a bitmask of PG_ALM_* (threshold bits only). */
unsigned pg_eval_alarms(int32_t hr_x10, int32_t spo2_x10, int32_t resp_x10);

/* The scripted desaturation profile used while fault injection is on:
 * SpO2 (x10) as a function of how long injection has been running.
 * Starts at a healthy 98.0, falls steadily, and floors at 83.0 — deep
 * inside alarm territory — modelling a patient whose oxygen saturation
 * collapses at the exact moment the system is under maximum load. */
int32_t pg_fault_spo2_x10(uint32_t seconds_on);

/* Human-readable sensor name ("HR", "SpO2", "RESP") and unit string. */
const char *pg_sensor_name(int sensor);
const char *pg_sensor_unit(int sensor);

/* Sampling period for a sensor, in milliseconds. */
int pg_sensor_period_ms(int sensor);

/* Fixed priority of a sensor thread (matches PG_PRIO_SENSOR_*). */
int pg_sensor_priority(int sensor);

#endif /* PG_VITALS_H */
