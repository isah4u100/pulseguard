/*
 * pulseguard.h — shared definitions for PulseGuard.
 *
 * PulseGuard is a real-time patient-monitor core for QNX OS 8.0.  It is a
 * single multi-threaded process built entirely on Neutrino primitives:
 *
 *   - synchronous message passing (MsgSend/MsgReceive/MsgReply) between the
 *     sensor threads, the monitor server, the watchdog and the /dev
 *     resource manager;
 *   - kernel pulses delivered by per-thread timers (timer_create +
 *     SIGEV_PULSE_INIT) for all periodic work;
 *   - fixed-priority preemptive scheduling (SCHED_FIFO) so the alarm path
 *     always outranks the user interface and any injected load;
 *   - a resource manager (resmgr/iofunc framework) publishing the control
 *     and status device /dev/pulseguard.
 *
 * This header is deliberately free of QNX-only includes so the pure-logic
 * translation units (vitals.c, stats.c) can be compiled and unit-tested
 * with a host compiler.  QNX headers are included only inside the .c files
 * that need them, guarded by #ifdef __QNX__.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PULSEGUARD_H
#define PULSEGUARD_H

#include <stdint.h>
#include <stddef.h>

/* ------------------------------------------------------------------ */
/* Device published by the resource manager                            */
/* ------------------------------------------------------------------ */
#define PG_DEVICE_PATH          "/dev/pulseguard"

/* ------------------------------------------------------------------ */
/* Thread priorities (QNX SCHED_FIFO scale, 0..255, higher wins).      */
/* The ordering *is* the safety argument:                              */
/*   monitor (alarm evaluation) > watchdog > sensors > resmgr > hog.   */
/* ------------------------------------------------------------------ */
#define PG_PRIO_MONITOR         30
#define PG_PRIO_WATCHDOG        26
#define PG_PRIO_SENSOR_HR       24
#define PG_PRIO_SENSOR_SPO2     23
#define PG_PRIO_SENSOR_RESP     22
#define PG_PRIO_RESMGR          15
#define PG_PRIO_FAULT           5

/* ------------------------------------------------------------------ */
/* Sensors                                                             */
/* ------------------------------------------------------------------ */
enum {
    PG_SENSOR_HR = 0,           /* heart rate, bpm            */
    PG_SENSOR_SPO2,             /* blood oxygen saturation, % */
    PG_SENSOR_RESP,             /* respiration rate, /min     */
    PG_SENSOR_COUNT
};

/* Sampling periods (milliseconds).  A missed deadline is defined as a
 * wake-up lateness greater than 10% of the sensor's period. */
#define PG_PERIOD_HR_MS         250
#define PG_PERIOD_SPO2_MS       500
#define PG_PERIOD_RESP_MS       1000

/* ------------------------------------------------------------------ */
/* Pulse codes.  User pulse codes must lie in the range                */
/* _PULSE_CODE_MINAVAIL (0x40) .. _PULSE_CODE_MAXAVAIL (0x7f); see     */
/* <sys/neutrino.h>.  Each periodic thread owns a private channel, so  */
/* codes only need to be unique per channel; we still keep them        */
/* distinct for readability of traces.                                 */
/* ------------------------------------------------------------------ */
#define PG_PULSE_TICK           0x41    /* monitor housekeeping, 1 s   */
#define PG_PULSE_SENSOR         0x42    /* sensor sampling timer       */
#define PG_PULSE_WATCHDOG       0x43    /* watchdog check timer        */

/* ------------------------------------------------------------------ */
/* Message types used with MsgSend() to the monitor server.            */
/* All custom message structs begin with a uint16_t type field, the    */
/* Neutrino convention; values are kept above _IO_MAX so they can      */
/* never collide with I/O messages if the design is later moved        */
/* behind a dispatch/resmgr front end.                                 */
/* ------------------------------------------------------------------ */
#define PG_MSG_SAMPLE           0x1000  /* sensor  -> monitor: a sample   */
#define PG_MSG_COMMAND          0x1001  /* client  -> monitor: a command  */
#define PG_MSG_PING             0x1002  /* watchdog-> monitor: liveness   */
#define PG_MSG_ALERT            0x1003  /* watchdog-> monitor: stale data */

/* Commands carried by PG_MSG_COMMAND. */
enum {
    PG_CMD_INJECT_ON = 1,       /* start fault injection (arg: seconds) */
    PG_CMD_INJECT_OFF,          /* stop fault injection                 */
    PG_CMD_SILENCE,             /* acknowledge currently active alarms  */
    PG_CMD_SET_OVERRIDE,        /* force a sensor's effective value     */
    PG_CMD_CLEAR_OVERRIDES,     /* drop all overrides                   */
    PG_CMD_GET_STATUS           /* reply with a formatted status text   */
};

/* ------------------------------------------------------------------ */
/* Wire structures (fixed size, no pointers — safe to MsgSend).        */
/* Values are carried as value_x10: the physical value multiplied by   */
/* 10, so 72.4 bpm is 724 and 98.1 % SpO2 is 981.  Fixed point keeps   */
/* the message path free of floating-point formatting surprises.       */
/* ------------------------------------------------------------------ */
typedef struct {
    uint16_t type;              /* PG_MSG_SAMPLE                    */
    uint16_t sensor;            /* PG_SENSOR_*                      */
    int32_t  value_x10;         /* simulated measurement            */
    uint32_t seq;               /* per-sensor sequence number       */
    int64_t  jitter_ns;         /* sensor's wake lateness (ns)      */
    uint64_t tstamp_ns;         /* monotonic sample timestamp (ns)  */
} pg_sample_msg_t;

typedef struct {
    uint16_t type;              /* echoes the request type          */
    int32_t  status;            /* 0 == EOK-style success           */
} pg_reply_t;

typedef struct {
    uint16_t type;              /* PG_MSG_COMMAND                   */
    uint16_t cmd;               /* PG_CMD_*                         */
    int32_t  sensor;            /* SET_OVERRIDE target, else -1     */
    int32_t  value_x10;         /* SET_OVERRIDE value               */
    int32_t  duration_s;        /* INJECT_ON duration; 0 = no limit */
} pg_cmd_msg_t;

typedef struct {
    uint16_t type;              /* PG_MSG_COMMAND                   */
    int32_t  status;            /* 0 == success                     */
    char     text[1024];        /* status text (GET_STATUS) or ack  */
} pg_cmd_reply_t;

typedef struct {
    uint16_t type;              /* PG_MSG_PING                      */
} pg_ping_msg_t;

typedef struct {
    uint16_t type;              /* PG_MSG_PING                      */
    int32_t  status;            /* 0 == success                     */
    int32_t  age_ms[PG_SENSOR_COUNT]; /* age of newest sample; -1 none */
} pg_ping_reply_t;

typedef struct {
    uint16_t type;              /* PG_MSG_ALERT                     */
    uint16_t sensor;            /* sensor whose data went stale     */
} pg_alert_msg_t;

/* ------------------------------------------------------------------ */
/* Cross-thread state                                                  */
/* ------------------------------------------------------------------ */

/* Channel owned by the monitor thread; created in main() before any
 * thread starts so clients can ConnectAttach() immediately. */
extern int g_monitor_chid;

/* Fault-injection control.  This flag is the one deliberate exception
 * to "everything is a message": the hog thread must be able to notice
 * a stop request *while it is spinning*, when it cannot block in
 * MsgReceive().  It is written by the monitor thread (on command) and
 * by main() (for the --inject-fault CLI flag), and only ever read by
 * the fault thread.  All data paths — samples, commands, status — use
 * message passing; see fault.c for the full rationale. */
extern volatile int      g_fault_on;        /* 0 = off, 1 = hog running */
extern volatile uint64_t g_fault_until_ns;  /* monotonic stop time, 0 = none */

/* Thread entry points (one per .c file). */
void *pg_monitor_thread(void *arg);
void *pg_sensor_thread(void *arg);          /* arg = (void *)(intptr_t)sensor */
void *pg_resmgr_thread(void *arg);
void *pg_watchdog_thread(void *arg);
void *pg_fault_thread(void *arg);

/* Create a detached SCHED_FIFO thread at an explicit priority.
 * Implemented in main.c.  Returns 0 on success, -1 on failure. */
int pg_spawn(void *(*fn)(void *), void *arg, int prio, const char *name);

#endif /* PULSEGUARD_H */
