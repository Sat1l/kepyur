// A stand-in for wsdr::Receiver that plays a recording back as a live, tunable 8812BU (kp_sim only).
// The recording's VTX stays at its real frequency: tuning elsewhere moves it in the band, and a step far
// from it shows only noise. Bank pacing is real time. If the recording has a twin NAME-b.cs16 (the adapter's second
// antenna), that is played as path B of each word and the adapter has two paths. Env: KP_SIM_FILE (.cs16, 40 MS/s), KP_SIM_CENTRE (Hz, the
// recording's hardware centre; default 5770e6), KP_SIM_JAM_S (seconds after the first
// start at which the stream jams as the chip's send path does on a Quest 3S: no more banks, restarts that fail,
// then Error; a new open() streams again), KP_SIM_JAM_OPENS (that many opens after the jam jam at once too).
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>

#include "receiver.h"
#include "stream88xx.h"

namespace wsdr {

const char *rx_state_name(RxState s) {
  switch (s) {
  case RxState::Closed: return "closed";
  case RxState::Opening: return "opening";
  case RxState::Starting: return "starting";
  case RxState::Streaming: return "streaming";
  case RxState::Lost: return "lost";
  case RxState::Error: return "error";
  }
  return "?";
}

namespace {
struct Sim {
  std::vector<int16_t> rec;  // I,Q (value << 4)
  std::vector<int16_t> rec_b;  // the second antenna's, the same length, or empty
  size_t pos = 0;
  double rec_centre = 5770e6;
};
Sim *g_sim = nullptr;
bool g_jammed = false;  // KP_SIM_JAM_S has happened
int g_jam_opens = std::getenv("KP_SIM_JAM_OPENS") ? std::atoi(std::getenv("KP_SIM_JAM_OPENS")) : 0;  // still to jam
}  // namespace

Receiver::Receiver(Logger_t log) : _log(std::move(log)) {}
Receiver::~Receiver() { close(); }

void Receiver::set_state(RxState s, const std::string &err, RxGaveUp gave_up) {
  std::lock_guard<std::mutex> l(_m);
  _st.state = s;
  _st.error = err;
  _st.gave_up = gave_up;
}

void Receiver::open(uint16_t pid, const RxSettings &initial, int, const std::string &, int) {
  close();
  {
    std::lock_guard<std::mutex> l(_m);
    _st = {};
  }
  const char *f = std::getenv("KP_SIM_FILE");
  if (!f) throw std::runtime_error("KP_SIM_FILE not set");
  FILE *fp = std::fopen(f, "rb");
  if (!fp) throw std::runtime_error(std::string("cannot open ") + f);
  g_sim = new Sim;
  std::fseek(fp, 0, SEEK_END);
  const long bytes = std::min<long>(std::ftell(fp), 40000000L * 4 * 3);  // up to 3 s
  std::fseek(fp, 0, SEEK_SET);
  g_sim->rec.resize(bytes / 2);
  if (std::fread(g_sim->rec.data(), 2, g_sim->rec.size(), fp) != g_sim->rec.size()) throw std::runtime_error("short read");
  std::fclose(fp);
  std::string twin = f;
  if (twin.size() > 5 && twin.compare(twin.size() - 5, 5, ".cs16") == 0) twin.insert(twin.size() - 5, "-b");
  if (FILE *fb = twin != f ? std::fopen(twin.c_str(), "rb") : nullptr) {
    g_sim->rec_b.resize(g_sim->rec.size());
    if (std::fread(g_sim->rec_b.data(), 2, g_sim->rec_b.size(), fb) != g_sim->rec_b.size()) g_sim->rec_b.clear();
    std::fclose(fb);
  }
  if (const char *c = std::getenv("KP_SIM_CENTRE")) g_sim->rec_centre = std::atof(c);
  _set = initial;
  _caps = {};
  _caps.pid = pid;
  _caps.superspeed = std::getenv("KP_SIM_USB2") == nullptr;
  _caps.chip = "SIM (recording)";
  _caps.min_rate_sel = _caps.superspeed ? 1 : 4;
  _caps.paths = g_sim->rec_b.empty() ? 1 : 2;
  _open = true;
  set_state(RxState::Starting);
}

void Receiver::close() {
  stop();
  _open = false;
  delete g_sim;
  g_sim = nullptr;
}

void Receiver::start(BankSink sink) {
  _sink = std::move(sink);
  _active = true;
  _worker = std::thread([this] { worker(); });
}

void Receiver::stop() {
  _active = false;
  if (_worker.joinable()) _worker.join();
}

void Receiver::set(const RxSettings &s) {
  std::lock_guard<std::mutex> l(_m);
  _set = s;
  _restart = true;
}

RxSettings Receiver::settings() const {
  std::lock_guard<std::mutex> l(_m);
  return _set;
}

RxStatus Receiver::status() const {
  std::lock_guard<std::mutex> l(_m);
  RxStatus s = _st;
  s.running = _active;
  return s;
}

void Receiver::worker() {
  // a little noise so empty steps have a floor: drawn once (a draw per sample kept the loop under real time)
  std::vector<float> noise(1 << 16);
  {
    std::mt19937 rng(7);
    std::normal_distribution<float> nd(0, 3);
    for (float &v : noise) v = nd(rng);
  }
  uint32_t nz = 0;
  const auto la = [](float v) { return static_cast<uint64_t>((static_cast<int>(v + 2048.5f) - 2048) & 0xFFF); };  // rounded
  const size_t N = Stream8822b::kBankSamples;
  std::vector<uint8_t> bank(N * 8);
  uint64_t seq = 0;
  double ph = 0;
  auto t_next = std::chrono::steady_clock::now();
  RxSettings s;
  BankMeta m;
  bool first = true;
  const char *jam = std::getenv("KP_SIM_JAM_S");
  const bool again = g_jammed && g_jam_opens > 0;  // this open jams before its first bank
  const auto t_jam = std::chrono::steady_clock::now() + std::chrono::duration<double>(jam && !again ? std::atof(jam) : 0);
  while (_active) {
    if (jam && (!g_jammed || again) && std::chrono::steady_clock::now() >= t_jam) {
      g_jam_opens -= again;
      g_jammed = true;
      for (int n = 1; n <= 5 && _active; n++) {  // receiver.cpp: five faults in a row, then it gives up
        std::this_thread::sleep_for(std::chrono::milliseconds(n == 1 ? 200 : 400));
        std::lock_guard<std::mutex> l(_m);
        _st.restarts++;
        _st.error = _st.last_fault = "sim: no packet within timeout";
        _st.state = n < 5 ? RxState::Starting : RxState::Error;
      }
      _active = false;
      break;
    }
    bool restart;
    {
      std::lock_guard<std::mutex> l(_m);
      restart = _restart || first;
      _restart = false;
      s = _set;
    }
    if (restart) {
      if (!first) std::this_thread::sleep_for(std::chrono::milliseconds(150));  // retune + stream restart
      first = false;
      m = {};
      m.gen = ++_gen;
      m.fs = rate_of(s.rate_sel);
      m.centre_hz = std::lround(s.freq / 5e6) * 5e6;
      m.shift_hz = s.freq - m.centre_hz;
      seq = 0;
      t_next = std::chrono::steady_clock::now();
      std::lock_guard<std::mutex> l(_m);
      _st.state = RxState::Streaming;
      _st.fs = m.fs;
      _st.centre_hz = m.centre_hz;
      _st.gen = m.gen;
    }
    // the recording at 40 MS/s, moved by (rec centre - hw centre); decimated naively for lower rates
    const int dec = static_cast<int>(std::lround(40e6 / m.fs));
    const double move = g_sim->rec_centre - m.centre_hz;
    const bool visible = std::fabs(move) < 30e6;
    const std::complex<float> rot(static_cast<float>(std::cos(2 * M_PI * move / 40e6)),
                                  static_cast<float>(std::sin(2 * M_PI * move / 40e6)));
    std::complex<float> lo(static_cast<float>(std::cos(ph)), static_cast<float>(std::sin(ph)));
    for (size_t i = 0; i < N; i++) {
      float re = 0, im = 0, re_b = 0, im_b = 0;
      for (int k = 0; k < dec; k++) {
        const size_t p = g_sim->pos;
        g_sim->pos = (g_sim->pos + 2) % g_sim->rec.size();
        if (visible) {
          const std::complex<float> x(g_sim->rec[p] / 16.f, g_sim->rec[p + 1] / 16.f);
          const auto y = x * lo;
          re += y.real();
          im += y.imag();
          if (!g_sim->rec_b.empty()) {
            const auto yb = std::complex<float>(g_sim->rec_b[p] / 16.f, g_sim->rec_b[p + 1] / 16.f) * lo;
            re_b += yb.real();
            im_b += yb.imag();
          }
        }
        lo *= rot;
      }
      nz += 2;
      const uint64_t li = la(re / dec + noise[nz & 0xFFFF]), lq = la(im / dec + noise[(nz + 1) & 0xFFFF]);
      // (path B at [47:24] as the 8812BU sends it, without the noise: the recording has its own)
      const uint64_t w = li | (lq << 12) | (la(re_b / dec) << 24) | (la(im_b / dec) << 36);
      std::memcpy(bank.data() + 8 * i, &w, 8);
    }
    ph = std::arg(lo);
    m.seq = seq++;
    _sink(bank.data(), bank.size(), m);
    {
      std::lock_guard<std::mutex> l(_m);
      _st.banks++;
    }
    t_next += std::chrono::nanoseconds(static_cast<int64_t>(N / m.fs * 1e9));
    std::this_thread::sleep_until(t_next);
  }
}

}  // namespace wsdr
