# Video script (3 minutes)

Word for word, timed against the dashboard's **Run the demo** button, which
takes about 75 seconds. Spoken lines are in quotes. About 400 words at a normal
pace.

## Before recording

1. Start the dashboard and open <http://localhost:8765>. Press F11 for full screen.
2. Do one practice run of **Run the demo** so the QNX guest is warm.
3. Have a terminal ready with a QNX shell (`./scripts/vm.sh ssh`) for the `pidin` shot.
4. Record the screen at 1080p. Record the voice separately if that is easier,
   and line it up with the captions that appear at the top of the banner.

## 0:00 to 0:25. The problem

**Screen:** title card "Tether", then the How it works page.

> "Some people with epilepsy have an implant in their skull. It watches their
> brain and gives a tiny electrical pulse when a seizure starts. Today these
> devices run on simple fixed rules. Smarter software, like AI, could catch
> seizures better. But would you let an AI decide when to shock someone's
> brain?"

## 0:25 to 0:50. The idea

**Screen:** How it works page. Point at each box as it is named. Cut briefly to
the QNX shell showing `pidin` with `eeg`, `detector`, `guardian`, `stim` and
`supervisor`.

> "Tether lets you use the AI without trusting it. The AI detector can only ask
> for a pulse. A small guardian checks every request against fixed safety
> limits. And QNX, a real-time operating system, keeps them apart as separate
> programs, so the detector has no other way to reach the stimulator."

## 0:50 to 2:05. The demo

**Screen:** Live page. Click **Run the demo** at 0:50 and do not touch anything
else. The step captions appear at the top of the banner; say each line as its
caption appears.

| Demo clock | Caption on screen | Say |
| --- | --- | --- |
| 0 s | Demo: starting | "This is real brain data from a real patient, running live on QNX. The AI has never seen this recording." |
| about 14 s | Step 1, the seizure | "There is the seizure. A fast alarm gives one small pulse about a second in. Two seconds later the careful check confirms it, and the guardian allows the full treatment: five pulses and no more." |
| about 29 s | Step 2, go around the guardian | "Now we break the AI on purpose. It tries to reach the stimulator directly. QNX says permission denied." |
| about 35 s | Step 3, out-of-date data | "It uses old brain data. Refused." |
| about 39 s | Step 4, crash | "It crashes. A simple backup takes over at once, and the AI has to earn trust back." |
| about 45 s | Step 5, flood | "It floods the guardian with requests, and gets locked out." |
| about 56 s | Step 6, 10 times the current | "It asks for ten times the current. The guardian cuts it to the safe limit." |
| about 62 s | Step 7, low battery | "The battery runs low. Follow-up pulses are trimmed, but the first pulse for a seizure is always allowed." |
| about 68 s | Step 8, the log | "And every decision is sealed in a log. Change one line and the seals break." |

## 2:05 to 2:40. Why trust it

**Screen:** stay on the Live page with the numbers in the banner, then show the
results table in the README.

> "The guardian's slowest decision was about a millisecond, inside a hundred
> and twenty-five millisecond budget. On hours of recordings kept aside from
> training, the AI caught nine out of nine seizures across four patients, with
> the first pulse inside five seconds for eight of them. On two patients
> tested once after everything was frozen, the fixed rules missed three of
> four seizures and the AI missed none. A false alarm costs one
> small pulse, because the guardian holds back the rest until the seizure is
> confirmed."

Read the slowest decision off the banner on the day ("Worst decision") and say
that number. It has ranged from 0.4 to 1.3 ms on the emulator.

## 2:40 to 3:00. Honest limits and close

**Screen:** the "What is real and what is simulated" section, then the title
card with the repository link.

> "This is a research demo, not a medical device. The stimulator is simulated,
> the data is from four patients, false alarms are still too frequent, and
> the timings come from an emulator. What
> Tether shows is the pattern: put the clever part in a box, and let a small,
> simple guardian on QNX have the last word. Thank you."

## If a take goes wrong

- A step's banner is covered by another message: run the demo again, the order
  and timing are the same every time.
- The numbers in "Why trust it" must match what is on screen and in the README.
  If you retrain, update this script.
