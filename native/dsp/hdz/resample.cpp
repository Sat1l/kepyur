#include "resample.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstring>

#include "vec.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#if defined(__linux__)
#include <sys/auxv.h>
#endif
#endif

namespace hdz {

static_assert(Resampler::TAPS % 8 == 0);

namespace {

double bessel_i0(double x) {
  double s = 1, t = 1;
  for (int k = 1; k < 40; k++) t *= (x / (2 * k)) * (x / (2 * k)), s += t;
  return s;
}

// (xr, xi)[i] = (iq[i] (I, Q pairs) - (di, dq)) * (cr, ci)[i], and the input's I and Q added to si, sq: a plain loop,
// it vectorises (the sums in it cost the arm64 build one instruction a vector of 8 pairs; a loop of their own cost
// five a pair)
void mix(const int16_t *__restrict iq, const float *__restrict cr, const float *__restrict ci, float *__restrict xr, float *__restrict xi, int n, float di, float dq,
         int32_t &si, int32_t &sq) {
  int32_t sa = 0, sb = 0;
  for (int i = 0; i < n; i++) {
    const int32_t ia = iq[2 * i], ib = iq[2 * i + 1];
    sa += ia, sb += ib;
    const float a = float(ia) - di, b = float(ib) - dq;
    xr[i] = a * cr[i] - b * ci[i], xi[i] = a * ci[i] + b * cr[i];
  }
  si += sa, sq += sb;
}

// (a0 + a1, a2 + a3, b0 + b1, b2 + b3): each vector's neighbours added. arm64 has an instruction for it, which Clang
// does not make of the shuffles (three instructions there, and on a Cortex-A75 each one on four floats takes both
// of its vector pipes for a cycle).
inline f4 pair_sums(f4 a, f4 b) {
#if defined(__aarch64__)
  return vpaddq_f32(a, b);
#else
  return __builtin_shufflevector(a, b, 0, 2, 4, 6) + __builtin_shufflevector(a, b, 1, 3, 5, 7);
#endif
}

// Half's arithmetic (resample.h): IEEE 16-bit floats, each sum, product and multiply-add rounded once, to the
// nearest. On arm64 by NEON's FP16 instructions, in functions of their own that only a core with them runs
// (Resampler::has_half). Elsewhere (the PC: for the tests and the tools) each step worked out as a double, which holds
// it whole, and rounded by to_half: the same bits. to_half and from_half go by the bits themselves: with -ffast-math
// the compiler may make of "a double's sum, as a 16-bit float" a 16-bit sum of its own, rounded twice.
#if defined(__aarch64__)
#define KP_HALF_CODE __attribute__((target("arch=armv8.2-a+fp16")))
#define KP_HALF_INLINE KP_HALF_CODE inline __attribute__((always_inline))  // (into such a function, or no build)
KP_HALF_INLINE float16x8_t load8h(const uint16_t *p) { return vreinterpretq_f16_u16(vld1q_u16(p)); }
KP_HALF_INLINE void store8h(uint16_t *p, float16x8_t v) { vst1q_u16(p, vreinterpretq_u16_f16(v)); }
#else
#define KP_HALF_CODE
#define KP_HALF_INLINE inline
#endif

// v as a 16-bit float, its bits: sign, 5 bits of exponent, 10 of the 11 it keeps (v = 1.f x 2^e: 2^-14 and over; under
// that its steps stay 2^-24). To the nearest, a tie to the even one; past the range (65520 and over), infinity.
[[maybe_unused]] inline uint16_t to_half(double v) {
  uint64_t u;
  std::memcpy(&u, &v, sizeof u);
  const uint16_t sign = uint16_t(u >> 48 & 0x8000);
  const int e = int(u >> 52 & 0x7ff) - 1023;  // (0: -1023)
  if (e > 15) return sign | 0x7c00;
  if (e < -25) return sign;  // under half the smallest step
  const uint64_t f = (u & ((uint64_t(1) << 52) - 1)) | uint64_t(1) << 52;  // 1.f x 2^52
  const int drop = e >= -14 ? 42 : 28 - e;  // the bits it has no room for
  const uint64_t rest = f & ((uint64_t(1) << drop) - 1), tie = uint64_t(1) << (drop - 1);
  uint64_t keep = f >> drop;
  keep += rest > tie || (rest == tie && (keep & 1));  // (a carry goes into the exponent, as it should)
  return sign | uint16_t(e >= -14 ? (uint64_t(e + 14) << 10) + keep : keep);
}
// ... and a 16-bit float's value (not infinity's: Half's numbers stay in range)
[[maybe_unused]] inline double from_half(uint16_t bits) {
  static constexpr auto kStep = [] {  // an exponent's step: 2^-24, 2^-24, 2^-23, ...
    std::array<double, 32> s{};
    double step = 0x1p-24;
    s[0] = step;
    for (int e = 1; e < 32; e++, step *= 2) s[size_t(e)] = step;
    return s;
  }();
  const int e = bits >> 10 & 31, f = bits & 1023;
  const double v = (e ? f + 1024 : f) * kStep[size_t(e)];
  return bits & 0x8000 ? -v : v;
}

// Half's mixer: (xr, xi)[i] = (iq[i] / 2048 - (di, dq)) * (cr, ci)[i], and the input's I and Q added to si, sq. On
// arm64 it reads the oscillator and writes the mixed samples up to 7 values past n (their arrays have the room).
#if defined(__aarch64__)
KP_HALF_INLINE void mix8h(const int16_t *iq, const uint16_t *cr, const uint16_t *ci, uint16_t *xr, uint16_t *xi,
                          float16x8_t di, float16x8_t dq, int32x4_t &sa, int32x4_t &sb) {
  const int16x8x2_t v = vld2q_s16(iq);
  sa = vpadalq_s16(sa, v.val[0]), sb = vpadalq_s16(sb, v.val[1]);
  const float16x8_t a = vsubq_f16(vcvtq_n_f16_s16(v.val[0], 11), di), b = vsubq_f16(vcvtq_n_f16_s16(v.val[1], 11), dq);
  const float16x8_t c = load8h(cr), s = load8h(ci);
  store8h(xr, vfmsq_f16(vmulq_f16(a, c), b, s));
  store8h(xi, vfmaq_f16(vmulq_f16(a, s), b, c));
}
#endif
KP_HALF_CODE void mix_half(const int16_t *__restrict iq, const uint16_t *__restrict cr, const uint16_t *__restrict ci,
                           uint16_t *__restrict xr, uint16_t *__restrict xi, int n, double di, double dq, int32_t &si,
                           int32_t &sq) {
#if defined(__aarch64__)
  int32x4_t sa = vdupq_n_s32(0), sb = vdupq_n_s32(0);
  const float16x8_t vdi = vreinterpretq_f16_u16(vdupq_n_u16(to_half(di)));
  const float16x8_t vdq = vreinterpretq_f16_u16(vdupq_n_u16(to_half(dq)));
  int i = 0;
  for (; i + 8 <= n; i += 8) mix8h(iq + 2 * i, cr + i, ci + i, xr + i, xi + i, vdi, vdq, sa, sb);
  if (i < n) {  // the last few (a bank is whole eights): with zeros after them, which add nothing to the sums
    int16_t last[16] = {};
    std::memcpy(last, iq + 2 * i, size_t(n - i) * 2 * sizeof last[0]);
    mix8h(last, cr + i, ci + i, xr + i, xi + i, vdi, vdq, sa, sb);
  }
  si += vaddvq_s32(sa), sq += vaddvq_s32(sb);
#else
  const double hi = from_half(to_half(di)), hq = from_half(to_half(dq));
  for (int i = 0; i < n; i++) {
    si += iq[2 * i], sq += iq[2 * i + 1];
    const double a = from_half(to_half(from_half(to_half(iq[2 * i] / 2048.0)) - hi));
    const double b = from_half(to_half(from_half(to_half(iq[2 * i + 1] / 2048.0)) - hq));
    const double c = from_half(cr[i]), s = from_half(ci[i]);
    xr[i] = to_half(from_half(to_half(a * c)) - b * s), xi[i] = to_half(from_half(to_half(a * s)) + b * c);
  }
#endif
}

// Half's filter: one output from a branch's TAPS taps h and the TAPS mixed samples (xr, xi) they meet. Eight sums
// of three products side by side, the middle taps' first (the large ones: a small tap's product alone may be too
// small for a 16-bit float to hold whole, added to the sum it is not rounded by itself), added up two and two as
// 16-bit floats, the last two as 32-bit: at the output's scale already (resample.h: the mixed samples / 2048, the
// taps / 16, the output / 32768).
KP_HALF_INLINE void fir_half(const uint16_t *h, const uint16_t *xr, const uint16_t *xi, std::complex<float> *out) {
  static_assert(Resampler::TAPS == 24);
#if defined(__aarch64__)
  const float16x8_t h0 = load8h(h), h1 = load8h(h + 8), h2 = load8h(h + 16);
  float16x8_t re = vmulq_f16(h1, load8h(xr + 8)), im = vmulq_f16(h1, load8h(xi + 8));
  re = vfmaq_f16(re, h0, load8h(xr)), im = vfmaq_f16(im, h0, load8h(xi));
  re = vfmaq_f16(re, h2, load8h(xr + 16)), im = vfmaq_f16(im, h2, load8h(xi + 16));
  const float16x8_t s = vpaddq_f16(re, im);                             // re's four pairs, im's four
  const float32x4_t q = vcvt_f32_f16(vget_low_f16(vpaddq_f16(s, s)));  // re's two halves, im's two
  const float32x2_t y = vget_low_f32(vpaddq_f32(q, q));
  __builtin_memcpy(static_cast<void *>(out), &y, sizeof *out);
#else
  const auto half_of = [&](const uint16_t *x, int j) {  // (lanes j to j + 3 added up)
    double lane[4];
    for (int l = 0; l < 4; l++) {
      const double first = from_half(to_half(from_half(h[j + l + 8]) * from_half(x[j + l + 8])));
      const double two = from_half(to_half(first + from_half(h[j + l]) * from_half(x[j + l])));
      lane[l] = from_half(to_half(two + from_half(h[j + l + 16]) * from_half(x[j + l + 16])));
    }
    return float(from_half(to_half(from_half(to_half(lane[0] + lane[1])) + from_half(to_half(lane[2] + lane[3])))));
  };
  *out = {half_of(xr, 0) + half_of(xr, 4), half_of(xi, 0) + half_of(xi, 4)};
#endif
}

// Half's outputs: every one whose newest input is among the `fill` mixed samples, from the place t on, as
// process_at steps them; t moved on. Returns how many.
template <int UP>
KP_HALF_CODE size_t outputs_half(const uint16_t *hs, const uint16_t *mix_r, const uint16_t *mix_i, long fill,
                                 int64_t &t, std::complex<float> *out) {
  constexpr int TAPS = Resampler::TAPS, DOWN = Resampler::DOWN;
  size_t n = 0;
  long b = long(t / UP), ph = long(t % UP);
  while (b < fill) {
    fir_half(hs + ph * TAPS, mix_r + (b - (TAPS - 1)), mix_i + (b - (TAPS - 1)), &out[n++]);
    b += DOWN / UP, ph += DOWN % UP;
    if (ph >= UP) ph -= UP, b++;
  }
  t = int64_t(b) * UP + ph;
  return n;
}

}  // namespace

std::atomic<int> Resampler::default_{-1};

bool Resampler::has_half() {
#if defined(__aarch64__) && defined(__linux__)
  constexpr unsigned long fphp = 1ul << 9, asimdhp = 1ul << 10;  // <asm/hwcap.h>: FP16, scalar and vector
  return (getauxval(AT_HWCAP) & (fphp | asimdhp)) == (fphp | asimdhp);
#elif defined(__aarch64__) && defined(__ARM_FEATURE_FP16_VECTOR_ARITHMETIC)
  return true;  // (arm64 off Linux: built for cores that have it, as for an Apple one)
#elif defined(__aarch64__)
  return false;
#else
  return true;  // (in plain C++)
#endif
}

Resampler::Arithmetic Resampler::default_arithmetic() {
  const int set = default_.load(std::memory_order_relaxed);
  if (set >= 0) return Arithmetic(set);
#if defined(__aarch64__)
  if (has_half()) return Arithmetic::Half;
#endif
  return Arithmetic::Float;
}

void ramp(float *__restrict cr, float *__restrict ci, int n, double a, double b) {
  const std::complex<double> w = std::polar(1.0, b), w2 = w * w, w4 = w2 * w2, w8 = w4 * w4, w16 = w8 * w8;
  std::complex<double> r = std::polar(1.0, a);
  for (int l = 0; l < 8; l++, r *= w) cr[l] = float(r.real()), ci[l] = float(r.imag());
  const auto extend = [&](int from, int to, int d, std::complex<double> s) {  // each value: the one d before, times s
    const float sr = float(s.real()), si = float(s.imag());
    for (int i = from; i < to; i++) cr[i] = cr[i - d] * sr - ci[i - d] * si, ci[i] = cr[i - d] * si + ci[i - d] * sr;
  };
  extend(8, 16, 8, w8), extend(16, 32, 16, w16), extend(32, n, 32, w16 * w16);
}

// Kaiser-windowed sinc at UP x 40 MS/s, cutoff 12.9 MHz: at least 46 dB down from 15.25 MHz, which is where
// what would alias onto the occupied band starts (27 - 11.75 MHz, the outermost carrier and the carrier's own
// offset). The passband is flat to 10 MHz and droops to -0.8 dB at 11.5 MHz and -1.3 dB at the outermost carrier:
// the equalizer takes that out with the channel (signal and noise droop alike), and it buys 24 taps for 40.
// (32 taps at 13.15 MHz, beta 5.1 gave 55 dB and -0.5 dB: a third more work in the two fullest threads of a Quest
// with two antennas, for 9 dB on what is noise unless another transmitter sits 15 to 20 MHz away.) The narrow band's
// in proportion: UP 17, cutoff 8.12 MHz (kepyur's, bd401c4).
Resampler::Resampler(double offset_hz, Band band, Arithmetic arithmetic)
    : up_(msps(band)), cycles_per_sample_(-offset_hz / 40e6) {
  // Half's oscillator turns `turns` times in GRID inputs: a whole number, or the arithmetic is Float
  const double turns = cycles_per_sample_ * GRID;
  half_ = arithmetic == Arithmetic::Half && has_half() && std::fabs(turns - std::round(turns)) < 1e-6;
  const int len = up_ * TAPS;
  const double fs = 40e6 * up_, fc = (band == Band::Narrow ? 8.12e6 : 12.9e6) / fs, beta = 4.0, mid = (len - 1) / 2.0;
  std::vector<double> p(len);
  double sum = 0;
  for (int j = 0; j < len; j++) {
    const double t = j - mid, r = t / mid;
    p[j] = (t == 0 ? 2 * fc : std::sin(2 * M_PI * fc * t) / (M_PI * t)) * bessel_i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / bessel_i0(beta);
    sum += p[j];
  }
  // branch ph, tap k = prototype[ph + up_ * k]; stored so tap k multiplies the input k samples before the newest,
  // reversed to line up with the delay line's oldest-first order; gain up_ (zero stuffing)
  std::vector<double> taps(p.size());
  for (int ph = 0; ph < up_; ph++)
    for (int k = 0; k < TAPS; k++) taps[size_t(ph) * TAPS + (TAPS - 1 - k)] = p[ph + up_ * k] * up_ / sum;
  if (!half_) {  // the int16 scale in the taps
    for (const double tap : taps) h_.push_back(float(tap / 32768));
    work_.resize(3 * STRIDE + BLOCK);
    return;
  }
  // Half: the taps / 16 (the mixer's / 2048 has the rest of the int16 scale), and the oscillator's one table
  for (const double tap : taps) h16_.push_back(to_half(tap / 16));
  work16_.resize(3 * STRIDE16 + BLOCK + 8);
  const long step = std::lround(turns) % GRID;  // input i's phase: i x step of GRID to a turn, exactly
  for (long i = 0, at = 0; i < GRID; i++, at = (at + step + GRID) % GRID) {
    const double a = 2 * M_PI * double(at) / GRID;
    work16_[OSC_R16 + i] = to_half(std::cos(a)), work16_[OSC_I16 + i] = to_half(std::sin(a));
  }
}

size_t Resampler::process(const int16_t *iq, size_t pairs, std::complex<float> *out) {
  // (the per-output loop's divisor a constant)
  constexpr int narrow = msps(Band::Narrow), wide = msps(Band::Wide);
  if (half_) return up_ == narrow ? process_half<narrow>(iq, pairs, out) : process_half<wide>(iq, pairs, out);
  return up_ == narrow ? process_at<narrow>(iq, pairs, out) : process_at<wide>(iq, pairs, out);
}

// A BLOCK begins: the mean of the one before into the offset.
void Resampler::take_block_mean() {
  const int k = std::min(++dc_blocks_, 64);
  mean_i_ += (double(sum_i_) / BLOCK - mean_i_) / k, mean_q_ += (double(sum_q_) / BLOCK - mean_q_) / k;
  sum_i_ = sum_q_ = 0, dc_blocks_ = k;
}

// A BLOCK's inputs all mixed: its last TAPS - 1 kept as the next one's history.
template <class T>
void Resampler::keep_history(T *mix_r, T *mix_i) {
  std::copy(mix_r + BLOCK, mix_r + BLOCK + (TAPS - 1), mix_r);
  std::copy(mix_i + BLOCK, mix_i + BLOCK + (TAPS - 1), mix_i);
  t_ -= int64_t(up_) * BLOCK;
  fill_ = TAPS - 1;
}

template <int UP>
size_t Resampler::process_at(const int16_t *iq, size_t pairs, std::complex<float> *out) {
  size_t n_out = 0;
  float *const osc_r = &work_[OSC_R], *const osc_i = &work_[OSC_I], *const mix_r = &work_[RE], *const mix_i = &work_[IM];
  while (pairs) {
    // mix up to the next multiple of BLOCK (absolute), so any chunking of the input gives the same numbers
    const size_t at = n_ % BLOCK, m = std::min({pairs, size_t(BLOCK - at), size_t(TAPS - 1 + BLOCK - fill_)});
    if (at == 0) {  // a BLOCK begins: the oscillator for its inputs, from the exact phase (it does not drift)
      ramp(osc_r, osc_i, BLOCK, 2 * M_PI * std::fmod(cycles_per_sample_ * double(n_), 1.0), 2 * M_PI * cycles_per_sample_);
      if (n_) {  // and the mean of the one before into the offset: take_block_mean(), written out (called here, g++
                 // keeps `out` on the stack in the output loop below: an extra load an output, 1 % on the PC)
        const int k = std::min(++dc_blocks_, 64);
        mean_i_ += (double(sum_i_) / BLOCK - mean_i_) / k, mean_q_ += (double(sum_q_) / BLOCK - mean_q_) / k;
        sum_i_ = sum_q_ = 0, dc_blocks_ = k;
      }
    }
    mix(iq, osc_r + at, osc_i + at, mix_r + fill_, mix_i + fill_, int(m), float(mean_i_), float(mean_q_), sum_i_, sum_q_);
    fill_ += int(m), n_ += m, iq += 2 * m, pairs -= m;
    // every output whose newest input has arrived: TAPS inputs ending there, through its polyphase branch. b: its
    // newest input, ph: its branch (t_ = UP b + ph); the output after it is DOWN / UP inputs and DOWN % UP branches
    // on, one input more where the branch wraps (so no division for each)
    const float *const hs = h_.data();
    const long fill = fill_;
    long b = long(t_ / UP), ph = long(t_ % UP);
    while (b < fill) {
      const float *h = hs + ph * TAPS, *xr = mix_r + (b - (TAPS - 1)), *xi = mix_i + (b - (TAPS - 1));
      // four taps at a time (vec.h: as a plain loop of 32, Clang leaves it scalar), into two sums each so the
      // additions do not wait on one another
      f4 re = {}, im = {}, re2 = {}, im2 = {};
      for (int k = 0; k < TAPS; k += 8) {
        const f4 hk = load4(h + k), hk2 = load4(h + k + 4);
        re += hk * load4(xr + k), im += hk * load4(xi + k);
        re2 += hk2 * load4(xr + k + 4), im2 += hk2 * load4(xi + k + 4);
      }
      // sum4 of each, (v0 + v1) + (v2 + v3), the two side by side: y[0] the real part's, y[1] the imaginary's
      const f4 s = pair_sums(re + re2, im + im2), y = pair_sums(s, s);
      __builtin_memcpy(static_cast<void *>(&out[n_out++]), &y, sizeof out[0]);
      b += DOWN / UP, ph += DOWN % UP;
      if (ph >= UP) ph -= UP, b++;
    }
    t_ = int64_t(b) * UP + ph;
    if (fill_ == TAPS - 1 + BLOCK) keep_history(mix_r, mix_i);
  }
  return n_out;
}

// process_at in Half's arithmetic (resample.h), its oscillator from the one table
template <int UP>
size_t Resampler::process_half(const int16_t *iq, size_t pairs, std::complex<float> *out) {
  size_t n_out = 0;
  uint16_t *const w = work16_.data(), *const mix_r = w + RE16, *const mix_i = w + IM16;
  while (pairs) {
    // mix up to the BLOCK's end or the table's, whichever is first
    const size_t m = std::min({pairs, size_t(TAPS - 1 + BLOCK - fill_), size_t(GRID - osc_at_)});
    if (fill_ == TAPS - 1 && n_) take_block_mean();
    mix_half(iq, w + OSC_R16 + osc_at_, w + OSC_I16 + osc_at_, mix_r + fill_, mix_i + fill_, int(m), mean_i_ / 2048,
             mean_q_ / 2048, sum_i_, sum_q_);
    fill_ += int(m), n_ += m, iq += 2 * m, pairs -= m;
    osc_at_ = (osc_at_ + int(m)) % GRID;
    n_out += outputs_half<UP>(h16_.data(), mix_r, mix_i, fill_, t_, out + n_out);
    if (fill_ == TAPS - 1 + BLOCK) keep_history(mix_r, mix_i);
  }
  return n_out;
}

const int16_t *AntennaPrep::process_ahead(int16_t *b, size_t pairs) {
  if (pairs < SKEW) return process(b, pairs), b;
  std::copy(held_, held_ + 2 * SKEW, b - 2 * SKEW);
  std::copy(b + 2 * (pairs - SKEW), b + 2 * pairs, held_);
  return b - 2 * SKEW;
}

void AntennaPrep::process(int16_t *b, size_t pairs) {
  // a delay line of SKEW pairs: what was held comes out first, the chunk's last pairs are held
  int16_t tail[2 * SKEW];
  if (pairs >= SKEW) {
    std::copy(b + 2 * (pairs - SKEW), b + 2 * pairs, tail);
    std::copy_backward(b, b + 2 * (pairs - SKEW), b + 2 * pairs);
    std::copy(held_, held_ + 2 * SKEW, b);
    std::copy(tail, tail + 2 * SKEW, held_);
  } else {
    std::copy(b, b + 2 * pairs, tail);
    std::copy(held_, held_ + 2 * pairs, b);
    std::copy(held_ + 2 * pairs, held_ + 2 * SKEW, held_);
    std::copy(tail, tail + 2 * pairs, held_ + 2 * (SKEW - pairs));
  }
}

}  // namespace hdz
