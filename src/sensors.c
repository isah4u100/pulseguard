/*
 * sensors.c — simulated sensor threads (priorities 24/23/22).
 *
 * One thread per vital sign.  Each thread:
 *   1. creates a PRIVATE channel;
 *   2. arms a periodic kernel timer whose expiry delivers a pulse
 *      (SIGEV_PULSE) to that channel — the classic Neutrino pattern
 *      for periodic work, with no signals and no polling;
 *   3. on each pulse, measures its own wake-up lateness against the
 *      ideal deadline grid (the "jitter" the whole demo is about),
 *      generates the next simulated sample, and MsgSend()s it to the
 *      monitor server.
 *
 * The deadline grid is anchored once at start-up and advanced by
 * exactly one period per pulse, so lateness is measured against the
 * schedule the sensor *promised*, not against whenever it happened to
 * run last — that is what makes the jitter numbers meaningful.
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef __QNX__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/neutrino.h>

#include "pulseguard.h"
#include "vitals.h"
#include "timeutil.h"

/* Receive buffer: this channel only ever receives our own pulse. */
typedef union {
    struct _pulse pulse;
} sensor_buf_t;

void *pg_sensor_thread(void *arg)
{
    int sensor = (int)(intptr_t)arg;
    int period_ms = pg_sensor_period_ms(sensor);
    uint64_t period_ns = (uint64_t)period_ms * 1000000ull;
    pg_vital_gen_t gen;
    struct sigevent ev;
    struct itimerspec itime;
    timer_t timerid;
    sensor_buf_t buf;
    int chid, coid_self, coid_monitor;
    uint64_t deadline_ns = 0;
    uint32_t seq = 0;

    /* Deterministic per-sensor seed: runs are reproducible, which
     * matters when comparing jitter reports between runs. */
    pg_vital_gen_init(&gen, sensor,
                      0x51ab3u + (uint32_t)sensor * 0x9e37u);

    chid = ChannelCreate(0);
    if (chid == -1) {
        perror("sensor: ChannelCreate");
        return NULL;
    }
    coid_self = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid_self == -1) {
        perror("sensor: ConnectAttach(self)");
        return NULL;
    }
    coid_monitor = ConnectAttach(0, getpid(), g_monitor_chid, 0, 0);
    if (coid_monitor == -1) {
        perror("sensor: ConnectAttach(monitor)");
        return NULL;
    }

    /* Deliver the timer pulse at *this sensor's* priority: when
     * several threads become ready in the same tick, the kernel
     * schedules them in priority order — HR before SpO2 before RESP,
     * and all of them before the /dev layer and the hog. */
    SIGEV_PULSE_INIT(&ev, coid_self, pg_sensor_priority(sensor),
                     PG_PULSE_SENSOR, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &timerid) == -1) {
        perror("sensor: timer_create");
        return NULL;
    }
    memset(&itime, 0, sizeof itime);
    itime.it_value.tv_sec = period_ms / 1000;
    itime.it_value.tv_nsec = (long)(period_ms % 1000) * 1000000L;
    itime.it_interval = itime.it_value;
    if (timer_settime(timerid, 0, &itime, NULL) == -1) {
        perror("sensor: timer_settime");
        return NULL;
    }

    printf("sensor %s: period %d ms, priority %d\n",
           pg_sensor_name(sensor), period_ms, pg_sensor_priority(sensor));
    fflush(stdout);

    for (;;) {
        rcvid_t rcvid = MsgReceive(chid, &buf, sizeof buf, NULL);
        uint64_t now_ns;
        pg_sample_msg_t msg;
        pg_reply_t reply;

        if (rcvid == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("sensor: MsgReceive");
            break;
        }
        if (rcvid != 0 || buf.pulse.code != PG_PULSE_SENSOR) {
            continue;           /* not our timer pulse; ignore */
        }

        now_ns = pg_now_ns();
        if (deadline_ns == 0) {
            /* First pulse anchors the grid; no lateness to report. */
            deadline_ns = now_ns + period_ns;
            continue;
        }

        /* Lateness against the promised grid.  If we fell a full
         * period or more behind (pulses coalesced while we were
         * starved), re-anchor instead of reporting nonsense. */
        {
            int64_t jitter_ns = (int64_t)now_ns - (int64_t)deadline_ns;

            if (jitter_ns < 0) {
                jitter_ns = 0;
            }
            if ((uint64_t)jitter_ns >= period_ns) {
                deadline_ns = now_ns;
                jitter_ns = 0;
            }
            deadline_ns += period_ns;

            msg.type = PG_MSG_SAMPLE;
            msg.sensor = (uint16_t)sensor;
            msg.value_x10 = pg_vital_gen_next(&gen, sensor);
            msg.seq = ++seq;
            msg.jitter_ns = jitter_ns;
            msg.tstamp_ns = now_ns;

            /* Synchronous send: we block until the monitor replies.
             * The monitor replies before processing (see monitor.c),
             * so this round trip is short and bounded — and while we
             * are blocked, the monitor inherits our priority. */
            if (MsgSend(coid_monitor, &msg, sizeof msg,
                        &reply, sizeof reply) == -1) {
                perror("sensor: MsgSend(monitor)");
            }
        }
    }
    return NULL;
}

#endif /* __QNX__ */
