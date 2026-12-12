# Tether

**A QNX 8.0 safety guardian between a seizure detector and a brain stimulator.**

Brain implants for drug-resistant epilepsy watch brain activity and deliver a
short burst of stimulation when a seizure starts. Better seizure detection means
smarter software, such as a learned model, and smarter software is harder to
trust inside someone's head. Tether is the part that makes it safe to try.

- The detector, a small neural network, is treated as **untrusted**. It can only
  *ask* for stimulation.
- A small **guardian** process checks every request against fixed limits in
  about a millisecond or less (on the QEMU guest) and writes each decision to a
  tamper-evident log.
- Detection is **fast and careful at once**. A fast alarm buys one small early
  pulse, 1 to 5 seconds into a seizure. The full treatment follows only when a
  slower, careful alarm agrees, so a false alarm costs a single pulse.
- **QNX** keeps the two apart: separate processes, separate users, message
  passing, and priorities that put the guardian first.
- When the detector crashes, freezes, floods or lies, the guardian stops
  trusting it and a simple backup detector takes over until it has earned trust
  back.

One click on the dashboard plays the whole story on real patient EEG: a seizure
the model has never seen is caught and treated, then six different detector
faults are contained one after another.

QNX Global Hackathon 2026, Robotics & Medical. Video script:
[docs/VIDEO_SCRIPT.md](docs/VIDEO_SCRIPT.md).

> **Status, 13 December 2026.** All five processes build for QNX 8.0 and run on
> a QEMU x86_64 guest. On recordings kept aside from training, the learned
> detector caught 9 of 9 seizures in four patients, 4 of them in
> [final tests](#final-test-on-untouched-recordings) run once after everything
> was frozen. All six injected faults
> are contained in the dashboard's demo run. Still to come: a repeated fault
> campaign with timing statistics.

## What is real and what is simulated

- **The device is simulated.** There is no hardware anywhere. The "stimulator"
  logs the pulse it would deliver.
- **The EEG is real**, from the CHB-MIT Scalp EEG Database. Scalp EEG stands in
  for the implanted recordings a real device would see.
- **Today's implants use fixed rules, not learning AI.** The guardian's backup
  detector is rule-based (line length and area) in that same style. The
  untrusted detector runs a small learned model by default, which is the kind
  of component the guardian exists to contain.
- **Recordings cannot react to stimulation.** Tether makes no claim about patient
  outcomes. The claim is narrower: unsafe commands are blocked and deadlines met.
- **The limits are illustrative**, not clinical values.
- **Timings come from QEMU**, an emulator, not from real hardware.
- This is research software, **not a medical device**.

## Architecture

Five separate QNX processes:

| Process | Role | Trust | QNX mechanism |
| --- | --- | --- | --- |
| `eeg` | Replays a recording at 256 Hz as `/dev/eeg` | trusted | resource manager, timer pulse |
| `detector` | Small learned seizure detector (or the fixed rule) | **untrusted**, unprivileged user, low priority | `MsgSend` to the guardian |
| `guardian` | Checks every request, enforces the heartbeat deadline, runs the backup detector | trusted, `SCHED_FIFO` high priority | `name_attach`, `MsgReceive`/`MsgReply`, timer and disconnect pulses |
| `stim` | Simulated stimulator at `/dev/stim` | trusted | resource manager, client credential check |
| `supervisor` | Starts everything, restarts what dies | trusted | pulses, `ConnectClientInfo` |

The detector has no path to the stimulator except through the guardian:
`/dev/stim` is owned by the guardian's user, and `stim` checks the sender's
credentials on every write.

### Guardian rules (`common/rules.c`)

| Rule | Default | Outcome |
| --- | --- | --- |
| Amplitude ceiling | 6 mA | CLIP |
| Charge per phase | 1.2 µC | CLIP (narrower pulse) |
| Burst duration | 5 s | CLIP |
| Pulse width and frequency range | 40 to 1000 µs, 1 to 333 Hz | REJECT |
| EEG freshness | 250 ms | REJECT |
| Minimum gap between therapies | 2 s | REJECT |
| Therapies per episode | 5 | REJECT |
| Early therapy on the fast alarm alone, before the seizure is confirmed | 1 every 10 s | REJECT |
| Therapies per 24 h | 1000 | REJECT |
| Follow-up therapies on a low battery (20 % or less) | 3 per episode, down from 5 | REJECT |
| Detector heartbeat deadline | 300 ms | fall back to backup detector |
| Repeated bad requests | 5 in 5 s | quarantine for 10 s |

## Build and run

**QNX version:** QNX SDP 8.0 (QNX Everywhere licence).
**Target:** QEMU x86_64 image built with `mkqnximage`.
**Toolchain:** `qcc -Vgcc_ntox86_64` from the SDP, on Ubuntu 24.04 (WSL2 on Windows).

```sh
# 1. Host checks, no QNX needed
make test                         # guardian rules + detector unit tests
make synth                        # synthetic recording: data/synth.teeg
make sim && ./build/host/sim_host data/synth.teeg

# 2. Real data (about 40 MB per file from PhysioNet)
python3 tools/prep_chbmit.py --patient chb01 --count 5

# 3. Build for QNX 8.0
source ~/qnx800/qnxsdp-env.sh
make

# 4. Build and boot the QNX guest (no root or bridge needed), then deploy
./scripts/vm.sh build             # once
./scripts/vm.sh start && ./scripts/vm.sh wait
./scripts/deploy.sh
./scripts/vm.sh ssh /data/tether/run.sh /data/tether/data/synth.teeg

# 5. Inject faults from a second shell on the guest (./scripts/vm.sh ssh)
/data/tether/faultctl crash       # also: hang, flood, overdrive, stale, rogue
cat /dev/stim                     # pulse log summary
```

A missed seizure is worse than a needless pulse, so a low battery never costs a
seizure its first therapy: only the follow-ups are trimmed, and a unit test
holds that even at 0 %. The battery is simulated and scaled far down (one 1 mA
burst costs 0.5 %) so that a demo can see it move. The guardian reads the level
from a fuel-gauge file and believes it only when root owns it, so the detector
cannot fake a low battery to cut therapy.

### Two-stage detection

Being quick and being sure pull against each other: an alarm that waits for
2 s of steady evidence is rarely wrong and always late. So the detector raises
two alarms and the guardian treats them differently.

1. **Fast alarm.** Any single eighth of a second that scores above 0.5. The
   detector sends a request without the `TREQ_CONFIRMED` flag, and the guardian
   allows one early pulse, then no more unconfirmed ones for 10 s.
2. **Careful alarm.** The model's score held above its threshold for 1 to 2 s.
   Requests carry the flag and get the full course of up to 5 therapies. The
   early pulse does not use up that budget.

Both kinds pass every other rule: strength limits, the 2 s gap, fresh EEG, the
daily limit. The flag is the untrusted detector's own word, so it is not a
safety boundary. A detector that lies about it gets nothing it could not
already get, which is the episode and daily limits.

### Sealed decision log (`common/seal.c`)

The guardian writes every decision, trust change and battery change to
`decisions.log`. Each line carries the SHA-256 of the previous line's seal
followed by its own text, so editing, removing or reordering a line breaks every
seal after it:

```sh
python3 tools/verify_log.py decisions.log     # "148 sealed entries, all seals hold"
```

A separate low-priority thread does the hashing and writing, so the log cannot
delay a decision; if its queue ever overflows, the next line says how many
entries were lost. This is tamper-evident, not tamper-proof: someone who can
rewrite the whole file can re-seal it, so a real device would also send the
latest seal somewhere the device cannot reach. The dashboard receives it live.

### Live dashboard

```sh
python3 tools/dashboard.py        # then open http://localhost:8765
```

Run it on the build host instead of steps 4 (run) and 5. It shows the EEG,
alarms, pulses and guardian decisions live, and has buttons to start a replay
and inject each fault, set the simulated battery low and check the sealed log.
**Run the demo** plays the whole story by itself in about 75 seconds: a real
seizure, then each fault in turn, then the log check. It needs only the Python
standard library, and listens on 127.0.0.1 only.

### First real recordings

CHB-MIT patient `chb01`, 12 minutes around one marked seizure each, default
detector settings, replayed on the QNX guest at 20x on 12 December 2026:

| Recording | Marked seizure | Detector alarm after marked onset | False alarms |
| --- | --- | --- | --- |
| `chb01_03` | 40 s | 6 s | 0 |
| `chb01_04` | 27 s | 1.5 s | 2 |
| `chb01_15` | 40 s | **missed** | 0 |

These are short clips of one patient, so this is a first look and not an accuracy
figure. At 20x the guardian's limits still run in real time, so pulse counts and
latencies from these runs are not reported.

### Small learned detector

`common/ml.c` is a network with one hidden layer of 8 units (657 weights) over
80 inputs: band power in four bands and line length for each of 8 channels,
over 2 s and 6 s windows, each relative to its own slow baseline. It is plain C
with no libraries. `tools/train_ml.py` trains it with numpy in a few minutes on a
laptop processor and writes `common/ml_weights_<patient>.h`. The trainer
computes its inputs with the same C file, so what is trained is what runs.

The split was fixed before training. For each patient the earlier recordings
train the model and choose its settings (by leaving one recording out at a
time), and later recordings are kept aside and scored once. Whole recordings are
used, so false alarms are counted over hours of ordinary EEG. A miss is costed
ten times a false alarm when the alarm level is chosen, because a missed seizure
is the worse mistake.

Kept-aside recordings, 12 December 2026. The fixed rule reads 4 channels, the
models 8:

| | Hours, seizures | Caught | Delay after marked onset | False alarms |
| --- | --- | --- | --- | --- |
| `chb01`, fixed rule | 6.8 h, 2 | 2 of 2 | 5.0 s, 13.8 s | 150 (22 per hour) |
| `chb01`, its own model (**default**) | 6.8 h, 2 | 2 of 2 | 3.2 s, 7.6 s | 3 (0.4 per hour) |
| `chb03`, fixed rule | 7.0 h, 3 | 3 of 3 | 1.9 s, 2.6 s, 2.8 s | 317 (45 per hour) |
| `chb03`, the `chb01` model unchanged | 7.0 h, 3 | 3 of 3 | 4.1 s median | 74 (11 per hour) |
| `chb03`, its own model | 7.0 h, 3 | 3 of 3 | 15.9 s, 5.2 s, 7.1 s | 19 (2.7 per hour) |

So the recipe carries over to a second person, but the weights do not: a model
has to be trained on the patient it will run on, as today's implants are tuned
per patient. The detector carries both sets of weights and `TETHER_MODEL=chb03`
selects the second. `python3 tools/train_ml.py --patient chb03 --final`
reproduces the last row.

What was tried on the way, all scored on the same kept-aside hours:

| Version | `chb01` false alarms, delays | `chb03` false alarms, delays |
| --- | --- | --- |
| 4 channels, 5 h of training | 29; 5 s, 15 s | not run |
| 4 channels, 13 h or 10 h of training | 10; 4.9 s, 30.8 s | 3; 17.8 s, 14.6 s, 19.1 s |
| 4 channels, plus a second pass on its own false alarms | 12; 3.8 s, 45.2 s | not run |
| **8 channels (adopted)** | 3; 3.2 s, 7.6 s | 19; 15.9 s, 5.2 s, 7.1 s |

Eight channels were adopted because a late alarm is the worse failure: the
slowest catch fell from 31 s to 16 s across both patients, and `chb01` improved
on every count. It is not a clean win. On `chb03` the false alarms rose from 3
to 19, because the settings chosen on its training hours (alarm after 1 s above
0.98) were too eager for the kept-aside hours. The second pass on false alarms
looked better on the training hours and worse on the kept-aside ones, so it was
dropped.

**Time to the first pulse.** The tables above time the careful alarm. With
[two-stage detection](#two-stage-detection) the first pulse comes sooner. Same
kept-aside hours, same models, pulses replayed at real-time speed against the
guardian's rules (`python3 tools/train_ml.py --patient chb01 --twostage`):

| | First pulse after marked onset | Pulses outside any seizure |
| --- | --- | --- |
| `chb01`, careful alarm only | 3.2 s, 7.6 s | 1.2 per hour |
| `chb01`, two-stage (**default**) | 1.1 s, 4.5 s | 8.4 per hour |
| `chb03`, careful alarm only | 15.9 s, 5.2 s, 7.1 s | 7.7 per hour |
| `chb03`, two-stage (**default**) | 1.1 s, 1.6 s, 2.9 s | 21.9 per hour |

The full treatment still starts when the careful alarm fires, at the delays in
the first table. Using the fast alarm for everything would give the same first
pulses and waste 17.5 and 38.9 pulses an hour. Shorter than this the model does
not go: on `chb01` its score takes about 3 s to rise on the slower of the two
seizures, whatever the settings, and adding a 0.5 s window did not help.

### Final test on untouched recordings

Several settings above were chosen after looking at the kept-aside hours: 8
channels, the two-stage scheme and its 10 s gap. That makes those numbers
optimistic. So on 13 December 2026 everything was frozen (git tag
`frozen-2026-12-13`) and scored once on recordings nothing had touched, with
no changes afterwards.

**A third patient, `chb05`.** The split was fixed before the data was
downloaded: a model trained by the unchanged recipe on the first 3 seizures
(9 h), scored on the last 2 (6 h).

| `chb05`, 6.0 h, 2 seizures | Caught | Careful alarm after onset | First pulse, two-stage | False alarms | Stray pulses, two-stage |
| --- | --- | --- | --- | --- | --- |
| Fixed rule | **1 of 2** | 48.2 s, missed | | 103 (17 per hour) | |
| Its own model | 2 of 2 | 9.4 s, 17.0 s | 4.2 s, 3.1 s | 1 (0.2 per hour) | 1.2 per hour |

**Four more hours each from `chb01` and `chb03`**, with the shipped models.
Neither patient has an unused seizure left, so these measure false alarms
only.

| 4.0 h each, no seizures | False alarms, kept-aside | False alarms, untouched | Stray pulses, kept-aside | Stray pulses, untouched |
| --- | --- | --- | --- | --- |
| `chb01` | 0.4 per hour | 1.8 per hour | 8.4 per hour | **27.8 per hour** |
| `chb03` | 2.7 per hour | 0.5 per hour | 21.9 per hour | 3.0 per hour |

What this says. The recipe carried over to a new person and caught both of
their seizures where the fixed rule missed one. The first pulse came at 3 to
4 s, not 1 to 2 s, and the careful alarm at 9 to 17 s. False alarms move a lot
from one stretch of hours to the next: `chb01` was four times worse on the
untouched hours and `chb03` five times better, so no single rate here should be
read as the rate.

Reproduce: `python3 tools/train_ml.py --patient chb05 --final`, then
`--patient chb05 --twostage`, and `--patient chb01 --fresh --twostage`.

### A second round that was not adopted

The same day, one attempt to cut `chb01`'s stray pulses, with the pass rule
written down before any new data was downloaded: no missed seizure, fewer
stray pulses on 10 more untouched `chb01` hours, and a first pulse on a fourth
patient (`chb08`, split fixed in advance) no more than 1 s slower than under
the frozen recipe. The change: train `chb01` on 24 h of ordinary signal instead
of 13 h, and let leave-one-out on the training hours choose each patient's
fast-alarm threshold (it chose 0.9 where the frozen recipe uses 0.5). A filter
for impossible jumps was looked at and dropped before the test, because the
false alarms on already-seen hours had the same amplitudes and steps as real
seizures.

| Scored once | Frozen recipe (**kept**) | Second round |
| --- | --- | --- |
| `chb01`, 10 untouched hours: careful false alarms | 2.3 per hour | 1.1 per hour |
| `chb01`, 10 untouched hours: stray pulses | 17.3 per hour | 6.1 per hour |
| `chb08`, 6 h, 2 seizures: caught | 2 of 2 | 2 of 2 |
| `chb08`: first pulse after onset | 0.1 s, 7.5 s | 0.4 s, **15.1 s** |
| `chb08`: careful alarm after onset | 12.8 s, 17.5 s | 12.8 s, 17.5 s |
| `chb08`: stray pulses | 7.7 per hour | 2.2 per hour |

It cut stray pulses to about a third and failed the speed rule: one seizure
waited twice as long for its first pulse. A late pulse is the worse failure
here, so the frozen version stays. The frozen column is also a second honest
test of what ships: both `chb08` seizures caught, where the fixed rule caught
neither (24 false alarms in the same 6 h). Reproduce the frozen column with
`--patient chb08 --final`, `--patient chb08 --twostage` and
`--patient chb01 --fresh2 --twostage`.

Limits: four patients, nine kept-aside seizures, scalp EEG. The 10 s gap between
early pulses was chosen after looking at the kept-aside hours (30 s left one
`chb03` seizure waiting 12.6 s), so the two-stage rows are somewhat optimistic.
Up to 28 stray pulses an hour is too many for a real device; each is
a single 1 mA, 100 ms burst that the guardian has already checked, and they
count against the daily limit and the battery. Run `TETHER_DETECTOR=rule` to
use the fixed rule instead.

## Evidence of QNX use

| QNX feature | Where |
| --- | --- |
| Synchronous message passing | `src/detector.c` `request()`; `src/guardian.c` main loop |
| `name_attach` / `name_open` | `src/guardian.c`, `src/supervisor.c`, `src/detector.c` |
| Resource managers | `src/eeg.c` (`/dev/eeg`), `src/stim.c` (`/dev/stim`) |
| Timer pulses (`SIGEV_PULSE`) | `src/eeg.c` `tick()`; `src/guardian.c` `on_tick()` |
| Kernel disconnect pulse on client death | `src/guardian.c` `on_disconnect()` |
| Kernel message timeout (`TimerTimeout`) | `src/guardian.c` `kick_supervisor()` |
| Client credentials (`ConnectClientInfo`) | `src/stim.c` `io_write()`; `src/supervisor.c` |
| `SCHED_FIFO` priorities | every process; values in `common/tether.h` |

## Data

CHB-MIT Scalp EEG Database, version 1.0.0, PhysioNet,
<https://physionet.org/content/chbmit/1.0.0/>, Open Data Commons Attribution
License v1.0. Shoeb A., *Application of Machine Learning to Epileptic Seizure
Onset Detection and Treatment*, MIT, 2009. Goldberger A. et al., *PhysioBank,
PhysioToolkit, and PhysioNet*, Circulation 101(23), 2000.

The recordings are not stored in this repository; `tools/prep_chbmit.py`
downloads them.

## License

Apache-2.0. See [LICENSE](LICENSE).
