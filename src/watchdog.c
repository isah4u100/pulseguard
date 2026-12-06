/*
 * watchdog.c — sensor liveness watchdog (priority 26).
 *
 * A patient monitor that stops receiving samples must not sit there
 * displaying the last values as if they were live.  The watchdog
 * proves, every two seconds, that data is still flowing:
 *
 *   1. a private timer pulse wakes it every 500 ms;
 *   2. every fourth wake it MsgSend()s PG_MSG_PING to the monitor,
 *      which replies with the age of the newest sample per sensor;
 *   3. if a sensor's data is older than three of its periods, the
 *      watchdog raises PG_MSG_ALERT; the monitor turns that into a
 *      STALE alarm (and clears it automatically when samples resume).
 *
 * The watchdog sits *above* the sensors in priority: the checker must
 * be able to run even when the checked are misbehaving.
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef __QNX__

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/neutrino.h>

#include "pulseguard.h"
#include "vitals.h"
#include "timeutil.h"

typedef union {
    struct _pulse pulse;
} watchdog_buf_t;

#define PG_WATCHDOG_PERIOD_MS   500
#define PG_WATCHDOG_PING_EVERY  4       /* ping every 2 s */

void *pg_watchdog_thread(void *arg)
{
    struct sigevent ev;
    struct itimerspec itime;
    timer_t timerid;
    watchdog_buf_t buf;
    int chid, coid_self, coid_monitor;
    unsigned stale_reported = 0;        /* per-sensor bitmask */
    int tick = 0;

    (void)arg;

    chid = ChannelCreate(0);
    if (chid == -1) {
        perror("watchdog: ChannelCreate");
        return NULL;
    }
    coid_self = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid_self == -1) {
        perror("watchdog: ConnectAttach(self)");
        return NULL;
    }
    coid_monitor = ConnectAttach(0, getpid(), g_monitor_chid, 0, 0);
    if (coid_monitor == -1) {
        perror("watchdog: ConnectAttach(monitor)");
        return NULL;
    }

    SIGEV_PULSE_INIT(&ev, coid_self, PG_PRIO_WATCHDOG,
                     PG_PULSE_WATCHDOG, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &timerid) == -1) {
        perror("watchdog: timer_create");
        return NULL;
    }
    memset(&itime, 0, sizeof itime);
    itime.it_value.tv_nsec = PG_WATCHDOG_PERIOD_MS * 1000000L;
    itime.it_interval = itime.it_value;
    if (timer_settime(timerid, 0, &itime, NULL) == -1) {
        perror("watchdog: timer_settime");
        return NULL;
    }

    printf("watchdog: checking sensor liveness every %d ms at "
           "priority %d\n", PG_WATCHDOG_PERIOD_MS, PG_PRIO_WATCHDOG);
    fflush(stdout);

    for (;;) {
        rcvid_t rcvid = MsgReceive(chid, &buf, sizeof buf, NULL);
        pg_ping_msg_t ping;
        pg_ping_reply_t pong;
        int s;

        if (rcvid == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("watchdog: MsgReceive");
            break;
        }
        if (rcvid != 0 || buf.pulse.code != PG_PULSE_WATCHDOG) {
            continue;
        }
        if (++tick % PG_WATCHDOG_PING_EVERY != 0) {
            continue;
        }

        ping.type = PG_MSG_PING;
        if (MsgSend(coid_monitor, &ping, sizeof ping,
                    &pong, sizeof pong) == -1) {
            perror("watchdog: MsgSend(PING)");
            continue;
        }

        for (s = 0; s < PG_SENSOR_COUNT; s++) {
            int limit_ms = 3 * pg_sensor_period_ms(s);
            int stale = (pong.age_ms[s] == -1)
                        || (pong.age_ms[s] > limit_ms);

            if (stale && !(stale_reported & (1u << s))) {
                pg_alert_msg_t alert;
                pg_reply_t reply;

                stale_reported |= (1u << s);
                printf("watchdog: %s data is stale (age %d ms, "
                       "limit %d ms) — raising alert\n",
                       pg_sensor_name(s), pong.age_ms[s], limit_ms);
                fflush(stdout);

                alert.type = PG_MSG_ALERT;
                alert.sensor = (uint16_t)s;
                if (MsgSend(coid_monitor, &alert, sizeof alert,
                            &reply, sizeof reply) == -1) {
                    perror("watchdog: MsgSend(ALERT)");
                }
            } else if (!stale) {
                stale_reported &= ~(1u << s);
            }
        }
    }
    return NULL;
}

#endif /* __QNX__ */
