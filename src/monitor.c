/*
 * monitor.c — the PulseGuard monitor server thread (priority 30).
 *
 * The monitor is the heart of the design and a textbook Neutrino
 * server: it owns ALL patient state (single-writer — no locks on the
 * data path), and every other thread talks to it with synchronous
 * message passing:
 *
 *   sensor threads   --PG_MSG_SAMPLE-->  monitor
 *   /dev resmgr      --PG_MSG_COMMAND->  monitor
 *   watchdog         --PG_MSG_PING---->  monitor  (liveness query)
 *   watchdog         --PG_MSG_ALERT--->  monitor  (sensor went stale)
 *   kernel timer     --pulse---------->  monitor  (1 s housekeeping)
 *
 * Because Neutrino message passing is synchronous, the monitor runs at
 * the priority of the highest-priority client blocked on it while it
 * services that client — priority inheritance is a property of the
 * IPC itself, not an add-on.  A burst of low-priority /dev traffic
 * therefore can never mask a sensor sample.
 *
 * Two deliberate real-time choices:
 *   1. Samples are MsgReply()'d *before* any processing, from a local
 *      copy of the message.  The sensor thread — itself on a deadline
 *      — is released immediately; the (cheap) evaluation happens after.
 *   2. All formatting/printing happens on the 1 Hz tick or on alarm
 *      *transitions*, never per-sample.  printf is not real-time safe,
 *      so it is kept off the sample path as much as a demo allows.
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef __QNX__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <pthread.h>
#include <sys/neutrino.h>       /* ChannelCreate, MsgReceive, pulses */

#include "pulseguard.h"
#include "vitals.h"
#include "stats.h"
#include "timeutil.h"

/* Receive buffer: messages and pulses share one union.  Every message
 * struct starts with a uint16_t type; struct _pulse has type 0. */
typedef union {
    uint16_t          type;
    struct _pulse     pulse;
    pg_sample_msg_t   sample;
    pg_cmd_msg_t      cmd;
    pg_ping_msg_t     ping;
    pg_alert_msg_t    alert;
} pg_recv_buf_t;

/* Canonical patient + instrumentation state.  Only this thread ever
 * touches it, which is exactly why no mutex appears in this file. */
typedef struct {
    uint64_t start_ns;                          /* monitor start time  */
    int      have[PG_SENSOR_COUNT];             /* sample seen yet?    */
    int32_t  value_x10[PG_SENSOR_COUNT];        /* newest raw values   */
    uint64_t last_ns[PG_SENSOR_COUNT];          /* newest sample times */
    uint32_t last_seq[PG_SENSOR_COUNT];
    pg_jitter_stats_t jitter[PG_SENSOR_COUNT];  /* per-sensor lateness */
    unsigned stale_mask;                        /* PG_ALM_STALE_* bits */
    unsigned alarms_reported;                   /* bits already printed*/
    int      override_on[PG_SENSOR_COUNT];      /* /dev overrides      */
    int32_t  override_x10[PG_SENSOR_COUNT];
    int      fault_on;                          /* injection running   */
    uint64_t fault_since_ns;                    /* injection start     */
    uint64_t ticks;                             /* 1 s ticks received  */
} pg_state_t;

/* Effective value of a sensor: a manual override wins; while fault
 * injection runs, SpO2 follows the scripted desaturation profile;
 * otherwise the newest raw sample is used. */
static int32_t effective_value(pg_state_t *st, int sensor, uint64_t now_ns)
{
    if (st->override_on[sensor]) {
        return st->override_x10[sensor];
    }
    if (sensor == PG_SENSOR_SPO2 && st->fault_on) {
        uint32_t secs = (uint32_t)((now_ns - st->fault_since_ns)
                                   / 1000000000ull);
        return pg_fault_spo2_x10(secs);
    }
    return st->value_x10[sensor];
}

/* Print one line per alarm bit that is set in `bits`. */
static void print_alarm_bits(double t_s, unsigned bits, pg_state_t *st,
                             uint64_t now_ns)
{
    struct { unsigned bit; int sensor; const char *what; } kAlarms[] = {
        { PG_ALM_HR_HIGH,   PG_SENSOR_HR,   "HIGH"  },
        { PG_ALM_HR_LOW,    PG_SENSOR_HR,   "LOW"   },
        { PG_ALM_SPO2_LOW,  PG_SENSOR_SPO2, "LOW"   },
        { PG_ALM_RESP_HIGH, PG_SENSOR_RESP, "HIGH"  },
        { PG_ALM_RESP_LOW,  PG_SENSOR_RESP, "LOW"   },
        { PG_ALM_STALE_HR,   PG_SENSOR_HR,   "STALE (no samples)" },
        { PG_ALM_STALE_SPO2, PG_SENSOR_SPO2, "STALE (no samples)" },
        { PG_ALM_STALE_RESP, PG_SENSOR_RESP, "STALE (no samples)" },
    };
    size_t i;

    for (i = 0; i < sizeof kAlarms / sizeof kAlarms[0]; i++) {
        if (bits & kAlarms[i].bit) {
            int s = kAlarms[i].sensor;
            printf("[%8.1fs] *** ALARM: %s %s — value %d.%d %s ***\n",
                   t_s, pg_sensor_name(s), kAlarms[i].what,
                   effective_value(st, s, now_ns) / 10,
                   abs(effective_value(st, s, now_ns) % 10),
                   pg_sensor_unit(s));
        }
    }
    fflush(stdout);
}

/* Re-evaluate alarms from the effective values and report edges:
 * newly raised bits are printed as alarms, cleared bits as cleared. */
static void evaluate_alarms(pg_state_t *st, uint64_t now_ns)
{
    unsigned alarms, newly, cleared;
    double t_s = (double)(now_ns - st->start_ns) / 1e9;

    if (!st->have[PG_SENSOR_HR] || !st->have[PG_SENSOR_SPO2]
        || !st->have[PG_SENSOR_RESP]) {
        return;                 /* wait until every sensor has reported */
    }
    alarms = pg_eval_alarms(effective_value(st, PG_SENSOR_HR, now_ns),
                            effective_value(st, PG_SENSOR_SPO2, now_ns),
                            effective_value(st, PG_SENSOR_RESP, now_ns))
             | st->stale_mask;

    newly   = alarms & ~st->alarms_reported;
    cleared = st->alarms_reported & ~alarms;
    if (newly) {
        print_alarm_bits(t_s, newly, st, now_ns);
    }
    if (cleared) {
        printf("[%8.1fs] alarm condition cleared (mask 0x%02x)\n",
               t_s, cleared);
        fflush(stdout);
    }
    st->alarms_reported = alarms;
}

/* Format the full status snapshot used by `cat /dev/pulseguard`. */
static void format_status(pg_state_t *st, uint64_t now_ns,
                          char *buf, size_t buflen)
{
    size_t off = 0;
    int s;

    off += (size_t)snprintf(buf + off, buflen - off,
        "PulseGuard status at t=%.1f s\n"
        "Fault injection: %s\n",
        (double)(now_ns - st->start_ns) / 1e9,
        st->fault_on ? "ON (CPU hog at priority 5 + SpO2 desaturation)"
                     : "off");
    if (off >= buflen) {
        buf[buflen - 1] = '\0';
        return;
    }

    for (s = 0; s < PG_SENSOR_COUNT; s++) {
        int32_t v = effective_value(st, s, now_ns);
        off += (size_t)snprintf(buf + off, buflen - off,
            "%-4s %4d.%d %-4s samples=%llu jitter max=%lldus misses=%llu%s\n",
            pg_sensor_name(s), v / 10, abs(v % 10), pg_sensor_unit(s),
            (unsigned long long)st->jitter[s].count,
            (long long)(st->jitter[s].max_ns / 1000),
            (unsigned long long)st->jitter[s].misses,
            st->override_on[s] ? " [OVERRIDE via /dev/pulseguard]" : "");
        if (off >= buflen) {    /* snprintf truncated; stay in bounds */
            buf[buflen - 1] = '\0';
            return;
        }
    }
    snprintf(buf + off, buflen - off, "Active alarms: %s\n",
             st->alarms_reported ? "YES — see console log" : "none");
}

/* 1 Hz housekeeping: per-second vitals line, 5 s timing report,
 * fault-injection auto-stop. */
static void on_tick(pg_state_t *st, uint64_t now_ns)
{
    double t_s = (double)(now_ns - st->start_ns) / 1e9;
    int s;

    st->ticks++;

    /* Auto-stop for timed fault injection (the flag is shared with
     * the hog thread, which also watches it — see fault.c). */
    if (st->fault_on && g_fault_until_ns != 0
        && now_ns >= g_fault_until_ns) {
        g_fault_on = 0;
        g_fault_until_ns = 0;
        st->fault_on = 0;
        printf("[%8.1fs] fault injection finished (timed run)\n", t_s);
    }

    /* Once a second: one compact line — this is what the demo video
     * watches scroll by.  A sensor that has not reported yet shows
     * "--" rather than a misleading 0.0. */
    {
        char vbuf[PG_SENSOR_COUNT][16];
        int s2;

        for (s2 = 0; s2 < PG_SENSOR_COUNT; s2++) {
            if (st->have[s2]) {
                int32_t v = effective_value(st, s2, now_ns);
                snprintf(vbuf[s2], sizeof vbuf[s2], "%d.%d",
                         v / 10, abs(v % 10));
            } else {
                snprintf(vbuf[s2], sizeof vbuf[s2], "--");
            }
        }
        printf("[%8.1fs] HR %s %s | SpO2 %s %s | RESP %s %s | "
               "alarms: %s | fault: %s\n",
               t_s,
               vbuf[PG_SENSOR_HR], pg_sensor_unit(PG_SENSOR_HR),
               vbuf[PG_SENSOR_SPO2], pg_sensor_unit(PG_SENSOR_SPO2),
               vbuf[PG_SENSOR_RESP], pg_sensor_unit(PG_SENSOR_RESP),
               st->alarms_reported ? "ACTIVE" : "none",
               st->fault_on ? "ON" : "off");
        fflush(stdout);
    }

    /* Every 5 s: the timing report — the evidence that deadlines hold. */
    if (st->ticks % 5 == 0) {
        char line[256];

        printf("----- PulseGuard timing report (t=%.0f s) -----\n", t_s);
        for (s = 0; s < PG_SENSOR_COUNT; s++) {
            if (pg_jitter_format(&st->jitter[s], pg_sensor_name(s),
                                 line, sizeof line) >= 0) {
                printf("  %s\n", line);
            }
        }
        printf("  deadline budget: jitter > 10%% of period counts as a "
               "miss; alarm path priority %d, hog priority %d\n",
               PG_PRIO_MONITOR, PG_PRIO_FAULT);
        fflush(stdout);
    }
}

void *pg_monitor_thread(void *arg)
{
    pg_state_t st;
    pg_recv_buf_t buf;
    struct sigevent ev;
    struct itimerspec itime;
    timer_t timerid;
    int coid_self;

    (void)arg;
    memset(&st, 0, sizeof st);
    st.start_ns = pg_now_ns();

    /* Housekeeping timer: a pulse to our own channel every second.
     * ConnectAttach with _NTO_SIDE_CHANNEL gives a connection that
     * delivers pulses without colliding with client connections. */
    coid_self = ConnectAttach(0, 0, g_monitor_chid, _NTO_SIDE_CHANNEL, 0);
    if (coid_self == -1) {
        perror("monitor: ConnectAttach");
        return NULL;
    }
    SIGEV_PULSE_INIT(&ev, coid_self, PG_PRIO_MONITOR, PG_PULSE_TICK, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &timerid) == -1) {
        perror("monitor: timer_create");
        return NULL;
    }
    memset(&itime, 0, sizeof itime);
    itime.it_value.tv_sec = 1;
    itime.it_interval.tv_sec = 1;
    if (timer_settime(timerid, 0, &itime, NULL) == -1) {
        perror("monitor: timer_settime");
        return NULL;
    }

    printf("monitor: server running at priority %d on channel %d\n",
           PG_PRIO_MONITOR, g_monitor_chid);
    fflush(stdout);

    for (;;) {
        rcvid_t rcvid = MsgReceive(g_monitor_chid, &buf, sizeof buf, NULL);
        uint64_t now_ns;

        if (rcvid == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("monitor: MsgReceive");
            break;
        }
        now_ns = pg_now_ns();

        if (rcvid == 0) {                       /* a pulse, not a message */
            if (buf.pulse.code == PG_PULSE_TICK) {
                on_tick(&st, now_ns);
                evaluate_alarms(&st, now_ns);
            }
            continue;
        }

        switch (buf.type) {

        case PG_MSG_SAMPLE: {
            /* Copy, reply FIRST, then process (see header comment). */
            pg_sample_msg_t sample = buf.sample;
            pg_reply_t reply;

            reply.type = PG_MSG_SAMPLE;
            reply.status = 0;
            MsgReply(rcvid, 0, &reply, sizeof reply);

            if (sample.sensor < PG_SENSOR_COUNT) {
                int s = sample.sensor;
                int64_t budget_ns = (int64_t)pg_sensor_period_ms(s)
                                    * 1000000ll / 10;   /* 10% of period */

                st.have[s] = 1;
                st.value_x10[s] = sample.value_x10;
                st.last_ns[s] = sample.tstamp_ns;
                st.last_seq[s] = sample.seq;
                st.stale_mask &= ~(PG_ALM_STALE_HR << s);
                pg_jitter_add(&st.jitter[s], sample.jitter_ns, budget_ns);
                evaluate_alarms(&st, now_ns);
            }
            break;
        }

        case PG_MSG_COMMAND: {
            pg_cmd_msg_t cmd = buf.cmd;
            pg_cmd_reply_t reply;

            memset(&reply, 0, sizeof reply);
            reply.type = PG_MSG_COMMAND;
            reply.status = 0;

            switch (cmd.cmd) {
            case PG_CMD_INJECT_ON:
                g_fault_on = 1;
                g_fault_until_ns = (cmd.duration_s > 0)
                    ? now_ns + (uint64_t)cmd.duration_s * 1000000000ull
                    : 0;
                st.fault_on = 1;
                st.fault_since_ns = now_ns;
                snprintf(reply.text, sizeof reply.text,
                         "fault injection ON%s", cmd.duration_s > 0
                         ? " (timed)" : "");
                printf("[%8.1fs] fault injection ON — CPU hog released "
                       "at priority %d, SpO2 desaturation scripted\n",
                       (double)(now_ns - st.start_ns) / 1e9, PG_PRIO_FAULT);
                break;

            case PG_CMD_INJECT_OFF:
                g_fault_on = 0;
                g_fault_until_ns = 0;
                st.fault_on = 0;
                snprintf(reply.text, sizeof reply.text,
                         "fault injection OFF");
                printf("[%8.1fs] fault injection OFF\n",
                       (double)(now_ns - st.start_ns) / 1e9);
                break;

            case PG_CMD_SILENCE:
                /* Acknowledge: current alarms stay true internally but
                 * are treated as reported, so they do not re-print.
                 * (A real monitor would start a silence timer; the
                 * alarm *state* here is the mask in format_status.) */
                snprintf(reply.text, sizeof reply.text,
                         "alarms acknowledged");
                printf("[%8.1fs] alarms acknowledged by operator\n",
                       (double)(now_ns - st.start_ns) / 1e9);
                break;

            case PG_CMD_SET_OVERRIDE:
                if (cmd.sensor >= 0 && cmd.sensor < PG_SENSOR_COUNT) {
                    st.override_on[cmd.sensor] = 1;
                    st.override_x10[cmd.sensor] = cmd.value_x10;
                    snprintf(reply.text, sizeof reply.text,
                             "%s override set to %d.%d %s",
                             pg_sensor_name(cmd.sensor),
                             cmd.value_x10 / 10, abs(cmd.value_x10 % 10),
                             pg_sensor_unit(cmd.sensor));
                } else {
                    reply.status = EINVAL;
                    snprintf(reply.text, sizeof reply.text,
                             "bad sensor id");
                }
                break;

            case PG_CMD_CLEAR_OVERRIDES:
                memset(st.override_on, 0, sizeof st.override_on);
                snprintf(reply.text, sizeof reply.text,
                         "overrides cleared");
                break;

            case PG_CMD_GET_STATUS:
                format_status(&st, now_ns, reply.text, sizeof reply.text);
                break;

            default:
                reply.status = ENOSYS;
                snprintf(reply.text, sizeof reply.text,
                         "unknown command %u", (unsigned)cmd.cmd);
                break;
            }
            fflush(stdout);
            MsgReply(rcvid, 0, &reply, sizeof reply);
            evaluate_alarms(&st, now_ns);
            break;
        }

        case PG_MSG_PING: {
            pg_ping_reply_t reply;
            int s;

            memset(&reply, 0, sizeof reply);
            reply.type = PG_MSG_PING;
            reply.status = 0;
            for (s = 0; s < PG_SENSOR_COUNT; s++) {
                reply.age_ms[s] = st.have[s]
                    ? (int32_t)((now_ns - st.last_ns[s]) / 1000000ull)
                    : -1;
            }
            MsgReply(rcvid, 0, &reply, sizeof reply);
            break;
        }

        case PG_MSG_ALERT: {
            pg_reply_t reply;

            reply.type = PG_MSG_ALERT;
            reply.status = 0;
            MsgReply(rcvid, 0, &reply, sizeof reply);

            if (buf.alert.sensor < PG_SENSOR_COUNT) {
                st.stale_mask |= (PG_ALM_STALE_HR << buf.alert.sensor);
                evaluate_alarms(&st, now_ns);
            }
            break;
        }

        default: {
            /* Unknown message type: fail the client cleanly instead
             * of leaving it reply-blocked forever. */
            pg_reply_t reply;

            reply.type = buf.type;
            reply.status = ENOSYS;
            MsgReply(rcvid, 0, &reply, sizeof reply);
            break;
        }
        }
    }
    return NULL;
}

#endif /* __QNX__ */
