// Which core a thread runs on. Android resets a thread's affinity whenever it moves the app between cpusets
// (seen on the vivo X200 Pro around the USB permission dialog), so a pin has to be re-applied, not set once.
#pragma once

namespace kp {

// The core with the highest cpufreq max frequency (the phone's X925), -1 if cpufreq is not readable.
// alone: whether no other core is as fast (a Quest 3S has four alike); top_khz: that frequency.
int fastest_core(bool *alone = nullptr, long *top_khz = nullptr);
// The clock cpu may run at now (cpufreq's scaling_max_freq, which a phone lowers as it warms), kHz; -1 unreadable.
long allowed_khz(int cpu);

// Whether HDZero's front-end thread is pinned to the fastest core: decided again at every look (ten a second) from
// the debug switch and from the clock that core may run at (fpvDROID's, 7e85302). Android keeps the USB stream thread
// on that core too, so pinned the two share it; at its full clock that fits, but a phone lowers the clock it allows as
// it warms, and at 1.9 to 2.4 GHz (a Pixel 8 Pro's 2.91) two of five runs pinned had a storm of lost banks where
// unpinned ones held 60 fps. So the thread is pinned only while the core is allowed kFull of its top clock or more, let
// off at the first look that finds less, and pinned again after kBackLooks looks in a row with the clock whole.
struct PinRule {
  static constexpr double kFull = 0.95;  // of the core's top clock (cpuinfo_max_freq)
  static constexpr int kBackLooks = 50;  // 5 s
  bool pinned = false;
  int whole = kBackLooks - 1;  // looks in a row that found the clock whole (as made: the first look decides)

  // The rule one look on. mode: Radio::set_pin (1 always, 0 never, -1 by the clock); alone: one core is faster than
  // all the others; allowed: the clock that core may run at now, as a share of its top (1 where it cannot be read).
  PinRule after(int mode, bool alone, double allowed) const;
};
// Pin the calling thread to `cpu` unless it already is pinned there alone. True when it changed the affinity.
bool keep_on_core(int cpu);
// The calling thread back on every core.
void any_core();

}  // namespace kp
