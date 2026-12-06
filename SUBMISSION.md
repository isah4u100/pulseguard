# Devpost Submission — QNX Global Hackathon

**Deadline: 15 Dec 2026, 2:00 pm ET (20:00 WAT).**
Copy each field into the Devpost form at qnx.devpost.com. Placeholders in
⟨angle brackets⟩ need the final URLs once the repo and video are public.

---

## Project name

PulseGuard

## Elevator pitch (short description)

A real-time patient-monitor core for QNX OS 8.0 that proves — with live
jitter statistics, not adjectives — that medical alarms meet their
deadlines even while a fault-injection hog saturates the CPU.

## Category

**Robotics & Medical**

## Built with

`qnx-neutrino` · `qnx-sdp-8.0` · `c` · `qcc` · `neutrino-message-passing` ·
`resmgr` · `qemu` · `make`

## Project story (Description field)

### Inspiration

Every patient monitor makes the same promise: *if something goes wrong,
someone is told in time.* "In time" is the hard part. On a general-purpose
OS, an alarm is just another thread waiting for a timeslice — and under
load, "eventually" can be seconds late. In a hospital, seconds are the
whole story. We wanted to build the smallest system that takes that
promise seriously, and then attack it on camera.

### What it does

PulseGuard is the software core of a bedside patient monitor, running on
QNX OS 8.0 in QEMU (no hardware needed):

- Three simulated sensors — heart rate (250 ms), SpO2 (500 ms),
  respiration (1000 ms) — each a thread released by a kernel timer pulse
  on an exact deadline grid.
- A **monitor server** (priority 30) that receives every sample by
  synchronous message passing, owns all patient state, and evaluates
  alarm thresholds.
- A **watchdog** (priority 26) that pings the monitor every 2 s and
  raises a STALE alarm if any sensor's data stops flowing.
- A **resource manager** publishing `/dev/pulseguard`: `cat` it for a
  status snapshot; `echo "set spo2 85" > /dev/pulseguard` to force a
  value; no client software required.
- **Deadline instrumentation everywhere:** each sensor measures its own
  wake-up lateness with `ClockCycles()` and reports it with every sample;
  every 5 s the monitor prints a jitter histogram and a deadline-miss
  count per sensor.

Then the experiment: `echo "inject on 30" > /dev/pulseguard` releases a
priority-5 thread that saturates the CPU and thrashes the caches, while
the patient's SpO2 follows a scripted collapse to 83 %. On QNX the
conclusion is foregone — the hog is preempted by every real thread, the
SpO2 alarm fires the moment the threshold is crossed, and the jitter
report stays flat. The demo video shows exactly that.

### How we built it

Pure C, one process, five thread roles, and Neutrino primitives
throughout: `ChannelCreate`/`ConnectAttach`, `MsgSend`/`MsgReceive`/
`MsgReply`, `SIGEV_PULSE_INIT` + `timer_create` for all periodic work,
explicit `SCHED_FIFO` priorities via pthread attributes, the
resmgr/iofunc framework with the dispatch loop for `/dev/pulseguard`,
and `ClockCycles()` + the system page's cycles-per-second for timing.
The vitals simulation, alarm thresholds and jitter math are pure logic
in separate modules, unit-tested off-target with a host compiler
(`make host-check`), so the parts that must be right are verified even
before the target boots. Built with `qcc` from QNX SDP 8.0 for the
x86_64 QEMU target (`-Vgcc_ntox86_64`); run on the QNX Quick Start
Target Image via `mkqnximage --run`.

### Challenges we ran into

- **Measuring lateness honestly.** Comparing "now" to "when I last ran"
  hides drift. Each sensor anchors a deadline grid at start-up and
  advances it by exactly one period per pulse, so jitter is measured
  against the promised schedule — including recognising when pulses
  have coalesced after a stall.
- **Not blocking the patient on the paperwork.** The monitor replies to
  a sensor *before* evaluating its sample, and all printing happens on
  a 1 Hz tick or on alarm transitions, never per sample.
- **State without locks.** Making the monitor the single writer of all
  patient state removed every mutex from the data path — even the
  `/dev` front end is just another message-passing client.

### Accomplishments we're proud of

- An alarm path whose timing we can *show*: per-sensor jitter
  histograms and a zero-miss report while the CPU is pegged.
- Alarms that are always meaningful — simulated vitals are clamped so
  they can never trip a threshold by themselves; every alarm in the
  demo has a cause.
- A complete operator interface using nothing but `cat` and `echo`.

### What we learned

Priority is a design material. Once the priority map *is* the safety
argument (monitor > watchdog > sensors > interface > load), most
real-time bugs become visible in the diagram before they exist in code.
We also learned to distrust any real-time claim that doesn't ship its
own measurements — hence the histogram.

### What's next

Drive the sensors from a real data source (a replayed PhysioNet record
would do), add a second monitor process supervising the first over a
network-transparent MsgSend connection (Qnet), and port the target
from QEMU to a Raspberry Pi QSTI image to run the identical binary on
hardware.

## Evidence of QNX use (required explanation)

PulseGuard is not a POSIX program that happens to compile for QNX; its
core mechanisms exist only on Neutrino: synchronous message passing and
kernel pulses as the *only* IPC, the resmgr/iofunc framework for its
device, fixed-priority preemptive scheduling as its safety argument,
and `ClockCycles()`/system-page timing for its instrumentation. The
repo contains the `qcc` build (Makefile, `-Vgcc_ntox86_64`), QNX 8.0
build/run instructions, and the demo video shows it running on the
QNX 8.0 QEMU target.

## Bonus prize: Best use of QNX-specific Technologies

PulseGuard's design is a tour of what makes Neutrino different, each
used for the reason it exists:

| QNX technology | Where | Why |
|---|---|---|
| MsgSend/MsgReceive/MsgReply | sensors → monitor, resmgr → monitor, watchdog ↔ monitor | synchronous IPC; the server inherits the client's priority, so priority inheritance comes free |
| Pulses (SIGEV_PULSE_INIT, timer_create) | every periodic thread | kernel-timed release on an exact deadline grid; no signals, no polling |
| SCHED_FIFO fixed priorities (5–30) | whole process | the priority map is the safety case: alarm path > sensors > UI > injected load |
| Resource manager (resmgr/iofunc + dispatch) | /dev/pulseguard | a real Neutrino device: shell tools become the operator console |
| ClockCycles() + SYSPAGE qtime | sensors, monitor | cycle-accurate jitter instrumentation at register-read cost |
| ChannelCreate / ConnectAttach (_NTO_SIDE_CHANNEL) | all threads | private channels for timers, shared channel for the server |
| mkqnximage / QSTI | target | the official QNX 8.0 QEMU route, no hardware required |

## Bonus prize: Best Codelab / Tutorial

Codelab URL: ⟨URL of the rendered codelab — source in this repo at
`docs/codelab.md`; publish via GitHub Pages or the Devpost-provided
link and paste the final URL here⟩

The codelab walks a reader from a bare laptop to the full experiment:
licence and SDP install, building with `qcc`, booting the QSTI under
QEMU, copying the binary in, driving `/dev/pulseguard`, running the
fault-injection experiment, and reading the jitter report like an
engineer (with exercises: change a priority and predict the histogram
before you run it).

## Links

- **Public repo:** ⟨https://github.com/isah4u100/pulseguard⟩ (confirm final URL)
- **Demo video (< 3 min, public YouTube):** ⟨paste URL⟩
- **Licence:** MIT (LICENSE at repo root — detected by GitHub)

---

## Demo video shot script (< 3:00)

Record the laptop screen (QEMU console + a target shell). No music with
copyright issues; narration or captions as noted. Total ≈ 2:45.

| Time | On screen | Narration / caption |
|---|---|---|
| 0:00–0:15 | QEMU booting the QNX 8.0 QSTI; log in | Caption: "PulseGuard — a patient-monitor core on QNX OS 8.0, running in QEMU. No hardware." |
| 0:15–0:35 | `./pulseguard` starts; banner + thread list prints; 1 Hz vitals line scrolling | "Three sensors — heart rate, SpO2, respiration — each released by a kernel timer pulse, sending samples by message passing to a monitor at priority 30." |
| 0:35–0:55 | Second shell: `cat /dev/pulseguard` | "The operator interface is a QNX resource manager. `cat` gives status; `echo` gives control. No client app." |
| 0:55–1:20 | `echo "set spo2 85" > /dev/pulseguard`; console shows `*** ALARM: SpO2 LOW — value 85.0 % ***`; then `echo "clear" > /dev/pulseguard`, alarm clears | "Force SpO2 to 85 — the alarm fires immediately. Clear it." |
| 1:20–1:35 | Timing report scrolls past (5 s block) | "Every sensor reports its own wake-up jitter. Deadline misses: zero. Now we attack it." |
| 1:35–1:55 | `echo "inject on 60" > /dev/pulseguard`; hog message prints; (optional: `pidin` showing CPU busy) | "Fault injection: a priority-5 hog saturates the CPU and thrashes the caches — while the patient's SpO2 starts to collapse." |
| 1:55–2:20 | SpO2 line falling … 92, 90, 89 — `*** ALARM: SpO2 LOW ***` fires mid-load (profile crosses 90 % ≈7 s after injection starts) | "Under full load, the alarm still fires the moment the threshold is crossed. The hog only ever runs in time nobody else wants." |
| 2:20–2:45 | `echo "inject off" > /dev/pulseguard`; next timing report: misses still 0, jitter flat | Caption: "Deadlines held under load. That's what real-time means. PulseGuard — MIT, link in description." |

**Recording checklist:** QEMU with 1 vCPU for the strongest effect ·
terminal font large · run `./pulseguard --run-seconds 300` not needed —
plain `./pulseguard` · rehearse the `set spo2` beat once so the alarm
lands inside the shot · keep total under 3:00 (judges may not watch
past it) · upload as **Public** on YouTube.

---

## Submission checklist (against the official requirements)

- [ ] Public repo with source + build/run instructions (QNX 8.0, QEMU x86_64, qcc) — README.md
- [ ] OSI licence detectable at repo root — LICENSE (MIT)
- [ ] Text description with Evidence-of-QNX-use — above
- [ ] Demo video < 3 min, public YouTube, running on the QEMU target — shot script above
- [ ] Category selected: **Robotics & Medical**
- [ ] Codelab URL in the bonus field — docs/codelab.md (publish, then link)
- [ ] Project created within 2 Nov – 15 Dec 2026 window — yes, Dec 2026
