#include "resample.h"

#include <algorithm>
#include <cmath>
#include <complex>

#if defined(__APPLE__) && defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "vec.h"

namespace hdz {

static_assert(Resampler::TAPS % 8 == 0);

namespace {

double bessel_i0(double x) {
  double s = 1, t = 1;
  for (int k = 1; k < 40; k++) t *= (x / (2 * k)) * (x / (2 * k)), s += t;
  return s;
}

// (xr, xi)[i] = iq[i] (I, Q pairs) * (cr, ci)[i]: a plain loop, it vectorises
void mix(const int16_t *__restrict iq, const float *__restrict cr, const float *__restrict ci, float *__restrict xr, float *__restrict xi, int n) {
  for (int i = 0; i < n; i++) {
    const float a = iq[2 * i], b = iq[2 * i + 1];
    xr[i] = a * cr[i] - b * ci[i], xi[i] = a * ci[i] + b * cr[i];
  }
}

// Collect the next DC estimate while the input is in registers for mixing.
void mix_dc(const int16_t *__restrict iq, const float *__restrict cr, const float *__restrict ci,
            float *__restrict xr, float *__restrict xi, int n, float di, float dq, int32_t &sum_i, int32_t &sum_q) {
  int32_t si = 0, sq = 0;
  for (int i = 0; i < n; i++) {
    si += iq[2 * i];
    sq += iq[2 * i + 1];
    const float a = float(iq[2 * i]) - di, b = float(iq[2 * i + 1]) - dq;
    xr[i] = a * cr[i] - b * ci[i], xi[i] = a * ci[i] + b * cr[i];
  }
  sum_i += si;
  sum_q += sq;
}

#if defined(__APPLE__) && defined(__aarch64__)
// The notch estimator consumes eight pairs per update. Sum them as integers
// while they are in registers, then mix both halves with the same bias.
inline float32x2_t mix_group8(const int16_t *iq, const float *cr, const float *ci, float *xr, float *xi,
                              float32x2_t bias) {
  const int16x8x2_t pairs = vld2q_s16(iq);
  const f4 di = vdupq_lane_f32(bias, 0), dq = vdupq_lane_f32(bias, 1);
  const auto mix_four = [&](int j, int16x4_t iv, int16x4_t qv) {
    const f4 a = vcvtq_f32_s32(vmovl_s16(iv)) - di;
    const f4 b = vcvtq_f32_s32(vmovl_s16(qv)) - dq;
    const f4 c = load4(cr + j), s = load4(ci + j);
    // FMULX keeps both finite products rounded before the real subtraction,
    // matching the scalar group mixer even with fast-math contraction enabled.
    store4(xr + j, vmulxq_f32(a, c) - vmulxq_f32(b, s));
    store4(xi + j, mul_add4(a * s, b, c));
  };
  mix_four(0, vget_low_s16(pairs.val[0]), vget_low_s16(pairs.val[1]));
  mix_four(4, vget_high_s16(pairs.val[0]), vget_high_s16(pairs.val[1]));
  const int32x4_t sums = vpaddq_s32(vpaddlq_s16(pairs.val[0]), vpaddlq_s16(pairs.val[1]));
  return vcvt_n_f32_s32(vpadd_s32(vget_low_s32(sums), vget_high_s32(sums)), 3);
}
#endif

inline std::complex<float> filter(const f4 *h, const float *xr, const float *xi) {
  // Start each sum with a rounded multiply, then accumulate taps in their original order.
  f4 re = h[0] * load4(xr), im = h[0] * load4(xi);
  f4 re2 = h[1] * load4(xr + 4), im2 = h[1] * load4(xi + 4);
  for (int k = 8; k < Resampler::TAPS; k += 8) {
    re = mul_add4(re, load4(xr + k), h[k / 4]);
    im = mul_add4(im, load4(xi + k), h[k / 4]);
    re2 = mul_add4(re2, load4(xr + k + 4), h[k / 4 + 1]);
    im2 = mul_add4(im2, load4(xi + k + 4), h[k / 4 + 1]);
  }
#if defined(__APPLE__) && defined(__aarch64__)
  // Reduce adjacent tap lanes in the same order, combining I and Q in parallel.
  const float32x4_t pairs = vpaddq_f32(re + re2, im + im2);
  const float32x2_t iq = vpadd_f32(vget_low_f32(pairs), vget_high_f32(pairs));
  return {vget_lane_f32(iq, 0), vget_lane_f32(iq, 1)};
#else
  return {sum4(re + re2), sum4(im + im2)};
#endif
}

void filter_block(const float *__restrict taps, const float *__restrict real, const float *__restrict imag,
                  std::complex<float> *__restrict out, int time, int count) {
  constexpr int UP = Resampler::UP, DOWN = Resampler::DOWN, TAPS = Resampler::TAPS;
  for (int j = 0; j < std::min(count, UP); ++j) {
    const int t = time + j * DOWN;
    const int start = t / UP - (TAPS - 1);
    const float *h = taps + (t % UP) * TAPS;
    f4 weights[TAPS / 4];
    for (int k = 0; k < TAPS; k += 4) weights[k / 4] = load4(h + k);
#if defined(__APPLE__) && defined(__aarch64__) && defined(__clang__)
#pragma clang loop unroll_count(2)
#endif
    for (int dst = j, src = start; dst < count; dst += UP, src += DOWN)
      out[dst] = filter(weights, real + src, imag + src);
  }
}

}  // namespace

void ramp(float *__restrict cr, float *__restrict ci, int n, double a, double b) {
  const std::complex<double> w = std::polar(1.0, b), w2 = w * w, w4 = w2 * w2, w8 = w4 * w4, w16 = w8 * w8;
  std::complex<double> r = std::polar(1.0, a);
  for (int l = 0; l < 8; l++, r *= w) cr[l] = float(r.real()), ci[l] = float(r.imag());
  const auto extend = [&](int from, int to, int d, std::complex<double> s) {  // each value: the one d before, times s
    const float sr = float(s.real()), si = float(s.imag());
    for (int i = from; i < to; i++) cr[i] = cr[i - d] * sr - ci[i - d] * si, ci[i] = cr[i - d] * si + ci[i - d] * sr;
  };
  extend(8, 16, 8, w8);
  extend(16, 32, 16, w16);
  const std::complex<double> step = w16 * w16;
  const float sr = float(step.real()), si = float(step.imag());
  // Advance eight oscillator chains at once, keeping the previous values in registers.
  const f4 real_step{sr, sr, sr, sr}, neg_imag_step{-si, -si, -si, -si};
  for (int lane = 0; lane < 32; lane += 8) {
    f4 r0 = load4(cr + lane), i0 = load4(ci + lane);
    f4 r1 = load4(cr + lane + 4), i1 = load4(ci + lane + 4);
    int j = lane + 32;
    for (; j + 8 <= n; j += 32) {
      const f4 next_r0 = mul_add4(r0 * sr, i0, neg_imag_step);
      const f4 next_r1 = mul_add4(r1 * sr, i1, neg_imag_step);
      i0 = mul_add4(r0 * si, i0, real_step);
      i1 = mul_add4(r1 * si, i1, real_step);
      r0 = next_r0;
      r1 = next_r1;
      store4(cr + j, r0);
      store4(ci + j, i0);
      store4(cr + j + 4, r1);
      store4(ci + j + 4, i1);
    }
    extend(j, std::min(j + 8, n), 32, step);
  }
}

// Kaiser-windowed sinc at UP x 40 MS/s, cutoff 12.9 MHz: at least 46 dB down from 15.25 MHz, which is where
// what would alias onto the occupied band starts (27 - 11.75 MHz, the outermost carrier and the carrier's own
// offset). The passband is flat to 10 MHz and droops to -0.8 dB at 11.5 MHz and -1.3 dB at the outermost carrier:
// the equalizer takes that out with the channel (signal and noise droop alike), and it buys 24 taps for 40.
// (32 taps at 13.15 MHz, beta 5.1 gave 55 dB and -0.5 dB: a third more work in the two fullest threads of a Quest
// with two antennas, for 9 dB on what is noise unless another transmitter sits 15 to 20 MHz away.)
Resampler::Resampler(double offset_hz, bool correct_dc_notch)
    : h_(size_t(UP) * TAPS), re_(TAPS - 1 + BLOCK), im_(TAPS - 1 + BLOCK), cycles_per_sample_(-offset_hz / 40e6),
      // A receiver centre near the transmitter centre falls in HDZero's empty carriers.
      correct_dc_notch_(correct_dc_notch && std::abs(offset_hz) >= 300e3) {
  // Many tuned offsets repeat after a few mixer blocks. Reuse a ramp only
  // when its double-precision starting phase matches the one that generated it.
  for (int period = 1; period <= MAX_PHASES; ++period) {
    const double turns = cycles_per_sample_ * (BLOCK * period);
    if (std::abs(turns - std::round(turns)) < 1e-10) {
      phase_slots_ = period;
      break;
    }
  }
  std::fill_n(phase_keys_, MAX_PHASES, 2.0);
  osc_r_.resize(BLOCK * phase_slots_);
  osc_i_.resize(BLOCK * phase_slots_);
  const int len = UP * TAPS;
  const double fs = 40e6 * UP, fc = 12.9e6 / fs, beta = 4.0, mid = (len - 1) / 2.0;
  std::vector<double> p(len);
  double sum = 0;
  for (int j = 0; j < len; j++) {
    const double t = j - mid, r = t / mid;
    p[j] = (t == 0 ? 2 * fc : std::sin(2 * M_PI * fc * t) / (M_PI * t)) * bessel_i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / bessel_i0(beta);
    sum += p[j];
  }
  // branch ph, tap k = prototype[ph + UP * k]; stored so tap k multiplies the input k samples before the newest,
  // reversed to line up with the delay line's oldest-first order; gain UP / 32768 (zero stuffing, int16 scale)
  for (int ph = 0; ph < UP; ph++)
    for (int k = 0; k < TAPS; k++) h_[size_t(ph) * TAPS + (TAPS - 1 - k)] = float(p[ph + UP * k] * UP / sum / 32768);
}

// Invert the Archer's narrow high-pass response while rejecting DC. The two
// states implement (1 - z^-1)(1 - h z^-1) / (1 - p z^-1)^2 on group means,
// where h and p are the 39 kHz and 1.4 kHz poles. Updating at 5 MS/s
// keeps the carrier mixer vectorizable and is fast relative to either pole.
void Resampler::mix_corrected(const int16_t *iq, size_t at, int count) {
  constexpr int group = 8;
  constexpr float rate = 0.0017577452f;  // 1 - p
  constexpr float gain = 26.2094565f;  // (p - h) / (1 - p)
  const float *cr = osc_r_.data() + at, *ci = osc_i_.data() + at;
  float *xr = re_.data() + fill_, *xi = im_.data() + fill_;
  auto dc = notch_dc_, low = notch_low_;
  const auto update = [&](int32_t si, int32_t sq) {
    const auto ac = std::complex<float>(si, sq) / float(group) - dc;
    dc += rate * ac;
    low += rate * (ac - low);
  };
  int i = 0;
  while (i < count) {
#if defined(__APPLE__) && defined(__aarch64__)
    // Complete groups have no partial sum to carry between mixer calls.
    if (!notch_fill_) {
      float32x2_t dc_v{dc.real(), dc.imag()}, low_v{low.real(), low.imag()};
      for (; i + group <= count; i += group) {
        const float32x2_t bias = vfma_n_f32(dc_v, low_v, -gain);
        const float32x2_t ac = mix_group8(iq + 2 * i, cr + i, ci + i, xr + i, xi + i, bias) - dc_v;
        dc_v = vfma_n_f32(dc_v, ac, rate);
        low_v = vfma_n_f32(low_v, ac - low_v, rate);
      }
      dc = {vget_lane_f32(dc_v, 0), vget_lane_f32(dc_v, 1)};
      low = {vget_lane_f32(low_v, 0), vget_lane_f32(low_v, 1)};
      if (i == count) break;
    }
#endif
    const int n = std::min(count - i, group - notch_fill_);
#if defined(__APPLE__) && defined(__aarch64__)
    const std::complex<float> bias{std::fma(-gain, low.real(), dc.real()), std::fma(-gain, low.imag(), dc.imag())};
    // A caller may split a group across two buffers. Match the vector rounding.
    for (int j = i; j < i + n; ++j) {
      const float a = float(iq[2 * j]) - bias.real(), b = float(iq[2 * j + 1]) - bias.imag();
      xr[j] = vmulxs_f32(a, cr[j]) - vmulxs_f32(b, ci[j]);
      xi[j] = std::fma(b, cr[j], a * ci[j]);
      notch_sum_i_ += iq[2 * j];
      notch_sum_q_ += iq[2 * j + 1];
    }
#else
    const auto bias = dc - gain * low;
    mix_dc(iq + 2 * i, cr + i, ci + i, xr + i, xi + i, n, bias.real(), bias.imag(), notch_sum_i_, notch_sum_q_);
#endif
    i += n;
    notch_fill_ += n;
    if (notch_fill_ == group) {
      update(notch_sum_i_, notch_sum_q_);
      notch_sum_i_ = notch_sum_q_ = notch_fill_ = 0;
    }
  }
  notch_dc_ = dc;
  notch_low_ = low;
}

size_t Resampler::process(const int16_t *iq, size_t pairs, std::complex<float> *out) {
  size_t n_out = 0;
  while (pairs) {
    // mix up to the next multiple of BLOCK (absolute), so any chunking of the input gives the same numbers
    const size_t at = n_ % BLOCK, m = std::min({pairs, size_t(BLOCK - at), size_t(TAPS - 1 + BLOCK - fill_)});
    if (at == 0) {
      const int slot = (n_ / BLOCK) % phase_slots_;
      osc_slot_ = size_t(slot) * BLOCK;
      const double phase = std::fmod(cycles_per_sample_ * double(n_), 1.0);
      if (phase != phase_keys_[slot]) {
        ramp(osc_r_.data() + osc_slot_, osc_i_.data() + osc_slot_, BLOCK, 2 * M_PI * phase, 2 * M_PI * cycles_per_sample_);
        phase_keys_[slot] = phase;
      }
    }
    if (correct_dc_notch_) {
      mix_corrected(iq, osc_slot_ + at, int(m));
    } else if (dc_) {
      if (at == 0 && n_) {  // a whole BLOCK has been summed
        const int k = std::min(++dc_blocks_, 64);
        mean_i_ += (double(sum_i_) / BLOCK - mean_i_) / k, mean_q_ += (double(sum_q_) / BLOCK - mean_q_) / k;
        sum_i_ = sum_q_ = 0, dc_blocks_ = k;
      }
      mix_dc(iq, &osc_r_[osc_slot_ + at], &osc_i_[osc_slot_ + at], &re_[fill_], &im_[fill_], int(m), float(mean_i_), float(mean_q_), sum_i_, sum_q_);
    } else {
      mix(iq, &osc_r_[osc_slot_ + at], &osc_i_[osc_slot_ + at], &re_[fill_], &im_[fill_], int(m));
    }
    fill_ += int(m), n_ += m, iq += 2 * m, pairs -= m;
    // Each group of UP outputs repeats the same filter phases DOWN inputs later.
    // Work on one phase at a time so its taps stay in registers across the block.
    const int count = int((int64_t(fill_) * UP - t_ + DOWN - 1) / DOWN);
    filter_block(h_.data(), re_.data(), im_.data(), out + n_out, int(t_), count);
    t_ += count * DOWN;
    n_out += count;
    if (fill_ == TAPS - 1 + BLOCK) {  // keep the last TAPS - 1 as history
      std::copy(re_.end() - (TAPS - 1), re_.end(), re_.begin());
      std::copy(im_.end() - (TAPS - 1), im_.end(), im_.begin());
      t_ -= int64_t(UP) * (fill_ - (TAPS - 1));
      fill_ = TAPS - 1;
    }
  }
  return n_out;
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
