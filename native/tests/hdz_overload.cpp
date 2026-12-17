// The radio's front end when it falls behind (phone throttled: its queue drops the oldest blocks): banks of 8192
// pairs are resampled, then from 2 s to 4 s the front end only gets random runs of them (keep 10..40 blocks, drop
// 1..20). Once it gets every block again a picture must come within 1 s, for every seed: on the phone a lock taken
// between gaps once stayed "locked" with no picture for 20 s and more.
//   hdz_overload spike/out/stress/loop.cs16
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

#include "hdz.h"

static double first_frame_after(const char *rec, unsigned seed, hdz::Status *end) {
  constexpr size_t B = 8192;
  constexpr double FROM = 2, TO = 4, END = 6;
  FILE *f = std::fopen(rec, "rb");
  assert(f);
  std::vector<int16_t> bank(2 * B);
  hdz::Resampler rs(-1.98e6);
  hdz::FrontEnd fe(-1.98e6);
  std::vector<std::complex<float>> y(B * 27 / 40 + 2);
  std::mt19937 rng(seed);
  std::uniform_int_distribution<int> keep_len(10, 40), drop_len(1, 20);
  double t = 0, first = -1;
  const hdz::FrontEnd::FrameFn on = [&](const uint8_t *, size_t, const hdz::Mode &, int, int) {
    if (t >= TO && first < 0) first = t - TO;
  };
  int left = 0;
  bool keeping = true;
  for (size_t nb = 0; t < END && std::fread(bank.data(), 4, B, f) == B; nb++) {
    t = double(nb * B) / 40e6;
    const size_t n = rs.process(bank.data(), B, y.data());
    bool keep = true;
    if (t >= FROM && t < TO) {
      if (left <= 0) keeping = !keeping, left = keeping ? keep_len(rng) : drop_len(rng);
      left--;
      keep = keeping;
    }
    if (keep) fe.push_resampled(y.data(), n, on);
  }
  std::fclose(f);
  *end = fe.status();
  return first;
}

int main(int argc, char **argv) {
  assert(argc == 2);
  bool ok = true;
  for (unsigned seed = 1; seed <= 6; seed++) {
    hdz::Status st;
    const double s = first_frame_after(argv[1], seed, &st);
    std::printf("seed %u: first picture %.2f s after the drops end, at the end evm %.1f dB frames %llu dropped %llu\n", seed, s, st.evm_db,
                (unsigned long long)st.frames, (unsigned long long)st.dropped);
    ok &= s >= 0 && s < 1.0 && st.evm_db < -15;
  }
  std::puts(ok ? "overload: ok" : "overload: FAIL");
  return ok ? 0 : 1;
}
