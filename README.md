# PulseGuard

**A real-time patient-monitor core for QNX OS 8.0 — built to prove, with
numbers, that medical alarms meet their deadlines even when the machine is
under maximum load.**

PulseGuard simulates the software core of a bedside patient monitor:
heart rate, SpO2 and respiration sensors sampling on strict periods, a
monitor server evaluating alarm thresholds, a watchdog verifying that data
keeps flowing, and a `/dev/pulseguard` device for operators. Then it does
the thing most demos avoid: it **injects a fault** — a CPU-saturating hog
thread plus a scripted patient desaturation — and shows the alarm firing
*on time anyway*, with the jitter statistics to prove it.

> **Status:** source-complete. The pure logic (vitals simulation, alarm
> thresholds, jitter accounting) is unit-tested off-target
> (`make host-check`). The QNX target build requires the QNX SDP 8.0
> (free non-commercial licence) — see *Build & run* below.

---

## Why real-time matters here

A patient monitor is a promise: *if the patient's oxygen saturation falls,
someone is told within a bounded time.* On a general-purpose OS that bound
is statistical — under load, an alarm thread waits its turn like everyone
else. On QNX Neutrino, the bound is architectural:

- **Fixed-priority preemptive scheduling.** The alarm path (monitor,
  priority 30) preempts sensors (22–24), which preempt the operator
  interface (15), which preempts everything else — including a runaway
  CPU hog (priority 5). The hog runs *only* in time nobody else wants.
- **Synchronous message passing.** Sensors `MsgSend()` their samples to
  the monitor. While a client is blocked on the monitor, the monitor
  inherits the client's priority — priority inheritance is a property of
  Neutrino IPC itself, so low-priority `/dev` traffic can never mask a
  sensor sample.
- **Pulses and kernel timers** drive every periodic activity. No signals,
  no polling loops, no "sleep and hope".
- **Deadline instrumentation.** Every sensor measures its own wake-up
  lateness against its promised schedule using `ClockCycles()` and
  reports it with each sample. PulseGuard doesn't *claim* real-time
  behaviour; it prints the histogram.

## Architecture

```
            timer pulse            timer pulse            timer pulse
                │                      │                      │
          ┌─────▼─────┐          ┌─────▼─────┐          ┌─────▼─────┐
          │ HR sensor │          │SpO2 sensor│          │RESP sensor│
          │ prio 24   │          │ prio 23   │          │ prio 22   │
          │ 250 ms    │          │ 500 ms    │          │ 1000 ms   │
          └─────┬─────┘          └─────┬─────┘          └─────┬─────┘
                │ MsgSend(SAMPLE)      │                      │
                └──────────────┬───────┴──────────────────────┘
                               ▼
   /dev/pulseguard      ┌─────────────┐   PG_MSG_ALERT   ┌────────────┐
   (resmgr, prio 15) ────►│   MONITOR   │◄────────────────│  WATCHDOG  │
   cat / echo             │  prio 30    │   PG_MSG_PING    │  prio 26   │
        ▲                 │ owns ALL    │─────────────────►│ checks data│
        └─────────────────│ state; alarm│                  │ freshness  │
             GET_STATUS   │ evaluation; │                  └────────────┘
                          │ jitter stats│
                          └──────┬──────┘
                                 │ shared flag (documented exception)
                                 ▼
                          ┌─────────────┐
                          │  FAULT HOG  │  prio 5: saturates the CPU,
                          │             │  thrashes caches, and still
                          │             │  cannot delay an alarm
                          └─────────────┘
```

Design rules worth noticing:

- **Single-writer state.** Only the monitor thread ever touches patient
  state, so the data path needs no locks at all. Everything else is a
  message-passing client of the monitor — including the resource
  manager, which translates `read()`/`write()` on `/dev/pulseguard`
  into the same command messages the CLI path uses.
- **Reply before processing.** The monitor `MsgReply()`s to a sensor
  *before* evaluating its sample (from a local copy), so a thread that
  is itself on a deadline is never held up by bookkeeping.
- **Alarms are events, not noise.** The simulated vitals are clamped so
  they can *never* cross a threshold on their own. An alarm therefore
  always means something happened: an injection, an operator override,
  or a sensor going silent (the watchdog catches that case).

## The operator interface

No client program needed — just a shell on the target:

```sh
cat /dev/pulseguard                    # status snapshot + jitter summary
echo "inject on 30"  > /dev/pulseguard # 30 s fault injection
echo "inject off"    > /dev/pulseguard # stop early
echo "set spo2 85"   > /dev/pulseguard # force SpO2 to 85.0 % (alarm!)
echo "clear"         > /dev/pulseguard # drop all overrides
echo "silence"       > /dev/pulseguard # acknowledge alarms
./pulseguard --inject-fault 30         # same thing, from the CLI
```

## Build & run

### Toolchain

- **QNX SDP 8.0** (QNX Everywhere, free non-commercial licence via
  [myQNX](https://www.qnx.com/getqnx)), host: 64-bit Windows or Linux
  x86_64. Install through QNX Software Center.
- Target: **x86_64 QEMU** (no hardware required). Also builds for other
  SDP targets by changing `QNX_ARCH` in the Makefile.

### Build

```sh
source ~/qnx800/qnxsdp-env.sh     # puts qcc on PATH (Linux/WSL2 host)
git clone https://github.com/isah4u100/pulseguard.git
cd pulseguard
make                              # qcc -Vgcc_ntox86_64 → ./pulseguard
make host-check                   # optional: off-target logic tests (gcc)
```

### Run on QEMU (Quick Start Target Image route)

1. In QNX Software Center, install the **QNX 8.0 Quick Start Target
   Image for QEMU** package (`com.qnx.qnx800.quickstart.qemu`) and
   unpack it per its instructions (files land under
   `~/qnx800/images/qemu`).
2. Start the target:
   ```sh
   source ~/qnx800/qnxsdp-env.sh
   cd ~/qnx800/images/qemu/qemu
   mkqnximage --run               # serial console in this terminal
   ```
   On Windows, use the official QNX codelab *"Running the QSTI on QEMU
   using WSL"* — the flow is identical inside WSL2.
   For the most dramatic fault-injection demo, run QEMU with a single
   vCPU so the hog truly saturates the machine the monitor lives on.
3. Get the guest IP (`ifconfig` on the console, the QSTI welcome
   screen, or `mkqnximage --getip` from a second terminal) and copy
   the binary over:
   ```sh
   scp pulseguard qnxuser@<guest-ip>:~/
   ```
4. On the target console:
   ```sh
   chmod +x ~/pulseguard
   ./pulseguard
   ```
   In a second shell on the target, drive `/dev/pulseguard` as shown
   above. Stop with Ctrl+C.

### What you should see

```
[    1.0s] HR 72.1 bpm | SpO2 98.0 % | RESP 14.0 /min | alarms: none | fault: off
...
[   20.0s] fault injection ON — CPU hog released at priority 5, SpO2 desaturation scripted
[   27.0s] *** ALARM: SpO2 LOW — value 89.2 % ***
----- PulseGuard timing report (t=30 s) -----
  HR   n=116 mean=9us max=183us misses=0 buckets(us)[...]
  ...
```

*(Representative output; exact jitter figures depend on the host.)*

## Repository layout

```
include/   pulseguard.h (IPC contract, priorities), vitals.h, stats.h, timeutil.h
src/       main.c monitor.c sensors.c resmgr.c watchdog.c fault.c
           vitals.c stats.c timeutil.c (pure logic + clock)
tests/     host_smoke.c — off-target tests for the pure logic
docs/      codelab.md — full step-by-step tutorial
Makefile   qcc target build + `make host-check`
```

## QNX-specific technologies used

Neutrino message passing (`MsgSend`/`MsgReceive`/`MsgReply`) ·
pulses (`SIGEV_PULSE_INIT`, `timer_create`) · the dispatch framework
in the resource manager (`dispatch_create`, `dispatch_block`,
`dispatch_handler`) · the resmgr/iofunc framework
(`/dev/pulseguard`) · fixed-priority preemptive scheduling
(`SCHED_FIFO`, explicit pthread priorities) · priority inheritance via
synchronous IPC · `ClockCycles()` + system-page cycles-per-second for
latency instrumentation · `ChannelCreate`/`ConnectAttach`
(`_NTO_SIDE_CHANNEL`) · `mkqnximage` QEMU targets.

## Licence

MIT — see [LICENSE](LICENSE).
