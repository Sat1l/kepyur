// hdz_unit: C++ unit tests, plain asserts; exit code 0 = pass. Built under ASan + UBSan (HDZ_SANITIZE).
#include <algorithm>
#include <cassert>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>
#include <type_traits>
#include <vector>

#include "blocks.h"
#include "datalink.h"
#include "fft.h"
#include "resample.h"
#include "select.h"
#include "hdz.h"
#include "tables.h"

// Global Constraints: nothing is allocated in push. Count operator new while a Decoder runs.
static long g_news = 0;
void *operator new(size_t n) {
  g_news++;
  if (void *p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, size_t) noexcept { std::free(p); }

namespace {

// Review Focus 3: any bits, including all ones, parse without reading out of bounds.
void blocks_garbage() {
  std::mt19937 rng(1);
  uint8_t l[88], c[36];
  int32_t out[64];
  for (int n = 0; n < 100000; n++) {
    for (auto &b : l) b = rng() & 1;
    for (auto &b : c) b = rng() & 1;
    hdz::luma_coefficients(l, out);
    hdz::chroma_coefficients(c, out);
  }
  for (auto &b : l) b = 1;
  for (auto &b : c) b = 1;
  hdz::luma_coefficients(l, out);
  assert(out[0] == -63 * hdz::DC_STEP * 8);  // code 63 = (6, 8): brightness 6 ones, negative
  hdz::chroma_coefficients(c, out);
}

// Review Focus 3: a random stream, an empty one and a short one decode without reading out of bounds.
void decode_garbage() {
  std::mt19937 rng(2);
  std::vector<uint8_t> cells(hdz::STREAM), rgbx(size_t(hdz::W) * hdz::H * 4);
  for (auto &c : cells) c = rng() & 15;
  hdz::decode_frame(cells.data(), cells.size(), rgbx.data());
  std::vector<uint8_t> few(cells.begin(), cells.begin() + 1000);  // exactly 1000 bytes: ASan sees a read past it
  hdz::decode_frame(few.data(), few.size(), rgbx.data());
  hdz::decode_frame(nullptr, 0, rgbx.data());
  // zero bits = luma code 0, whose three level-1 values are +512 (thumb gives grey 127..129, not flat 128)
  size_t grey = 0;
  for (size_t i = 0; i < rgbx.size(); i += 4)
    grey += rgbx[i] == rgbx[i + 1] && rgbx[i] == rgbx[i + 2] && rgbx[i] >= 127 && rgbx[i] <= 129 && rgbx[i + 3] == 255;
  assert(grey == size_t(hdz::W) * hdz::H);

  const auto &nano = hdz::NANO_540P90;
  const size_t nano_bytes = size_t(nano.width) * nano.height * 4;
  std::vector<uint8_t> whole(nano_bytes), split(nano_bytes, 0x55);
  const int rows = (nano.height + 7) / 8;
  for (size_t n : {size_t(0), nano.max_cells - 19, nano.max_cells}) {
    nano.decode(cells.data(), n, whole.data());
    nano.decode_rows(cells.data(), n, split.data(), rows - 1, rows, nullptr);
    nano.decode_rows(cells.data(), n, split.data(), 0, rows - 1, nullptr);
    assert(split == whole);
  }
}

using cf = std::complex<float>;
constexpr double OFFSET = -1.98e6;

// int16 tone of amplitude 8000 at `hz` (40 MS/s), `pairs` long.
std::vector<int16_t> tone(double hz, size_t pairs) {
  std::vector<int16_t> iq(2 * pairs);
  for (size_t n = 0; n < pairs; n++) {
    double a = 2 * M_PI * std::fmod(hz / 40e6 * double(n), 1.0);
    iq[2 * n] = int16_t(std::lround(8000 * std::cos(a))), iq[2 * n + 1] = int16_t(std::lround(8000 * std::sin(a)));
  }
  return iq;
}

std::vector<cf> resample(const std::vector<int16_t> &iq, size_t chunk, bool dc = false, bool correct_dc_notch = false) {
  hdz::Resampler r(OFFSET, correct_dc_notch);
  if (dc) r.remove_dc();
  const size_t pairs = iq.size() / 2;
  std::vector<cf> out(pairs * 27 / 40 + 2 + pairs / chunk * 2);
  size_t n = 0;
  for (size_t at = 0; at < pairs; at += chunk) n += r.process(&iq[2 * at], std::min(chunk, pairs - at), &out[n]);
  out.resize(n);
  return out;
}

// Peak bin of a Hann-windowed 4096-point DFT at 27 MS/s, as a frequency in Hz.
double peak_hz(const std::vector<cf> &y, size_t from) {
  constexpr int M = 4096;
  std::vector<std::complex<double>> tw(M);
  for (int k = 0; k < M; k++) tw[k] = std::polar(1.0, -2 * M_PI * k / M);
  int best = 0;
  double best_p = -1;
  for (int k = 0; k < M; k++) {
    std::complex<double> a = 0;
    for (int n = 0; n < M; n++) a += std::complex<double>(y[from + n]) * (0.5 - 0.5 * std::cos(2 * M_PI * n / M)) * tw[size_t(k) * n % M];
    if (std::norm(a) > best_p) best_p = std::norm(a), best = k;
  }
  return (best < M / 2 ? best : best - M) * 27e6 / M;
}

double rms(const std::vector<cf> &y, size_t from) {
  double s = 0;
  for (size_t n = from; n < y.size(); n++) s += std::norm(y[n]);
  return std::sqrt(s / double(y.size() - from));
}

void resampler() {
  const double want = 8000.0 / 32768;
  for (double f : {0.0, 5e6, -5e6, 11.5e6, -11.5e6}) {
    auto y = resample(tone(OFFSET + f, 20000), 20000);
    const double hz = peak_hz(y, 2000), db = 20 * std::log10(rms(y, 2000) / want);
    std::printf("resampler: tone %+.1f MHz -> %+.3f MHz, %+.3f dB\n", f / 1e6, hz / 1e6, db);
    assert(std::abs(hz - f) <= 27e6 / 4096 && std::abs(db) <= (std::abs(f) > 11e6 ? 0.9 : 0.1));  // the edge droops, see resample.cpp
  }
  // what aliases onto the band: from 27 - 11.75 = 15.25 MHz out (the first lands on the outermost carrier)
  for (double f : {15.25e6, -15.25e6, 16e6, 18e6, -19.5e6}) {
    auto y = resample(tone(OFFSET + f, 20000), 20000);
    const double db = 20 * std::log10(rms(y, 2000) / want);
    std::printf("resampler: tone %+.2f MHz -> %.1f dB\n", f / 1e6, db);
    assert(db <= -45);
  }
  const auto iq = tone(OFFSET + 3.1e6, 1000000);
  const auto whole = resample(iq, iq.size());
  assert(whole.size() + 1 >= 675000 && whole.size() <= 675001);
  for (size_t chunk : {size_t(1), size_t(7), size_t(4096)}) {
    const auto part = resample(iq, chunk);
    assert(part.size() == whole.size());
    for (size_t n = 0; n < whole.size(); n++) assert(std::abs(part[n] - whole[n]) <= 1e-6f);
  }
  // remove_dc: antenna B's offset (file units, 2026-11-24) under the tone is gone once blocks have been seen, the
  // tone is left as it was, and chunking changes nothing
  auto off = iq;
  for (size_t i = 0; i < off.size(); i += 2) off[i] = int16_t(off[i] - 269), off[i + 1] = int16_t(off[i + 1] - 204);
  const auto clean = resample(off, off.size(), true);
  assert(clean.size() == whole.size());
  float worst = 0, left = 0;
  const auto with = resample(off, off.size());
  for (size_t n = 65536; n < whole.size(); n++) worst = std::max(worst, std::abs(clean[n] - whole[n])), left = std::max(left, std::abs(with[n] - whole[n]));
  std::printf("resampler: offset of %.4f left in the output, with remove_dc %.5f\n", left, worst);
  assert(left > 0.009f && worst < 0.0005f);
  for (size_t chunk : {size_t(1), size_t(1000), size_t(65536)}) {
    const auto part = resample(off, chunk, true);
    assert(part.size() == clean.size());
    for (size_t n = 0; n < clean.size(); n++) assert(std::abs(part[n] - clean[n]) <= 1e-6f);
  }
}

void receiver_dc_notch() {
  constexpr double hz = 26000, sample_rate = 40e6;
  constexpr size_t pairs = 160000, settled = 60000;
  const auto clean = tone(hz, pairs);
  const auto delay = std::polar(1.0, -2 * M_PI * hz / sample_rate);
  const auto notch = (1.0 - delay) / (1.0 - std::exp(-2 * M_PI * 39000 / sample_rate) * delay);
  std::vector<int16_t> distorted(clean.size());
  for (size_t i = 0; i < pairs; ++i) {
    const auto sample = std::complex<double>(clean[2 * i], clean[2 * i + 1]) * notch;
    distorted[2 * i] = int16_t(std::lround(sample.real() + 1800));
    distorted[2 * i + 1] = int16_t(std::lround(sample.imag() - 2300));
  }
  const auto reference = resample(clean, 4096);
  const auto baseline = resample(distorted, 4096, true);
  const auto restored = resample(distorted, 4096, false, true);
  const auto split = resample(distorted, 777, false, true);
  assert(restored.size() == reference.size() && split.size() == reference.size());
#if defined(__APPLE__) && defined(__aarch64__)
  // Exercise both the vector mixer and buffers that end partway through a group.
  assert(split == restored);
  assert(resample(distorted, 1, false, true) == restored);
#endif
  double err_before = 0, err_after = 0;
  for (size_t n = 0; n < restored.size(); ++n) {
    assert(std::abs(restored[n] - split[n]) <= 1e-6f);
    if (n >= settled) {
      err_before += std::norm(baseline[n] - reference[n]);
      err_after += std::norm(restored[n] - reference[n]);
    }
  }
  assert(err_after < 0.04 * err_before);
}

void ramp() {  // against sin / cos, over the longest run the resampler asks for
  std::vector<float> cr(4096), ci(4096);
  hdz::ramp(cr.data(), ci.data(), 4096, 1.234, -0.311);
  for (int i = 0; i < 4096; i++) assert(std::abs(cf(cr[i], ci[i]) - cf(std::polar(1.0, 1.234 - 0.311 * i))) < 2e-5f);
}

void fft() {
  std::vector<cf> x(1024, 0);
  x[0] = 1;
  hdz::fft1024(x.data());
  for (auto v : x) assert(std::abs(v - cf(1, 0)) < 1e-5f);
  for (int n = 0; n < 1024; n++) x[n] = std::polar(1.0f, float(2 * M_PI * 5 * n / 1024));
  hdz::fft1024(x.data());
  for (int k = 0; k < 1024; k++) assert(k == 5 ? std::abs(x[k] - cf(1024, 0)) < 1e-2f : std::abs(x[k]) < 1e-2f);
  // random input against a direct DFT
  std::mt19937 rng(3);
  std::normal_distribution<float> g;
  std::vector<cf> in(1024);
  for (auto &v : in) v = {g(rng), g(rng)};
  x = in;
  hdz::fft1024(x.data());
  double worst = 0;
  for (int k = 0; k < 1024; k++) {
    std::complex<double> a = 0;
    for (int n = 0; n < 1024; n++) a += std::complex<double>(in[n]) * std::polar(1.0, -2 * M_PI * double((size_t(k) * n) % 1024) / 1024);
    worst = std::max(worst, std::abs(a - std::complex<double>(x[k])));
  }
  std::printf("fft: worst error against a direct DFT %.2e (values about 32)\n", worst);
  assert(worst < 1e-3);
  // The tracking path mixes with a complex oscillator inside the first FFT pass.
  std::vector<float> cos_phase(1024), sin_phase(1024), re(1024), im(1024), tr(1024), ti(1024);
  hdz::ramp(cos_phase.data(), sin_phase.data(), 1024, 0.41, -0.035);
  for (size_t n = 0; n < in.size(); ++n) x[n] = in[n] * cf(cos_phase[n], sin_phase[n]);
  hdz::fft1024(x.data());
  hdz::fft1024_rotated(in.data(), cos_phase.data(), sin_phase.data(), re.data(), im.data(), tr.data(), ti.data());
  for (size_t n = 0; n < in.size(); ++n) assert(std::abs(x[n] - cf(tr[n], ti[n])) < 1e-3f);
  // DATA_CELL: 823 picture cells per symbol, 824 in pilot phase 3 (its scattered pilot falls in the centre gap)
  for (int p = 0; p < 4; p++) {
    int n = 0;
    for (int j = 0; j < hdz::N; j++) n += hdz::DATA_CELL[p][j];
    assert(n == (p == 3 ? 824 : 823));
  }
}

// 0.3 s of a recording through a Decoder, in odd chunks: frames come out, and push allocates nothing.
void decoder_no_alloc(const char *rec) {
  FILE *f = std::fopen(rec, "rb");
  assert(f);
  std::vector<int16_t> iq(2 * 12000000);
  assert(std::fread(iq.data(), 4, 12000000, f) == 12000000);
  std::fclose(f);
  hdz::Decoder dec;
  int frames = 0;
  const hdz::Decoder::FrameFn on_frame = [&](const uint8_t *rgbx) { frames += rgbx[3] == 255; };
  const long before = g_news;
  for (size_t at = 0; at < 12000000; at += 30011) dec.push(&iq[2 * at], std::min<size_t>(30011, 12000000 - at), on_frame);
  std::printf("decoder: %d frames, %ld allocations in push\n", frames, g_news - before);
  assert(frames >= 10 && g_news == before);
}

// The resampler run apart (its own thread in the radio) feeding push_resampled gives exactly the picture streams
// push gives, on 0.5 s of a recording in chunks of 4096 pairs.
void push_resampled(const char *rec) {
  constexpr size_t PAIRS = 20000000, CHUNK = 4096;
  FILE *f = std::fopen(rec, "rb");
  assert(f);
  std::vector<int16_t> iq(2 * PAIRS);
  assert(std::fread(iq.data(), 4, PAIRS, f) == PAIRS);
  std::fclose(f);
  std::vector<std::vector<uint8_t>> a, b;
  hdz::FrontEnd fa(OFFSET), fb(OFFSET);
  const hdz::FrontEnd::FrameFn to_a = [&](const uint8_t *c, size_t n, int, int) { a.emplace_back(c, c + n); };
  const hdz::FrontEnd::FrameFn to_b = [&](const uint8_t *c, size_t n, int, int) { b.emplace_back(c, c + n); };
  for (size_t at = 0; at < PAIRS; at += CHUNK) fa.push(&iq[2 * at], std::min(CHUNK, PAIRS - at), to_a);
  hdz::Resampler rs(OFFSET);
  std::vector<cf> y(CHUNK * 27 / 40 + 2);
  for (size_t at = 0; at < PAIRS; at += CHUNK) {
    const size_t n = rs.process(&iq[2 * at], std::min(CHUNK, PAIRS - at), y.data());
    fb.push_resampled(y.data(), n, to_b);
  }
  std::printf("push_resampled: %zu frames, %zu via push\n", b.size(), a.size());
  assert(a.size() >= 25 && a == b);
  // and its two halves apart (two threads in the radio): push_sync's symbols through equalize, the same again
  std::vector<std::vector<uint8_t>> c;
  hdz::FrontEnd fc(OFFSET);
  const hdz::FrontEnd::FrameFn to_c = [&](const uint8_t *p, size_t n, int, int) { c.emplace_back(p, p + n); };
  hdz::Resampler rc(OFFSET);
  std::vector<hdz::EqIn> syms;
  std::vector<std::vector<hdz::EqIn>> spare;
  size_t n_syms = 0;
  for (size_t at = 0; at < PAIRS; at += CHUNK) {
    const size_t n = rc.process(&iq[2 * at], std::min(CHUNK, PAIRS - at), y.data());
    if (!spare.empty()) syms = std::move(spare.back()), spare.pop_back();  // (the batches come back a few calls later)
    syms.clear();
    fc.push_sync(y.data(), n, syms);
    n_syms += syms.size();
    fc.equalize(std::move(syms), to_c, spare);
  }
  const hdz::Status sb = fb.status(), sc = fc.status();
  std::printf("push_sync: %zu frames from %zu symbols\n", c.size(), n_syms);
  assert(c == b && sc.frames == sb.frames && sc.dropped == sb.dropped && sc.evm_db == sb.evm_db);
}

}  // namespace

// Strips (FrontEnd::set_strips): a frame's picture rows come ten at a time, with the symbol that completes them,
// and decoded strip by strip from the cells that came with them they are the picture the whole frame gives.
void strips(const char *rec) {
  constexpr size_t PAIRS = 20000000, CHUNK = 4096, ROW = hdz::UNITS * hdz::UNIT;  // (cells in a picture row)
  FILE *f = std::fopen(rec, "rb");
  assert(f);
  std::vector<int16_t> iq(2 * PAIRS);
  assert(std::fread(iq.data(), 4, PAIRS, f) == PAIRS);
  std::fclose(f);
  std::vector<std::vector<uint8_t>> whole, built;
  std::vector<uint8_t> one(size_t(hdz::W) * hdz::H * 4), pic(one.size());
  const hdz::FrontEnd::FrameFn to_whole = [&](const uint8_t *c, size_t n, int row0, int row1) {
    assert(row0 == 0 && row1 == hdz::ROWS);  // without strips: every frame at once
    hdz::decode_frame(c, n, one.data());
    whole.push_back(one);
  };
  hdz::FrontEnd fa(OFFSET);
  for (size_t at = 0; at < PAIRS; at += CHUNK) fa.push(&iq[2 * at], std::min(CHUNK, PAIRS - at), to_whole);
  // strips throughout, ten rows at a time and thirty (the Quest posts a whole picture for each: fewer, larger);
  // then switched on and off every 3.8 ms as Settings' Low latency can be, anywhere in a frame: off, what is left of
  // the frame comes with its last symbol; on, the rows there so far come at once
  struct Case { int rows; bool toggle; };
  for (const Case k : {Case{10, false}, Case{30, false}, Case{10, true}}) {
    int next = 0;
    size_t calls = 0;
    built.clear();
    const hdz::FrontEnd::FrameFn to_built = [&](const uint8_t *c, size_t n, int row0, int row1) {
      assert(row0 == next && row1 > row0 && row1 <= hdz::ROWS);
      // before the frame's last: a strip's rows, all their cells there, and out before another symbol (under 900 cells) came
      if (row1 < hdz::ROWS) assert(n >= row1 * ROW && (k.toggle ? row1 - row0 >= k.rows : row1 - row0 == k.rows && n < row1 * ROW + 900));
      hdz::decode_rows(c, n, pic.data(), row0, row1);
      calls++;
      next = row1 < hdz::ROWS ? row1 : 0;
      if (!next) built.push_back(pic);
    };
    hdz::FrontEnd fb(OFFSET);
    for (size_t at = 0, i = 0; at < PAIRS; at += CHUNK, i++) {
      fb.set_strips(!k.toggle || i / 37 % 2 == 0 ? k.rows : 0);
      fb.push(&iq[2 * at], std::min(CHUNK, PAIRS - at), to_built);
    }
    std::printf("strips of %d rows%s: %zu frames in %zu strips, %zu whole\n", k.rows, k.toggle ? ", switched on and off" : "", built.size(), calls, whole.size());
    const size_t each = hdz::ROWS / k.rows;  // strips in a frame
    assert(whole.size() >= 25 && (k.toggle ? calls > 3 * whole.size() && calls < 8 * whole.size() : calls == each * whole.size()));
    assert(built == whole && fb.status().frames == fa.status().frames && fb.status().dropped == fa.status().dropped);
  }
}

// on_cells_ captures `this`: a copied or moved Decoder would call into the old one (use after free)
static_assert(!std::is_copy_constructible_v<hdz::Decoder> && !std::is_move_constructible_v<hdz::Decoder> &&
              !std::is_copy_assignable_v<hdz::Decoder> && !std::is_move_assignable_v<hdz::Decoder>);

// The data link, made up: packets -> 15-byte blocks (flags, sync word, permutation, idle XOR) -> the code -> cells
// with noise, starting in the middle of a block and with the cells' sign either way.
void datalink() {
  uint8_t crc8[256];
  for (int i = 0; i < 256; i++) {
    int c = i;
    for (int k = 0; k < 8; k++) c = (c & 0x80) ? ((c << 1) ^ 0xD5) & 0xFF : (c << 1) & 0xFF;
    crc8[i] = uint8_t(c);
  }
  std::vector<uint8_t> bytes;
  const auto packet = [&](uint8_t type, std::vector<uint8_t> d) {
    std::vector<uint8_t> p = {0x56, 0x80, type, uint8_t(d.size())};
    p.insert(p.end(), d.begin(), d.end());
    uint8_t c0 = 0, c1 = 0;
    for (uint8_t v : p) c0 ^= v, c1 = crc8[c1 ^ v];
    p.push_back(c0), p.push_back(c1);
    bytes.insert(bytes.end(), p.begin(), p.end());
  };
  const std::vector<uint8_t> status = {0x99, 'B', 'T', 'F', 'L', 7, 0x87, 0, 0, 0x5c, 3, 0xaa, 1, 7, 0};
  packet(0xFF, status);
  packet((1 << 5) | 9, {0x06, 0, 0, 0, 0, 0, 0x02, 'H', 'D', 0x7b, 0x04});  // 50 x 18, row 9: columns 1, 2, 49; the third on page 2
  bytes.insert(bytes.end(), {0x56, 0x80, 0x29, 3, 1, 2, 3, 0, 0});            // a packet with wrong checksums
  packet((1 << 5) | 17, {0x01, 0, 0, 0, 0, 0, 0, 'Z', 0});
  packet(0xFF, status);
  packet(10, {0x00, 0x00, 0x60, 0x00, 0x00, 0x00, 0x20, 0x00, 'H', 'D'});  // 30 x 16, row 10: a string at column 21
  packet((2 << 5) | 3, {0x01, 0, 0, 0, 0, 0, 0, 0, 'Q', 0});                 // HD 30 x 16, row 3, column 0
  while (bytes.size() % 15) bytes.push_back(0);
  for (int flip = 0; flip < 2; flip++) {
    std::vector<uint8_t> bits;
    int place = 5;
    const auto block = [&](const uint8_t *data) {  // nullptr: idle
      uint8_t b[128];
      for (int i = 0; i < 128; i++) b[i] = (hdz::DL_IDLE[place][i / 8] >> (7 - i % 8)) & 1;
      if (data) {
        b[0] = b[1] = 1;
        for (int d = 0; d < 120; d++) b[8 + hdz::DL_PERM[d]] ^= (data[d / 8] >> (7 - d % 8)) & 1;
      }
      bits.insert(bits.end(), b, b + 128);
      place = (place + 1) % 8;
    };
    for (int i = 0; i < 12; i++) block(nullptr);
    for (size_t i = 0; i < bytes.size(); i += 15) {
      block(&bytes[i]);
      if (i == 30) block(nullptr);  // an idle block inside a packet
    }
    for (int i = 0; i < 3; i++) block(nullptr);
    std::mt19937 rng(7);
    std::normal_distribution<float> noise(0, 0.6f);
    hdz::DataLink dl;
    int reg = 0;
    std::complex<float> c[3];
    for (size_t i = 77; i + 3 <= bits.size(); i += 3) {  // from the middle of a block
      for (int k = 0; k < 3; k++) {
        reg = ((reg << 1) | bits[i + k]) & 127;
        const float u = __builtin_parity(reg & 0b1101101) ? 1.0f : -1.0f, v = __builtin_parity(reg & 0b1001111) ? 1.0f : -1.0f;
        c[k] = std::complex<float>(v + noise(rng), u + noise(rng)) * (flip ? -1.0f : 1.0f);
      }
      dl.push(c);
    }
    const hdz::Osd &o = dl.osd();
    assert(o.packets == 6 && o.bad == 1 && o.have_status && !memcmp(o.status, status.data(), 15));
    assert(o.cols == 50 && o.rows == 18 && o.serial == 5);  // the size, then four rows
    assert(o.cell[10][35] == 'H' && o.cell[10][36] == 'D' && o.cell[10][21] == 0);  // 21 * 427 >> 8 = 35, as the goggles
    assert(o.cell[4][10] == 'Q');                                                  // 10 columns in, a row down
    assert(o.cell[9][1] == 'H' && o.cell[9][2] == 'D' && o.cell[9][49] == 0x7b + 256 && o.cell[9][0] == 0 && o.cell[17][0] == 'Z');
    dl.reset();
    assert(dl.osd().cell[9][1] == 'H' && dl.osd().serial == 5);  // the screen stays
  }
}

// AntennaPrep: B comes out 6 samples later, and chunking changes nothing.
void antenna_prep() {
  const size_t n = 1000000;
  std::vector<int16_t> b(2 * n);
  for (size_t i = 0; i < n; i++) b[2 * i] = int16_t((i % 2 ? -1 : 1) * int(i / 2 % 1000 + 1)), b[2 * i + 1] = int16_t(-b[2 * i] + 7);
  const auto in = b;
  hdz::AntennaPrep().process(b.data(), n);
  static_assert(hdz::AntennaPrep::SKEW == 6);
  for (size_t i = 0; i < 12; i++) assert(b[i] == 0);
  for (size_t i = 12; i < 2 * n; i++) assert(b[i] == in[i - 12]);
  for (size_t chunk : {size_t(1), size_t(5), size_t(1000), size_t(65536)}) {
    auto cb = in;
    hdz::AntennaPrep prep;
    for (size_t at = 0; at < n; at += chunk) prep.process(&cb[2 * at], std::min(chunk, n - at));
    assert(cb == b);
  }
}

// AntennaSelect: which antenna goes on, when it changes, what comes out.
namespace sel_test {
std::vector<int16_t> noise(size_t pairs, double rms, int dc_i, int dc_q, unsigned seed) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> nd(0, rms / std::sqrt(2.0));
  std::vector<int16_t> x(2 * pairs);
  for (size_t i = 0; i < pairs; i++) x[2 * i] = int16_t(std::lround(nd(rng)) + dc_i), x[2 * i + 1] = int16_t(std::lround(nd(rng)) + dc_q);
  return x;
}
struct Out {
  std::vector<int16_t> out;
  int active;
  uint64_t switches;
};
Out run(std::vector<int16_t> a, std::vector<int16_t> b, bool locked, float reading, size_t chunk = 0) {
  hdz::AntennaSelect sel;
  const size_t n = a.size() / 2;
  if (!chunk) chunk = n;
  for (size_t at = 0; at < n; at += chunk) sel.process(&a[2 * at], &b[2 * at], std::min(chunk, n - at), locked, reading);
  return {a, sel.active(), sel.switches()};
}
}  // namespace sel_test

void antenna_select() {
  using namespace sel_test;
  const size_t B = hdz::AntennaSelect::BLOCK, n = 100 * B;
  const auto a200 = noise(n, 200, 0, 0, 1), b400 = noise(n, 400, 0, 0, 2), zeros = std::vector<int16_t>(2 * n);
  // 1: B louder, but the receiving antenna reads clean: nothing changes
  Out o = run(a200, b400, true, 25);
  assert(o.switches == 0 && o.active == 0);
  // 2: the same with a weak reading: over to B, once
  const Out weak = run(a200, b400, true, 15);
  assert(weak.switches == 1 && weak.active == 1);
  // 3: no lock
  o = run(a200, b400, false, 0);
  assert(o.active == 1);
  // 4: B louder by less than the step
  o = run(a200, noise(n, 220, 0, 0, 3), true, 15);
  assert(o.switches == 0);
  // 5: the receiving antenna's offset comes out
  {
    const size_t m = 200 * B;
    o = run(noise(m, 200, 40, -24, 4), noise(m, 20, 0, 0, 5), true, 25);
    double si = 0, sq = 0;
    for (size_t i = 150 * B; i < m; i++) si += o.out[2 * i], sq += o.out[2 * i + 1];
    assert(std::fabs(si / double(50 * B)) < 2 && std::fabs(sq / double(50 * B)) < 2);
  }
  // 6: B comes out 6 pairs late (as AntennaPrep), less one offset for the whole block
  {
    const size_t first = 99 * B;
    const int di = b400[2 * (first - 6)] - weak.out[2 * first], dq = b400[2 * (first - 6) + 1] - weak.out[2 * first + 1];
    assert(std::abs(di) <= 6 && std::abs(dq) <= 6);
    for (size_t i = first; i < n; i++) assert(b400[2 * (i - 6)] - weak.out[2 * i] == di && b400[2 * (i - 6) + 1] - weak.out[2 * i + 1] == dq);
  }
  // 7: any chunking, the same samples
  assert(run(a200, b400, true, 15, 777).out == weak.out);
  // 8: a dead antenna (all zeros) is left, and never gone to
  o = run(zeros, a200, false, 0);
  assert(o.active == 1);
  o = run(a200, zeros, false, 0);
  assert(o.active == 0 && o.switches == 0);
  // 9: an overloaded input (every other pair on both rails, I = Q = -32768) is the strongest there is: two
  // full-scale squares in one sum must not wrap to a negative power
  {
    auto clip = a200;
    for (size_t i = 0; i < n; i += 2) clip[2 * i] = clip[2 * i + 1] = int16_t(-32768);
    o = run(clip, a200, false, 0);
    assert(o.active == 0 && o.switches == 0);
  }
  // (an input stuck on a rail, with no change at all, is a dead one: its offset is all of it. It is left, as zeros are)
  o = run(std::vector<int16_t>(2 * n, int16_t(-32768)), a200, false, 0);
  assert(o.active == 1);
}

int main(int argc, char **argv) {
  static_assert(hdz::STREAM == 334180);
  assert(hdz::W == 960 && hdz::H == 720 && hdz::ROWS * 8 == hdz::H && hdz::UNITS * 16 == hdz::W);
  blocks_garbage();
  decode_garbage();
  resampler();
  receiver_dc_notch();
  antenna_prep();
  antenna_select();
  ramp();
  fft();
  datalink();
  if (argc > 1) decoder_no_alloc(argv[1]);
  if (argc > 1) push_resampled(argv[1]);
  if (argc > 1) strips(argv[1]);
  std::puts("unit ok");
  return 0;
}
