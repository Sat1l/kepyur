# Analog Auto gain: how its numbers were chosen

The rule is in `native/radio/analog_gain.h`, with the hardware measurements behind each number: the receiver's
noise at each gain, the limiter's ceiling, the colour it costs. This page keeps what the test traces gave for the
choices between candidate numbers (PR 95, December 2026). The traces are `native/tests/gain_tests.cpp`:
`kp_gain_tests --show` prints each one's steps and its time too low and too high. The figures are as measured
then, and a change to the traces or the rule moves them.

## The quick step up (kUpReadings, 0.15 s)

A strong signal with short dips steps up with each of them, and the rung above then has it over the ceiling until
the wait down has run. On the tests' model with 25 dB dips of 0.3 s:

- a dip every 6 s takes 2 steps a dip (the wait down backed off to kDownMaxMs: over the ceiling 4 s of every 6);
- a dip every 3 or 4 s holds the gain a rung too high (each dip starting the wait down again: over the ceiling some
  90 % of the time).

That is colour noise, never a picture left at a low rung. A wait of a second there took 1 or 2 steps in all, but
stepped up 0.85 s later on the laps and swings. The user kept 0.15 s (2026-12-13).

## The up line (kUp, 50 counts)

A higher line keeps more fade margin at a lower rung, but the glance already gives a collapse its step. On the test
traces a line of 70, 100 or 140 cuts no time too low and only adds steps and time over the ceiling:

- a strong signal (+9) with 20 dB fades: 24 steps and 86 s over the ceiling in 2 min at 70, against 1 step and 1 s
  at 50;
- a level swinging -8 / +8 dB (at 100): 4 to 50 steps in 10 min, against 1.

## The wait down (kDownMs 1 s, kDownMaxMs 4 s, kBounceMs 5 s)

Against the 3 s that doubled to 48 s (30 s to count as held), on the test traces:

- 55 % less time over the ceiling (2125 -> 961 s on the 79 traces of the rule);
- the same time too low (0.4 s: the chip's late writes and the glances);
- twice the steps (153 -> 326: passes, laps, swings and strong signals with deep fades step where they waited).

The candidates around it:

- 0.5 s takes another 9 % off the time over the ceiling for 5 % more steps (6 to 8 for the laps, against 4 to 5);
- 2 s keeps 28 % more of it;
- a ceiling of 8 s has 11 % fewer steps and 1 % more time over it, one of 2 s steps for every lap;
- 10 or 30 s to count as held keep 7 or 19 % more.
