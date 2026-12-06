#include "../macos/PlaybackTiming.h"
#include "../macos/Preview.h"
#include <chrono>
#include <cmath>
#include <cstdio>

int main() {
  PlaybackTiming timing;
  const double period = 1.0 / 90;
  const auto first = timing.schedule(1.0, period);
  const auto burst = timing.schedule(1.001, period);
  const auto overflow = timing.schedule(1.002, period);
  const auto recovery = timing.schedule(1.25, period);
  if (!first || !burst || overflow || !recovery || std::abs(*first - 1.04) > 1e-6 ||
      std::abs(*burst - *first - period) > 1e-6 || std::abs(*recovery - 1.29) > 1e-6) {
    std::fputs("Playback cadence, queue bound or rebuffer delay failed\n", stderr);
    return 1;
  }
  std::atomic<bool> stop{false};
  int fields = 0, correct = 0;
  auto started = std::chrono::steady_clock::now();
  run_preview([&](const kp::Frame &f) {
    ++fields;
    // The test card rises from left to right. Ignore blanking and the acquisition interval.
    if (f.width == 720 && f.height == 484 && f.finished()) {
      const auto *line = f.data + f.height/2 * f.width*4;
      bool bars = true;
      for (int col = 1; col < 8; ++col) {
        const int x = (2*col+1)*f.width/16;
        bars &= line[4*x] > line[4*(x-f.width/8)] + 5;
      }
      correct += bars;
    }
    stop = fields >= 240;
  }, stop, false);
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  std::printf("%d/%d NTSC fields with increasing greyscale bars in %.3f s (%.1f fields/s, including acquisition)\n",
              correct, fields, seconds, fields/seconds);
  return correct >= fields - 2 ? 0 : 1;
}
