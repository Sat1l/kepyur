// Radio rules (the list of pilots, what is watched after a scan, USB faults, signal bars, gain): plain asserts,
// exit code.
#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>

#include "cores.h"
#include "rules.h"

#ifdef __linux__
#include <sched.h>
#endif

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

static void test_raceband() {
  assert(kRaceband.size() == 8);
  assert(std::string(kRaceband[0].first) == "R1" && kRaceband[0].second == 5658e6);
  assert(std::string(kRaceband[7].first) == "R8" && kRaceband[7].second == 5917e6);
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

static void test_gain_control() {
  GainControl g(12, 49.4);
  assert(g.update(150) == 12 && g.update(86) == 12 && g.update(259) == 12);  // in range: nothing
  assert(g.update(75) == 18);    // 6 dB low
  assert(g.update(1) == 18);     // the stretch after a change is skipped
  assert(g.update(150) == 18);
  assert(g.update(2) == 24);     // far too low: at most 6 dB up at a time
  g.update(150);
  assert(g.update(300) == 18);   // 6 dB high
  g.update(150);
  assert(g.update(1250) == 0);   // overloaded: 18 dB down, stopped by the bottom
  assert(g.update(150) == 0 && g.update(2000) == 0);  // no skip without a change
  GainControl hot(49.4, 49.4);   // the VTX comes on while the gain sits at the top
  assert(std::fabs(hot.update(1250) - 31.4) < 1e-9);
  hot.update(1250);
  assert(std::fabs(hot.update(900) - 15.4) < 1e-9);
  GainControl top(48, 49.4);
  assert(top.update(1) == 49.4 && top.update(1) == 49.4 && top.update(1) == 49.4);
  GainControl none(12, 0);       // a receiver without a gain range (the simulator)
  assert(none.update(1e4) == 0);
}

int main() {
  test_gain_control();
  test_scan_nothing_ever();
  test_scan_nothing_keeps_watched_channel();
  test_scan_best_first();
  test_scan_merge_rule();
  test_scan_prefers_watched_over_best();
  test_scan_old_pilots_not_auto_watched();
  test_scan_back_to_blind_watch();
  test_scan_both_systems();
  test_scan_drops_gone_channel();
  test_scan_keeps_channel_still_there_or_not_scanned();
  test_snr_bars();
  test_fault_window();
  test_evm_bars();
  test_raceband();
  test_keep_on_core();
  std::puts("radio_unit: ok");
  return 0;
}
