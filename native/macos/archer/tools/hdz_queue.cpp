// The radio's front-end queue, replayed: blocks of 8192 pairs arrive in real time (every 204.8 us), the front end
// takes them one by one (push_sync timed, x SCALE), at most 256 wait and the oldest is dropped (radio.cpp).
// The equalizer runs untimed (another thread in the radio). SCALE stretches the timings: this PC x 8..12 is about a
// Quest 3S core. A fade (spike/rec/phone-124122.cs16, offset -2e6) is the case that dropped blocks on the Quest.
// With REC-b.cs16, the second antenna's recording, both go through (README "Two antennas").
//   hdz_queue REC.cs16 [OFFSET_HZ [SCALE [REC-b.cs16]]]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <vector>
#include "hdz.h"
int main(int argc, char **argv) {
  const double off = argc > 2 ? std::atof(argv[2]) : -1.98e6, scale = argc > 3 ? std::atof(argv[3]) : 1;
  constexpr size_t B = 8192, CAP = 256;
  constexpr double P = B / 40e6;
  FILE *f = std::fopen(argv[1], "rb"), *fb = argc > 4 ? std::fopen(argv[4], "rb") : nullptr;
  if (!f || (argc > 4 && !fb)) return 1;
  std::vector<int16_t> bank(2 * B), bank_b(2 * B);
  hdz::Resampler rs(off), rs_b(off);
  if (fb) rs.remove_dc(), rs_b.remove_dc();
  hdz::AntennaPrep prep;
  hdz::FrontEnd fe(off, 8, fb ? 2 : 1);
  struct Block {
    std::vector<std::complex<float>> y, y_b;
  };
  std::deque<Block> q;
  std::vector<hdz::EqIn> out;
  std::vector<std::vector<hdz::EqIn>> spare;
  const hdz::FrontEnd::FrameFn none = [](const uint8_t *, size_t, int, int) {};
  double now = 0, busy = 0, slow_ms = 0, worst = 0, eq_busy = 0;
  size_t next = 0, drops = 0, depth = 0, done = 0, slow = 0;
  bool eof = false;
  for (;;) {
    while (!eof && double(next + 1) * P <= now) {
      if (std::fread(bank.data(), 4, B, f) != B || (fb && std::fread(bank_b.data(), 4, B, fb) != B)) { eof = true; break; }
      Block k;
      k.y.resize(B * 27 / 40 + 2);
      if (fb) {
        prep.process(bank_b.data(), B);
        k.y_b.resize(k.y.size());
        k.y_b.resize(rs_b.process(bank_b.data(), B, k.y_b.data()));
      }
      k.y.resize(rs.process(bank.data(), B, k.y.data()));
      q.push_back(std::move(k));
      if (q.size() > CAP) q.pop_front(), drops++;
      next++;
    }
    if (q.empty()) {
      if (eof) break;
      now = double(next + 1) * P;
      continue;
    }
    const Block k = std::move(q.front());
    q.pop_front();
    depth = std::max(depth, q.size());
    if (!spare.empty()) out = std::move(spare.back()), spare.pop_back();  // (as the radio: a batch the equalizer is done with)
    out.clear();
    const auto a = std::chrono::steady_clock::now();
    fe.push_sync(k.y.data(), k.y.size(), out, fb ? k.y_b.data() : nullptr);
    const auto e = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(e - a).count() * scale;
    fe.equalize(std::move(out), none, spare);
    eq_busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - e).count() * scale;
    now += t, busy += t, done++;
    worst = std::max(worst, t);
    if (t > 5 * P) slow++, slow_ms += t * 1e3;
  }
  const hdz::Status st = fe.status();
  std::printf("%zu blocks, load %.0f %% (the equalizer's, untimed in the queue: %.0f %%), dropped %zu blocks, deepest queue %zu of %zu, "
              "%zu blocks over 1 ms (%.0f ms, worst %.2f ms), frames %llu dropped %llu\n",
              done + drops, 100 * busy / (double(next) * P), 100 * eq_busy / (double(next) * P), drops, depth, CAP, slow, slow_ms, worst * 1e3,
              (unsigned long long)st.frames, (unsigned long long)st.dropped);
}
