# PulseGuard: Build a Real-Time Patient Monitor on QNX 8.0

**Duration:** about 90 minutes (plus SDP/QSTI download time)
**Level:** intermediate — you should be comfortable in a C file and a shell
**You will build:** a multi-threaded QNX Neutrino application that samples
simulated vital signs on strict deadlines, evaluates medical alarms,
publishes a `/dev` control device, and then survives a deliberate CPU
fault-injection attack with its deadlines intact — proven by its own
jitter statistics.

**What you need**

- A 64-bit Windows or Linux x86_64 computer (on Windows we'll work inside
  WSL2, exactly as in QNX's own QSTI codelab)
- A free myQNX account and the QNX SDP 8.0 non-commercial licence
- ~25 GB free disk (SDP + QEMU quick-start image) and patience for the
  downloads
- No hardware. The target is QEMU.

---

## Step 1 — Get the licence and the SDP

**Duration:** 15 min + downloads

1. Go to <https://www.qnx.com/getqnx> and create a myQNX account.
2. Sign in and accept the **QNX SDP 8.0 non-commercial licence**
   (QNX Everywhere). In the myQNX License Manager, **deploy** the
   licence to your account. (Entitlement can take up to ~30 minutes to
   appear — start this first and read ahead while you wait.)
3. Download and install **QNX Software Center** from myQNX, sign in
   inside it, and install:
   - **QNX Software Development Platform 8.0**
   - **QNX 8.0 Quick Start Target Image for QEMU**
     (package `com.qnx.qnx800.quickstart.qemu`)
4. On Ubuntu/WSL2, also install QEMU:
   ```bash
   sudo apt update && sudo apt install -y qemu-system-x86 build-essential git
   ```

> **Checkpoint:** `ls ~/qnx800/qnxsdp-env.sh` exists, and
> `ls ~/qnx800/images/qemu` shows the unpacked QSTI folder.

## Step 2 — Clone and read the code before you build it

**Duration:** 10 min

```bash
git clone https://github.com/isah4u100/pulseguard.git
cd pulseguard
```

Skim in this order — the architecture fits on one screen:

1. `include/pulseguard.h` — the whole IPC contract: priorities, message
   types, wire structs. Notice the priority map: monitor 30, watchdog
   26, sensors 24/23/22, resmgr 15, hog 5. *That ordering is the safety
   argument of the entire program.*
2. `src/sensors.c` — a thread that waits for a timer pulse, measures
   its own lateness, and `MsgSend()`s a sample.
3. `src/monitor.c` — the server. It replies to samples *before*
   processing them, owns all state, and prints a timing report every
   5 seconds.
4. `src/resmgr.c` — how `cat /dev/pulseguard` becomes a message to the
   monitor.

## Step 3 — Test the logic without a target

**Duration:** 5 min

The vitals simulation, alarm thresholds and jitter math are pure C.
Verify them on your host first:

```bash
make host-check
```

Expected ending:

```
sample report line: HR   n=102 mean=313us max=30000us misses=1 ...
HOST SMOKE: PASS
```

The test proves, among other things, that simulated vitals can *never*
trip an alarm by themselves — in PulseGuard an alarm always has a
cause. Remember that property; the experiment in Step 7 depends on it.

## Step 4 — Cross-compile with qcc

**Duration:** 5 min

```bash
source ~/qnx800/qnxsdp-env.sh
make
file pulseguard
```

Expected: `pulseguard: ELF 64-bit LSB executable, x86-64, ...` built by
`qcc -Vgcc_ntox86_64`. If `qcc` is not found, your SDP environment is
not sourced in this shell — re-run the `source` line.

## Step 5 — Boot QNX 8.0 under QEMU

**Duration:** 10 min

```bash
source ~/qnx800/qnxsdp-env.sh
cd ~/qnx800/images/qemu/qemu
mkqnximage --run
```

The terminal becomes the target's serial console. Log in as the QSTI
user shown on the welcome screen. In a **second** host terminal, get
the guest address:

```bash
cd ~/qnx800/images/qemu/qemu && mkqnximage --getip
```

> **Tip for Step 7:** the fault-injection demo is most dramatic on a
> single-CPU guest, where the hog truly owns the whole machine whenever
> it runs. If your QEMU launch gives you a CPU-count option, pick 1.

## Step 6 — Run PulseGuard on the target

**Duration:** 5 min

From the host:

```bash
scp /path/to/pulseguard/pulseguard qnxuser@<guest-ip>:~/
```

On the target console:

```bash
chmod +x ~/pulseguard
./pulseguard
```

You should see the thread banner, then one line per second:

```
[    1.0s] HR 72.1 bpm | SpO2 98.0 % | RESP 14.0 /min | alarms: none | fault: off
```

Open a second target shell (another console or an ssh session) — you
will drive the experiment from there so the monitor's output stays
visible in the first.

## Step 7 — The experiment: alarms under fire

**Duration:** 15 min

**7a. Meet the device.** In shell 2:

```bash
cat /dev/pulseguard
echo "set spo2 85" > /dev/pulseguard
```

Shell 1 immediately prints:

```
*** ALARM: SpO2 LOW — value 85.0 % ***
```

A plain `echo` just raised a medical alarm, because `/dev/pulseguard`
is a Neutrino resource manager translating writes into messages to the
monitor. Clear it:

```bash
echo "clear" > /dev/pulseguard
```

**7b. Check the baseline.** Watch shell 1 for a timing report (every
5 s). Note the `misses=` counts: zero, and the jitter histogram piled
into the smallest buckets. This is the system at peace.

**7c. Inject the fault.**

```bash
echo "inject on 30" > /dev/pulseguard
```

Two things happen at once: a priority-5 thread starts saturating the
CPU (check with `pidin` — the machine is *busy*), and the patient's
SpO2 begins a scripted collapse, about 1.2 %/s. Roughly 7 seconds in:

```
*** ALARM: SpO2 LOW — value 89.x % ***
```

**7d. Read the verdict.** Wait for the next timing report. The CPU was
pegged, the patient crashed — and the miss count is still zero, because
every real thread in the system outranks the hog and preempts it the
instant it becomes ready. *That* is the difference between "fast" and
"real-time", measured rather than asserted.

## Step 8 — Exercises

1. **Break it on purpose.** Edit `include/pulseguard.h`: drop
   `PG_PRIO_MONITOR` to 4 — *below* the hog. Rebuild, rerun Step 7c.
   Predict the timing report first; then look. (Restore 30 after.)
2. **Tighten a deadline.** Change the miss budget in `monitor.c` from
   10 % of period to 1 %. Does the baseline run still report zero
   misses under QEMU? What does that tell you about the difference
   between an emulated and a hardware target?
3. **Add a sensor.** A temperature sensor at 2000 ms, priority 21,
   alarm above 38.5 °C. The changes stay contained: a new id and
   period in `pulseguard.h`, a row in the generator tables and a
   threshold in `vitals.*`, and one more term in the monitor's alarm
   gate. Notice what does *not* change: the IPC contract, the
   watchdog, the device, and the timing machinery all scale by
   `PG_SENSOR_COUNT` already.
4. **Silence properly.** `PG_CMD_SILENCE` currently only acknowledges.
   Give it a real 120 s silence window: alarms stay visible in
   `cat /dev/pulseguard` but do not re-print until the window expires
   or a *new* alarm bit rises.

## Wrap-up

You built a Neutrino application the way Neutrino applications are
meant to be built: message passing as the only IPC, pulses for time,
priorities as a safety argument, a resource manager for the outside
world, and instrumentation that turns "it's real-time" from a claim
into a measurement. The same binary, unchanged, will run on a
Raspberry Pi QSTI image — the QEMU target was never a shortcut, just a
convenience.

**Further reading:** QNX docs for this project live at
<https://www.qnx.com/developers/docs/8.0/> — start with the
*Programmer's Guide* chapters "Interprocess Communication" and
"Writing a Resource Manager", and the Library Reference entries for
`MsgSend()`, `timer_create()` and `ClockCycles()`.
