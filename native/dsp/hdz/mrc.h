// Two antennas combined carrier by carrier (FrontEnd::equalize_symbol with two antennas): each equalized by its own
// channel, then the two averaged, each weighted by its signal over its noise there (|h|^2 / noise: maximal-ratio
// combining). Either channel comes from squared pilots, so its sign is its own: the second antenna's sign against the
// first, per band half, is the one that makes the two equalized halves agree (the data is the same in both).
//
// The weights are worked out with the gains, once per pilot cycle, and kept in them (weigh): each antenna's gain times
// its weight's share q / (q0 + q1), q = |h|^2 / noise. A symbol is then two multiplies and a sum per carrier
// (symbol). The noise is a running mean of 64 symbols and the gains are a cycle's anyway, so a cycle's weights are as
// good as a symbol's own (the same PSNR against a known picture), for a divide per carrier less.
#pragma once
#include <algorithm>

namespace hdz {

// (Both functions are FrontEnd::equalize_symbol's own code, inlined there as it was written there.)
struct Mrc {
  static constexpr int N = 896;  // the gains' carriers (channel_gain): the band's 889, 8 per comb gap and the last alone

  // The weights from the gains just worked out (antenna x's g: gr[x], gi[x]; its |h|^2: a2[x]) and each antenna's
  // noise (its power on the empty carriers, a running mean)
  [[gnu::always_inline]] void weigh(const float *const gr[2], const float *const gi[2], const float *const a2[2],
                                    const float noise[2]) {
    // an antenna without noise (a dead input: all zeros) has no signal either and its weight is 0 x a large number
    const float n0 = noise[0], n1 = noise[1], big = 1e9f / (std::max(n0, n1) + 1e-30f);
    const float w0 = n0 > 0 ? std::min(1 / n0, big) : big, w1 = n1 > 0 ? std::min(1 / n1, big) : big;
    w[0] = w0, w[1] = w1;
    for (int j = 0; j < N; j++) {
      const float q0 = a2[0][j] * w0, q1 = a2[1][j] * w1, inv = 1 / (q0 + q1 + 1e-30f);
      const float k0 = q0 * inv, k1 = q1 * inv;
      g_re[0][j] = gr[0][j] * k0, g_im[0][j] = gi[0][j] * k0;
      g_re[1][j] = gr[1][j] * k1, g_im[1][j] = gi[1][j] * k1;
      sum2[j] = (q0 + q1) * (q0 + q1);
    }
  }

  // One symbol: the antennas' carriers x0 and x1 (nb of them, real and imaginary parts in turn; the band's halves
  // [0, mid) and [mid, nb)) combined into o, and agree, each half's sign of the second antenna against the first.
  // Returns the sum of the combined carriers' power, each times sf (the scale's carriers: 1, the others 0).
  [[gnu::always_inline]] float symbol(const float *x0, const float *x1, const float *sf, int mid, int nb, float *o,
                                      float agree[2]) const {
    // each antenna's share of every carrier, then their agreement per half: the sum over its carriers of z0 conj(z1)
    // q0 q1 (z: the antenna's carrier equalized; here as the two shares' product times the weights' sum squared)
    float y0r[N], y0i[N], y1r[N], y1i[N];
    const float *const p0r = g_re[0], *const p0i = g_im[0], *const p1r = g_re[1], *const p1i = g_im[1];
    const float *const s2 = sum2;
    for (int half = 0; half < 2; half++) {
      float c = 0;
      for (int j = half ? mid : 0; j < (half ? nb : mid); j++) {
        const float ar = x0[2 * j], ai = x0[2 * j + 1], br = x1[2 * j], bi = x1[2 * j + 1];
        y0r[j] = ar * p0r[j] - ai * p0i[j], y0i[j] = ar * p0i[j] + ai * p0r[j];
        y1r[j] = br * p1r[j] - bi * p1i[j], y1i[j] = br * p1i[j] + bi * p1r[j];
        c += (y0r[j] * y1r[j] + y0i[j] * y1i[j]) * s2[j];
      }
      agree[half] = c < 0 ? -1.0f : 1.0f;
    }
    float pw = 0;
    for (int half = 0; half < 2; half++) {
      const float sg = agree[half];
      for (int j = half ? mid : 0; j < (half ? nb : mid); j++) {
        const float re = y0r[j] + sg * y1r[j], im = y0i[j] + sg * y1i[j];
        o[2 * j] = re, o[2 * j + 1] = im;
        pw += sf[j] * (re * re + im * im);
      }
    }
    return pw;
  }

  float g_re[2][N], g_im[2][N];  // each antenna's gain times its share of the weights, q / (q0 + q1)
  float sum2[N];                 // the two weights' sum, squared
  float w[2];                    // 1 / noise of each antenna, as it was then
};

}  // namespace hdz
