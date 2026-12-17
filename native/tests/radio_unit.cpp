// Radio rules (the list of pilots, what is watched after a scan, USB faults, signal bars, gain): plain asserts,
// exit code.
#undef NDEBUG
#include <cassert>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>

#include "analog_gain.h"
#include "cores.h"
#include "picture_grade.h"
#include "rules.h"

#include <sched.h>

using namespace kp;

static Pilot A(double hz, float snr, int64_t seen) {
  Pilot p;
  p.kind = Kind::Analog, p.hz = hz, p.snr_db = snr, p.seen_ms = seen;
  return p;
}
static Pilot H(const char *name, double hz, float evm, int64_t seen) {
  Pilot p;
  p.kind = Kind::Hdz, p.hz = hz, p.name = name, p.evm_db = evm, p.seen_ms = seen;
  return p;
}
static const int64_t kNow = 1000000, kT0 = kNow - 1000;  // a scan that began a second ago

static void test_scan_nothing_ever() {
  std::vector<Pilot> list;
  merge_pilots(list, {});
  assert(list.empty() && next_watch(list, 0, Kind::Analog, kT0).hz == 0);
}

static void test_scan_nothing_keeps_watched_channel() {
  std::vector<Pilot> list{H("R1", 5658e6, -20, kNow - 120000)};
  merge_pilots(list, {});
  const Next n = next_watch(list, 5658e6, Kind::Hdz, kT0);
  assert(n.hz == 5658e6 && n.kind == Kind::Hdz && list.size() == 1);
}

static void test_scan_best_first() {
  std::vector<Pilot> list;
  merge_pilots(list, {H("R1", 5658e6, -15, kNow), H("R4", 5769e6, -20, kNow)});
  assert(list.size() == 2 && list[0].name == "R4" && list[1].name == "R1");
  const Next n = next_watch(list, 0, Kind::Analog, kT0);
  assert(n.hz == 5769e6 && n.kind == Kind::Hdz);
  std::vector<Pilot> an;
  merge_pilots(an, {A(5800e6, 20, kNow), A(5740e6, 40, kNow)});
  assert(an[0].hz == 5740e6 && next_watch(an, 0, Kind::Analog, kT0).hz == 5740e6);
}

static void test_scan_merge_rule() {
  std::vector<Pilot> list{H("R1", 5658e6, -20, 1000)};
  merge_pilots(list, {H("R1", 5658e6, -16, 2000)});  // much worse: keep the old reading, update when seen
  assert(list.size() == 1 && list[0].evm_db == -20 && list[0].seen_ms == 2000);
  merge_pilots(list, {H("R1", 5658e6, -18, 3000)});  // within 3 dB: the newer reading wins
  assert(list.size() == 1 && list[0].evm_db == -18 && list[0].seen_ms == 3000);
  std::vector<Pilot> an{A(5800e6, 30, 1000)};
  merge_pilots(an, {A(5801e6, 20, 2000)});  // the same pilot (within 4 MHz), much weaker
  assert(an.size() == 1 && an[0].snr_db == 30 && an[0].hz == 5800e6 && an[0].seen_ms == 2000);
  merge_pilots(an, {A(5801e6, 28, 3000)});
  assert(an.size() == 1 && an[0].snr_db == 28 && an[0].hz == 5801e6);
  merge_pilots(an, {A(5820e6, 28, 3000)});  // another pilot
  assert(an.size() == 2);
}

// One HDZero carrier is one pilot: the front end also locks, badly, 20 MHz beside a VTX (its signal is 27 MHz wide, so
// its edge is in the neighbour's passband: F1 and F2), and the scan visits both.
static void test_scan_hdz_edge_is_not_a_pilot() {
  std::vector<Pilot> list;
  merge_pilots(list, {H("F1", 5740e6, -21, kNow)});
  merge_pilots(list, {H("F2", 5760e6, -7, kNow + 40)});  // the next step of the same scan
  assert(list.size() == 1 && list[0].name == "F1" && list[0].evm_db == -21);
  list.clear();
  merge_pilots(list, {H("F1", 5740e6, -7, kNow)});       // the VTX on F2: the edge is seen first
  merge_pilots(list, {H("F2", 5760e6, -21, kNow + 40)});
  assert(list.size() == 1 && list[0].name == "F2");
  list.clear();
  merge_pilots(list, {H("R1", 5658e6, -20, kNow), H("R2", 5695e6, -8, kNow)});  // 37 MHz apart: two pilots
  assert(list.size() == 2);
  list.clear();
  merge_pilots(list, {H("F2", 5760e6, -8, kNow)});       // a pilot who was on F2 ten minutes ago stays listed (as old)
  merge_pilots(list, {H("F1", 5740e6, -21, kNow + 600000)});
  assert(list.size() == 2);
}

static void test_scan_prefers_watched_over_best() {
  std::vector<Pilot> list;
  merge_pilots(list, {H("R1", 5658e6, -22, kNow), H("R4", 5769e6, -15, kNow)});
  assert(next_watch(list, 5769e6, Kind::Hdz, kT0).hz == 5769e6);
  // the watched frequency as the other system is not that pilot: the best of this scan
  assert(next_watch(list, 5769e6, Kind::Analog, kT0).hz == 5658e6);
}

static void test_scan_old_pilots_not_auto_watched() {
  // nothing watched before, only a pilot an earlier scan saw: go idle
  std::vector<Pilot> list{H("R3", 5732e6, -20, kNow - 120000)};
  merge_pilots(list, {});
  assert(next_watch(list, 0, Kind::Analog, kT0).hz == 0 && list.size() == 1);
  // also when it is 20 s old: a scan for one system that finds nothing does not go to the other's pilot
  std::vector<Pilot> an{A(5800e6, 30, kNow - 20000)};
  assert(next_watch(an, 0, Kind::Hdz, kT0).hz == 0);
}

static void test_scan_back_to_blind_watch() {
  // watching a frequency nothing was found at, a scan finds nothing: watch it again, as the same system
  const Next n = next_watch({}, 5700e6, Kind::Hdz, kT0);
  assert(n.hz == 5700e6 && n.kind == Kind::Hdz);
  // a scan finds something else: that
  std::vector<Pilot> list;
  merge_pilots(list, {A(5800e6, 30, kNow)});
  assert(next_watch(list, 5700e6, Kind::Hdz, kT0).hz == 5800e6);
}

static void test_scan_drops_gone_channel() {
  // watched R1 before a rescan of both systems; this scan saw only an analog pilot: R1 is off the air
  std::vector<Pilot> list{H("R1", 5658e6, -20, kNow - 120000)};
  merge_pilots(list, {A(5800e6, 30, kNow)});
  assert(drop_gone(list, 5658e6, Kind::Hdz, kBoth, kT0));
  assert(list.size() == 1 && list[0].kind == Kind::Analog);
  assert(next_watch(list, 0, Kind::Hdz, kT0).hz == 5800e6);  // then the best of this scan
  // nothing seen at all: nothing to resume, go idle
  std::vector<Pilot> none{H("R1", 5658e6, -20, kNow - 120000)};
  assert(drop_gone(none, 5658e6, Kind::Hdz, kBoth, kT0) && none.empty() && next_watch(none, 0, Kind::Hdz, kT0).hz == 0);
  // a channel tuned by hand (never listed) that this scan didn't see either
  std::vector<Pilot> blind;
  assert(drop_gone(blind, 5700e6, Kind::Analog, kAnalog, kT0));
}

static void test_scan_keeps_channel_still_there_or_not_scanned() {
  // seen again in this scan: kept
  std::vector<Pilot> list{H("R1", 5658e6, -20, kNow - 120000)};
  merge_pilots(list, {H("R1", 5658e6, -21, kNow)});
  assert(!drop_gone(list, 5658e6, Kind::Hdz, kBoth, kT0) && list.size() == 1);
  // its system wasn't scanned (an analog-only rescan while on HDZero): kept
  std::vector<Pilot> h{H("R1", 5658e6, -20, kNow - 120000)};
  assert(!drop_gone(h, 5658e6, Kind::Hdz, kAnalog, kT0) && h.size() == 1);
  // nothing was watched: nothing to drop
  assert(!drop_gone(h, 0, Kind::Analog, kBoth, kT0) && h.size() == 1);
}

static void test_scan_both_systems() {
  // most bars first, HDZero before analog among equals
  std::vector<Pilot> list;
  merge_pilots(list, {A(5800e6, 40, kNow), H("R1", 5658e6, -23, kNow), A(5740e6, 20, kNow), H("R8", 5917e6, -14, kNow)});
  assert(list.size() == 4);
  assert(list[0].kind == Kind::Hdz && list[0].name == "R1" && list[1].hz == 5800e6);  // 4 bars each
  assert(list[2].hz == 5740e6 && list[3].name == "R8");                                // 2 bars, 1 bar
  // one carrier is one pilot: an analog sighting on an HDZero carrier seen in the same scan goes
  std::vector<Pilot> same;
  merge_pilots(same, {H("R1", 5658e6, -20, kNow)});
  merge_pilots(same, {A(5660e6, 30, kNow + 300)});
  assert(same.size() == 1 && same[0].kind == Kind::Hdz);
  // ... but an analog pilot found there minutes after the HDZero one was last seen stays (the VTX was changed)
  merge_pilots(same, {A(5660e6, 30, kNow + 120000)});
  assert(same.size() == 2);
}

static void test_fault_window() {
  FaultWindow f;
  f.add(0);
  f.add(1000);
  assert(!f.unstable(1000));
  f.add(2000);
  assert(f.unstable(2000));
  assert(!f.unstable(7001));
  f.clear();
  assert(!f.unstable(2000));
}

static void test_snr_bars() {
  assert(snr_bars(10) == 1 && snr_bars(15) == 2 && snr_bars(25) == 3 && snr_bars(35) == 4 && snr_bars(60) == 4);
}

static void test_evm_bars() {
  assert(evm_bars(-13) == 1);
  assert(evm_bars(-16) == 2);
  assert(evm_bars(-19) == 3);
  assert(evm_bars(-22) == 4);
  assert(evm_bars(-40) == 4);
  assert(evm_bars(-5) == 1);
}

// The picture's grade: a window's mean past the line is poor, back past the other line is ok again, in between it
// stays as it was; nothing changes while a window is open; weights count.
static void test_picture_grade() {
  PictureGrade lo(4.f, 6.f);  // lower is worse (analog sync_snr)
  lo.add(10, 1, 0), lo.add(10, 1, 600);
  assert(!lo.poor());
  lo.add(3, 1, 700), lo.add(3, 1, 1200);
  assert(lo.poor());
  lo.add(5, 1, 1300), lo.add(5, 1, 1800);
  assert(lo.poor());
  lo.add(7, 1, 1900), lo.add(7, 1, 2400);
  assert(!lo.poor());
  lo.add(3, 1, 2500), lo.add(3, 0, 2600);
  assert(!lo.poor());
  lo.reset(), lo.add(1, 1, 3000);
  assert(!lo.poor());
  PictureGrade hi(0.15f, 0.10f);  // higher is worse (HDZero damaged share)
  hi.add(0.f, 9, 0), hi.add(1.f, 1, 500);
  assert(!hi.poor());
  hi.add(1.f, 3, 600), hi.add(0.f, 1, 1100);
  assert(hi.poor());
  // no readings for a while (the picture was lost): what came before is forgotten, poor with it
  hi.add(1.f, 1, 1200);                       // a window opened before the gap ...
  hi.add(0.f, 1, 1200 + 3 * PictureGrade::kWindowMs);
  assert(!hi.poor());                         // ... is not closed with the readings after it
  hi.add(0.f, 1, 1200 + 4 * PictureGrade::kWindowMs);
  assert(!hi.poor());
}

static void test_hdz_channels() {  // what an HDZero scan visits: Raceband, the Lowband, E1, F1, F2, F4, by frequency
  assert(kHdzChannels.size() == 20);
  assert(std::string(kHdzChannels[0].first) == "L1" && kHdzChannels[0].second == 5362e6);
  assert(std::string(kHdzChannels[19].first) == "R8" && kHdzChannels[19].second == 5917e6);
  for (size_t i = 1; i < kHdzChannels.size(); i++) assert(kHdzChannels[i - 1].second < kHdzChannels[i].second);
  const auto has = [](const char *name, double hz) {
    for (const auto &c : kHdzChannels)
      if (std::string(c.first) == name) return c.second == hz;
    return false;
  };
  assert(has("R1", 5658e6) && has("L8", 5621e6) && has("E1", 5705e6) && has("F1", 5740e6) && has("F2", 5760e6) && has("F4", 5800e6));
}

// Android resets a thread's affinity when it moves the app between cpusets: keep_on_core puts it back.
static void test_keep_on_core() {
#ifdef __linux__
  const int c = fastest_core();
  assert(c >= 0);
  assert(keep_on_core(c));    // was on all cores: pinned now
  assert(!keep_on_core(c));   // already there: nothing to do
  assert(sched_getcpu() == c);
  cpu_set_t all;
  CPU_ZERO(&all);
  for (int i = 0; i < CPU_SETSIZE; i++) CPU_SET(i, &all);
  assert(sched_setaffinity(0, sizeof all, &all) == 0);  // what Android did to the front-end thread
  assert(keep_on_core(c));
  cpu_set_t now;
  assert(sched_getaffinity(0, sizeof now, &now) == 0);
  assert(CPU_COUNT(&now) == 1 && CPU_ISSET(c, &now));
  assert(sched_setaffinity(0, sizeof all, &all) == 0);
#else
  bool alone = true;
  assert(fastest_core(&alone) == -1 && !alone);
  assert(!keep_on_core(0));
  any_core();
#endif
}

// HDZero's front-end thread's pin (PinRule), a look every 0.1 s: on the fastest core while that core may run at its
// full clock, off it at the first look that finds the clock held back, back on once the clock has been whole for
// kBackLooks looks in a row; the debug switch forces it either way, and where no core is faster than the others there
// is no pin. The clocks are a Pixel 8 Pro's cpu8: 2914 MHz at the top, 2850, 2687 and 1885 as heat takes it down.
static void test_front_end_pin() {
  const auto share = [](double mhz) { return mhz / 2914; };
  const auto looks = [](PinRule r, int n, int mode, bool alone, double allowed) {
    for (int i = 0; i < n; i++) r = r.after(mode, alone, allowed);
    return r;
  };
  const int kBack = PinRule::kBackLooks;
  // a watch begun on a cool phone: pinned with its first look, and for as long as the clock is whole
  PinRule r = PinRule().after(-1, true, share(2914));
  assert(r.pinned);
  assert(looks(r, 1000, -1, true, share(2914)).pinned);
  assert(looks(r, 1000, -1, true, share(2850)).pinned);  // a step down the core's table, 2 %: still whole
  assert(PinRule::kFull > share(2687) && PinRule::kFull <= share(2850));
  // the clock held back (the runs that lost the picture were at 1885 to 2363): off at that look
  r = r.after(-1, true, share(1885));
  assert(!r.pinned);
  assert(!looks(PinRule().after(-1, true, 1), 1, -1, true, share(2687)).pinned);  // 8 % down is enough
  // whole again: not before kBackLooks looks in a row
  assert(!looks(r, kBack - 1, -1, true, share(2914)).pinned);
  assert(looks(r, kBack, -1, true, share(2914)).pinned);
  // a clock that comes and goes (a second whole, a look held back) never brings the pin back; nor does it flap
  PinRule edge = r;
  int changes = 0;
  for (int i = 0; i < 3000; i++) {
    const PinRule next = edge.after(-1, true, i % 11 == 10 ? share(2687) : share(2914));
    changes += next.pinned != edge.pinned;
    edge = next;
  }
  assert(!edge.pinned && changes == 0);
  // ... and one that is whole five seconds in six changes the pin once each way in those six
  edge = r, changes = 0;
  for (int i = 0; i < 3000; i++) {
    const PinRule next = edge.after(-1, true, i % 60 >= 50 ? share(2687) : share(2914));
    changes += next.pinned != edge.pinned;
    edge = next;
  }
  assert(changes >= 98 && changes <= 100);
  // a watch begun on a warm phone: not pinned until the clock has been whole that long
  r = PinRule().after(-1, true, share(1885));
  assert(!r.pinned && !looks(r, kBack - 1, -1, true, 1).pinned && looks(r, kBack, -1, true, 1).pinned);
  // a clock that cannot be read counts as whole (the caller gives 1), as before there was this rule
  assert(PinRule().after(-1, true, 1).pinned);
  // no core faster than the others: never by itself
  assert(!looks(PinRule(), 100, -1, false, 1).pinned);
  // forced: always, whatever the clock or the cores; never, likewise; and back to the rule, the first look decides
  assert(looks(PinRule(), 3, 1, true, share(1885)).pinned && looks(PinRule(), 3, 1, false, share(1885)).pinned);
  assert(!looks(PinRule(), 3, 0, true, 1).pinned && !looks(looks(PinRule(), 3, 1, true, 1), 1, 0, true, 1).pinned);
  assert(looks(looks(PinRule(), 3, 0, true, 1), 1, -1, true, 1).pinned);
  assert(!looks(looks(PinRule(), 3, 1, true, 1), 1, -1, true, share(1885)).pinned);
}

static void test_gain_control() {
  GainControl g(12, 49.4);
  assert(g.update(150) == 12 && g.update(86) == 12 && g.update(259) == 12);  // in range: nothing
  assert(g.update(75) == 18);    // 6 dB low
  assert(g.update(150) == 18);   // (the stretch a change falls in is the radio's to leave out: its stamps)
  assert(g.update(2) == 24);     // far too low: at most 6 dB up at a time
  assert(g.update(300) == 18);   // 6 dB high
  assert(g.update(1250) == 0);   // overloaded: 18 dB down, stopped by the bottom
  assert(g.update(150) == 0 && g.update(2000) == 0);  // nothing below the bottom
  GainControl hot(49.4, 49.4);   // the VTX comes on while the gain sits at the top: kTop, not the receiver's 49.4
  assert(hot.gain() == GainControl::kTop);
  assert(hot.update(1250) == 18);
  GainControl top(30, 49.4);
  assert(top.update(1) == 36 && top.update(1) == 36 && top.update(1) == 36);
  GainControl small(12, 20);     // a receiver whose top is under kTop: its own
  assert(small.update(1) == 18 && small.update(1) == 20);
  GainControl none(12, 0);       // a receiver without a gain range (the simulator)
  assert(none.update(1e4) == 0);
}

// A carrier of `size` counts turning through every phase, cut off at +-limit as the chip's converter does.
static std::vector<std::complex<float>> carrier(float size, float limit) {
  std::vector<std::complex<float>> v(8192);
  for (size_t i = 0; i < v.size(); i++) {
    const float p = 0.37f * static_cast<float>(i);
    v[i] = {std::clamp(size * std::cos(p), -limit, limit), std::clamp(size * std::sin(p), -limit, limit)};
  }
  return v;
}

// An analog watch's Auto gain (analog_gain.h, fpvDROID's rule) as watch_gain_analog drives it: banks every 5 ms of a
// carrier whose size at the top rung is `top` counts rms (15 dB less a rung down), less the DC line the chip adds,
// the stream held by the receiver's limiter at 1300. Starts at 30 dB; a strong signal goes down a rung after a second
// at the ceiling; a collapse takes it back up on a glance, two rungs from the bottom; a step down undone soon doubles
// the next wait.
static void test_analog_gain() {
  AnalogGain g;
  LevelReading level;
  int64_t t = 0;
  // fed until the gain changes or `ms` have gone by; true: it changed
  const auto feed = [&](float top, int64_t ms) {
    for (const int64_t end = t + ms; t < end; t += 5) {
      const float size = std::min(top * std::pow(10.f, float(g.db() - AnalogGain::kTop) / 20), 1300.f);
      std::vector<std::complex<float>> v = carrier(size, 1e9f);
      for (auto &x : v) x += std::complex<float>(10, -7);  // the chip's DC line: left out of the size
      LevelReading::Looked la;
      LevelReading::look(v.data(), v.size(), la);
      level.add(la, nullptr, t);
      bool changed = false;
      if (const auto gl = level.glance(t); gl && g.glanced(*gl, t)) changed = true;
      else if (const auto r = level.reading(t)) changed = g.read(r->size, r->len, t);
      if (changed) {
        g.forget();
        level.restart();
        return true;
      }
    }
    return false;
  };
  assert(g.db() == AnalogGain::kTop);
  assert(!feed(20, 3000) && g.db() == AnalogGain::kTop);  // weak: stays at the top
  assert(!feed(500, 3000));                               // strong but under the ceiling: stays
  int64_t t0 = t;
  assert(feed(5000, 3000) && g.db() == AnalogGain::kMid);  // at the ceiling: down a rung ...
  assert(t - t0 >= AnalogGain::kDownMs && t - t0 <= AnalogGain::kDownMs + 2 * LevelReading::kWindowMs + 10);
  t0 = t;
  assert(feed(5000, 3000) && g.db() == AnalogGain::kLow);  // ... and the next after its own second
  t0 = t;
  assert(feed(20, 1000) && g.db() == AnalogGain::kTop);    // a collapse (behind a wall): two rungs up ...
  assert(t - t0 <= 2 * LevelReading::kGlanceMs + 5);       // ... within a glance or two
  // that step up undid a step down within kBounceMs: the next wait down is twice as long
  t0 = t;
  assert(feed(5000, 5000) && g.db() == AnalogGain::kMid && t - t0 >= 2 * AnalogGain::kDownMs);
  // the size read is the carrier's alone, the DC line out (from the second reading on)
  LevelReading lr;
  std::vector<std::complex<float>> v = carrier(100, 1e9f);
  for (auto &x : v) x += std::complex<float>(30, 30);
  std::optional<LevelReading::Reading> r;
  for (int64_t tt = 0; tt <= 3 * LevelReading::kWindowMs; tt += 5) {
    LevelReading::Looked la;
    LevelReading::look(v.data(), v.size(), la);
    lr.add(la, nullptr, tt);
    if (auto x = lr.reading(tt)) r = x;
  }
  assert(r && std::fabs(r->size - 100) < 2);
}

// The chip's centre for an analog watch: beside the carrier at 40 MS/s, the nearest at 20.
static void test_analog_centre() {
  assert(analog_centre(5769e6, 40e6) == 5775e6);  // R4: 6 MHz under its centre
  assert(analog_centre(5769e6, 20e6) == 5770e6);
  for (double hz = 5362e6; hz <= 5945e6; hz += 0.5e6) {
    const double c = analog_centre(hz, 40e6), d = std::fabs(hz - c);
    assert(std::fmod(c, 5e6) == 0 && d >= 4.5e6 && d <= 7.5e6);
    assert(std::fabs(hz - analog_centre(hz, 20e6)) <= 2.5e6);
  }
}

int main() {
  test_analog_centre();
  test_gain_control();
  test_analog_gain();
  test_scan_nothing_ever();
  test_scan_nothing_keeps_watched_channel();
  test_scan_best_first();
  test_scan_merge_rule();
  test_scan_hdz_edge_is_not_a_pilot();
  test_scan_prefers_watched_over_best();
  test_scan_old_pilots_not_auto_watched();
  test_scan_back_to_blind_watch();
  test_scan_both_systems();
  test_scan_drops_gone_channel();
  test_scan_keeps_channel_still_there_or_not_scanned();
  test_snr_bars();
  test_fault_window();
  test_evm_bars();
  test_hdz_channels();
  test_picture_grade();
  test_keep_on_core();
  test_front_end_pin();
  std::puts("radio_unit: ok");
  return 0;
}
