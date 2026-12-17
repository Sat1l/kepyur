#include "combine.h"

#include <algorithm>
#include <cstring>

namespace kp {

Combiner::Combiner(int skew, bool select, double fs, double shift_hz)
    : _fs(fs), _skew(std::max(skew, 0)), _bw(_skew + BLOCK), _select(select) {
  _dec = 1;
  while (_dec < 8 && fs / (2 * _dec) >= kBandHz) _dec *= 2;
  for (int i = 0; i < 8; i++) _turn[i] = std::polar(1.f, static_cast<float>(-2 * M_PI * shift_hz / fs * i));
}

namespace {
// (D a constant: the runs are then worked several at a time, which a run length read from memory is not, at three
// times the cost)
template <int D>
void run_sums(const Combiner::cf *__restrict ua, const Combiner::cf *__restrict ub, const Combiner::cf *dc,
              const Combiner::cf *turn, int runs, float q[6]) {
  const float ar = dc[0].real(), ai = dc[0].imag(), br = dc[1].real(), bi = dc[1].imag();
  float tr[D], ti[D];
  for (int i = 0; i < D; i++) tr[i] = turn[i].real(), ti[i] = turn[i].imag();
  float p2a = 0, p4a = 0, p2b = 0, p4b = 0, cr = 0, ci = 0;
  for (int r = 0; r < runs; r++) {
    float xr = 0, xi = 0, yr = 0, yi = 0;
    for (int i = 0; i < D; i++) {
      const float ur = ua[r * D + i].real() - ar, ui = ua[r * D + i].imag() - ai;
      const float vr = ub[r * D + i].real() - br, vi = ub[r * D + i].imag() - bi;
      xr += ur * tr[i] - ui * ti[i], xi += ur * ti[i] + ui * tr[i];
      yr += vr * tr[i] - vi * ti[i], yi += vr * ti[i] + vi * tr[i];
    }
    const float pa = xr * xr + xi * xi, pb = yr * yr + yi * yi;
    p2a += pa, p4a += pa * pa, p2b += pb, p4b += pb * pb;
    cr += xr * yr + xi * yi, ci += xi * yr - xr * yi;  // a conj(b)
  }
  q[0] = p2a, q[1] = p4a, q[2] = p2b, q[3] = p4b, q[4] = cr, q[5] = ci;
}
}  // namespace

void Combiner::process(cf *a, const cf *b, size_t n) {
  while (n > 0) {
    const int m = static_cast<int>(std::min<size_t>(n, BLOCK - _fill));
    if (_skew) std::memcpy(_bw.data() + _skew, b, m * sizeof(cf));  // _bw[i]: B as it was _skew samples before a[i]
    const cf *__restrict bd = _skew ? _bw.data() : b;
    const float ar = _dc[0].real(), ai = _dc[0].imag(), br = _dc[1].real(), bi = _dc[1].imag();
    const cf wa0 = _wa + float(_fill) * _wa_step, wb0 = _wb + float(_fill) * _wb_step;
    const float ur0 = wa0.real(), ui0 = wa0.imag(), dur = _wa_step.real(), dui = _wa_step.imag();
    const float vr0 = wb0.real(), vi0 = wb0.imag(), dvr = _wb_step.real(), dvi = _wb_step.imag();
    float sar = 0, sai = 0, sbr = 0, sbi = 0;
    // The estimates' sums (combine.h), of what the block's estimates go by: whole runs several at a time, and a run
    // that a chunk's end cuts sample by sample.
    {
      const int cnt = std::min(m, (_select ? kStat : kEst) - _fill);
      int i = 0;
      const auto one = [&] {
        const int at = (_fill + i) % _dec;
        const float tr = _turn[at].real(), ti = _turn[at].imag();
        const float xr = a[i].real() - ar, xi = a[i].imag() - ai, yr = bd[i].real() - br, yi = bd[i].imag() - bi;
        _run[0] += xr * tr - xi * ti, _run[1] += xr * ti + xi * tr, _run[2] += yr * tr - yi * ti, _run[3] += yr * ti + yi * tr;
        if (at == _dec - 1) {
          const float pa = _run[0] * _run[0] + _run[1] * _run[1], pb = _run[2] * _run[2] + _run[3] * _run[3];
          _q[0] += pa, _q[1] += pa * pa, _q[2] += pb, _q[3] += pb * pb;
          _q[4] += _run[0] * _run[2] + _run[1] * _run[3], _q[5] += _run[1] * _run[2] - _run[0] * _run[3];
          _run[0] = _run[1] = _run[2] = _run[3] = 0;
        }
        i++;
      };
      while (i < cnt && (_fill + i) % _dec) one();
      if (const int runs = (cnt - i) / _dec; runs > 0) {
        float q[6];
        switch (_dec) {
          case 1: run_sums<1>(a + i, bd + i, _dc, _turn, runs, q); break;
          case 2: run_sums<2>(a + i, bd + i, _dc, _turn, runs, q); break;
          case 4: run_sums<4>(a + i, bd + i, _dc, _turn, runs, q); break;
          default: run_sums<8>(a + i, bd + i, _dc, _turn, runs, q);
        }
        for (int k = 0; k < 6; k++) _q[k] += q[k];
        i += runs * _dec;
      }
      while (i < cnt) one();
    }
    if (_select) {
      for (int i = 0, ms = std::min(m, kStat - _fill); i < ms; i++) {  // (the same as below)
        const float xr = a[i].real() - ar, xi = a[i].imag() - ai;
        const float yr = bd[i].real() - br, yi = bd[i].imag() - bi;
        sar += xr, sai += xi, sbr += yr, sbi += yi;
      }
      const cf *x = _sel ? bd : a;
      const float dr = _dc[_sel].real(), di = _dc[_sel].imag(), wr = _wa.real(), wi = _wa.imag();
      for (int i = 0; i < m; i++) {
        const float xr = x[i].real() - dr, xi = x[i].imag() - di;
        a[i] = cf(wr * xr - wi * xi, wr * xi + wi * xr);
      }
    } else
    for (int i = 0; i < m; i++) {
      const float xr = a[i].real() - ar, xi = a[i].imag() - ai;
      const float yr = bd[i].real() - br, yi = bd[i].imag() - bi;
      sar += xr, sai += xi, sbr += yr, sbi += yi;
      const float ur = ur0 + i * dur, ui = ui0 + i * dui, vr = vr0 + i * dvr, vi = vi0 + i * dvi;
      a[i] = cf(ur * xr - ui * xi + vr * yr - vi * yi, ur * xi + ui * xr + vr * yi + vi * yr);
    }
    _sx[0][0] += sar, _sx[0][1] += sai, _sx[1][0] += sbr, _sx[1][1] += sbi;
    if (_skew) std::memmove(_bw.data(), _bw.data() + m, _skew * sizeof(cf));
    _fill += m;
    if (_fill == BLOCK) block_done();
    a += m, b += m, n -= m;
  }
}

float Combiner::snr_db(int t) {
  // (as _snr: no more than 40 dB, -30 without a carrier. A run of _dec samples has the carrier's power _dec^2 times
  // and the noise's _dec times: over the whole band it is that much less.)
  if (_sum_s[t] + _sum_n[t] > 0)
    _last_db[t] = static_cast<float>(10 * std::log10(std::min(_sum_s[t] / std::max(_sum_n[t] * _dec, 1e-30), 1e4) + 1e-3));
  _sum_s[t] = _sum_n[t] = 0;
  return _last_db[t];
}

void Combiner::block_done() {
  const double k = _first ? 1 : kAlpha;
  _first = false;
  const int runs = (_select ? kStat : kEst) / _dec;  // what the block's sums are over
  const double q2[2] = {_q[0], _q[2]}, q4[2] = {_q[1], _q[3]}, qc[2] = {_q[4], _q[5]};
  for (double &v : _q) v = 0;
  const double per = runs;
  if (++_dc_blocks == kDcBlocks) {
    const double n = static_cast<double>(_select ? kStat : BLOCK) * kDcBlocks;
    for (int t = 0; t < 2; t++) {
      _dc[t] += (_dc_first ? 1.f : 0.3f) * cf(static_cast<float>(_sx[t][0] / n), static_cast<float>(_sx[t][1] / n));
      _sx[t][0] = _sx[t][1] = 0;
    }
    _dc_first = false;
    _dc_blocks = 0;
  }
  float g[2];
  double b2[2], b4[2];  // this block's own moments
  for (int t = 0; t < 2; t++) {
    b2[t] = q2[t] / per, b4[t] = q4[t] / per;
    _m2[t] += k * (q2[t] / per - _m2[t]);
    _m4[t] += k * (q4[t] / per - _m4[t]);
    // constant envelope + noise: M2 = s + n, M4 = s^2 + 4 s n + 2 n^2
    const double s = std::sqrt(std::max(0.0, 2 * _m2[t] * _m2[t] - _m4[t])), nz = _m2[t] - s;
    _snr[t] = static_cast<float>(nz > 0 ? std::min(s / nz, 1e4) : _m2[t] > 0 ? 1e4 : 0);
    _sum_s[t] += s, _sum_n[t] += std::max(nz, 0.0);
    const double snr = std::min<double>(_snr[t], kSnrCap);
    // the MRC weight |h| / noise, from snr = s / n and M2 = s + n
    g[t] = _m2[t] > 0 ? static_cast<float>(std::sqrt(snr * (1 + snr) / _m2[t])) : 0;
  }
  _c += k * (std::complex<double>(qc[0], qc[1]) / per - _c);
  _fill = 0;
  if (_select) {
    const float s[2] = {std::min(_snr[0], kSnrCap), std::min(_snr[1], kSnrCap)};
    if (s[!_sel] > kSwitch * s[_sel]) {
      // a = (c / |c|) b in phase: onto B the angle turns by that, back onto A by its opposite (an antenna that
      // gives nothing at all has no phase against the other: no turn)
      const double c = std::abs(_c);
      const cf turn = c > 0 ? cf(static_cast<float>(_c.real() / c), static_cast<float>(_c.imag() / c)) : cf(1, 0);
      _wa *= _sel ? std::conj(turn) : turn;
      _wa /= std::abs(_wa);
      _sel = !_sel, _switches++;
    }
    return;
  }
  // the weights this block ended on, and where the next one goes: no carrier read on either antenna -> one alone,
  // by the weak readings (combine.h), which are kept up on every block
  for (int t = 0; t < 2; t++) _weak[t].block(b2[t], b4[t], _m2[t], _m4[t], BLOCK, _fs);
  _wa += float(BLOCK) * _wa_step;
  _wb += float(BLOCK) * _wb_step;
  cf wa{1, 0}, wb{};
  const float gm = std::max(g[0], g[1]);
  const double c = std::abs(_c);
  if (gm > 0 && c > 0) {
    wa = g[0] / gm;
    wb = (g[1] / gm) * cf(static_cast<float>(_c.real() / c), static_cast<float>(_c.imag() / c));
    _alone = g[1] > g[0];
  } else {
    if (_weak[!_alone].snr() > kSwitch * _weak[_alone].snr()) _alone = !_alone;
    if (_alone) wa = 0, wb = cf(1, 0);
  }
  // the same pair, turned to lie nearest the one in use (combine.h)
  const cf in = std::conj(_wa) * wa + std::conj(_wb) * wb;
  if (const float mag = std::abs(in); mag > 0) wa *= std::conj(in) / mag, wb *= std::conj(in) / mag;
  _wa_step = (wa - _wa) / float(BLOCK);
  _wb_step = (wb - _wb) / float(BLOCK);
}

}  // namespace kp
