/*
 * resmgr.c — the /dev/pulseguard resource manager (priority 15).
 *
 * PulseGuard publishes a character device, /dev/pulseguard, using the
 * standard Neutrino resource-manager framework (dispatch + iofunc).
 * This is the operator interface, and it works with nothing but shell
 * tools — no client program to build or ship:
 *
 *   cat  /dev/pulseguard                 -> status snapshot
 *   echo "inject on 30" > /dev/pulseguard -> 30 s of fault injection
 *   echo "inject off"   > /dev/pulseguard
 *   echo "set spo2 85"  > /dev/pulseguard -> force SpO2 to 85.0 %
 *   echo "clear"        > /dev/pulseguard -> drop all overrides
 *   echo "silence"      > /dev/pulseguard -> acknowledge alarms
 *
 * The resource manager holds no state of its own.  Reads and writes
 * are translated into PG_MSG_COMMAND messages to the monitor server
 * (this thread is simply a MsgSend client of the monitor, exactly
 * like every other thread) — so the device can never observe a torn
 * or half-updated patient state, and the monitor's single-writer
 * invariant survives having a filesystem front end.
 *
 * The dispatch loop is single-threaded: /dev traffic is operator
 * traffic, it is never urgent, and one thread keeps the offset
 * bookkeeping for reads trivially correct.
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef __QNX__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>            /* strcasecmp */
#include <errno.h>
#include <sys/types.h>
#include <sys/stat.h>           /* S_IFCHR */
#include <unistd.h>
#include <pthread.h>
#include <sys/neutrino.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>          /* SETIOV */

#include "pulseguard.h"
#include "vitals.h"

static int g_coid_monitor = -1;         /* our connection to the monitor */

/* Snapshot cache for io_read().  Regenerated whenever a read starts at
 * offset 0 (i.e. a fresh `cat`), then served from the buffer so the
 * offset arithmetic of a multi-chunk read sees one consistent text. */
static char   g_snapshot[1200];
static size_t g_snapshot_len = 0;

/* Send one command to the monitor and copy out its reply. */
static int send_command(pg_cmd_msg_t *cmd, pg_cmd_reply_t *reply)
{
    if (g_coid_monitor == -1) {
        return -1;
    }
    memset(reply, 0, sizeof *reply);
    return MsgSend(g_coid_monitor, cmd, sizeof *cmd,
                   reply, sizeof *reply);
}

/* ------------------------------------------------------------------ */
/* io_read: serve the status snapshot.                                 */
/* ------------------------------------------------------------------ */
static int pg_io_read(resmgr_context_t *ctp, io_read_t *msg,
                      iofunc_ocb_t *ocb)
{
    int status;
    size_t nleft;
    int nbytes, nparts;

    if ((status = iofunc_read_verify(ctp, msg, ocb, NULL)) != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    if (ocb->offset == 0) {
        /* Fresh read: fetch a fresh snapshot from the monitor. */
        pg_cmd_msg_t cmd;
        pg_cmd_reply_t reply;

        memset(&cmd, 0, sizeof cmd);
        cmd.type = PG_MSG_COMMAND;
        cmd.cmd = PG_CMD_GET_STATUS;
        cmd.sensor = -1;
        if (send_command(&cmd, &reply) == -1) {
            return EIO;
        }
        strncpy(g_snapshot, reply.text, sizeof g_snapshot - 1);
        g_snapshot[sizeof g_snapshot - 1] = '\0';
        g_snapshot_len = strlen(g_snapshot);
    }

    nleft = (ocb->offset < (off_t)g_snapshot_len)
          ? g_snapshot_len - (size_t)ocb->offset : 0;
    nbytes = (msg->i.nbytes < (int)nleft) ? msg->i.nbytes : (int)nleft;

    if (nbytes > 0) {
        SETIOV(ctp->iov, g_snapshot + ocb->offset, nbytes);
        nparts = 1;
    } else {
        nparts = 0;                     /* EOF */
    }
    _IO_SET_READ_NBYTES(ctp, nbytes);
    ocb->offset += nbytes;
    return _RESMGR_NPARTS(nparts);
}

/* ------------------------------------------------------------------ */
/* io_write: parse and forward one operator command.                   */
/* ------------------------------------------------------------------ */
static int parse_sensor_name(const char *name)
{
    if (strcasecmp(name, "hr") == 0)   return PG_SENSOR_HR;
    if (strcasecmp(name, "spo2") == 0) return PG_SENSOR_SPO2;
    if (strcasecmp(name, "resp") == 0) return PG_SENSOR_RESP;
    return -1;
}

static int pg_io_write(resmgr_context_t *ctp, io_write_t *msg,
                       iofunc_ocb_t *ocb)
{
    int status;
    char buf[256];
    int nread;
    pg_cmd_msg_t cmd;
    pg_cmd_reply_t reply;
    char *tok, *saveptr = NULL;

    if ((status = iofunc_write_verify(ctp, msg, ocb, NULL)) != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    _IO_SET_WRITE_NBYTES(ctp, msg->i.nbytes);

    /* Read the client's data out of the message (it sits right after
     * the io_write_t header).  Commands are one short line; anything
     * longer is truncated to the buffer. */
    nread = (msg->i.nbytes < (int)sizeof buf - 1)
          ? msg->i.nbytes : (int)sizeof buf - 1;
    if (resmgr_msgread(ctp, buf, nread, sizeof msg->i) == -1) {
        return EIO;
    }
    buf[nread] = '\0';
    buf[strcspn(buf, "\r\n")] = '\0';   /* strip the trailing newline */

    memset(&cmd, 0, sizeof cmd);
    cmd.type = PG_MSG_COMMAND;
    cmd.sensor = -1;

    tok = strtok_r(buf, " \t", &saveptr);
    if (tok == NULL) {
        return _RESMGR_NPARTS(0);       /* empty write: nothing to do */
    }

    if (strcasecmp(tok, "inject") == 0) {
        char *mode = strtok_r(NULL, " \t", &saveptr);
        char *secs = strtok_r(NULL, " \t", &saveptr);

        if (mode != NULL && strcasecmp(mode, "on") == 0) {
            cmd.cmd = PG_CMD_INJECT_ON;
            cmd.duration_s = (secs != NULL) ? atoi(secs) : 0;
        } else if (mode != NULL && strcasecmp(mode, "off") == 0) {
            cmd.cmd = PG_CMD_INJECT_OFF;
        } else {
            return EINVAL;
        }
    } else if (strcasecmp(tok, "silence") == 0) {
        cmd.cmd = PG_CMD_SILENCE;
    } else if (strcasecmp(tok, "clear") == 0) {
        cmd.cmd = PG_CMD_CLEAR_OVERRIDES;
    } else if (strcasecmp(tok, "set") == 0) {
        char *name = strtok_r(NULL, " \t", &saveptr);
        char *val = strtok_r(NULL, " \t", &saveptr);
        int sensor = (name != NULL) ? parse_sensor_name(name) : -1;

        if (sensor == -1 || val == NULL) {
            return EINVAL;
        }
        cmd.cmd = PG_CMD_SET_OVERRIDE;
        cmd.sensor = sensor;
        /* Operator types natural units ("85"); the wire format is
         * value_x10 ("850"). */
        cmd.value_x10 = (int32_t)(strtod(val, NULL) * 10.0 + 0.5);
    } else {
        return EINVAL;                  /* unknown command */
    }

    if (send_command(&cmd, &reply) == -1) {
        return EIO;
    }
    if (reply.status != 0) {
        return reply.status;
    }
    return _RESMGR_NPARTS(0);
}

/* ------------------------------------------------------------------ */
/* Thread entry: build the dispatch framework and serve forever.       */
/* ------------------------------------------------------------------ */
void *pg_resmgr_thread(void *arg)
{
    dispatch_t *dpp;
    resmgr_attr_t resmgr_attr;
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    iofunc_attr_t attr;
    dispatch_context_t *ctp;

    (void)arg;

    g_coid_monitor = ConnectAttach(0, getpid(), g_monitor_chid, 0, 0);
    if (g_coid_monitor == -1) {
        perror("resmgr: ConnectAttach(monitor)");
        return NULL;
    }

    if ((dpp = dispatch_create()) == NULL) {
        perror("resmgr: dispatch_create");
        return NULL;
    }

    memset(&resmgr_attr, 0, sizeof resmgr_attr);
    resmgr_attr.nparts_max = 1;         /* we reply with at most 1 part */
    resmgr_attr.msg_max_size = 2048;    /* I/O msgs + write payloads    */

    /* Start from the iofunc defaults (open/close/stat/... all behave
     * like a well-mannered character device), then override the two
     * operations that make /dev/pulseguard more than a file. */
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                     _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = pg_io_read;
    io_funcs.write = pg_io_write;

    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    if (resmgr_attach(dpp, &resmgr_attr, PG_DEVICE_PATH, _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr: resmgr_attach");
        return NULL;
    }

    printf("resmgr: %s ready (try: cat %s)\n",
           PG_DEVICE_PATH, PG_DEVICE_PATH);
    fflush(stdout);

    ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            continue;                   /* interrupted; keep serving */
        }
        dispatch_handler(ctp);
    }
    return NULL;
}

#endif /* __QNX__ */
