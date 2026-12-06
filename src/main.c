/*
 * main.c — PulseGuard startup.
 *
 * Creates the monitor's channel, spawns the five worker threads at
 * their designed SCHED_FIFO priorities, optionally kicks off fault
 * injection from the command line, and parks.
 *
 * Usage:
 *   pulseguard [--inject-fault [seconds]] [--run-seconds N]
 *
 *   --inject-fault [s]  Start with fault injection on (the hog plus
 *                       the SpO2 desaturation profile).  Without a
 *                       duration it runs until stopped via
 *                       /dev/pulseguard.
 *   --run-seconds N     Exit after N seconds (smoke tests / CI);
 *                       default is to run until killed (Ctrl+C).
 *
 * Thread map (all SCHED_FIFO; see pulseguard.h):
 *   monitor 30 · watchdog 26 · HR 24 · SpO2 23 · RESP 22
 *   resmgr 15 · fault hog 5
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef __QNX__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <sys/neutrino.h>

#include "pulseguard.h"
#include "vitals.h"
#include "timeutil.h"

int g_monitor_chid = -1;
volatile int g_fault_on = 0;
volatile uint64_t g_fault_until_ns = 0;

/* Create a detached thread running `fn` under SCHED_FIFO at `prio`.
 * Explicit scheduling (PTHREAD_EXPLICIT_SCHED) is essential: with the
 * default PTHREAD_INHERIT_SCHED the carefully designed priority map
 * would silently collapse to "whatever main() runs at". */
int pg_spawn(void *(*fn)(void *), void *arg, int prio, const char *name)
{
    pthread_attr_t attr;
    struct sched_param param;
    pthread_t tid;
    int rc;

    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    memset(&param, 0, sizeof param);
    param.sched_priority = prio;
    pthread_attr_setschedparam(&attr, &param);
    /* 256 KiB stacks: the monitor formats status text and the resmgr
     * keeps a snapshot buffer; QNX default thread stacks are small. */
    pthread_attr_setstacksize(&attr, 256 * 1024);

    rc = pthread_create(&tid, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        fprintf(stderr, "pg_spawn(%s): pthread_create: %s\n",
                name, strerror(rc));
        return -1;
    }
    return 0;
}

static void sleep_seconds(int seconds)
{
    struct timespec ts;

    ts.tv_sec = seconds;
    ts.tv_nsec = 0;
    nanosleep(&ts, NULL);
}

int main(int argc, char **argv)
{
    int inject_seconds = -1;    /* -1: off; 0: on, untimed; >0: timed */
    int run_seconds = 0;
    int i, s;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--inject-fault") == 0) {
            inject_seconds = 0;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                inject_seconds = atoi(argv[++i]);
            }
        } else if (strcmp(argv[i], "--run-seconds") == 0
                   && i + 1 < argc) {
            run_seconds = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--help") == 0
                   || strcmp(argv[i], "-h") == 0) {
            printf("usage: pulseguard [--inject-fault [seconds]] "
                   "[--run-seconds N]\n");
            return 0;
        } else {
            fprintf(stderr, "pulseguard: unknown argument '%s' "
                    "(try --help)\n", argv[i]);
            return 2;
        }
    }

    printf("PulseGuard — real-time patient-monitor core\n"
           "QNX OS 8.0 · message passing + pulses · SCHED_FIFO "
           "priorities · /dev/pulseguard\n");
    fflush(stdout);

    /* The monitor's channel is created here, before any thread runs,
     * so every client thread can ConnectAttach() to it immediately —
     * no start-up races, no name-lookup service needed. */
    g_monitor_chid = ChannelCreate(0);
    if (g_monitor_chid == -1) {
        perror("pulseguard: ChannelCreate");
        return 1;
    }

    /* Start order matters only for tidiness of the banner output:
     * server first, then its clients. */
    if (pg_spawn(pg_monitor_thread, NULL, PG_PRIO_MONITOR,
                 "monitor") == -1) {
        return 1;
    }
    if (pg_spawn(pg_watchdog_thread, NULL, PG_PRIO_WATCHDOG,
                 "watchdog") == -1) {
        return 1;
    }
    for (s = 0; s < PG_SENSOR_COUNT; s++) {
        if (pg_spawn(pg_sensor_thread, (void *)(intptr_t)s,
                     pg_sensor_priority(s), "sensor") == -1) {
            return 1;
        }
    }
    if (pg_spawn(pg_resmgr_thread, NULL, PG_PRIO_RESMGR,
                 "resmgr") == -1) {
        return 1;
    }
    if (pg_spawn(pg_fault_thread, NULL, PG_PRIO_FAULT,
                 "fault") == -1) {
        return 1;
    }

    /* CLI fault injection goes through the same command path as the
     * /dev interface: main() is just another MsgSend client of the
     * monitor.  One code path, no special cases. */
    if (inject_seconds >= 0) {
        int coid = ConnectAttach(0, getpid(), g_monitor_chid, 0, 0);

        if (coid != -1) {
            pg_cmd_msg_t cmd;
            pg_cmd_reply_t reply;

            memset(&cmd, 0, sizeof cmd);
            cmd.type = PG_MSG_COMMAND;
            cmd.cmd = PG_CMD_INJECT_ON;
            cmd.sensor = -1;
            cmd.duration_s = inject_seconds;
            MsgSend(coid, &cmd, sizeof cmd, &reply, sizeof reply);
            ConnectDetach(coid);
        }
    }

    if (run_seconds > 0) {
        sleep_seconds(run_seconds);
        printf("pulseguard: --run-seconds %d elapsed, exiting\n",
               run_seconds);
        fflush(stdout);
        return 0;
    }

    /* Park forever; the worker threads are the program. */
    for (;;) {
        sleep_seconds(3600);
    }
    return 0;
}

#else  /* !__QNX__: host stub so `make host-check` can link every file */

#include <stdio.h>

int main(void)
{
    printf("pulseguard: this binary was built without the QNX SDP.\n"
           "PulseGuard is a QNX OS 8.0 program; build it with qcc "
           "(see README.md).\n"
           "The host build exists so the pure-logic modules can be "
           "tested off-target (tests/host_smoke.c).\n");
    return 0;
}

#endif /* __QNX__ */
