#pragma once

#include <optional>

// Host-clock seconds. A small delay gives frames that arrive in bursts room
// to play at their usual cadence. Bound the queue if bursts fill that room.
struct PlaybackTiming {
  static constexpr double delay = 0.040;

  std::optional<double> schedule(double now, double period) {
    if (next < now) next = now + delay;
    if (next > now + delay + period) return std::nullopt;
    const double pts = next;
    next += period;
    return pts;
  }

private:
  double next = -1;
};
