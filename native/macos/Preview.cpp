#include "Preview.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

void run_preview(const kp::FrameSink &sink, const std::atomic<bool> &stop, bool paced) {
  constexpr double fs = 20e6, offset = 1e6, lineUs = 572.0 / 9;
  const size_t count = std::lround(525 * lineUs * fs / 1e6);
  std::vector<kp::cf> iq(count);
  double phase = 0;
  for (size_t i = 0; i < count; ++i) {
    double lines = i * 1e6 / (fs * lineUs);
    const int half = static_cast<int>(2 * lines) % 525;
    const double t = (lines - std::floor(lines)) * lineUs;
    const double halfTime = std::fmod(t, lineUs / 2);
    double level = 0;
    if (half < 18) {
      const bool broad = half >= 6 && half < 12;
      if (halfTime < (broad ? lineUs / 2 - 4.7 : 2.3)) level = -2;
    } else if (t < 4.7) {
      level = -2;
    } else if (t >= 9.4 && t < 62.0) {
      level = 0.3 + 0.45 * static_cast<int>((t - 9.4) * 8 / (62.0 - 9.4));
    }
    phase = std::remainder(phase + 2*M_PI*(offset + level*1e6)/fs, 2*M_PI);
    iq[i] = {static_cast<float>(std::cos(phase)), static_cast<float>(std::sin(phase))};
  }
  kp::FrontEnd decoder(fs, offset, sink);
  auto start = std::chrono::steady_clock::now();
  uint64_t samples = 0;
  while (!stop.load()) {
    for (size_t pos = 0; pos < count && !stop.load();) {
      const size_t n = std::min<size_t>(8192, count - pos);
      decoder.feed(iq.data() + pos, n);
      pos += n;
      samples += n;
      if (paced) std::this_thread::sleep_until(start + std::chrono::duration<double>(samples/fs));
    }
  }
}
