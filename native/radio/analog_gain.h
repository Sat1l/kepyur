// fpvDROID radio: an analog watch's Auto gain. LevelReading reads the watched stream's size from the banks' samples;
// AnalogGain is the rule that picks one of three rungs from those readings. Whose the gain is, which banks are read,
// the hold at 40 MS/s and how a change reaches the chip are GainControl's (gain_control.h), as for HDZero's pick
// (hdz_gain.h). How the numbers below were chosen, trace by trace: docs/analog-gain.md.
//
// The rungs, kTop, kMid and kLow, 15 dB apart:
//   kTop (30 dB)  where every watch of a new carrier starts, and where a weak signal is received. MEASURED (Pixel 8
//                 Pro, 20 MS/s, a weak NTSC carrier at the noise, 2026-12-10): the receiver's noise seen from its
//                 input is 2.5 dB lower at 22 dB than at 15, 5.5 to 6 dB lower at 30 and no lower at 40. At 15 dB most
//                 of the noise is added after the gain (the converter and what follows); from 30 on it is the input's
//                 own, amplified. Those 6 dB were the difference between snow (15 dB: 1.9 % of lines locked) and a
//                 clear picture in colour (30 dB: 10 to 48 %).
//   kMid (15 dB), kLow (0 dB)  for a signal too strong for kTop, and for one too strong even for kMid (a
//                 transmitter close by).
// A gain too low costs the picture, and suddenly: a quad flown behind a wall loses 20 to 30 dB from one moment to the
// next, and a stream left at a low rung then is snow, where the pilot crashes. A gain too high costs colour: the
// stream is held at the receiver's ceiling, and at 20 MS/s that is 2 to 5 times the colour noise, with the picture
// still locked. So the gain goes UP at once, and DOWN after a second at the ceiling, backing off when a step down is
// undone soon.
//
// The sizes are the stream's (counts rms, less its DC line) at the rung in use. MEASURED on a model of a weak
// carrier (a strong recording scaled down into the receiver's noise at the rung and decoded, which draws the real weak
// recordings' pictures right; logs/rev40/impl/gain2.md): the receiver's noise is some 3 counts at kMid and kLow; the
// lock goes under 6 dB over it (7 counts); the picture is 1.5 times noisier than a clean one at 15 dB over it (18
// counts at kMid, 15 at kLow); at 24 dB (50 counts) luma is within 7 % of clean and the colour within 20 %.
// Up at once: a reading, or a glance of kGlanceMs, at most kDeep (18 counts: where the picture suffers at kMid) takes
// the gain up on the first look that shows it, two rungs from kLow. The glance is for the wall: a stream that has
// collapsed is answered within one to two glances and the chip's write, not a whole reading later. A 50 ms reading's
// own noise is a fraction of a dB at any of these sizes; what a single look can be fooled by is a multipath null
// (20 dB, 30 to 120 ms), and a null of a stream that the rung above would have over its ceiling (142 counts and over)
// reads under kDeep only for streams within 2 dB of that, where a needless step up costs little colour.
// Up soon: kUpReadings readings in a row (0.15 s) at most kUp. Three, because a null of up to 120 ms cannot fill
// three readings, and a fade that lasts longer is followed. What the quick step costs: a strong signal with short dips
// steps up with each of them, and the rung above then has it over the ceiling until the wait down has run (on the
// tests' model, a 25 dB dip of 0.3 s every 3 to 6 s keeps it over the ceiling 4 s of every 6 or more). That is
// colour noise, never a picture left at a low rung. kUp is where the rung above has room (x 5.62: 281 counts, 9 dB
// under kDown, so a stream that has just gone up does not stand near the line), and where the picture stops being
// clean (24 dB over the noise: up to there the rung above takes the colour back from 20-50 % more noise to clean). A
// higher line keeps more fade margin at a lower rung, but the glance already gives a collapse its step, and on the
// test traces a higher line cuts no time too low and only adds steps and time over the ceiling.
// Down after kDownMs: once the stream has stood at kDown or more for the wait (kDownMs at first), readings under kDown
// taking back kLeak times their time (a multipath null does not start the wait again), and a dip that the rung below
// would answer with a step up starting it again: such a signal needs this rung. kDownMs is twenty readings, so a
// blip over the ceiling or a null never makes a step; what it does let through is a pass close by the receiver (over
// the ceiling 1 to 3 s): a step down and one back up as the pass ends. With the step up at once that costs nothing,
// where a longer wait left the picture's colour at the ceiling for the whole pass. A step down undone by a step up
// within kBounceMs doubles the wait, up to kDownMaxMs, and a step down that holds kBounceMs has it back at kDownMs:
// laps of 2 s passes take steps for the first two or three, then none; a level that stays over the ceiling longer
// than kDownMaxMs at a time is followed down and up every time. kBounceMs is a little over kDownMaxMs: a step down
// that outlasts the longest wait was right.
// The ceiling, kDown: the chain does not clip at the converter: ahead of it a limiter on I and on Q holds the stream
// to some 1230 to 1380 counts rms (1260 at 40 MS/s), softly: linear to about 750 counts a component. MEASURED (Pixel
// 8 Pro, 2026-12-10; logs/rev40/impl/gain.md): luma hardly minds the limiter (px-20-30, 2.7 dB over: 4.7 levels of
// noise against 4.5 at 15 dB; the VTX next to the phone, 23 to 33 dB over: 6 to 13 % more), but at 20 MS/s the
// COLOUR does: in the picture's dark parts Cb 24.8 and Cr 19.6 levels of noise at 2.7 dB over, against 6.1 and 3.7 at
// 15 dB on the same carrier. A model of the limiter, put on the 15 dB recording at more and more gain, has the dark
// parts' colour noise as it was up to a stream of 780 counts, 3 % more at 860, 11 to 15 % at 940, 30 to 40 % at 1010
// and 65 to 80 % at 1080; it draws less than the real limiter does (16.5 against 24.8 at 2.7 dB over), so kDown is
// where the model shows nothing. The size is the reading: what is over the line is in the limiter whatever the rate.
//
// The readings leave the stream's own DC line out (each path's samples less their mean of the reading before). It
// is added after the gain, about 10 counts at every gain: 89 % of a weak stream's power at 15 dB, where the carrier
// and the noise are 3.5 counts rms. A reading is of both paths when both are in use, and the stronger path decides:
// the gain is the same for both (wifi-sdr writes each path's register in turn).
//
// Both are the radio's DSP thread's; the clock is the caller's, in ms of one steady clock.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace kp {

// The watched stream's size, from what was looked through of its banks: a reading every kWindowMs, and a glance
// every kGlanceMs in between, for a collapse alone. Each is the stronger path's rms, less its DC line.
class LevelReading {
public:
  static constexpr int64_t kWindowMs = 50;  // a reading of the stream (125,000 samples looked at, at 20 MS/s)
  static constexpr int64_t kGlanceMs = 10;  // a glance, for a collapse alone
  static constexpr int kStride = 8;         // every so many samples are looked at

  // What a reading is made from: a path's sums over the samples looked at, of I, of Q and of I^2 + Q^2, and how
  // many those were (the DC line is taken off in add(), from the sums).
  struct Looked {
    float s1r = 0, s1i = 0, s2 = 0;
    size_t n = 0;
  };
  // The samples looked at among the n at iq (the first, then every stride-th), added to `to` in their order. So a
  // bank can be looked through a stretch at a time, each stretch but the last a whole number of kStride samples,
  // or from its samples to look at picked out beforehand (stride 1): the sums are the ones of the whole bank looked
  // through at once, to the last bit.
  static void look(const std::complex<float> *iq, size_t n, Looked &to, size_t stride = kStride);

  // A bank's sums, path A's and path B's when both are in use (b: null for A alone), taken at t_ms.
  void add(const Looked &a, const Looked *b, int64_t t_ms);
  // The glance, when one is due at t_ms: its size. (Due or not, it is not given twice.)
  std::optional<float> glance(int64_t t_ms);
  // The reading, when one is due at t_ms: its size and how long it took; the next one begins.
  struct Reading {
    float size;
    int64_t len;
  };
  std::optional<Reading> reading(int64_t t_ms);
  // What was read goes (the DC lines stay): the next reading and glance begin with the next bank.
  void restart();

private:
  // A window's sums of |x - dc|^2 and their count.
  struct Window {
    double s2 = 0;
    size_t n = 0;
  };
  // One path: its reading's sums of I and Q (for the next DC line), its reading and glance, and its DC line.
  struct Path {
    double s1r = 0, s1i = 0;
    Window read, glanced;
    float dc_r = 0, dc_i = 0;
  };
  // The stronger path's rms over one of its windows; 0 with nothing looked at.
  float stronger(Window Path::*w) const;

  Path _path[2];
  int64_t _t0 = -1, _g0 = -1;  // when the reading, the glance, under way began (< 0: with the next bank)
};

// The rule: the rung for the carrier being watched, moved by the stream's glances and readings.
class AnalogGain {
public:
  static constexpr double kTop = 30, kMid = 15, kLow = 0;  // dB on wifi-sdr's scale (RxSettings::gain_db)
  static constexpr double kRung = 15;                      // dB from one to the next
  static constexpr float kDeep = 18;        // counts rms, less the DC line: the picture suffers, up at once
  static constexpr float kUp = 50;          // counts rms: the rung above has room (x 5.62: 281, 9 dB under kDown)
  static constexpr int kUpReadings = 3;     // readings in a row at most kUp before the gain goes up (0.15 s)
  static constexpr float kDown = 800;       // counts rms: at the ceiling from here
  static constexpr int64_t kDownMs = 1000, kDownMaxMs = 4000;  // at the ceiling this long before a step down
  static constexpr int kLeak = 2;              // a reading under kDown takes back this many times its time
  static constexpr int64_t kBounceMs = 5000;   // a step up this soon after a step down undoes it

  double db() const { return _db; }
  // A glance of the stream at t_ms. True: the gain has gone up.
  bool glanced(float size, int64_t t_ms);
  // A reading of the stream that took len ms, at t_ms. True: the gain has moved.
  bool read(float size, int64_t len, int64_t t_ms);
  // To kTop, and the wait down as at first. False: it was there.
  bool to_top();
  // What the readings counted goes: the gain has moved, the stream is a new one, or its readings move nothing.
  void forget();

private:
  // The step-up test, as it is for a stream `scale` times smaller (a rung down: kGrown): at once at most kDeep,
  // or after kUpReadings readings in a row (counted in `run`) at most kUp.
  static bool wants_up(float size, float scale, int &run);
  void step_up(float size, int64_t t_ms);

  double _db = kTop;
  int _low_n = 0;                // readings in a row at most kUp
  int _dip_n = 0;                // readings in a row that the rung below would have at most kUp
  int64_t _over_ms = 0;          // time at the ceiling, less what readings under it took back
  int64_t _down_ms = -1;         // when the gain last went down (< 0: never, or undone or held since)
  int64_t _down_wait = kDownMs;  // how long the stream must be at the ceiling
};

}  // namespace kp
