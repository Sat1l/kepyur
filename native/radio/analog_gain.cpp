#include "analog_gain.h"

#include <algorithm>
#include <cmath>

namespace kp {

namespace {
const float kGrown = static_cast<float>(std::pow(10.0, AnalogGain::kRung / 20));  // a rung, as a size ratio
}

// ------------------------------------------------------------------------------------------------ LevelReading

// (A sample's power is made in a statement of its own and added in the next. Written into the sum's own statement, a
// phone's compiler makes one fused multiply-add of the two or keeps them apart as it happens to lay the loop out, and
// a reading's last bits went by how many samples a call was given.)
void LevelReading::look(const std::complex<float> *iq, size_t n, Looked &to, size_t stride) {
  float s1r = to.s1r, s1i = to.s1i, s2 = to.s2;
  size_t looked = to.n;
  for (size_t i = 0; i < n; i += stride, looked++) {
    const float r = iq[i].real(), q = iq[i].imag();
    const float power = r * r + q * q;
    s1r += r;
    s1i += q;
    s2 += power;
  }
  to = {s1r, s1i, s2, looked};
}

// A bank's sums into each path's reading and glance, less the DC line of the reading before: over the samples looked
// at, |x - dc|^2 adds up to the sum of |x|^2, less 2 (dc_r sum of I + dc_i sum of Q), plus n |dc|^2.
void LevelReading::add(const Looked &a, const Looked *b, int64_t t_ms) {
  if (_t0 < 0) _t0 = _g0 = t_ms;
  for (int k = 0; k < (b ? 2 : 1); k++) {
    const Looked &l = k ? *b : a;
    Path &p = _path[k];
    const double dr = p.dc_r, di = p.dc_i;
    const double q2 =
        std::max(0.0, l.s2 - 2 * (dr * l.s1r + di * l.s1i) + static_cast<double>(l.n) * (dr * dr + di * di));
    p.s1r += l.s1r;
    p.s1i += l.s1i;
    p.read.s2 += q2;
    p.read.n += l.n;
    p.glanced.s2 += q2;
    p.glanced.n += l.n;
  }
}

float LevelReading::stronger(Window Path::*w) const {
  float size = 0;
  for (const Path &p : _path)
    if ((p.*w).n) size = std::max(size, static_cast<float>(std::sqrt((p.*w).s2 / static_cast<double>((p.*w).n))));
  return size;
}

std::optional<float> LevelReading::glance(int64_t t_ms) {
  if (t_ms - _g0 < kGlanceMs) return std::nullopt;
  const float size = stronger(&Path::glanced);
  for (Path &p : _path) p.glanced = {};
  _g0 = t_ms;
  return size;
}

std::optional<LevelReading::Reading> LevelReading::reading(int64_t t_ms) {
  if (t_ms - _t0 < kWindowMs) return std::nullopt;
  const Reading r{stronger(&Path::read), t_ms - _t0};
  for (Path &p : _path) {
    if (p.read.n) {
      p.dc_r = static_cast<float>(p.s1r / static_cast<double>(p.read.n));
      p.dc_i = static_cast<float>(p.s1i / static_cast<double>(p.read.n));
    }
    p.s1r = p.s1i = 0, p.read = {};
  }
  _t0 = t_ms;
  return r;
}

void LevelReading::restart() {
  for (Path &p : _path) p.s1r = p.s1i = 0, p.read = {}, p.glanced = {};
  _t0 = _g0 = -1;
}

// ------------------------------------------------------------------------------------------------ AnalogGain

bool AnalogGain::wants_up(float size, float scale, int &run) {
  run = size <= kUp * scale ? run + 1 : 0;
  return size <= kDeep * scale || run >= kUpReadings;
}

bool AnalogGain::glanced(float size, int64_t t_ms) {
  if (_db >= kTop || size > kDeep) return false;
  step_up(size, t_ms);
  return true;
}

bool AnalogGain::read(float size, int64_t len, int64_t t_ms) {
  // up: at once for a collapse, after kUpReadings readings in a row for a stream that the rung above has room for
  if (wants_up(size, 1, _low_n) && _db < kTop) {
    step_up(size, t_ms);
    return true;
  }
  // down: at the ceiling for _down_wait, readings under it taking back kLeak times their time; a dip that the rung
  // below would answer with a step up starts the wait again
  if (_down_ms >= 0 && t_ms - _down_ms >= kBounceMs) _down_wait = kDownMs, _down_ms = -1;
  const bool dip = wants_up(size, kGrown, _dip_n);
  if (size >= kDown) _over_ms += len;
  else _over_ms = std::max<int64_t>(0, _over_ms - kLeak * len);
  if (dip) _over_ms = 0;
  if (_db <= kLow || _over_ms < _down_wait) return false;
  _db -= kRung;
  _down_ms = t_ms;
  return true;
}

// Up from a reading (or glance) of `size`: one rung, or two from kLow when even kTop would have room. A step up that
// undoes a step down within kBounceMs doubles the wait before the next step down.
void AnalogGain::step_up(float size, int64_t t_ms) {
  if (_down_ms >= 0 && t_ms - _down_ms < kBounceMs) _down_wait = std::min(2 * _down_wait, kDownMaxMs);
  _down_ms = -1;
  _db += kRung;
  if (_db < kTop && size * kGrown <= kUp) _db += kRung;
}

bool AnalogGain::to_top() {
  if (_db == kTop) return false;
  _db = kTop;
  _down_wait = kDownMs, _down_ms = -1;
  return true;
}

void AnalogGain::forget() {
  _low_n = _dip_n = 0;
  _over_ms = 0;
}

}  // namespace kp
