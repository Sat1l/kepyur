// hdz_replay: the HDZero decoder (dsp/hdz) over a recording on a PC. fpvDROID's version of kepyur's tool
// (github.com/Auburn/fpvDROID native/tools/hdz_replay.cpp at 565a8b6: the VTX's modes, dsp/hdz/mode.h), here
// kepyur: without the OSD drawn into the frames (--osd-font: fpvDROID's radio), with --bits back (the Python checks).
//
//   hdz_replay REC.cs16 [--offset HZ] [--start S] [--seconds S] [--snr DB] [--avg N] [--chunk PAIRS] [--osd] [--frames]
//                       [--bits OUT] [--b REC_b.cs16 [--select]] [--band 27|17] [--hide LEVELS]
//                       [--resampler float|half]
//   hdz_replay REC.cs16 --bench [--offset HZ] [--start S] [--seconds S] [--avg N] [--chunk PAIRS] [--b REC_b.cs16]
//                       [--hide LEVELS] [--hide-colour LEVELS] [--resampler float|half]
//
// --offset HZ: where the channel is from the recording's centre (an app recording's .json has it as shift_hz).
// --band: the VTX's band, 27 (MS/s: every mode but one) or 17 (the narrow band's 540p60); by default the one the
// recording's first 3.3 ms show (dsp/hdz/band.h), 27 if they show neither.
// --snr DB: white noise added to each antenna, the recording's power (antenna A's first chunk, DC out) that many dB over
// the noise inside the signal's 23 MHz (kepyur's, 66ecb98). The recording's own noise is still in it.
// Prints the status at the end: frames, lock, carrier, clock, EVM, frames dropped, the VTX's mode as the decoder
// learned it, and the speed (wall time of the decoding against the recording's length). Of a VTX whose status
// packet names a mode the decoder does not take (1080p24 and the like: dsp/hdz/mode.h, undecoded_mode) the decoder
// gives no frame from then on, and a line after the status counts those. --osd: the data link after it: packets, the
// status packet's 15 bytes, the OSD screen as text ('#': a symbol of the goggles' font).
// --frames: RGBX frames to stdout (the text then goes to stderr), each of its mode's size (960 x 720, 720 x 536,
//   1440 x 1080):
//   hdz_replay REC.cs16 --offset 2e6 --frames | ffplay -f rawvideo -pixel_format rgb0 -video_size 720x536 -framerate 90 -i -
// While no frame comes (lock lost, VTX off) the last good one is repeated every frame period of input, so a clip
// keeps real time; a recording whose VTX changes mode gives frames of each size.
// --bits OUT: the front end alone, every frame's picture cells (its mode's stream() bytes) to OUT.
// --b: the second antenna, both decoded together (Diversity Combine); --select: one at a time instead (Best:
// AntennaSelect in front of the one-antenna decoder, as the radio runs it, a decision per chunk of 4096 pairs).
// --bench: the recording loaded into memory and decoded three times; the best speed and the time per stage.
// --hide LEVELS: blocks received badly are shown as they were before, as the app has them (dsp/hdz/blocks.h Hide): those
// whose wrong bits are expected to change them by more than LEVELS (RMS; default 64, the app's); 0: every block shown.
// --hide-colour LEVELS: the same limit for a colour block by itself (default 20, the app's).
// --resampler: the resampler's arithmetic (dsp/hdz/resample.h); by default the machine's: half (16-bit floats) on a
// phone, float elsewhere. half gives the same numbers on every machine, so a PC shows a phone's.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "band.h"
#include "blocks.h"
#include "hdz.h"
#include "select.h"

namespace {

[[noreturn]] void die(const char *msg, const char *arg = "") {
  std::fprintf(stderr, "hdz_replay: %s%s\n", msg, arg);
  std::exit(2);
}

struct Args {
  const char *rec = nullptr, *b = nullptr, *bits = nullptr;  // b: the second antenna's recording; bits: --bits
  double offset = -1.98e6, start = 0, seconds = 1e30;
  std::optional<double> snr;  // --snr
  int avg = 8;
  std::optional<hdz::Band> band;  // --band; none: as the recording shows
  size_t chunk = 65536;
  bool frames = false, bench = false, osd = false, select = false;
  float hide = hdz::kHideLimit;  // --hide, levels (blocks.h Hide::limit); 0: none hidden
  float hide_colour = hdz::kHideColour;  // --hide-colour, levels (Hide::colour)
};

void print_status(const hdz::Status &s, double speed, FILE *to) {
  std::fprintf(to, "frames %llu locked %d carrier %.0f Hz clock %.1f ppm evm %.1f dB dropped %llu mode %s speed %.1f x "
               "real time\n", (unsigned long long)s.frames, int(s.locked), s.carrier_hz, s.clock_ppm, s.evm_db,
               (unsigned long long)s.dropped, s.mode->name, speed);
}

void print_osd(const hdz::Osd &o, FILE *to) {
  std::fprintf(to, "link packets %llu bad %llu status", (unsigned long long)o.packets, (unsigned long long)o.bad);
  for (int i = 0; i < 15 && o.have_status; i++) std::fprintf(to, " %02x", o.status[i]);
  std::fprintf(to, "%s osd %d x %d\n", o.have_status ? "" : " none", o.cols, o.rows);
  for (int r = 0; r < o.rows; r++) {
    std::fputc('|', to);
    for (int c = 0; c < o.cols; c++) std::fputc(o.cell[r][c] == 0 ? ' ' : o.cell[r][c] > 32 && o.cell[r][c] < 127 ? o.cell[r][c] : '#', to);
    std::fputs("|\n", to);
  }
}

// The band to decode in: --band's, or the one the recording's first kPairs (from --start) show (the wide if neither).
hdz::Band band_of_recording(const Args &a) {
  if (a.band) return *a.band;
  FILE *f = std::fopen(a.rec, "rb");
  if (!f) die("cannot open ", a.rec);
  std::vector<int16_t> iq(2 * hdz::BandProbe::kPairs);
  if (a.start > 0) std::fseek(f, long(a.start * 40e6) * 4, SEEK_SET);
  const size_t got = std::fread(iq.data(), 4, hdz::BandProbe::kPairs, f);
  std::fclose(f);
  const auto at = [&](size_t i) { return std::complex<float>(iq[2 * i], iq[2 * i + 1]); };
  const hdz::Band shown = hdz::band_shown(got, at).value_or(hdz::Band::Wide);
  if (shown == hdz::Band::Narrow) std::fprintf(stderr, "hdz_replay: the narrow band (17 MS/s)\n");
  return shown;
}

int replay(const Args &a) {
  FILE *in = std::fopen(a.rec, "rb");
  if (!in) die("cannot open ", a.rec);
  if (a.start > 0 && std::fseek(in, long(a.start * 40e6) * 4, SEEK_SET) != 0) die("cannot seek in ", a.rec);
  FILE *in_b = a.b ? std::fopen(a.b, "rb") : nullptr;
  if (a.b && !in_b) die("cannot open ", a.b);
  if (in_b && a.start > 0 && std::fseek(in_b, long(a.start * 40e6) * 4, SEEK_SET) != 0) die("cannot seek in ", a.b);
  if (a.select && !a.b) die("--select needs --b");
  const int ants = a.b && !a.select ? 2 : 1;
  hdz::AntennaSelect sel;
  uint64_t on_b = 0, chunks = 0;
  const hdz::Band band = band_of_recording(a);
  hdz::Decoder dec({a.offset, a.avg, ants, band, a.hide, a.hide_colour});
  hdz::AntennaPrep prep;
  // kepyur: --bits OUT, the front end alone: every frame's picture cells (its mode's stream(), the rest 0) to OUT
  hdz::FrontEnd fe(a.offset, a.avg, ants, band);
  FILE *bits = a.bits ? std::fopen(a.bits, "wb") : nullptr;
  if (a.bits && !bits) die("cannot write ", a.bits);
  std::vector<uint8_t> padded;
  const hdz::FrontEnd::FrameFn on_cells = [&](const uint8_t *cells, size_t n, const hdz::Mode &mode, int, int) {
    padded.assign(mode.stream(), 0);
    std::memcpy(padded.data(), cells, std::min(n, padded.size()));
    if (std::fwrite(padded.data(), 1, padded.size(), bits) != padded.size()) die("cannot write ", a.bits);
  };
  std::vector<int16_t> buf(2 * a.chunk), buf_b(in_b ? 2 * a.chunk : 0);
  std::vector<uint8_t> last;  // the last frame written (repeated while none comes)
  const hdz::Mode *last_mode = nullptr;
  uint64_t pairs = 0, last_at = 0, repeats = 0;
  const auto out_frame = [&](const uint8_t *rgbx, size_t bytes) {
    if (std::fwrite(rgbx, 1, bytes, stdout) != bytes) die("cannot write frames");
  };
  double dmg_sum = 0;  // this second's frames' damaged shares (the apps' picture grade), and how many
  uint64_t dmg_n = 0, dropped_at = 0, next_s = 40000000;
  const hdz::Decoder::FrameFn on_frame = [&](const uint8_t *rgbx, const hdz::Mode &mode) {
    dmg_sum += dec.damaged(), dmg_n++;
    if (!a.frames) return;
    const size_t bytes = size_t(mode.w) * mode.h * 4;
    last.assign(rgbx, rgbx + bytes);
    out_frame(last.data(), bytes);
    last_mode = &mode, last_at = pairs, repeats = 0;
  };
  uint64_t left = uint64_t(std::min(a.seconds * 40e6, 1e18));
  double wall = 0;
  size_t got;
  std::mt19937 rng(1);
  std::normal_distribution<float> gauss(0.f, 1.f);
  float noise_sd = -1;  // --snr: per I and Q, from the first chunk
  const auto add_noise = [&](int16_t *x, size_t n) {
    if (noise_sd < 0) {
      double p = 0, mi = 0, mq = 0;
      for (size_t i = 0; i < n; i++) mi += x[2 * i], mq += x[2 * i + 1], p += double(x[2 * i]) * x[2 * i] + double(x[2 * i + 1]) * x[2 * i + 1];
      p = p / double(n) - (mi / double(n)) * (mi / double(n)) - (mq / double(n)) * (mq / double(n));
      noise_sd = float(std::sqrt(p / std::pow(10, *a.snr / 10) * 40e6 / 23e6 / 2));
    }
    for (size_t i = 0; i < 2 * n; i++) x[i] = int16_t(std::lrint(std::clamp(x[i] + noise_sd * gauss(rng), -32768.f, 32767.f)));
  };
  while (left && (got = std::fread(buf.data(), 4, std::min<uint64_t>(left, a.chunk), in)) > 0) {
    if (a.snr) add_noise(buf.data(), got);
    if (in_b) {
      const size_t got_b = std::fread(buf_b.data(), 4, got, in_b);
      if (a.snr) add_noise(buf_b.data(), got_b);
      if (got_b < got) {
        std::fprintf(stderr, "hdz_replay: %s is shorter than %s: stopped after %.3f s\n", a.b, a.rec, double(pairs + got_b) / 40e6);
        left = got = got_b;  // this last piece, then stop
        if (!got) break;
      }
      if (a.select) {  // (the front end's state as the last chunk left it, as the radio's sample thread has it)
        const hdz::Status st = bits ? fe.status() : dec.status();
        sel.process(buf.data(), buf_b.data(), got, st.locked, st.ant_snr_db[0]);
        on_b += uint64_t(sel.active()), chunks++;
      } else {
        prep.process(buf_b.data(), got);
      }
    }
    const int16_t *b = in_b && !a.select ? buf_b.data() : nullptr;
    const auto t0 = std::chrono::steady_clock::now();
    if (bits) fe.push(buf.data(), got, on_cells, b);
    else dec.push(buf.data(), got, on_frame, b);
    wall += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    left -= got, pairs += got;
    if (!bits && a.hide > 0 && pairs >= next_s) {  // with a Hide: the picture grade's measure, once a second
      const uint64_t dropped = dec.status().dropped;
      std::fprintf(stderr, "t=%5.1fs damaged %.3f (frames %llu, dropped %llu)\n", double(pairs) / 40e6,
                   dmg_n ? dmg_sum / double(dmg_n) : 0.0, (unsigned long long)dmg_n, (unsigned long long)(dropped - dropped_at));
      dmg_sum = 0, dmg_n = 0, dropped_at = dropped, next_s += 40000000;
    }
    // frame periods since the last real frame, less one for the frame that would have come next
    while (last_mode && (pairs - last_at) * last_mode->fps() >= double(repeats + 2) * 40e6)
      out_frame(last.data(), last.size()), repeats++;
  }
  std::fclose(in);
  if (in_b) std::fclose(in_b);
  if (a.frames && std::fflush(stdout) != 0) die("cannot write frames");
  if (bits && std::fclose(bits) != 0) die("cannot write ", a.bits);
  FILE *const to = a.frames ? stderr : stdout;
  const hdz::Status st = bits ? fe.status() : dec.status();
  print_status(st, wall > 0 ? double(pairs) / 40e6 / wall : 0, to);
  if (const hdz::StatusMode *said = hdz::undecoded_mode(dec.osd()); said && st.held)
    std::fprintf(to, "held %llu of the %llu frames: the VTX said it was in %s (status 0x%02x), which the decoder does "
                 "not take\n", (unsigned long long)st.held, (unsigned long long)st.frames, said->name, said->code);
  if (a.osd) print_osd(bits ? fe.osd() : dec.osd(), to);
  if (a.select)
    std::fprintf(stderr, "select: %llu switches, %.0f %% of the time on B\n", (unsigned long long)sel.switches(),
                 100.0 * double(on_b) / double(std::max<uint64_t>(chunks, 1)));
  return 0;
}

int bench(const Args &a) {
  const auto load = [&](const char *name) {  // the part --start / --seconds name
    FILE *f = std::fopen(name, "rb");
    if (!f) die("cannot open ", name);
    std::vector<int16_t> iq;
    if (a.start > 0 && std::fseek(f, long(a.start * 40e6) * 4, SEEK_SET) != 0) die("cannot seek in ", name);
    const size_t most = size_t(std::min(a.seconds * 40e6, 1e18));
    int16_t buf[8192];
    size_t got;
    while (iq.size() / 2 < most && (got = std::fread(buf, 4, std::min<size_t>(4096, most - iq.size() / 2), f)) > 0)
      iq.insert(iq.end(), buf, buf + 2 * got);
    std::fclose(f);
    return iq;
  };
  std::vector<int16_t> iq = load(a.rec), iq_b;
  if (a.b) {
    iq_b = load(a.b);
    iq.resize(std::min(iq.size(), iq_b.size())), iq_b.resize(iq.size());
    hdz::AntennaPrep().process(iq_b.data(), iq.size() / 2);
  }
  const size_t pairs = iq.size() / 2;
  double best = 1e30;
  hdz::Profile prof;
  hdz::Status st{};
  for (int run = 0; run < 3; run++) {
    hdz::Decoder dec({a.offset, a.avg, a.b ? 2 : 1, band_of_recording(a), a.hide, a.hide_colour});
    uint64_t sink = 0;
    const hdz::Decoder::FrameFn on_frame = [&](const uint8_t *rgbx, const hdz::Mode &) { sink += rgbx[0]; };
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t at = 0; at < pairs; at += a.chunk)
      dec.push(&iq[2 * at], std::min(a.chunk, pairs - at), on_frame, a.b ? &iq_b[2 * at] : nullptr);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (wall < best) best = wall, prof = dec.profile(), st = dec.status();
  }
  print_status(st, double(pairs) / 40e6 / best, stdout);
  const double parts[] = {prof.resample, prof.sync_fft, prof.equalize, prof.blocks, prof.colour};
  const char *names[] = {"resample", "sync + FFT", "equalize + demap", "block decode", "colour"};
  double sum = 0;
  for (double p : parts) sum += p;
  for (int i = 0; i < 5; i++) std::printf("  %-17s %5.1f %%  %.3f s\n", names[i], 100 * parts[i] / best, parts[i]);
  std::printf("  %-17s %5.1f %%\n", "other", 100 * (best - sum) / best);
  return 0;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc >= 2 && argv[1][0] != '-') {
    Args a;
    a.rec = argv[1];
    for (int i = 2; i < argc; i++) {
      const bool more = i + 1 < argc;
      if (more && !std::strcmp(argv[i], "--offset")) a.offset = std::atof(argv[++i]);
      else if (more && !std::strcmp(argv[i], "--b")) a.b = argv[++i];
      else if (more && !std::strcmp(argv[i], "--start")) a.start = std::atof(argv[++i]);
      else if (more && !std::strcmp(argv[i], "--seconds")) a.seconds = std::atof(argv[++i]);
      else if (more && !std::strcmp(argv[i], "--avg")) a.avg = std::atoi(argv[++i]);
      else if (more && !std::strcmp(argv[i], "--snr")) a.snr = std::atof(argv[++i]);
      else if (more && !std::strcmp(argv[i], "--band")) {
        const int msps = std::atoi(argv[++i]);
        if (msps == hdz::msps(hdz::Band::Wide)) a.band = hdz::Band::Wide;
        else if (msps == hdz::msps(hdz::Band::Narrow)) a.band = hdz::Band::Narrow;
        else die("--band: 27 or 17, not ", argv[i]);
      }
      else if (more && !std::strcmp(argv[i], "--hide")) a.hide = float(std::max(0.0, std::atof(argv[++i])));
      else if (more && !std::strcmp(argv[i], "--hide-colour")) a.hide_colour = float(std::max(0.0, std::atof(argv[++i])));
      else if (more && !std::strcmp(argv[i], "--resampler")) {
        const bool half = !std::strcmp(argv[++i], "half");
        if (!half && std::strcmp(argv[i], "float")) die("--resampler: float or half, not ", argv[i]);
        hdz::Resampler::set_default(half ? hdz::Resampler::Arithmetic::Half : hdz::Resampler::Arithmetic::Float);
      }
      else if (more && !std::strcmp(argv[i], "--chunk")) a.chunk = size_t(std::max(1L, std::atol(argv[++i])));
      else if (more && !std::strcmp(argv[i], "--bits")) a.bits = argv[++i];
      else if (!std::strcmp(argv[i], "--frames")) a.frames = true;
      else if (!std::strcmp(argv[i], "--bench")) a.bench = true;
      else if (!std::strcmp(argv[i], "--osd")) a.osd = true;
      else if (!std::strcmp(argv[i], "--select")) a.select = true, a.chunk = 4096;
      else die("unknown argument ", argv[i]);
    }
    return a.bench ? bench(a) : replay(a);
  }
  die("usage: hdz_replay REC.cs16 [--b REC_b.cs16 [--select]] [--offset HZ] [--start S] [--seconds S] [--snr DB] [--avg N] "
      "[--chunk PAIRS] [--osd] [--frames | --bits OUT] [--bench] [--band 27|17] [--hide LEVELS] "
      "[--hide-colour LEVELS] [--resampler float|half]");
}
