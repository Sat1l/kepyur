// Combiner self-check (ctest -L kp): a synthetic FM carrier on two antennas with known gains, phases, noise, DC
// and antenna B's lead; the combined stream's carrier-to-noise ratio against each antenna's own.
#include <cassert>
#include <cmath>
#include <complex>
#include <cstdio>
#include <random>
#include <vector>

#include "combine.h"

using kp::Combiner;
using cf = std::complex<float>;

namespace {
constexpr int kSkew = 6, kN = 1 << 18, kBlock = 1024, kAmp = 300;

// A wideband FM carrier (random video-like modulation, +-3 MHz at 40 MS/s), kSkew samples longer than kN.
std::vector<cf> carrier() {
  std::mt19937 rng(1);
  std::normal_distribution<float> nd(0, 1);
  std::vector<cf> s(kN + kSkew);
  double ph = 0, f = 0;
  for (auto &v : s) {
    f += 0.05 * (nd(rng) * 3e6 - f);  // low-passed deviation
    ph += 2 * M_PI * f / 40e6;
    v = cf(kAmp * std::cos(ph), kAmp * std::sin(ph));
  }
  return s;
}

// dB of carrier over everything else in y, the carrier's gain fitted per block (the weights move with time).
double cnr_db(const std::vector<cf> &y, const std::vector<cf> &s) {
  double sig = 0, noise = 0;
  for (int k = 80; k + 1 <= kN / kBlock; k++) {  // past the combiner's first DC estimate (64 blocks)
    std::complex<double> g = 0;
    double ps = 0, py = 0;
    for (int i = k * kBlock; i < (k + 1) * kBlock; i++) {
      g += std::complex<double>(y[i]) * std::conj(std::complex<double>(s[i]));
      ps += std::norm(s[i]), py += std::norm(y[i]);
    }
    const double part = std::norm(g) / ps;
    sig += part, noise += py - part;
  }
  return 10 * std::log10(sig / noise);
}

struct Case {
  double snr_a_db, snr_b_db;  // each antenna's carrier over its noise; < -100: no carrier
  double phase_b;             // B's carrier against A's, rad
  bool dead_a = false;        // antenna A gives zeros (a dead input: no carrier, no noise, no DC)
};

// The largest turn of the carrier's phase in y from one block to the next, rad (the angle of sum(y conj(s)) per
// block of kBlock, from the first block on).
double phase_step(const std::vector<cf> &y, const std::vector<cf> &s) {
  double worst = 0;
  std::complex<double> prev = 0;
  for (int k = 0; k + 1 <= kN / kBlock; k++) {
    std::complex<double> g = 0;
    for (int i = k * kBlock; i < (k + 1) * kBlock; i++) g += std::complex<double>(y[i]) * std::conj(std::complex<double>(s[i]));
    if (k) worst = std::max(worst, std::abs(std::arg(g * std::conj(prev))));
    prev = g;
  }
  return worst;
}

// Each antenna: its carrier at kAmp x gain (B's kSkew samples early and turned), unit-power-scaled noise, DC.
// Returns the combined stream's CNR; out_a / out_b: each antenna's alone, measured the same way.
// select: the combiner's select mode; switches: how often it changed antenna.
double run(const Case &c, const std::vector<cf> &s, int chunk, double *alone_a, double *alone_b, std::vector<cf> *out,
           double *est = nullptr, bool select = false, unsigned long *switches = nullptr) {
  std::mt19937 rng(2);
  const float sd = kAmp / std::sqrt(2.f);  // noise of the carrier's own power: gain = 10^(snr / 20)
  std::normal_distribution<float> nd(0, sd);
  const auto gain = [](double db) { return db < -100 ? 0.f : static_cast<float>(std::pow(10, db / 20)); };
  const float ga = gain(c.snr_a_db), gb = gain(c.snr_b_db);
  const cf turn(std::cos(c.phase_b), std::sin(c.phase_b));
  std::vector<cf> a(kN), b(kN), ref(s.begin(), s.begin() + kN);
  for (int i = 0; i < kN; i++) {
    a[i] = ga * s[i] + cf(nd(rng), nd(rng)) + cf(2.4f, -1.f);
    if (c.dead_a) a[i] = 0;
    b[i] = gb * turn * s[i + kSkew] + cf(nd(rng), nd(rng)) + cf(21, 14);
  }
  if (alone_a) *alone_a = cnr_db(a, ref);
  if (alone_b) {
    std::vector<cf> bd(kN);
    for (int i = kSkew; i < kN; i++) bd[i] = b[i - kSkew];
    *alone_b = cnr_db(bd, ref);
  }
  Combiner comb(kSkew, select);
  for (int i = 0; i < kN; i += chunk) comb.process(a.data() + i, b.data() + i, std::min(chunk, kN - i));
  if (switches) *switches = comb.switches();
  const double both = cnr_db(a, ref);
  if (est) est[0] = comb.snr_db(0), est[1] = comb.snr_db(1);  // (over the whole run)
  if (out) *out = a;
  return both;
}

int g_fail = 0;
void check(bool ok, const char *what, double got, double limit) {
  std::printf("%s %-48s %7.3f (limit %.2f)\n", ok ? "ok  " : "FAIL", what, got, limit);
  g_fail += !ok;
}

// A weak signal on noise like the adapter's: a little heavier-tailed than Gaussian (M4 / M2^2 = 2.15), which M2M4
// reads as less than no carrier. The carrier is 8.2 dB under the noise, so neither antenna's estimate reads one, yet
// one antenna has the picture: first neither (banks 0-60), then B (60-260), then A (260-460). Combining fell back to
// A alone and lost B's picture; now the stream is the antenna with the carrier. (fpvDROID's test, f565441.)
// How much of the stream is an antenna, from sample `from`: per block, |out . conj(antenna)| over
// sqrt(|out|^2 |antenna|^2), the mean over the blocks.
void weak_signal_uses_the_antenna_with_the_carrier() {
  constexpr size_t kBank = 8192, kBlk = 1024, kB = 60 * kBank, kA = 260 * kBank, n = 460 * kBank;
  std::mt19937 rng(31);
  std::normal_distribution<float> nd(0.f, 1.f);
  std::bernoulli_distribution coin(0.5);
  const float g = std::sqrt(0.15f * 200);  // S / N = 0.15 on noise of power 200
  std::vector<cf> a(n), b(n);
  double u = 0, p = 0;
  for (size_t i = 0; i < n; i++) {
    u += (1.74 * nd(rng) - u) * 0.1;
    p += u;
    const cf carrier(static_cast<float>(g * std::cos(p)), static_cast<float>(g * std::sin(p)));
    const auto noise = [&] {
      const float k = 10 * std::sqrt(coin(rng) ? 1.274f : 0.726f);
      return cf(k * nd(rng), k * nd(rng));
    };
    a[i] = noise() + (i >= kA ? carrier : cf{});
    b[i] = noise() + (i >= kB && i < kA ? carrier : cf{});
  }
  std::vector<cf> out = a;
  Combiner comb(0, false, 40e6);
  comb.process(out.data(), b.data(), n);
  const auto part = [&](const std::vector<cf> &ant, size_t from, size_t to) {
    double sum = 0;
    size_t blocks = 0;
    for (size_t at = from; at + kBlk <= to; at += kBlk, blocks++) {
      std::complex<double> dot{};
      double po = 0, pp = 0;
      for (size_t i = at; i < at + kBlk; i++) {
        dot += std::complex<double>(out[i]) * std::conj(std::complex<double>(ant[i]));
        po += std::norm(out[i]), pp += std::norm(ant[i]);
      }
      sum += std::abs(dot) / std::sqrt(po * pp + 1e-30);
    }
    return sum / blocks;
  };
  check(part(b, 200 * kBank, kA) > 0.6, "weak carrier on B alone: B's part of the stream", part(b, 200 * kBank, kA), 0.6);
  // (The antenna without the carrier: under 0.2 while the estimates were of the whole stream and read no carrier here
  // at all, so that the other was used alone. Of the band around the carrier they read one now and then, by chance on
  // the empty antenna too, and the two are combined then: 0.24 of the stream, which costs the picture 0.3 dB.)
  check(part(a, 200 * kBank, kA) < 0.3, "weak carrier on B alone: A's part of the stream", part(a, 200 * kBank, kA), 0.3);
  check(part(a, 400 * kBank, n) > 0.6, "then on A alone: A's part of the stream", part(a, 400 * kBank, n), 0.6);
  check(part(b, 400 * kBank, n) < 0.3, "then on A alone: B's part of the stream", part(b, 400 * kBank, n), 0.3);
}
}  // namespace

int main() {
  const auto s = carrier();
  double a, b, y;
  // alike and at the FM threshold: nearly the 3 dB of adding two equal antennas
  y = run({6, 6, 2.1}, s, 8192, &a, &b, nullptr);
  check(y >= std::max(a, b) + 2.5, "two alike at 6 dB: dB over the better", y - std::max(a, b), 2.5);
  // B has no carrier at all (its noise as strong as A's): close to A alone, not 3 dB under it
  y = run({6, -200, 0}, s, 8192, &a, &b, nullptr);
  check(y >= a - 0.5, "B only noise: dB against A", y - a, -0.5);
  // A has none: close to B alone (the phase reference is then B's own)
  y = run({-200, 6, 0}, s, 8192, &a, &b, nullptr);
  check(y >= b - 0.5, "A only noise: dB against B", y - b, -0.5);
  // 10 dB apart: the better one, and a little more
  y = run({0, 10, -1.3}, s, 8192, &a, &b, nullptr);
  check(y >= b, "A 0 dB, B 10 dB: dB over B", y - b, 0);
  // both clean: nothing lost
  y = run({30, 30, 3.0}, s, 8192, &a, &b, nullptr);
  check(y >= std::max(a, b), "two alike at 30 dB: dB over the better", y - std::max(a, b), 0);
  // what the status shows: each antenna's own estimate, over the run, against what it was given
  double est[2];
  run({10, 4, 0.7}, s, 8192, &a, &b, nullptr, est);
  check(std::fabs(est[0] - a) < 1, "A at 10 dB: its estimate, dB off", est[0] - a, 1);
  check(std::fabs(est[1] - b) < 1, "B at 4 dB: its estimate, dB off", est[1] - b, 1);
  // chunking: whole banks against odd pieces
  std::vector<cf> y1, y2;
  run({6, 3, 1.0}, s, 8192, nullptr, nullptr, &y1);
  run({6, 3, 1.0}, s, 777, nullptr, nullptr, &y2);
  double worst = 0;
  for (int i = 0; i < kN; i++) worst = std::max<double>(worst, std::abs(y1[i] - y2[i]));
  check(worst < 0.05, "chunks of 8192 against 777: largest difference", worst, 0.05);

  // select: the cleaner antenna alone
  y = run({6, -200, 0}, s, 8192, &a, &b, nullptr, nullptr, true);
  check(y >= a - 0.5, "select, B only noise: dB against A", y - a, -0.5);
  y = run({-200, 6, 0}, s, 8192, &a, &b, nullptr, nullptr, true);
  check(y >= b - 0.5, "select, A only noise: dB against B", y - b, -0.5);
  y = run({0, 10, -1.3}, s, 8192, &a, &b, nullptr, nullptr, true);
  check(y >= b - 0.2, "select, A 0 dB, B 10 dB: dB against B", y - b, -0.2);
  // A dead (all zeros): B must be taken
  y = run({-200, 10, 0, true}, s, 8192, nullptr, &b, nullptr, nullptr, true);
  check(y >= b - 0.5, "select, A dead: dB against B", y - b, -0.5);
  // one switch (A 5 dB -> B 15 dB), and the carrier's phase runs through it (without the turn: 2.1 rad)
  unsigned long sw = 0;
  std::vector<cf> ys;
  run({5, 15, 2.1}, s, 8192, nullptr, nullptr, &ys, nullptr, true, &sw);
  check(sw == 1, "select, 5 and 15 dB: switches", sw, 1);
  check(phase_step(ys, s) < 0.3, "select: largest phase step between blocks, rad", phase_step(ys, s), 0.3);
  run({6, 3, 1.0}, s, 8192, nullptr, nullptr, &y1, nullptr, true);
  run({6, 3, 1.0}, s, 777, nullptr, nullptr, &y2, nullptr, true);
  worst = 0;
  for (int i = 0; i < kN; i++) worst = std::max<double>(worst, std::abs(y1[i] - y2[i]));
  check(worst < 0.05, "select, chunks of 8192 against 777: largest difference", worst, 0.05);
  weak_signal_uses_the_antenna_with_the_carrier();
  return g_fail ? 1 : 0;
}
