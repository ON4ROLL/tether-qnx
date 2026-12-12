# Tether

**A QNX 8.0 safety guardian between a seizure detector and a brain stimulator.**

Responsive neurostimulators are implants for drug-resistant epilepsy. They watch
brain activity and deliver a short burst of stimulation when a seizure starts.
Tether is the small trusted part of such a device: an untrusted detector can only
*ask* for stimulation, and a high-priority guardian process checks every request
against hard limits and a response deadline. When the detector crashes, stalls or
misbehaves, the guardian stops trusting it and falls back to its own backup
detector.

QNX Global Hackathon 2026, Robotics & Medical.

> **Status: work in progress.** All five processes build for QNX 8.0 and run on
> a QEMU x86_64 guest. All six injected faults were exercised once on
> 12 December 2026 with a **synthetic** recording. Three real recordings were
> replayed the same day: the detector caught 2 of 3 seizures, with 2 false alarms
> (see [First real recordings](#first-real-recordings)). Tuning, more recordings
> and a repeated fault campaign with timing statistics are still to come.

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
| Therapies per 24 h | 1000 | REJECT |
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

### Live dashboard

```sh
python3 tools/dashboard.py        # then open http://localhost:8765
```

Run it on the build host instead of steps 4 (run) and 5. It shows the EEG,
alarms, pulses and guardian decisions live, and has buttons to start a replay
and inject each fault. It needs only the Python standard library, and listens on
127.0.0.1 only.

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

`common/ml.c` is a network with one hidden layer of 8 units (337 weights) over
40 inputs: band power in four bands and line length, per channel, each relative
to its own slow baseline. It is plain C with no libraries. `tools/train_ml.py`
trains it with numpy in under a minute on a laptop processor and writes
`common/ml_weights.h`. The trainer computes its inputs with the same C file, so
what is trained is what runs.

The split was fixed before training: five recordings of patient `chb01` to
train and choose settings (by leaving one out at a time), and the two latest
recordings kept aside and scored once. Whole recordings were used, so false
alarms are counted over ordinary EEG too.

| Kept-aside recordings (1.6 h, 2 seizures) | Caught | Delay after marked onset | False alarms |
| --- | --- | --- | --- |
| Fixed rule | 2 of 2 | 5.0 s, 13.8 s | 15 |
| Learned model | 2 of 2 | 4.2 s, 15.1 s | 4 |

On the five training recordings, each scored by a model that had not seen it
(three random starts, so 15 seizure tests over 15 h): the model caught 15 of 15
with 1.2 false alarms per hour and a median delay of 5.6 s; the rule caught 4 of
5 with 4.2 per hour and a median delay of 2.7 s.

Limits: one patient, seven seizures, scalp EEG, and the model is trained on the
same patient it is tested on. Two to four false alarms per hour is far too many
for a real device. The model is slower than the rule on some seizures. Run
`TETHER_DETECTOR=rule` to use the fixed rule instead.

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
