// kp_hdz_tests: HDZero, kepyur's decoder (dsp/hdz), on the synthetic transmitter (tools/hdz_tx.h) (ctest: "hdz.*").
// kepyur checks its decoder on recordings of a real VTX that are not public; these check what fpvDROID adds around
// it: that the transmitter the other tests, kp_gen --hdz and kp_sim rely on is one the decoder takes (its carriers,
// its picture), and the decoder on it as the radio runs it: one antenna, two combined, the better of two, each with
// the adapter's own offset on the samples; in each of the VTX modes it takes (mode.h), and a VTX that changes mode;
// the VTX's status byte for its mode; and the resampler in 16-bit floats, as a phone runs it, against the 32-bit one.
//
//   kp_hdz_tests              every case; exits 1 if any fails
//   kp_hdz_tests -v           ... with each run's numbers
//   kp_hdz_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "band.h"
#include "blocks.h"
#include "cases.h"
#include "hdz.h"
#include "hdz_tests.h"
#include "hdz_tx.h"
// kepyur: left out (fpvDROID's radio): the scan's HDZero part (hdz_scan.h) and the OSD drawn (osd_draw.h), with their tests
#include "resample.h"
#include "select.h"
#include "tables.h"

// The transmitter's carriers are where the decoder looks for them: no picture cell on a pilot (continual, or the
// symbol's quarter of the scattered ones).
static void the_carriers() {
  const hdztx::Layout &L = hdztx::layout();
  for (int ph = 0; ph < 4; ph++) {
    int on_pilot = 0, on_scattered = 0, off_band = 0;
    for (int i = 0; i < L.n_cell[ph]; i++) {
      const int j = L.cell[ph][i];
      on_pilot += L.pilot[j];
      off_band += !L.band[j] || L.hole[j];
      for (int n = ph; n < 112; n += 4) on_scattered += L.comb[n] == j;
    }
    if (g_verbose) std::printf("phase %d: %d cells a symbol\n", ph, L.n_cell[ph]);
    CHECK(on_pilot == 0);
    CHECK(on_scattered == 0);
    CHECK(off_band == 0);
  }
}

// The transmitter's frames are laid out as a real VTX's (hdz_tx.h carries_cells): in each mode a frame's own picture
// symbols have no room for its whole picture, and with the next frame's first symbols (720p60, 1080p30 and 540p90
// symbol 2, or 3 where 1080p30's header comes a symbol late, 540p90 crop 0 to 2: mode.h TAIL_END) they have. So the
// decoder's frames in the tests below end as they do on the air.
static void the_frames_room() {
  const hdztx::Layout &L = hdztx::layout();
  for (const hdz::Mode *mp : hdz::kModes) {
    const hdz::Mode &m = *mp;
    // the cells a frame's own picture symbols carry, the most any frame's do, and with the next frame's first symbols
    // the fewest, through every place the long frame and 540p90 crop's odd symbols (one in 62) take. (To the cell:
    // 1080p30's symbol 2 has some 30 cells more than its frame still needs, as the real VTX's has.)
    size_t most = 0, fewest_whole = SIZE_MAX, before = 0;  // before: the frame before's own
    uint64_t sym = 0;
    for (int f = 0; f < 62 * m.long_every; f++) {
      size_t first = 0, own = 0;
      for (int s = 0; s < hdztx::frame_length(m, f); s++, sym++)
        if (hdztx::carries_cells(m, f, s, sym, hdztx::header_late(m, f)))
          (s < hdztx::header_end(m, f) ? first : own) += size_t(L.n_cell[hdztx::pilot_phase(sym)]);
      if (f > 0) fewest_whole = std::min(fewest_whole, before + first);
      most = std::max(most, own), before = own;
    }
    if (g_verbose)
      std::printf("%s: of a picture's %zu cells its frame's own symbols carry at most %zu, with the next frame's "
                  "first at least %zu\n", m.name, m.stream(), most, fewest_whole);
    CHECK(most < m.stream());
    CHECK(fewest_whole >= m.stream());
  }
}

// What the picture's blocks say a pixel is (the decoder's colour conversion, before its rounding).
static void expected_rgb(const hdztx::Picture &p, int x, int y, float rgb[3]) {
  const float L = p.y[y / 8][x / 8], cb = p.cb[y / 8][x / 16], cr = p.cr[y / 8][x / 16];
  rgb[0] = L + 1.402f * cr, rgb[1] = L - 0.344f * cb - 0.714f * cr, rgb[2] = L + 1.772f * cb;
}

// The test card's cells through the decoder's block decoder, in each mode: every block's middle pixel as the card
// has it. Its blocks carry their mean alone and three ripples at their least, so within a few levels. Two blocks at
// the top left are made brighter and darker than the levels go, red and blue past both ends: the conversion clips.
static void the_picture() {
  for (const hdz::Mode *mp : hdz::kModes) {
    const hdz::Mode &m = *mp;
    hdztx::Picture card = hdztx::test_card(5, m);
    card.y[0][0] = card.y[0][1] = 240, card.cb[0][0] = card.cr[0][0] = 110;   // R, B over 255
    card.y[1][0] = card.y[1][1] = 16, card.cb[1][0] = card.cr[1][0] = -110;   // R, B under 0
    std::vector<uint8_t> cells;
    hdztx::encode(card, m, cells);
    CHECK(cells.size() == m.stream());
    std::vector<uint8_t> rgbx(size_t(m.w) * m.h * 4);
    hdz::decode_frame(m, cells.data(), cells.size(), rgbx.data());
    float worst = 0;
    int sent = 0;
    for (int y = 4; y < m.h; y += 8)
      for (int x = 4; x < m.w; x += 8) {
        float want[3];
        expected_rgb(card, x, y, want);
        const uint8_t *px = &rgbx[(size_t(y) * m.w + x) * 4];
        for (int c = 0; c < 3; c++) worst = std::max(worst, std::fabs(std::clamp(want[c], 0.f, 255.f) - px[c]));
        sent++;
      }
    if (g_verbose) std::printf("picture %s: %d blocks, worst %.1f levels off\n", m.name, sent, worst);
    CHECK(worst <= 6);
    // and the box is where the card puts it (rows 70 to 77 of 720p60's 90): white on the ramp
    const uint8_t *box = &rgbx[(size_t(m.rows * 7 / 9 * 8 + 4) * m.w + 5 * 16 + 8) * 4];
    CHECK(box[0] > 220 && box[1] > 220 && box[2] > 220);
  }
}

// The block decoder's pixels one by one, in each mode: every block with its mean and its three level-1 values (the
// coarsest ripples: across, down, and twice down), the brightness from below black to above white (the stream's
// numbers reach further than the picture's levels) with each colour difference at either end and at nothing, the
// level-1 values of any size and sign, a size of 0 among them. Every pixel is the level those values come to, worked
// out here from the DCT's patterns themselves in double precision; what falls below 0 is 0, what rises above 255 is
// 255.
static void the_pixels_and_their_clip() {
  static const float ys[] = {-42, 0, 128, 255, 298}, cs[] = {-133, 0, 133};
  // pattern k of the 8-point DCT at sample place n (blocks.cpp Dct); the colour's 8 samples a row lie at the luma's
  // places (m - 0.5) / 2
  const auto basis = [](int k, double n) {
    return std::sqrt(2.0 / 8) * std::cos(M_PI * (n + 0.5) * k / 8) / (k ? 1 : std::sqrt(2.0));
  };
  struct Block {
    double mean, level1[3];  // the coefficients (0, 0); (0, 1), (1, 0), (2, 0): down, across
    double at(const decltype(basis) &b, int i, double n) const {
      return mean * b(0, i) * b(0, n) + level1[0] * b(0, i) * b(1, n) + level1[1] * b(1, i) * b(0, n) +
             level1[2] * b(2, i) * b(0, n);
    }
  };
  // A level-1 value (blocks.cpp luma, chroma): a size s of `step`, and a size of 0 by its sign +zp or -zm.
  const auto level1 = [](int s, bool neg, double step, double zp, double zm) {
    const double v = s ? s * step : neg ? zm : zp;
    return neg ? -v : v;
  };
  std::mt19937 rng(11);
  for (const hdz::Mode *mp : hdz::kModes) {
    const hdz::Mode &m = *mp;
    // Each block as the transmitter codes its mean (hdz_tx.h luma_bits, chroma_bits: the mean's sign at bit 21, its
    // size in the 8 bits from 25; for the colour at 10, and the 6 from 14), with level-1 values too: code 47 for the
    // luma (three sizes of 7 bits after the mean's, signs at bits 22 to 24: 1024 a step, a 0 +384 or -512) and 26 for
    // the colour (4 bits each, signs at 11 to 13: 160 a step, a 0 +60 or -80).
    std::vector<uint8_t> cells(m.stream());
    std::vector<Block> luma(size_t(m.rows) * m.units * 2), chroma(size_t(m.rows) * m.units * 2);
    for (int r = 0; r < m.rows; r++)
      for (int u = 0; u < m.units; u++) {
        const int n = r * m.units + u;
        uint8_t *unit = &cells[size_t(n) * m.unit.cells()];
        for (int j = 0; j < 2; j++) {
          const float y = ys[(n + 2 * j) % 5], c = j ? cs[n / 15 % 3] : cs[n / 5 % 3];
          Block &lb = luma[size_t(n) * 2 + j], &cb = chroma[size_t(n) * 2 + j];
          lb.mean = (y < 128 ? -1 : 1) * std::min(255.0, std::round(std::fabs(y - 128) * 1.5)) * hdz::DC_STEP * 8;
          cb.mean = (c < 0 ? -1 : 1) * std::min(63.0, std::round(std::fabs(c) / (256.0 * 127 / 1920 / 8))) *
                    hdz::CDC_STEP * 8;
          uint8_t lbits[92], cbits[40];
          hdztx::detail::luma_bits(y, lbits), hdztx::detail::put(lbits, 0, 6, 47);
          hdztx::detail::chroma_bits(c, cbits), hdztx::detail::put(cbits, 0, 5, 26);
          for (int k = 0; k < 3; k++) {
            const int ls = int(rng() % 128), lneg = rng() & 1, cs2 = int(rng() % 16), cneg = rng() & 1;
            lbits[22 + k] = uint8_t(lneg), hdztx::detail::put(lbits, 33 + 7 * k, 7, uint32_t(ls));
            cbits[11 + k] = uint8_t(cneg), hdztx::detail::put(cbits, 20 + 4 * k, 4, uint32_t(cs2));
            lb.level1[k] = level1(ls, lneg, 1024, 384, 512);
            cb.level1[k] = level1(cs2, cneg, 160, 60, 80);
          }
          hdztx::detail::put_block(lbits, m.unit.luma, unit + m.unit.luma * j);
          hdztx::detail::put_block(cbits, m.unit.chroma, unit + 2 * m.unit.luma + m.unit.chroma * j);
        }
      }
    std::vector<uint8_t> rgbx(size_t(m.w) * m.h * 4);
    hdz::decode_frame(m, cells.data(), cells.size(), rgbx.data());
    double worst = 0;
    int below = 0, above = 0, unclipped = 0, not_opaque = 0;
    for (int y = 0; y < m.rows * 8; y++)
      for (int x = 0; x < m.w; x++) {
        const size_t unit = size_t(y / 8) * m.units + x / 16;
        const double at = (x % 16 - 0.5) / 2;  // this pixel among the colour's samples
        const double L = 128 + luma[unit * 2 + x / 8 % 2].at(basis, y % 8, x % 8) * 128 / 24576;
        const double cb = chroma[unit * 2].at(basis, y % 8, at) * 127 / 1920,
                     cr = chroma[unit * 2 + 1].at(basis, y % 8, at) * 127 / 1920;
        const double want[3] = {L + 1.402 * cr, L - 0.344 * cb - 0.714 * cr, L + 1.772 * cb};
        const uint8_t *px = &rgbx[(size_t(y) * m.w + x) * 4];
        for (int c = 0; c < 3; c++) {
          worst = std::max(worst, std::fabs(std::floor(std::clamp(want[c], 0.0, 255.0)) - px[c]));
          if (want[c] <= -1) below++, unclipped += px[c] != 0;
          if (want[c] >= 256) above++, unclipped += px[c] != 255;
        }
        not_opaque += px[3] != 255;
      }
    if (g_verbose)
      std::printf("pixels %s: worst %.0f levels off, %d values below 0, %d above 255, %d of them not held\n", m.name,
                  worst, below, above, unclipped);
    CHECK(worst <= 1);  // (a value within the float sums' last places of a whole number may land either side)
    CHECK(below > m.w && above > m.w && unclipped == 0);
    CHECK(not_opaque == 0);
  }
}

// ---------------------------------------------------------------------------------------- decoding the air

enum class Ants { A, Combine, Best };
struct Run {
  int frames = 0;          // frames the decoder delivered
  double worst = 1, mean = 0;  // of those, the share of cells equal to the frame sent that they are nearest
  hdz::Status st{};
  hdz::Osd link{};         // the data link, as the decoder had it at the end
  uint64_t switches = 0;   // Best: changes of antenna
  int other_mode = 0;      // frames delivered in another mode than the transmitter's
  std::vector<double> each;  // each frame's share of cells right, as worst and mean have them
  std::vector<double> quads;  // each frame's share of cells in the right quadrant (their sign bits: a slip's damage)
};

// `seconds` of the transmitter through the decoder, as the radio runs it: whole banks (16 384 samples) at a time,
// each antenna's samples as the bank unpacks them, the decoder told where the channel is (decoder_offset_hz).
static Run decode(const hdztx::Options &o, double seconds, Ants ants = Ants::A, double decoder_offset_hz = NAN) {
  hdztx::Transmitter tx(o);
  const bool two = ants != Ants::A;
  hdz::FrontEnd fe(std::isnan(decoder_offset_hz) ? o.offset_hz : decoder_offset_hz, 8, ants == Ants::Combine ? 2 : 1,
                   o.mode->band);
  hdz::AntennaPrep prep;
  hdz::AntennaSelect sel;
  Run r;
  Sent sent{tx};
  double sum = 0;
  const auto on_frame = [&](const uint8_t *cells, size_t n, const hdz::Mode &mode, int, int) {
    const Sent::Match best = sent.nearest(cells, n, mode);
    r.other_mode += &mode != &tx.mode();
    r.each.push_back(best.equal), r.quads.push_back(best.quadrant);
    r.frames++;
    r.worst = std::min(r.worst, best.equal);
    sum += best.equal;
  };
  constexpr size_t kBank = 16384;
  std::vector<int16_t> a(2 * kBank), b(two ? 2 * kBank : 0);
  for (size_t done = 0; done < size_t(seconds * hdztx::kFs); done += kBank) {
    tx.next(a.data(), two ? b.data() : nullptr, kBank);
    if (ants == Ants::Combine) {
      prep.process(b.data(), kBank);
      fe.push(a.data(), kBank, on_frame, b.data());
    } else if (ants == Ants::Best) {
      const hdz::Status st = fe.status();
      sel.process(a.data(), b.data(), kBank, st.locked, st.ant_snr_db[0]);
      fe.push(a.data(), kBank, on_frame);
    } else {
      fe.push(a.data(), kBank, on_frame);
    }
  }
  r.st = fe.status();
  r.link = fe.osd();
  r.mean = r.frames ? sum / r.frames : 0;
  if (r.frames == 0) r.worst = 0;
  r.switches = sel.switches();
  return r;
}

static void show(const char *what, const Run &r) {
  if (!g_verbose) return;
  std::printf("%s: %d frames, cells equal worst %.4f mean %.4f, %s carrier %.0f Hz clock %.1f ppm evm %.1f dB, "
              "dropped %llu, snr %.1f/%.1f dB, switches %llu\n",
              what, r.frames, r.worst, r.mean, r.st.locked ? "locked" : "unlocked", r.st.carrier_hz, r.st.clock_ppm,
              r.st.evm_db, (unsigned long long)r.st.dropped, r.st.ant_snr_db[0], r.st.ant_snr_db[1],
              (unsigned long long)r.switches);
}

// A clean signal: the decoder locks within a frame or two and gives every frame after, cell for cell as sent, with the
// carrier where it is.
static void a_clean_signal() {
  hdztx::Options o;
  o.offset_hz = 1e6;  // R4 (5769 MHz) on the 5770 MHz grid point, as the radio tunes it
  o.snr_db = 35;
  const Run r = decode(o, 0.3, Ants::A);
  show("clean", r);
  CHECK(r.frames >= 15);  // 18 sent in 0.3 s
  CHECK(r.worst >= 0.999);
  CHECK(r.st.locked);
  CHECK(std::fabs(r.st.carrier_hz - 1e6) < 2e3);
  CHECK(r.st.evm_db < -25);
  CHECK(r.st.ant_snr_db[0] > 28);
  CHECK(r.st.mode == &hdz::k720p60 && r.other_mode == 0);  // (its header goes on to symbol 18, as a real VTX's)
}

// The VTX's clock and carrier a little off, more noise, the channel on the other side of the centre.
static void an_off_clock_and_noise() {
  hdztx::Options o;
  o.offset_hz = -2.3e6;
  o.snr_db = 25;
  o.clock_ppm = 25;
  const Run r = decode(o, 0.3, Ants::A, -2.3e6 - 40e3);  // its carrier 40 kHz from the channel's
  show("off clock, 25 dB", r);
  CHECK(r.frames >= 15);
  CHECK(r.mean >= 0.999);
  CHECK(std::fabs(r.st.carrier_hz + 2.3e6) < 2e3);
  CHECK(std::fabs(r.st.clock_ppm - 25) < 3);
  // and weak: the picture goes on, with errors in it
  o.snr_db = 14;
  const Run w = decode(o, 0.3, Ants::A, -2.3e6);
  show("14 dB", w);
  CHECK(w.frames >= 12);
  CHECK(w.mean >= 0.75);
}

// Nothing to lock to: a channel 3 MHz from where the decoder is told it is (another channel), and noise alone.
static void nothing_there() {
  hdztx::Options o;
  o.offset_hz = 1e6;
  const Run off = decode(o, 0.15, Ants::A, -2e6);
  show("3 MHz off", off);
  CHECK(off.frames == 0);
  std::mt19937 rng(3);
  std::normal_distribution<double> nd(0, 40);
  hdz::FrontEnd fe(1e6);
  int frames = 0;
  std::vector<int16_t> x(2 * 16384);
  for (int bank = 0; bank < 400; bank++) {
    for (auto &v : x) v = int16_t(std::lround(nd(rng)) * 16);
    fe.push(x.data(), 16384, [&](const uint8_t *, size_t, const hdz::Mode &, int, int) { frames++; });
  }
  CHECK(frames == 0);
  CHECK(!fe.status().locked);
}

// A VTX switched on after a while of its noise alone, the front end trying for a lock all along, 100 symbols apart:
// each try after one that found no prefix looks at its two halves' sums before it asks cp_start (FrontEnd::
// acq_prefix). That must never cost a lock: the front end locks at the try whose 200 symbols a fresh front end
// locks to at once (its first try asks cp_start straight away), and not at a later one; the two tries before hold too
// little of the signal for either. Fed a symbol period at a time, try j is made with the piece that ends 100 j + 201
// periods in. In both bands, one antenna and two; the VTX on at two times a try apart, so that the try that locks is
// an odd one in one and an even one in the other (a front end that tried every other time, a backoff, would lock a
// try late in one of them).
static void a_vtx_switched_on() {
  constexpr size_t T = hdz::T;
  for (const hdz::Mode *mode : {&hdz::k720p60, &hdz::k540p60})
    for (const int ants : {1, 2})
      for (const int later : {0, 100}) {
        const double fs = hdz::msps(mode->band) * 1e6, on = 0.1 * fs / T + later;  // the symbol periods before it came on
        hdztx::Options o;
        o.mode = mode;
        o.offset_hz = 1e6;
        o.snr_db = 10;  // (its prefix's sums agree to 0.9 of their power: a look whose line were too high would show)
        o.fade_a = o.fade_b = [on_s = on * T / fs](double t) { return t < on_s ? 0.0 : 1.0; };
        hdztx::Transmitter tx(o);
        // 0.2 s as the front end takes it: through the band's resampler, as the radio's threads give it
        const size_t pairs = size_t(0.2 * hdztx::kFs);
        std::vector<int16_t> a(2 * pairs), b(ants == 2 ? 2 * pairs : 0);
        tx.next(a.data(), ants == 2 ? b.data() : nullptr, pairs);
        hdz::Resampler ra(o.offset_hz, mode->band), rb(o.offset_hz, mode->band);
        std::vector<std::complex<float>> y(ra.capacity(pairs)), yb(ants == 2 ? y.size() : 0);
        if (ants == 2) {
          hdz::AntennaPrep().process(b.data(), pairs);
          rb.process(b.data(), pairs, yb.data());
        }
        y.resize(ra.process(a.data(), pairs, y.data()));
        // the try (from the first sample fed) at which a front end fed from `from` on is locked first; -1: none
        const auto locked_at = [&](size_t from) -> long {
          hdz::FrontEnd fe(o.offset_hz, 8, ants, mode->band);
          for (size_t m = 1; from + m * T <= y.size(); m++) {
            fe.push_resampled(&y[from + (m - 1) * T], T, [](const uint8_t *, size_t, const hdz::Mode &, int, int) {},
                              ants == 2 ? &yb[from + (m - 1) * T] : nullptr);
            if (fe.status().locked) return m >= 201 && (m - 201) % 100 == 0 ? long(m - 201) / 100 : -2;
          }
          return -1;
        };
        const long j = locked_at(0);
        if (g_verbose)
          std::printf("%s, %d antenna(s): on after %.0f symbol periods, locked at try %ld (%.0f periods after it came "
                      "on)\n", mode->name, ants, on, j, double(100 * j + 201) - on);
        CHECK(j > 2 && double(100 * j + 201) - on < 400);  // it waited, and locked within 16 ms (25 in the narrow band)
        if (j <= 2) continue;
        CHECK(locked_at(size_t(j) * 100 * T) == 0);
        CHECK(locked_at(size_t(j - 1) * 100 * T) != 0);
        CHECK(locked_at(size_t(j - 2) * 100 * T) != 0);
      }
}

// Two antennas through fades: each fades out (40 dB down for 40 ms, 5 ms in and out) while the other holds. Antenna A
// alone loses the frames of its fades and the re-lock after each, and gives none of them as noise (FrontEnd: a frame
// of noise alone is not given); combined, carrier by carrier, nothing after the first lock is lost. Antenna A alone
// also with its fades 1 and 2 ms later, where the frame each fade spoils has its header and 25 or 50 picture symbols
// before the fall: noise from there on, and as much of it lagging the equalizer's scale as with the fades at the
// frames' starts (SymbolKinds::noise_alone). Main 0ea3d68 gave that frame (0.23 and 0.29 of its cells right) in 7 and
// 8 of 8 draws of the noise, and with the fades at the frames' starts (0.17) as the app's arm64 build.
static void two_antennas_combined_through_fades() {
  const auto fade = [](double t, double first) {
    double db = 0;
    for (double s = first; s < 1; s += 0.2)
      db = std::min(db, -40 * std::clamp(std::min(t - s, s + 0.04 - t) / 0.005, 0.0, 1.0));
    return std::pow(10, db / 20);
  };
  const auto fading = [fade](double later) {  // A fades at 0.10 and 0.30, B at 0.20 and 0.40, each `later` seconds on
    hdztx::Options o;
    o.offset_hz = 1e6;
    o.snr_db = 30;
    o.b_gain = 0.8;
    o.fade_a = [fade, later](double t) { return fade(t, 0.10 + later); };
    o.fade_b = [fade, later](double t) { return fade(t, 0.20 + later); };
    return o;
  };
  const double secs = 0.5;  // 30 frames sent
  const Run a = decode(fading(0), secs, Ants::A), c = decode(fading(0), secs, Ants::Combine);
  show("fades, A alone", a);
  show("fades, combined", c);
  CHECK(c.frames >= 27);
  CHECK(c.worst >= 0.999);
  CHECK(c.st.ants == 2);
  CHECK(a.frames <= c.frames - 4);
  CHECK(a.worst >= 0.99);  // (the decoder kepyur's fix 66ecb98 came with gave the frames its fades spoiled: 0.11)
  for (const auto &[later, what] :
       {std::pair{1e-3, "fades 1 ms later, A alone"}, std::pair{2e-3, "fades 2 ms later, A alone"}}) {
    const Run l = decode(fading(later), secs, Ants::A);
    show(what, l);
    CHECK(l.frames <= c.frames - 4);
    CHECK(l.worst >= 0.99);
  }
}

// Combined, the antennas are weighed carrier by carrier by their signal over their noise, the weights worked out with
// the channel's gains once a pilot cycle (mrc.h). A weak signal: an antenna 12 dB weaker than the other adds a little
// to it and takes nothing from it, and one with nothing on it but its noise (an antenna broken off), or with nothing
// at all (its input dead: zeros, no noise to weigh it by), costs the other nothing. (MEASURED here: of the cells, 0.87
// right from A alone, 0.88 combined with the weaker B; with an equal share of each antenna's equalized carriers 0.53,
// with the shares the wrong way round 0.29.)
static void combined_by_each_antennas_signal() {
  hdztx::Options o;
  o.offset_hz = 1e6;
  o.snr_db = 14;
  const Run a = decode(o, 0.3, Ants::A);
  o.b_gain = 0.25;
  const Run weak = decode(o, 0.3, Ants::Combine);
  o.fade_b = [](double) { return 0.0; };
  const Run noise = decode(o, 0.3, Ants::Combine);
  o.b_dead = true;
  const Run dead = decode(o, 0.3, Ants::Combine);
  show("14 dB, A alone", a);
  show("14 dB, B 12 dB weaker, combined", weak);
  show("14 dB, B its noise alone, combined", noise);
  show("14 dB, B zeros, combined", dead);
  CHECK(a.frames >= 12);
  CHECK(weak.frames >= a.frames && weak.mean >= a.mean);
  CHECK(noise.frames >= a.frames - 1 && noise.mean >= a.mean - 0.005);
  CHECK(dead.frames >= a.frames - 1 && dead.mean >= a.mean - 0.005);
}

// The adapter's DC canceller (hdztx::Options::dc_notch_hz): a notch at the samples' 0 Hz that turns the channel by up
// to 90 degrees on the carriers next to it. With a comb carrier within a carrier or so of it (here, in the narrow band,
// 115 and 117 by the comb carrier 116: the owner's 540p60 recording of 2026-12-05 has it at 114.9; in the wide band
// 75.5 and 77 by 76, where a VTX 2 MHz from the tuned centre puts it) the channel's rotations were unwrapped through the
// notch onto the wrong root now and then (channel.cpp channel_gain), and every carrier from there to the band's centre
// was equalized upside down: a grid of wrong cells in every frame with any antenna setting (main 9fed9fc's front end:
// in 540p60 0.90 to 0.92 of the cells right, the worst frames 0.87 and 0.88; in 720p60 0.93 to 0.97, the worst 0.91 to
// 0.96; 0.99 with the DC between comb carriers; before #79, with Combine in 540p60, symbols of the header's kind inside
// the picture also read as picture there and moved the frame by a symbol: 0.50). That comb carrier is now taken from
// its neighbours: 0.99 in all eight.
static void the_adapters_dc_notch() {
  struct Place {
    const hdz::Mode *mode;
    double dc;  // the samples' 0 Hz as a carrier
  };
  for (const Place p : {Place{&hdz::k540p60, 115}, Place{&hdz::k540p60, 117}, Place{&hdz::k720p60, 75.5}, Place{&hdz::k720p60, 77}})
    for (Ants a : {Ants::A, Ants::Combine}) {
      hdztx::Options o;
      o.mode = p.mode;
      o.offset_hz = -p.dc * hdz::msps(o.mode->band) * 1e6 / hdz::N;
      o.dc_notch_hz = 40e3;
      o.snr_db = 30;
      const Run r = decode(o, 0.5, a);
      char what[80];
      std::snprintf(what, sizeof what, "%s, the DC notch by a comb carrier, %s", p.mode->name, a == Ants::A ? "antenna A" : "combined");
      show(what, r);
      CHECK(r.frames >= 25);  // 30 sent
      CHECK(r.worst >= 0.98);
      CHECK(r.st.dropped == 0);
    }
}

// A weak signal: 8 dB over the noise in each mode, where the decoder before kepyur's fix (66ecb98) no longer told the
// headers from the picture's symbols, or took the header's kind inside the picture for picture (in a second 38 of 60
// frames in 720p60, 15 of 90 in 540p90 crop, 12 of 30 in 1080p30, 15 to 30 % of their cells right). Every frame comes
// after the lock, and none has its cells moved by a symbol: as right as the noise lets a frame be (0.54 of the cells),
// none under 0.5. (960x720p60's too, all taken from symbol 19, as nothing is learned of where its pictures begin in a
// signal this weak: the 39 symbols from there on are of the header's kind, told by how their cells lie, and on this
// transmitter noise alone no longer makes one a picture symbol.)
static void a_weak_signal() {
  for (const hdz::Mode *m : hdz::kModes) {
    hdztx::Options o;
    o.mode = m;
    o.offset_hz = 1e6;
    o.snr_db = 8;
    o.status = hdztx::vtx_byte(*m);
    const double secs = m == &hdz::k1080p30 ? 1.0 : 0.5;
    const Run r = decode(o, secs, Ants::A);
    const int sent = int(secs * m->fps());
    show((std::string(m->name) + ", 8 dB").c_str(), r);
    CHECK(r.frames >= sent - 6);  // (the lock, and the first frames that settle the mode or the status packets)
    CHECK(r.worst >= 0.5 && r.mean >= 0.5);
    CHECK(r.other_mode == 0 && r.st.mode == m);
  }
}

// Fast fades: the signal falls 10 dB in 50 us (a symbol and a half), stays down 2 ms and comes back as fast, every 11
// ms. The equalizer's scale (a running mean of 64 symbols) lags each step: at a fall every symbol's points shrink into
// the 16QAM's inner square for a while, the header's kind's too (their share of inner points up to 1, far over the
// line), and at a rise they swell. Inside the pictures the symbols of the header's kind are told by how their cells lie
// all the same (symbol_kind.h picture_cells), so no frame's cells move by a symbol: after the first ten frames (the
// lock's own) every frame has all its cells in the right quadrant. (The front end before took them for picture symbols
// at the falls: 23 to 27 frames of 36 to 54 with their cells moved, on this transmitter, whose header's kind now lie on
// the axes as a real VTX's do. The inner and outer levels go wrong at the steps whatever the front end does: the
// scale's lag.) And a header in a fall is found by how its symbols' cells lie too (symbol_kind.h picture), so every
// frame comes but the lock's and the first that settle the mode: 35 of the 36 sent in 720p60, 50 of 54 in 540p90 crop,
// 32 of 36 in 1080p30. (By the share's line alone a header at a fall was 13 picture symbols and its frame lost: 33,
// 42 and 24 came.)
static void fast_fades_keep_the_cells_in_place() {
  for (const hdz::Mode *m : {&hdz::k720p60, &hdz::k540p90crop, &hdz::k1080p30}) {
    hdztx::Options o;
    o.mode = m;
    o.offset_hz = 1e6;
    o.snr_db = 30;
    o.fade_a = [](double t) {
      const double p = std::fmod(t + 0.0123, 0.011);
      const double db = p < 50e-6 ? -10 * p / 50e-6 : p < 2.05e-3 ? -10 : p < 2.1e-3 ? -10 * (2.1e-3 - p) / 50e-6 : 0;
      return std::pow(10, db / 20);
    };
    const double secs = m == &hdz::k1080p30 ? 1.2 : 0.6;
    const Run r = decode(o, secs, Ants::A);
    show((std::string(m->name) + ", fast fades").c_str(), r);
    double worst = 1;
    for (size_t i = 10; i < r.quads.size(); i++) worst = std::min(worst, r.quads[i]);
    if (g_verbose) std::printf("  quadrants right, the frames after the first ten: worst %.4f\n", worst);
    CHECK(r.frames >= int(secs * m->fps()) - 6);  // (the lock, and the first frames that settle the mode)
    CHECK(worst >= 0.99);
  }
}

// Samples go missing (a lost bank, a full queue, a recording played again): the symbols after the break start somewhere
// else in the samples, and the front end must find them again. Where they have moved by 256 or 512 samples of a
// symbol's 1056, from either neighbour (so 544 and 800 too), or by 128, the continual pilots still look coherent: all
// sit on carriers that are multiples of 4, and such a move turns each by whole turns. The front end before held its
// lock there with the window off the symbols, frame after frame of noise started on schedule, until half a second
// without a picture made it start over (30 frames of 720p60; at 512 and 544 a run of incoherent symbols came sooner
// by chance). Now the equalizer says that it cannot read the symbols, the cyclic prefix is asked, and the window is
// put onto the symbols again as after any other break (missing_samples_keep_the_lock): after each, no wait for a whole
// frame is longer than three frame periods (two, as measured: the frame the break cut), in both bands.
static void samples_go_missing() {
  for (const hdz::Mode *mode : {&hdz::k720p60, &hdz::k540p60}) {
    hdztx::Options o;
    o.mode = mode;
    o.offset_hz = 1e6;
    o.snr_db = 35;
    hdztx::Transmitter tx(o);
    hdz::FrontEnd fe(o.offset_hz, 8, 1, mode->band);
    Sent sent{tx};
    constexpr size_t kBank = 16384;
    const double rate = hdz::msps(mode->band) * 1e6, period = hdztx::kFs / mode->fps();  // (samples of the 40 MS/s a frame)
    uint64_t pushed = 0;            // samples the decoder has had
    std::vector<uint64_t> good;     // `pushed` at each frame that came cell for cell as sent
    const auto on_frame = [&](const uint8_t *cells, size_t n, const hdz::Mode &m, int, int) {
      if (sent.nearest(cells, n, m).equal >= 0.999) good.push_back(pushed);
    };
    std::vector<int16_t> a(2 * kBank), lost(2 * 4096);
    const auto run = [&](double seconds) {
      for (size_t done = 0; done < size_t(seconds * hdztx::kFs); done += kBank) {
        tx.next(a.data(), nullptr, kBank);
        fe.push(a.data(), kBank, on_frame);
        pushed += kBank;
      }
    };
    run(0.15);
    CHECK(!good.empty());
    for (const int moved : {256, 512, 544, 800, 128}) {
      // as many of the transmitter's samples as move the symbols by `moved` never reach the decoder
      const size_t pairs = size_t(std::lround(moved * hdztx::kFs / rate));
      tx.next(lost.data(), nullptr, pairs);
      const uint64_t at = pushed;
      const size_t before = good.size();
      run(0.15);
      // the longest wait for a whole frame from the break on (the frame the break cut may still come whole right
      // after it: its last symbols were in before)
      uint64_t last = at, longest = 0;
      for (size_t i = before; i < good.size(); i++) longest = std::max(longest, good[i] - last), last = good[i];
      longest = std::max(longest, pushed - last);
      if (g_verbose)
        std::printf("%s, %zu samples missing (the symbols %d on): %zu whole frames in the 0.15 s after, the longest "
                    "wait for one %.2f frame periods\n", mode->name, pairs, moved, good.size() - before,
                    double(longest) / period);
      CHECK(double(longest) <= 3 * period);
    }
    CHECK(fe.status().locked);
  }
}

// After missing samples the front end finds the symbols again without a new lock: the cyclic prefix's answer says
// where they start now, and nothing else has changed (the carrier, the clock, the channel), so the window is moved
// onto them (FrontEnd::move_window) instead of a lock's 200 symbols. Through one lost bank (wifi-sdr's 8192 samples),
// two of them 12 symbols apart (the phone loses them so), three in 30 symbols, and moves the continual pilots do not
// show (256, 512 and 800 samples of the band's): the front end is locked after every bank pushed, and no wait for a
// whole frame from a break on is longer than three frame periods (the frame the break cut, and the next when its
// header fell where the break was being found). And a burst of breaks a few symbols apart, which no answer of the
// prefix outlasts: its moves are not read, the front end locks again (MOVES_UNREAD), and whole frames come within
// three frame periods of the burst's end. In both bands.
static void missing_samples_keep_the_lock() {
  for (const hdz::Mode *mode : {&hdz::k720p60, &hdz::k540p60}) {
    hdztx::Options o;
    o.mode = mode;
    o.offset_hz = 1e6;
    o.snr_db = 35;
    hdztx::Transmitter tx(o);
    hdz::FrontEnd fe(o.offset_hz, 8, 1, mode->band);
    Sent sent{tx};
    constexpr size_t kBank = 8192;
    const double rate = hdz::msps(mode->band) * 1e6, period = hdztx::kFs / mode->fps();  // (samples of the 40 MS/s a frame)
    const auto pairs_of = [&](double samples) { return size_t(std::lround(samples * hdztx::kFs / rate)); };  // (the band's)
    uint64_t pushed = 0;         // samples the decoder has had
    std::vector<uint64_t> good;  // `pushed` at each frame that came cell for cell as sent
    const auto on_frame = [&](const uint8_t *cells, size_t n, const hdz::Mode &m, int, int) {
      if (sent.nearest(cells, n, m).equal >= 0.999) good.push_back(pushed);
    };
    std::vector<int16_t> a(2 * kBank);
    bool held = true;  // locked after every push
    const auto push = [&](size_t n) {
      for (size_t k = 0; k < n; k += kBank) {
        const size_t m = std::min(kBank, n - k);
        tx.next(a.data(), nullptr, m);
        fe.push(a.data(), m, on_frame);
        pushed += m;
        held = held && fe.status().locked;
      }
    };
    const auto lose = [&](size_t n) {
      for (size_t k = 0; k < n; k += kBank) tx.next(a.data(), nullptr, std::min(kBank, n - k));
    };
    // the longest wait for a whole frame from `at` on
    const auto longest_from = [&](uint64_t at, size_t from) {
      uint64_t last = at, longest = 0;
      for (size_t i = from; i < good.size(); i++) longest = std::max(longest, good[i] - last), last = good[i];
      return std::max(longest, pushed - last);
    };
    push(size_t(0.15 * hdztx::kFs));
    CHECK(fe.status().locked && !good.empty());
    const size_t sym = pairs_of(1056);  // a symbol's pairs
    struct Break {
      const char *what;
      std::vector<size_t> lost;  // pairs lost, with a symbol's pairs ...
      size_t apart;              // ... times this between them
    };
    const Break breaks[] = {{"a bank", {kBank}, 0},
                            {"two banks 12 symbols apart", {kBank, kBank}, 12},
                            {"three banks in 30 symbols", {kBank, kBank, kBank}, 15},
                            {"256 samples", {pairs_of(256)}, 0},
                            {"512 samples", {pairs_of(512)}, 0},
                            {"800 samples", {pairs_of(800)}, 0}};
    for (const Break &b : breaks) {
      const uint64_t at = pushed;
      const size_t before = good.size();
      held = true;
      for (size_t i = 0; i < b.lost.size(); i++) {
        if (i) push(b.apart * sym);
        lose(b.lost[i]);
      }
      push(size_t(0.12 * hdztx::kFs));
      const uint64_t longest = longest_from(at, before);
      if (g_verbose)
        std::printf("%s, %s missing: %s, %zu whole frames in the 0.12 s after, the longest wait for one %.2f frame "
                    "periods\n", mode->name, b.what, held ? "locked throughout" : "LOCKED AGAIN",
                    good.size() - before, double(longest) / period);
      CHECK(held);
      CHECK(double(longest) <= 3 * period);
    }
    // the burst: 300 samples lost every 6 symbols, 40 times
    held = true;
    for (int i = 0; i < 40; i++) push(6 * sym), lose(pairs_of(300));
    const bool held_burst = held;
    const uint64_t end = pushed;
    const size_t before = good.size();
    push(size_t(0.15 * hdztx::kFs));
    const uint64_t longest = longest_from(end, before);
    if (g_verbose)
      std::printf("%s, a burst of breaks: %s, then %zu whole frames in 0.15 s, the longest wait for one %.2f frame "
                  "periods\n", mode->name, held_burst ? "locked throughout" : "locked again", good.size() - before,
                  double(longest) / period);
    CHECK(!held_burst);
    CHECK(double(longest) <= 3 * period);
    CHECK(fe.status().locked);
  }
}

// Which frame a decoder gave, by its number as sent: the sent frame with the most of its cells as decoded, if that is
// at least `share` of them (-1: none). (The test card's frames differ only where its box is.)
static int which_frame(Sent &sent, const uint8_t *cells, size_t n, const hdz::Mode &mode, double share) {
  const Sent::Match best = sent.nearest(cells, n, mode);
  return best.equal >= share ? best.frame : -1;
}

// A front end locked to the synthetic transmitter, then a break in the samples (a lost bank, where the window is moved,
// or with `burst` 40 breaks that end in a new lock), then 7 frames. `runs`: in that many frames from the first whose
// header comes after the break (`from`), a header-like run in the picture: 14 symbols of the header's kind in a row,
// 100 to 113, as a fade's turned symbols read on the phone's recordings (they carry no cells, so a frame's last cells,
// 3 to 4 % of its stream, are not sent: a frame is told by 0.9 of its cells as sent, where one begun at the run has
// hardly any). `faded`: frame `from`'s header's first symbols, 3 to 3 + faded - 1, faded out.
struct AfterBreak {
  int from = -1;           // the first frame whose header comes after the break
  std::vector<int> came;   // the frames given, by their number as sent
  int out_of_place = 0;    // frames given that are none of those sent
  bool locked = false;
  bool has(int f) const { return std::find(came.begin(), came.end(), f) != came.end(); }
};
static AfterBreak after_a_break(const hdz::Mode &mode, bool burst, int runs, int faded = 0) {
  AfterBreak r;
  hdztx::Options o;
  o.mode = &mode;
  o.offset_hz = 1e6;
  o.snr_db = 35;
  o.header_kind = [&r, runs](int f, int s) { return r.from >= 0 && f >= r.from && f < r.from + runs && s >= 100 && s < 114; };
  o.fade_a = [&r, &mode, faded](double t) {
    const hdztx::Place at = hdztx::place_at(mode, t);
    return r.from >= 0 && at.frame == r.from && at.symbol >= 3 && at.symbol < 3 + faded ? 0.001 : 1.0;
  };
  hdztx::Transmitter tx(o);
  hdz::FrontEnd fe(o.offset_hz, 8, 1, mode.band);
  Sent sent{tx};
  const auto on_frame = [&](const uint8_t *cells, size_t n, const hdz::Mode &m, int, int) {
    const int f = which_frame(sent, cells, n, m, 0.9);
    if (f < 0) r.out_of_place++;
    else r.came.push_back(f);
  };
  constexpr size_t kBank = 8192;
  std::vector<int16_t> a(2 * kBank);
  const auto push = [&](size_t pairs) {
    for (size_t k = 0; k < pairs; k += kBank) {
      const size_t n = std::min(kBank, pairs - k);
      tx.next(a.data(), nullptr, n);
      fe.push(a.data(), n, on_frame);
    }
  };
  const auto lose = [&](size_t n) { tx.next(a.data(), nullptr, n); };  // (n <= kBank)
  const double period = hdztx::kFs / mode.fps();
  push(size_t(12 * period));  // the lock, and the mode settled
  if (burst) {
    const size_t sym = size_t(std::lround(1056 * hdztx::kFs / (hdz::msps(mode.band) * 1e6)));
    for (int i = 0; i < 40; i++) push(6 * sym), lose(sym * 300 / 1056);
  } else {
    lose(kBank);
  }
  r.from = tx.frames_begun();
  push(size_t(7 * period));
  r.locked = fe.status().locked;
  return r;
}

// A header-like run in the first two frames after a break. Until two headers whole frames apart showed the frames'
// rhythm again, such a run began a frame of its own, 97 symbols into the true one, which went, and so did the next
// (MEASURED on the phone's recordings: 7 true frames so given up as recorded, 4 after a move and 3 after a lock). A
// frame that says the VTX's mode by the run of the header's kind after its header (540p90 crop and 1080p30) is the
// VTX's, and a header in its picture begins nothing (FrontEnd::own_span). So every frame whose header comes after the
// window is on the symbols again comes, in place.
static void a_header_like_run_after_a_break() {
  for (const hdz::Mode *mode : {&hdz::k540p90crop, &hdz::k1080p30}) {
    for (const bool burst : {false, true}) {
      const AfterBreak r = after_a_break(*mode, burst, 2);
      int missed = 0;
      std::string which;
      for (int f = r.from; f < r.from + 5; f++)
        if (!r.has(f)) missed++, which += " " + std::to_string(f - r.from);
      if (g_verbose)
        std::printf("%s, a header-like run in the first two frames after %s: of the five frames from the break on %d "
                    "not given (%s), %d frames out of place\n", mode->name,
                    burst ? "a burst of breaks and a lock" : "a lost bank", missed, which.c_str(), r.out_of_place);
      CHECK(r.out_of_place == 0);
      CHECK(missed <= (burst ? 1 : 0));  // (after the burst the lock may take the first one's header)
      CHECK(r.locked);
    }
  }
}

// What a frame's word on its mode proves (FrontEnd::own_span): that it began at a header, not where to the symbol.
// - In 720p60 nothing: a frame begun at a header-like run inside a picture reads as 720p60 too. After a lost bank, with
//   the first frame's header faded out and a run in its picture, a frame begins at the run, and the next frame's header
//   begins its frame all the same. (Taken as the VTX's, the frame at the run kept that header out and was given, out of
//   place.)
// - A 540p90 crop frame says so begun up to 7 symbols late. After a lost bank, the first frame's header seen five
//   symbols late (its first five faded), the next frame's header five symbols sooner than a frame after it begins its
//   frame. (Kept out to a whole frame on, it was lost.) The frame begun five symbols late is given out of place, as it
//   always was: its cells are taken from its symbol 55.
static void what_a_frames_word_proves() {
  const AfterBreak a = after_a_break(hdz::k720p60, false, 1, 16);
  const AfterBreak b = after_a_break(hdz::k540p90crop, false, 0, 5);
  if (g_verbose)
    std::printf("720p60, the first frame after a lost bank begun at a header-like run (its header faded): the next frame "
                "%s, %d out of place; 540p90 crop, the first frame's header seen five symbols late: the next frame %s, %d "
                "out of place\n", a.has(a.from + 1) ? "given" : "NOT GIVEN", a.out_of_place,
                b.has(b.from + 1) ? "given" : "NOT GIVEN", b.out_of_place);
  CHECK(a.has(a.from + 1) && a.has(a.from + 2) && a.out_of_place == 0 && a.locked);
  CHECK(b.has(b.from + 1) && b.has(b.from + 2) && b.out_of_place <= 1 && b.locked);
}

// Headers seen late: a fade over the first ten symbols of two 540p90 crop headers in a row (symbols 3 to 12) leaves
// each one's run of the header's kind to be found ten symbols on (its kind runs to symbol 54). A header late against
// the frames' rhythm by no more than its mode's run allows is that frame's header seen late, not a sign that the
// frames have moved: it begins nothing, and the next header, on the rhythm, begins its frame. (Before, two such headers
// a frame apart were taken for moved frames: a frame began ten symbols late and read as another mode, the next true
// header was passed over as off the rhythm, and three frames went where two do. MEASURED on rec-134831 as recorded:
// two such headers in a fade, and the two whole frames after them.) Frames 4 and 5, before a long frame has told the
// place in the cycle (so no frame is started on schedule; a fresh front end's first frames go to settling the mode).
// Then samples go missing in whole symbols, five of them, where the window stays on the symbols: the frames have
// moved, and are followed.
static void late_headers_keep_the_frames_place() {
  const hdz::Mode &m = hdz::k540p90crop;
  hdztx::Options o;
  o.mode = &m;
  o.offset_hz = 1e6;
  o.snr_db = 35;
  o.fade_a = [](double t) {
    const hdztx::Place at = hdztx::place_at(hdz::k540p90crop, t);
    return (at.frame == 4 || at.frame == 5) && at.symbol >= 3 && at.symbol < 13 ? 0.001 : 1.0;
  };
  hdztx::Transmitter tx(o);
  hdz::FrontEnd fe(o.offset_hz, 8, 1, m.band);
  Sent sent{tx};
  std::vector<int> came;
  int wrong = 0;
  const auto on_frame = [&](const uint8_t *cells, size_t n, const hdz::Mode &mode, int, int) {
    const int f = which_frame(sent, cells, n, mode, 0.999);
    if (f < 0) wrong++;
    else came.push_back(f);
  };
  constexpr size_t kBank = 8192;
  std::vector<int16_t> a(2 * kBank);
  const auto push = [&](size_t pairs) {
    for (size_t k = 0; k < pairs; k += kBank) {
      const size_t n = std::min(kBank, pairs - k);
      tx.next(a.data(), nullptr, n);
      fe.push(a.data(), n, on_frame);
    }
  };
  const auto has = [&](int f) { return std::find(came.begin(), came.end(), f) != came.end(); };
  const double period = hdztx::kFs / m.fps();  // (samples of the 40 MS/s a frame)
  push(size_t(9.5 * period));
  if (g_verbose)
    std::printf("540p90 crop, headers 4 and 5 seen ten symbols late: frames 3, 6, 7 and 8 %s, %s, %s, %s\n",
                has(3) ? "given" : "NOT GIVEN", has(6) ? "given" : "NOT GIVEN", has(7) ? "given" : "NOT GIVEN",
                has(8) ? "given" : "NOT GIVEN");
  CHECK(wrong == 0);
  CHECK(has(3) && has(6) && has(7) && has(8));
  // five symbols' samples lost: the window stays on the symbols, and the frames come five symbols sooner
  const int cut = tx.frames_begun() - 1;  // (the frame under way: its cells after the loss are five symbols' off)
  std::vector<int16_t> lost(2 * size_t(std::lround(5 * 1056 * hdztx::kFs / (hdz::msps(m.band) * 1e6))));
  tx.next(lost.data(), nullptr, lost.size() / 2);
  const size_t before = came.size();
  wrong = 0;
  push(size_t(8 * period));
  int first = -1;
  for (size_t i = before; i < came.size(); i++)
    if (came[i] > cut && first < 0) first = came[i];
  if (g_verbose)
    std::printf("then five symbols lost in frame %d: the first frame after it given %d, %d frames out of place\n", cut,
                first, wrong);
  CHECK(wrong <= 1);                              // (the frame the loss cut, when it comes)
  CHECK(first >= 0 && first <= cut + 3);          // (the moved frames are followed from the second header on them)
  CHECK(has(first + 1) && has(first + 2) && has(first + 3));
  CHECK(fe.status().locked);
}

// The better of two antennas at a time (select.h): an antenna that goes dark is left for the other, which then gives
// every frame; a clean antenna is never left, however the other one does (a change spoils the frame it falls in).
static void the_better_antenna() {
  hdztx::Options o;
  o.offset_hz = 1e6;
  o.snr_db = 30;
  o.b_gain = 0.8;
  o.fade_a = [](double t) { return t < 0.1 ? 1.0 : 0.003; };  // A blocked from 0.1 s on (50 dB down)
  const Run a = decode(o, 0.5, Ants::A), best = decode(o, 0.5, Ants::Best);
  show("A dark, A alone", a);
  show("A dark, best", best);
  CHECK(a.frames <= 7);
  CHECK(best.frames >= a.frames + 18);
  CHECK(best.switches == 1);
  CHECK(best.st.locked);
  hdztx::Options f;
  f.offset_hz = 1e6;
  f.snr_db = 30;
  f.b_gain = 1.2;  // B the stronger, and fading in and out
  f.fade_b = [](double t) { return 0.5 + 0.5 * std::sin(2 * M_PI * 15 * t); };
  const Run keep = decode(f, 0.3, Ants::Best);
  show("A clean, best", keep);
  CHECK(keep.switches == 0);
  CHECK(keep.frames >= 15);
  CHECK(keep.worst >= 0.999);
}

// The adapter's own offset (its LO leak: about 10 LSB on path A and 6 on B in the phone's recordings; here twice that
// or more, (21, -13) and (-17, 12)) sits at the samples' centre, which the radio tunes to the 5 MHz grid: 1 MHz from
// R4's carrier it falls on data carriers, on R2 in the signal's empty centre, where the front end reads the noise (a
// VTX is a little off its channel, 70 to 90 kHz in the phone's recordings: there the offset is 3 carriers from the
// centre). The resampler takes it out of whatever it is given (resample.h; Best's selector each antenna's own before
// it, select.h), so on every use of the antennas the frames, their error and the antennas' signal over noise are those
// of the signal without it.
static void the_adapters_offset() {
  for (const double channel_hz : {1e6, 0.0}) {
    for (const Ants ants : {Ants::A, Ants::Combine, Ants::Best}) {
      hdztx::Options o;
      o.offset_hz = channel_hz + 70e3;
      o.snr_db = 30;
      o.b_gain = 0.8;
      const Run clean = decode(o, 0.3, ants, channel_hz);
      o.leak_a = {21, -13}, o.leak_b = {-17, 12};
      const Run leak = decode(o, 0.3, ants, channel_hz);
      const std::string what = std::string(channel_hz ? "R4" : "R2") +
                               (ants == Ants::A ? ", one antenna" : ants == Ants::Combine ? ", combined" : ", best");
      show((what + ", no offset").c_str(), clean);
      show((what + ", the adapter's offset").c_str(), leak);
      CHECK(leak.frames >= clean.frames - 1);
      CHECK(leak.worst >= 0.999);
      CHECK(std::fabs(leak.st.evm_db - clean.st.evm_db) < 0.5);
      CHECK(std::fabs(leak.st.ant_snr_db[0] - clean.st.ant_snr_db[0]) < 1);
      CHECK(ants != Ants::Combine || std::fabs(leak.st.ant_snr_db[1] - clean.st.ant_snr_db[1]) < 1);
    }
  }
}

// The resampler's two arithmetics (resample.h): Float, and Half, which the phones run. A transmitter's samples
// through both; what Half's output differs from Float's by, dB under Float's.
struct TwoResampled {
  std::vector<std::complex<float>> flt, half;
  double db() const {
    double err = 0, sig = 0;
    for (size_t i = 0; i < flt.size(); i++) err += std::norm(half[i] - flt[i]), sig += std::norm(flt[i]);
    return 10 * std::log10(err / sig);
  }
};
static std::vector<std::complex<float>> resampled(hdz::Resampler &&rs, const std::vector<int16_t> &iq, size_t chunk) {
  std::vector<std::complex<float>> y(rs.capacity(iq.size() / 2) + 2 * (iq.size() / 2 / chunk + 1));
  size_t n = 0;
  for (size_t at = 0; at < iq.size() / 2; at += chunk)
    n += rs.process(&iq[2 * at], std::min(chunk, iq.size() / 2 - at), &y[n]);
  y.resize(n);
  return y;
}
static TwoResampled both_arithmetics(const std::vector<int16_t> &iq, double offset_hz, hdz::Band band) {
  using A = hdz::Resampler::Arithmetic;
  return {resampled(hdz::Resampler(offset_hz, band, A::Float), iq, 8192),
          resampled(hdz::Resampler(offset_hz, band, A::Half), iq, 8192)};
}
static bool same_bits(const std::vector<std::complex<float>> &a, const std::vector<std::complex<float>> &b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof a[0]) == 0;
}
static bool no_half() {  // (an arm64 core before ARMv8.2)
  if (!hdz::Resampler::has_half()) std::printf("this machine has no 16-bit floats: Half is not tested\n");
  return !hdz::Resampler::has_half();
}

// Half gives Float's output within its rounding, and as near at any level: the gain's 150, its ceiling, a dead
// antenna's noise; in both bands, with the adapter's offset on the samples; the same whatever the chunks (odd ones
// too: its mixer works eight at a time); an input at full scale stays inside a 16-bit float; and at an offset its
// oscillator's table cannot hold, the Resampler is Float.
static void the_resampler_in_half_floats() {
  using A = hdz::Resampler::Arithmetic;
  if (no_half()) return;
  for (const hdz::Mode *mode : {&hdz::k720p60, &hdz::k540p60})
    for (const double level : {150.0, 245.0, 10.0}) {
      hdztx::Options o;
      o.mode = mode;
      o.offset_hz = mode == &hdz::k720p60 ? 1e6 : -2e6;
      o.level = level;
      o.leak_a = {21, -13};
      hdztx::Transmitter tx(o);
      std::vector<int16_t> iq(2 * 200000);  // 5 ms (off a PC's plain C++, Half takes 100 times as long)
      tx.next(iq.data(), nullptr, iq.size() / 2);
      const TwoResampled y = both_arithmetics(iq, o.offset_hz, mode->band);
      if (g_verbose) std::printf("%s, level %.0f: half floats %.1f dB from float\n", mode->name, level, y.db());
      CHECK(y.half.size() == y.flt.size());
      CHECK(y.db() < -60);  // (-63 to -68 dB)
      for (const size_t chunk : {size_t(200000), size_t(7)})
        CHECK(same_bits(resampled(hdz::Resampler(o.offset_hz, mode->band, A::Half), iq, chunk), y.half));
    }
  // full scale, turning slowly, and its corners (the mixed samples are 1.4 times the range there)
  std::vector<int16_t> iq(2 * 20000);
  for (size_t i = 0; i < iq.size() / 2; i++) {
    const double a = 2 * M_PI * 30e3 * double(i) / 40e6;
    iq[2 * i] = int16_t(std::lround(32767 * std::cos(a))), iq[2 * i + 1] = int16_t(std::lround(32767 * std::sin(a)));
  }
  for (size_t i = 0; i < 2000; i++) iq[2 * i] = iq[2 * i + 1] = i < 1000 ? 32767 : -32768;
  const TwoResampled y = both_arithmetics(iq, 1e6, hdz::Band::Wide);
  double worst = 0;
  for (size_t i = 0; i < y.flt.size(); i++) worst = std::max<double>(worst, std::abs(y.half[i] - y.flt[i]));
  if (g_verbose) std::printf("full scale: half floats at most %.4f from float (full scale: 1)\n", worst);
  CHECK(worst < 0.004);
  // 1 MHz and 10 kHz are whole turns of the table, 1234 Hz is not
  CHECK(hdz::Resampler(1e6, hdz::Band::Wide, A::Half).arithmetic() == A::Half);
  CHECK(hdz::Resampler(-2.34e6, hdz::Band::Narrow, A::Half).arithmetic() == A::Half);
  CHECK(hdz::Resampler(1e6, hdz::Band::Wide, A::Float).arithmetic() == A::Float);
  CHECK(hdz::Resampler(1e6 + 1234, hdz::Band::Wide, A::Half).arithmetic() == A::Float);
  CHECK(same_bits(resampled(hdz::Resampler(1e6 + 1234, hdz::Band::Wide, A::Half), iq, 8192),
                  resampled(hdz::Resampler(1e6 + 1234, hdz::Band::Wide, A::Float), iq, 8192)));
}

// Half's arithmetic is IEEE's, each step rounded once, so every machine gives the same bits: NEON's FP16 instructions
// on a phone (and under qemu), plain C++ on a PC. Held to that by its output's sum over samples that are whole numbers
// themselves (quiet ones, as the gain keeps them, at full scale; with an offset; odd chunks), in both bands.
static void the_resampler_is_the_same_on_every_machine() {
  if (no_half()) return;
  std::vector<int16_t> iq(2 * 60000);
  uint32_t seed = 1;
  for (size_t i = 0; i < iq.size(); i++) {
    seed = seed * 1664525u + 1013904223u;
    const int v = int(seed >> 16) - 32768, shift = i < 40000 ? 9 : i < 80000 ? 3 : 0;  // +-64, +-4096, the whole range
    iq[i] = int16_t(std::clamp(v / (1 << shift) + (i % 2 ? -208 : 336), -32768, 32767));
  }
  const auto sum_of = [&](double offset_hz, hdz::Band band) {
    uint64_t h = 1469598103934665603ull;  // FNV-1a of the output's bytes
    for (const size_t chunk : {size_t(8192), size_t(1001)}) {
      const auto y = resampled(hdz::Resampler(offset_hz, band, hdz::Resampler::Arithmetic::Half), iq, chunk);
      const auto *bytes = reinterpret_cast<const unsigned char *>(y.data());
      for (size_t i = 0; i < y.size() * sizeof y[0]; i++) h = (h ^ bytes[i]) * 1099511628211ull;
    }
    return h;
  };
  const uint64_t wide = sum_of(2e6, hdz::Band::Wide), narrow = sum_of(-1e6, hdz::Band::Narrow);
  if (g_verbose) std::printf("half floats' sums: wide %016llx, narrow %016llx\n", (unsigned long long)wide,
                             (unsigned long long)narrow);
  CHECK(wide == 0x7a7ec62340f5d7dbull);
  CHECK(narrow == 0xd3e624f2fe6da303ull);
}

// The decoder on Half's samples, as a phone runs it: the frames, their cells, the error and the carrier it reports
// are Float's, on a clean signal, a weak one off its channel, and two antennas combined, the adapter's offset on all.
static void the_decoder_on_the_half_float_resampler() {
  using A = hdz::Resampler::Arithmetic;
  if (no_half()) return;
  const A machines = hdz::Resampler::default_arithmetic();
  struct Case {
    const char *what;
    double offset_hz, decoder_hz, snr_db;
    Ants ants;
  };
  for (const Case &c : {Case{"clean", 1e6, 1e6, 35, Ants::A}, Case{"14 dB, 40 kHz off", -2.3e6, -2.34e6, 14, Ants::A},
                        Case{"combined", 2e6 + 70e3, 2e6, 25, Ants::Combine}}) {
    hdztx::Options o;
    o.offset_hz = c.offset_hz, o.snr_db = c.snr_db;
    o.leak_a = {21, -13}, o.leak_b = {-17, 12};
    Run r[2];
    for (const A a : {A::Float, A::Half}) {
      hdz::Resampler::set_default(a);
      r[a == A::Half] = decode(o, 0.15, c.ants, c.decoder_hz);  // 9 frames sent
      show((std::string(c.what) + (a == A::Half ? ", half floats" : ", float")).c_str(), r[a == A::Half]);
    }
    const Run &flt = r[0], &half = r[1];
    CHECK(half.st.locked && half.frames >= 6);
    CHECK(half.frames == flt.frames);
    CHECK(half.mean >= flt.mean - 0.01);
    CHECK(std::fabs(half.st.evm_db - flt.st.evm_db) < 0.2);
    CHECK(std::fabs(half.st.carrier_hz - c.offset_hz) < 2e3);  // where the VTX is, not where the decoder was told
    CHECK(std::fabs(half.st.carrier_hz - flt.st.carrier_hz) < 100);
    CHECK(std::fabs(half.st.ant_snr_db[0] - flt.st.ant_snr_db[0]) < 0.3);
  }
  hdz::Resampler::set_default(machines);
}

// A clean signal in 540p90 crop: after the lock and the frames that settle the mode, every frame comes, 90 a second,
// cell for cell as sent, its last units from the next frame's first symbols.
static void a_clean_540p90_signal() {
  hdztx::Options o;
  o.mode = &hdz::k540p90crop;
  o.offset_hz = 1e6;
  o.snr_db = 35;
  const Run r = decode(o, 0.3, Ants::A);
  show("540p90 crop, clean", r);
  CHECK(r.frames >= 22);  // 27 sent in 0.3 s
  CHECK(r.worst >= 0.999);
  CHECK(r.other_mode == 0);
  CHECK(r.st.locked && r.st.mode == &hdz::k540p90crop);
  CHECK(r.st.evm_db < -22);  // (720p60's -26: a sixth of 540p90's symbols are the header's, of more power)
  // and with both antennas combined, and through a 25 ppm clock
  o.clock_ppm = 25, o.snr_db = 25;
  const Run c = decode(o, 0.3, Ants::Combine);
  show("540p90 crop, two antennas, 25 ppm", c);
  CHECK(c.frames >= 22 && c.worst >= 0.999 && c.other_mode == 0 && c.st.mode == &hdz::k540p90crop);
}

// A clean signal in 1080p30: likewise, 30 frames a second in units of 54 cells, each one's last units from the next
// frame's symbol 2.
static void a_clean_1080p30_signal() {
  hdztx::Options o;
  o.mode = &hdz::k1080p30;
  o.offset_hz = 1e6;
  o.snr_db = 35;
  const Run r = decode(o, 0.6, Ants::A);
  show("1080p30, clean", r);
  CHECK(r.frames >= 13);  // 18 sent in 0.6 s
  CHECK(r.worst >= 0.999);
  CHECK(r.other_mode == 0);
  CHECK(r.st.locked && r.st.mode == &hdz::k1080p30);
  CHECK(r.st.evm_db < -24);
  o.clock_ppm = 25, o.snr_db = 25;
  const Run c = decode(o, 0.6, Ants::Combine);
  show("1080p30, two antennas, 25 ppm", c);
  CHECK(c.frames >= 13 && c.worst >= 0.999 && c.other_mode == 0 && c.st.mode == &hdz::k1080p30);
}

// 540p90 and 540p60 as recordings of a real VTX show them (mode.h, hdz_tx.h): their pictures begin at symbol 38 in
// some frames and at 39 in the rest (540p90 in the four frames after a long one, 540p60 in two frames of 60). Every
// frame comes whole, from the first after the status packets: they are taken from 38, the earliest they begin. (From
// the median of where the last frames' pictures began, 39, those that begin at 38 lost that symbol's cells and had the
// rest moved: on the recordings bursts of static, 2 or 4 frames in 11 of 540p90, 2 in 59 of 540p60.) And at 8 dB, with
// the frames' symbols 20 to 34 3 dB down: as noise draws a weak real VTX's symbols of the header's kind towards the
// inner points (on a recording with noise added they were taken for picture 15 to 53 % of the time), so the dip draws
// the transmitter's (the equalizer's scale, a mean over 64 symbols, lags it). From 38 every frame comes as right as
// 8 dB lets it (the 0.53 of a_weak_signal); taken from symbol 19, every 540p90 frame came moved (0.26 of its cells
// right). That is all this half shows: that the header's symbols before 38 are kept out. Symbol 38 of a frame whose
// picture begins at 39 is open to noise all the same (mode.h PictureStart), and is not dipped here.
static void two_starts_as_recorded() {
  for (const hdz::Mode *m : {&hdz::k540p90, &hdz::k540p60}) {
    hdztx::Options o;
    o.mode = m;
    o.offset_hz = 1e6;
    o.snr_db = 30;
    o.status = hdztx::vtx_byte(*m);
    // 540p90: 54 frames sent, five cycles of 11; 540p60: 48, frames 12 and 42 among them
    const double secs = m == &hdz::k540p90 ? 0.6 : 0.8;
    const int sent = int(secs * m->fps());
    const Run r = decode(o, secs, Ants::Combine);
    show((std::string(m->name) + " as recorded").c_str(), r);
    CHECK(r.frames >= sent - 8);  // (the lock, and the first status packets)
    CHECK(r.worst >= 0.999 && r.other_mode == 0 && r.st.mode == m);
    o.snr_db = 8;
    // 3 dB down over every frame's symbols 20 to 34, from the second frame (in the first, before the lock has a scale,
    // the dip took a narrow front end's scale down with it: 0.32 of the frame right, wherever it was taken from)
    o.fade_a = [m](double t) {
      const hdztx::Place at = hdztx::place_at(*m, t);
      return at.frame >= 1 && at.symbol >= 20 && at.symbol < 35 ? std::pow(10, -3 / 20.0) : 1.0;
    };
    const Run d = decode(o, secs, Ants::A);
    show((std::string(m->name) + " at 8 dB, the symbols after the header 3 dB down").c_str(), d);
    CHECK(d.frames >= sent - 8);
    CHECK(d.worst >= 0.5 && d.other_mode == 0);
  }
}

// 1080p30 as recordings of a real VTX show it (mode.h, hdz_tx.h header_late): through stretches of frames the header
// of each cycle's long frame comes a symbol late against its picture, which then begins at symbol 34 from that
// header's start where it else begins at 35. The transmitter's stretches (three cycles without, three with) at 14 dB,
// where a frame begun on schedule is given up as noise: by the first late header the front end knows the frames'
// cycle, so that frame is due a symbol before its header ends; it comes all the same, the header its own when it
// ends (before, the stretch's three late frames went: 20 frames for 23). And every fourth header late from the first
// frame on, so that the front end learns the cycle from the late headers themselves and those frames begin at their
// headers, their pictures at 34: every frame whole, clean and at 8 dB (with 1080p30's pictures taken from 35 the late
// frames lost their first symbol's cells and had the rest out of place: on this card 0.53 of their cells right clean
// and 0.30 at 8 dB, where a frame in place has all of them and 0.54).
static void late_headers_as_recorded() {
  hdztx::Options o;
  o.mode = &hdz::k1080p30;
  o.offset_hz = 1e6;
  o.snr_db = 14;
  const Run r = decode(o, 0.9, Ants::A);  // 27 frames sent, the late ones 15, 19 and 23
  show("1080p30, late headers in stretches, 14 dB", r);
  CHECK(r.frames >= 23);  // (the lock's first frames)
  CHECK(r.worst >= 0.85 && r.other_mode == 0 && r.st.mode == &hdz::k1080p30);
  o.late = [](int frame) { return frame % 4 == 3; };
  for (const double snr : {30.0, 8.0}) {
    o.snr_db = snr;
    const Run a = decode(o, 0.5, Ants::A);  // 15 sent, the late ones 3, 7 and 11
    show(("1080p30, every fourth header late from the first, " + std::to_string(int(snr)) + " dB").c_str(), a);
    CHECK(a.frames >= 10);
    CHECK(a.worst >= (snr > 20 ? 0.999 : 0.5) && a.other_mode == 0);
  }
}

// A start learned and kept (mode.h PictureStart), on 960x720p60, the mode whose picture's start was not measured: 4.6 s
// of clean signal, in which the front end learns where its pictures begin (the transmitter's at 58, after 39 symbols
// of the header's kind from the 19 its mode says), then half a second at 8 dB with the frames' symbols 20 to 34 3 dB
// down, which draws those towards the inner points as noise draws a weak real VTX's (two_starts_as_recorded). The
// frames of that half second come as right as 8 dB lets them: what was learned in the clean signal holds. (Taken from
// 19, as they are before anything is learned, they came moved. Whether the noise teaches does not show here: with
// SymbolKinds::quiet left out, the half second's frames are the same. kp_hdz_rules_tests holds quiet().)
static void a_start_learned_and_kept_through_noise() {
  const hdz::Mode &m = hdz::k960x720p60;
  hdztx::Options o;
  o.mode = &m;
  o.offset_hz = 1e6;
  o.snr_db = 30;
  o.status = hdztx::vtx_byte(m);
  const double clean_s = 4.6, secs = clean_s + 0.5;
  const double weak = std::pow(10, (8 - 30) / 20.0), dip = std::pow(10, -3 / 20.0);
  o.fade_a = [&](double t) {
    if (t < clean_s) return 1.0;
    const hdztx::Place at = hdztx::place_at(m, t);
    return at.symbol >= 20 && at.symbol < 35 ? weak * dip : weak;
  };
  const Run r = decode(o, secs, Ants::A);
  show("960x720p60, a start learned, then 8 dB with the symbols after the header 3 dB down", r);
  const int sent = int(secs * m.fps()), last = 24;  // the last 24 frames are of the weak half second (30 sent in it)
  CHECK(r.frames >= sent - 8 && r.other_mode == 0 && r.st.mode == &m);
  CHECK(int(r.each.size()) > 2 * last);
  if (int(r.each.size()) <= 2 * last) return;
  const double worst_weak = *std::min_element(r.each.end() - last, r.each.end());
  const double worst_clean = *std::min_element(r.each.begin(), r.each.end() - last - 10);
  if (g_verbose) std::printf("  worst frame of the clean part %.4f, of the last %d %.4f\n", worst_clean, last,
                             worst_weak);
  CHECK(worst_clean >= 0.999);
  CHECK(worst_weak >= 0.5);
}

// Low latency (FrontEnd::set_strips): a frame's rows in strips, each with its own rows' cells as soon as those are in,
// down the picture without gaps or overlaps; put together they are the whole-frame front end's frames, cell for cell,
// in each mode; and so they are with the strips switched on and off anywhere in a frame (as the setting can be).
static void strips_add_up() {
  constexpr int kRows = 10;
  for (const hdz::Mode *m : hdz::kModes) {
    hdztx::Options o;
    o.mode = m;
    o.offset_hz = 1e6;
    o.snr_db = 30;
    o.status = hdztx::vtx_byte(*m);  // (the modes the frames do not tell)
    hdztx::Transmitter tx(o);
    hdz::FrontEnd whole(1e6, 8, 1, m->band), strips(1e6, 8, 1, m->band), switched(1e6, 8, 1, m->band);
    strips.set_strips(kRows);
    std::vector<std::vector<uint8_t>> frames[3];  // whole, strips, switched
    struct Join {  // a frame put together from its strips
      std::vector<uint8_t> cells;
      int next_row = 0, parts = 0, gaps = 0, short_strips = 0, odd_cells = 0;
    } join[2];
    const auto on_whole = [&](const uint8_t *cells, size_t n, const hdz::Mode &, int row0, int row1) {
      CHECK(row0 == 0 && row1 == m->rows);
      frames[0].emplace_back(cells, cells + n);
    };
    const auto joining = [&](int k) {
      return [&, k](const uint8_t *cells, size_t n, const hdz::Mode &mode, int row0, int row1) {
        Join &j = join[k];
        j.cells.insert(j.cells.end(), cells, cells + n);
        j.parts++;
        j.gaps += row0 != j.next_row;
        j.short_strips += row1 < mode.rows && row1 - row0 != kRows;
        j.odd_cells += row1 < mode.rows && n != (row1 - row0) * mode.row_cells();  // (a strip's cells are its rows')
        j.next_row = row1 == mode.rows ? 0 : row1;
        if (row1 == mode.rows) frames[1 + k].push_back(std::move(j.cells)), j.cells.clear();
      };
    };
    const hdz::FrontEnd::FrameFn on_strips = joining(0), on_switched = joining(1);
    std::mt19937 rng(5);
    constexpr size_t kChunk = 4096;  // (a chunk at a time: the switch can fall anywhere in a frame)
    std::vector<int16_t> a(2 * kChunk);
    const double seconds = m == &hdz::k1080p30 ? 0.6 : 0.3;
    for (size_t done = 0; done < size_t(seconds * hdztx::kFs); done += kChunk) {
      tx.next(a.data(), nullptr, kChunk);
      whole.push(a.data(), kChunk, on_whole);
      strips.push(a.data(), kChunk, on_strips);
      switched.set_strips(rng() % 3 ? kRows : 0);
      switched.push(a.data(), kChunk, on_switched);
    }
    if (g_verbose)
      std::printf("strips, %s: %zu frames whole, %zu from %d strips, %zu from %d with the strips switched\n", m->name,
                  frames[0].size(), frames[1].size(), join[0].parts, frames[2].size(), join[1].parts);
    CHECK(frames[0].size() >= 13);  // (13 frames of 1080p30 in 0.6 s, 18 of 720p60 in 0.3 s, 27 of 540p90 crop)
    CHECK(whole.status().mode == m);
    CHECK(frames[1] == frames[0]);
    CHECK(frames[2] == frames[0]);
    CHECK(join[0].parts >= int(frames[0].size()) * (m->rows / kRows));
    CHECK(join[0].gaps == 0 && join[0].short_strips == 0 && join[1].gaps == 0);
    CHECK(join[0].odd_cells == 0 && join[1].odd_cells == 0);
  }
}

// A VTX whose pilot changes its mode: 720p60, then 540p90 crop, then 1080p30, then 720p60 again, each a fresh
// transmitter (the VTX starts its stream again). The fresh front end takes the first mode at once; each change takes
// 60 frames of the new mode (a second or two: mode.h ModeVote), after which every frame comes in it; no frame is ever
// delivered in the wrong mode. (The frame under way when the stream changes may end before the new stream's first
// header and come out of both streams: the one frame a restarted stream can cost, whatever the mode. It is left
// out.)
static void a_vtx_that_changes_mode() {
  hdz::FrontEnd fe(1e6);
  struct Seg { const hdz::Mode *mode; double seconds; int frames = 0, wrong = 0; double worst = 1; bool first = true; };
  Seg segs[] = {{&hdz::k720p60, 0.3}, {&hdz::k540p90crop, 1.2}, {&hdz::k1080p30, 2.5}, {&hdz::k720p60, 1.4}};
  constexpr size_t kBank = 16384;
  std::vector<int16_t> a(2 * kBank);
  for (Seg &seg : segs) {
    hdztx::Options o;
    o.mode = seg.mode;
    o.offset_hz = 1e6;
    o.snr_db = 35;
    o.seed = 7 + uint64_t(&seg - segs);
    hdztx::Transmitter tx(o);
    Sent sent{tx};
    const auto on_frame = [&](const uint8_t *cells, size_t n, const hdz::Mode &mode, int, int) {
      const double best = sent.nearest(cells, n, mode).equal;
      const bool straddles = seg.first && &seg != segs;  // (the old stream's frame under way)
      seg.first = false;
      if (straddles) return;
      seg.frames++, seg.wrong += &mode != seg.mode;
      seg.worst = std::min(seg.worst, best);
    };
    for (size_t done = 0; done < size_t(seg.seconds * hdztx::kFs); done += kBank) {
      tx.next(a.data(), nullptr, kBank);
      fe.push(a.data(), kBank, on_frame);
    }
    const int sent_n = int(seg.seconds * seg.mode->fps());
    if (g_verbose)
      std::printf("mode change, %s: %d frames of %d sent, %d in the wrong mode, worst %.4f\n", seg.mode->name,
                  seg.frames, sent_n, seg.wrong, seg.worst);
    if (&seg == segs) {
      CHECK(seg.frames >= sent_n - 5);  // the lock, and the first headers
    } else {
      // 60 frames of the new mode not delivered, and a few more at 1080p30, whose 60 take 2 s: the lock goes every
      // 0.5 s without a picture (FrontEnd::NO_FRAME), and the first frame after it has no header before it to vote
      CHECK(seg.frames >= sent_n - 70 && seg.frames <= sent_n - 55);
    }
    CHECK(seg.wrong == 0);
    CHECK(seg.worst >= 0.999);
  }
  CHECK(fe.status().mode == &hdz::k720p60);
}

// A burst of misread headers: a VTX in 540p90 crop whose signal fades over the frames' symbols 19 to 26 ten times in a
// row (the header itself seen, its run of the header's kind gone where the mode is read: it reads as 720p60, and
// the 13 or more that follow look like another header). Those ten frames go, the mode stays, and every frame after
// them comes. The same in 1080p30, whose run goes on to symbol 34. (A fade over 43 to 50, where 1080p30's picture
// tells it from 540p90 crop, is in its picture: noise has picture points, so the frame reads as 1080p30 and comes
// with the fade's damage in it, as any frame faded in its picture does.)
static void a_burst_of_misread_headers() {
  struct Case { const hdz::Mode *m; int first; double seconds; };  // ten frames from `first` faded
  for (const Case &k : {Case{&hdz::k540p90crop, 40, 0.8}, Case{&hdz::k1080p30, 8, 1.0}}) {
    const hdz::Mode &m = *k.m;
    hdztx::Options o;
    o.mode = &m;
    o.offset_hz = 1e6;
    o.snr_db = 30;
    o.fade_a = [&](double t) {
      const hdztx::Place at = hdztx::place_at(m, t);
      return at.frame >= k.first && at.frame < k.first + 10 && at.symbol >= 19 && at.symbol < 27 ? 0.001 : 1.0;
    };
    const Run r = decode(o, k.seconds, Ants::A);
    const int sent = int(k.seconds * m.fps());  // 72, 30
    show((std::string(m.name) + ", ten headers misread").c_str(), r);
    CHECK(r.st.mode == &m && r.other_mode == 0);
    CHECK(r.frames >= sent - 10 - 5 && r.frames <= sent - 10);
    CHECK(r.worst >= 0.999);
  }
}

// The modes the frames do not tell (960x720p60, 540p90: their frames' timing is 720p60's and 540p90 crop's): with
// the VTX's status packets every frame comes in the mode they say, cell for cell; without them no frame of theirs is
// shown as the mode the frames' timing would make it. And the narrow band's 540p60, to a narrow front end: its one
// mode.
static void the_modes_the_status_tells() {
  for (const hdz::Mode *m : {&hdz::k960x720p60, &hdz::k540p90, &hdz::k540p60}) {
    hdztx::Options o;
    o.mode = m;
    o.offset_hz = 1e6;
    o.snr_db = 30;
    o.status = hdztx::vtx_byte(*m);
    const double secs = m == &hdz::k540p90 ? 0.4 : 0.5;
    const Run r = decode(o, secs);
    const int sent = int(secs * m->fps());
    show((std::string(m->name) + ", the VTX's status packets").c_str(), r);
    CHECK(r.frames >= sent - 8);  // (the lock, and the first status packets)
    CHECK(r.worst >= 0.999 && r.other_mode == 0 && r.st.mode == m);
    CHECK(r.link.have_status && r.link.status[0] == hdztx::vtx_byte(*m));
    if (m->band == hdz::Band::Narrow) continue;
    o.status = -1;  // no data link: the frames alone
    const Run alone = decode(o, secs);
    show((std::string(m->name) + ", no data link").c_str(), alone);
    CHECK(alone.worst < 0.1 || alone.frames == 0);  // (none of them its picture: they are not laid out as the mode read)
    CHECK(alone.frames <= 2);
  }
}

// The band (band.h) told from the samples before any lock: the transmitter in each band at 30 and 10 dB, both bands'
// cyclic prefixes scored; noise alone and an analog-like tone tell neither. And the probe a watch runs: the other band
// once two stretches in a row show it.
static void the_band_told() {
  constexpr size_t kPairs = hdz::BandProbe::kPairs;
  std::vector<int16_t> a(2 * kPairs);
  const auto at = [&](size_t i) { return std::complex<float>(a[2 * i], a[2 * i + 1]); };
  for (const hdz::Mode *m : {&hdz::k720p60, &hdz::k540p60})
    for (double snr : {30.0, 10.0}) {
      hdztx::Options o;
      o.mode = m;
      o.offset_hz = 1e6;
      o.snr_db = snr;
      hdztx::Transmitter tx(o);
      tx.next(a.data(), nullptr, kPairs);
      const double wide = hdz::prefix_score(kPairs, hdz::Band::Wide, at), narrow = hdz::prefix_score(kPairs, hdz::Band::Narrow, at);
      if (g_verbose) std::printf("band: %s at %.0f dB, scores wide %.3f narrow %.3f\n", m->name, snr, wide, narrow);
      CHECK(hdz::band_shown(kPairs, at) == m->band);
      hdz::BandProbe probe;  // a watch of the other band: moved after the second stretch
      const hdz::Band other = hdz::other(m->band);
      CHECK(probe.check(other, a.data()) == other);
      CHECK(probe.check(other, a.data()) == m->band);
      CHECK(probe.check(m->band, a.data()) == m->band);  // and a watch of its own band stays
      // the same as a watch hands it its banks (8192 pairs each, these samples over and over): a stretch, a quarter of
      // a second let by, the second stretch
      hdz::BandProbe watch;
      hdz::Band watched = other;
      size_t pushed = 0;
      while (watched == other && pushed < 2 * kPairs + 2 * hdz::BandProbe::kEvery) {
        watched = watch.push(watched, &a[2 * (pushed % kPairs)], nullptr, 8192);
        pushed += 8192;
      }
      CHECK(watched == m->band && pushed > kPairs + hdz::BandProbe::kEvery &&
            pushed <= 2 * kPairs + hdz::BandProbe::kEvery + 8192);
    }
  std::mt19937 rng(7);
  std::normal_distribution<double> nd(0, 40);
  for (auto &v : a) v = int16_t(std::lround(nd(rng)) * 16);
  CHECK(!hdz::band_shown(kPairs, at));
  for (size_t i = 0; i < kPairs; i++)  // a tone 2 MHz off, over the noise
    a[2 * i] = int16_t(a[2 * i] + 3000 * std::cos(2 * M_PI * 2e6 / 40e6 * double(i))),
    a[2 * i + 1] = int16_t(a[2 * i + 1] + 3000 * std::sin(2 * M_PI * 2e6 / 40e6 * double(i)));
  CHECK(!hdz::band_shown(kPairs, at));
}

// The decoder on a VTX that says its mode (the transmitter's data link: its status packet, whatever its frames are;
// what the bytes mean is kp_hdz_rules_tests'). One that names the mode its frames are in has every frame given; one
// that names a mode the decoder does not take has none given from the first packet on, and those are counted.
static void a_vtx_that_says_a_mode_not_decoded() {
  hdztx::Options o;
  o.offset_hz = 1e6;
  o.status = 0xAA;  // 720p60, as its frames are
  const Run said = decode(o, 0.5);
  show("status 720p60", said);
  CHECK(said.link.have_status && said.link.status[0] == 0xAA && said.link.packets >= 50 && said.link.bad == 0);
  CHECK(said.frames >= 27 && said.worst >= 0.999 && said.st.held == 0);  // 30 sent in 0.5 s
  o.status = 0xBB;  // 1080p24
  const Run kept = decode(o, 0.5);
  show("status 1080p24", kept);
  CHECK(kept.link.have_status && kept.link.status[0] == 0xBB && kept.link.bad == 0);
  CHECK(kept.st.locked && kept.st.mode == &hdz::k720p60);  // the front end goes on as before: its frames are whole
  CHECK(kept.frames <= 2);                                  // (those before the first packet)
  CHECK(kept.st.held >= 25 && kept.st.frames == uint64_t(kept.frames) + kept.st.held);
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(the_carriers),
    KP_CASE(the_frames_room),
    KP_CASE(the_picture),
    KP_CASE(the_pixels_and_their_clip),
    KP_CASE(a_clean_signal),
    KP_CASE(a_clean_540p90_signal),
    KP_CASE(a_clean_1080p30_signal),
    KP_CASE(late_headers_as_recorded),
    KP_CASE(two_starts_as_recorded),
    KP_CASE(a_start_learned_and_kept_through_noise),
    KP_CASE(strips_add_up),
    KP_CASE(a_vtx_that_says_a_mode_not_decoded),
    KP_CASE(the_modes_the_status_tells),
    KP_CASE(the_band_told),
    KP_CASE(a_vtx_that_changes_mode),
    KP_CASE(a_burst_of_misread_headers),
    KP_CASE(an_off_clock_and_noise),
    KP_CASE(a_weak_signal),
    KP_CASE(fast_fades_keep_the_cells_in_place),
    KP_CASE(samples_go_missing),
    KP_CASE(missing_samples_keep_the_lock),
    KP_CASE(a_header_like_run_after_a_break),
    KP_CASE(what_a_frames_word_proves),
    KP_CASE(late_headers_keep_the_frames_place),
    KP_CASE(nothing_there),
    KP_CASE(a_vtx_switched_on),
    KP_CASE(two_antennas_combined_through_fades),
    KP_CASE(combined_by_each_antennas_signal),
    KP_CASE(the_adapters_dc_notch),
    KP_CASE(the_better_antenna),
    KP_CASE(the_adapters_offset),
    KP_CASE(the_resampler_in_half_floats),
    KP_CASE(the_resampler_is_the_same_on_every_machine),
    KP_CASE(the_decoder_on_the_half_float_resampler),
};

// kepyur: --write FILE WHAT, a made-up VTX for the radio's checks (check_sim.py modes), 2 MHz under the samples'
// centre, as a recording (.cs16, as the transmitter gives its samples). kp_sim plays a recording's first 3 s over and
// over. WHAT: "modes", 1 s of 720p60 then 2 s of 1080p30 (the VTX goes from each mode to the other); "undecoded", a
// VTX whose status says 1080p24; "narrow", the Nano 90's 540p60.
static int write_vtx(const char *path, const std::string &what) {
  FILE *f = std::fopen(path, "wb");
  if (!f) return 2;
  constexpr size_t kBank = 16384;
  std::vector<int16_t> a(2 * kBank);
  struct Seg { const hdz::Mode *mode; int status; double seconds; };
  std::vector<Seg> segs{{&hdz::k720p60, -1, 1.0}, {&hdz::k1080p30, -1, 2.0}};
  if (what == "undecoded") segs = {{&hdz::k720p60, 0xBB, 3.0}};
  if (what == "narrow") segs = {{&hdz::k540p60, -1, 3.0}};
  for (const auto &[mode, status, seconds] : segs) {
    hdztx::Options o;
    o.mode = mode, o.status = status < 0 ? hdztx::vtx_byte(*mode) : status, o.offset_hz = -2e6, o.snr_db = 30;
    hdztx::Transmitter tx(o);
    for (size_t done = 0; done < size_t(seconds * hdztx::kFs); done += kBank) {
      tx.next(a.data(), nullptr, kBank);
      if (std::fwrite(a.data(), 4, kBank, f) != kBank) return 2;
    }
  }
  return std::fclose(f) ? 2 : 0;
}

int main(int argc, char **argv) {
  if (argc == 4 && std::strcmp(argv[1], "--write") == 0) return write_vtx(argv[2], argv[3]);
  for (int i = 1; i < argc; i++) g_verbose |= std::strcmp(argv[i], "-v") == 0;
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
