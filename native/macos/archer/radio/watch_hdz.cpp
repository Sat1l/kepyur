// The HDZero half of the radio: its watch (resampler on the DSP thread, then the front-end, equalizer and decode
// threads) and its scan step (the decoder's lock test on a channel). Copied from kepyur-hd's radio.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "blocks.h"
#include "cores.h"
#include "log.h"
#include "radio.h"
#include "receiver.h"
#include "stream_cu.h"
#include "tables.h"

namespace kp {

namespace {
constexpr double kScanCapture = 0.03; // s of IQ per scan step: the decoder's lock-on reads ~10 ms, then tracks
constexpr int kGainBanks = 488;       // the gain controller's stretch: 100 ms
constexpr int kAvgCycles = 8;         // scattered-pilot cycles the front end's channel estimate averages
constexpr int kNanoPrepareRows = 52;  // begin reconstruction about 2 ms before the picture is complete
// Latency's fixed part, ms: the mean age of `rows` picture rows when the equalizer gives them out together (a
// whole frame, or a strip). Half of their share of the symbols a frame's picture takes (its first 17 are the
// header: FrontEnd::equalize_symbol), and the symbols it waits for after their last before that one is equalized
// (FrontEnd: look_ = half the channel window - 1), at 27 MS/s.
constexpr double rows_age_ms(int rows) {
  return ((hdz::FRAME - 17) * rows / double(hdz::ROWS) / 2 + (4 * kAvgCycles / 2 - 1)) * hdz::T / 27e6 * 1e3;
}
float ms_between(Radio::Clock::time_point a, Radio::Clock::time_point b) {
  return std::chrono::duration<float, std::milli>(b - a).count();
}

// One bank of LA words -> int16 I, Q as wsdr_probe writes .cs16 (the LA value x 16): what the decoder was checked on.
void unpack16(const std::vector<uint8_t> &data, std::vector<int16_t> &out) {
  const size_t ns = data.size() / 8;
  out.resize(2 * ns);
  const uint8_t *p = data.data();
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    out[2 * i] = static_cast<int16_t>(wsdr::la_i(w) * 16);
    out[2 * i + 1] = static_cast<int16_t>(wsdr::la_q(w) * 16);
  }
}

// The same with path B beside it: the 8812BU's word carries both antennas (wifi-sdr stream_cu.h).
void unpack16b(const std::vector<uint8_t> &data, std::vector<int16_t> &a, std::vector<int16_t> &b) {
  const size_t ns = data.size() / 8;
  a.resize(2 * ns), b.resize(2 * ns);
  const uint8_t *p = data.data();
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    a[2 * i] = static_cast<int16_t>(wsdr::la_i(w) * 16);
    a[2 * i + 1] = static_cast<int16_t>(wsdr::la_q(w) * 16);
    b[2 * i] = static_cast<int16_t>(wsdr::path_b_i(w, false) * 16);
    b[2 * i + 1] = static_cast<int16_t>(wsdr::path_b_q(w, false) * 16);
  }
}
}  // namespace

void Radio::start_hdz() {
  _fdropped = 0;
  _edropped = 0;
  {
    std::lock_guard<std::mutex> l(_bm);
    _b_quit = false;
  }
  _dsp_b = std::thread([this] { resample_b_loop(); });
  _frontend = std::thread([this] { frontend_loop(); });
  _equalizer = std::thread([this] { equalize_loop(); });
  _hdecoder = std::thread([this] { decode_hdz_loop(); });
}

void Radio::stop_hdz() {
  {
    std::lock_guard<std::mutex> l(_bm);
    _b_quit = true;
  }
  _bcv.notify_all();
  if (_dsp_b.joinable()) _dsp_b.join();
  _fqcv.notify_all();
  if (_frontend.joinable()) _frontend.join();
  {
    std::lock_guard<std::mutex> l(_fqm);
    _fq.clear();
  }
  _eqcv.notify_all();
  if (_equalizer.joinable()) _equalizer.join();
  {
    std::lock_guard<std::mutex> l(_eqm);
    _eq.clear();
  }
  _hdqcv.notify_all();
  if (_hdecoder.joinable()) _hdecoder.join();
  {
    std::lock_guard<std::mutex> l(_hdqm);
    _hdq.clear();
  }
  _rs.reset();
  std::lock_guard<std::mutex> l(_bm);
  _bq.clear();
}

// A mode change: what is on its way through the pipeline is of the watch before.
void Radio::reset_hdz() {
  ++_watch_id;
  _rs.reset();
  _lv_power = _lv_power_b = 0;
  _lv_banks = 0;
  {
    std::scoped_lock l(_bm, _fqm);
    for (auto &f : _bq) _bpool.push_back(std::move(f.iq_b)), recycle(f);
    _bq.clear();
    for (auto &f : _fq) recycle(f);
    _fq.clear();
  }
  {
    std::lock_guard<std::mutex> l(_eqm);
    for (auto &e : _eq) _epool.push_back(std::move(e.syms));
    _eq.clear();
  }
  {
    std::lock_guard<std::mutex> l(_hdqm);
    for (auto &c : _hdq) _hdpool.push_back(std::move(c.cells));
    _hdq.clear();
  }
}

void Radio::begin_watch_hdz() {
  std::lock_guard<std::mutex> l(_m);
  _vstat = {};
  _last_frame_ms = -1;
  _osd = {}, _osd_gen++;
  for (auto &v : _hlat) v = 0;
}

void Radio::tick_hdz(double dt) {
  double busy_b, cpu_b;
  {
    std::lock_guard<std::mutex> l(_bm);
    busy_b = _b_busy_s, cpu_b = _b_cpu_s;
    _b_busy_s = 0;
  }
  std::lock_guard<std::mutex> l(_m);
  _load_b = busy_b / dt;
  _cpu_b = (cpu_b - _cpu_b_t0) / dt;
  _cpu_b_t0 = cpu_b;
}

void Radio::watch_hdz(Bank &b) {
  const auto t_in = Clock::now();
  double req;
  bool nano_540p90;
  {
    std::lock_guard<std::mutex> l(_m);
    req = _req_hz;
    nano_540p90 = _watch_nano_540p90;
  }
  // ignore banks from before the retune
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3 || b.fs != kFs) return;
  if (!_rs || b.shift_hz != _rs_shift) {
    // the carrier sits at shift_hz (requested - hardware centre) in the samples
    _rs = std::make_unique<hdz::Resampler>(b.shift_hz, _correct_hdz_dc_notch);
    _rs_shift = b.shift_hz;
    _watch_id++;
    bool two, best, asked;
    {
      std::lock_guard<std::mutex> l(_m);
      asked = _div_req != Diversity::One;
      two = _div_req == Diversity::Combine && _paths >= 2;
      best = _div_req == Diversity::Best && _paths >= 2;
    }
    if (asked && !two && !best) KP_LOGW("radio: one antenna (the adapter has one path)");
    if (two) _rs->remove_dc();  // the offset of both antennas is taken out (resample.h); B's side: resample_b_loop
    // (Best: the selector takes each antenna's own offset out before the one resampler)
    _two = two;
    _best = best;
    _sel = hdz::AntennaSelect();
    _fe_locked = false, _fe_reading = 0;
    _ants = two || best ? 2 : 1;
    _ant_active = best ? 0 : -1;
    _lv_power = _lv_power_b = 0;
    _lv_banks = 0;
    KP_LOGI("radio: watching, carrier at %+.3f MHz of the centre %.1f MHz, %s", b.shift_hz / 1e6, b.centre_hz / 1e6,
            two ? "two antennas, combined" : best ? "two antennas, the better one at a time" : "one antenna");
  } else if (b.gen != _gen_seen) {
    // same settings: keep the front end; it re-locks onto the restarted stream within a frame
    std::string why;
    if (_rx) why = _rx->status().last_fault;
    KP_LOGW("radio: stream restarted (gen %u, %s), front end keeps going", b.gen, why.c_str());
    std::lock_guard<std::mutex> l(_m);
    _faults.add(now_ms());
  }
  _gen_seen = b.gen;
  if (_two || _best) unpack16b(b.data, _hiq, _hiq_b);
  else unpack16(b.data, _hiq);
  // Debug recording: the watched IQ as .cs16 (int16 I, Q = LA value x 16), whole banks, each antenna as it came
  // (hdz_replay REC.cs16 --b REC-b.cs16 lines B up itself).
  if (const size_t ns = record_begin(b, _hiq.size() / 2, _two || _best)) {
    std::fwrite(_hiq.data(), 4, ns, _rec);
    if (_rec_b) std::fwrite(_hiq_b.data(), 4, ns, _rec_b);
    record_wrote(ns);
  }
  gain_bank();
  if (_best) {  // one antenna from here on: the one in use, as the front end reads it now (select.h)
    _sel.process(_hiq.data(), _hiq_b.data(), _hiq.size() / 2, _fe_locked, _fe_reading);
    _ant_active = _sel.active();
  }
  std::vector<std::complex<float>> y;
  {
    std::lock_guard<std::mutex> l(_fqm);
    if (!_fpool.empty()) {
      y = std::move(_fpool.back());
      _fpool.pop_back();
    }
  }
  const size_t pairs = _hiq.size() / 2;
  y.resize(pairs * hdz::Resampler::UP / hdz::Resampler::DOWN + 2);
  y.resize(_rs->process(_hiq.data(), pairs, y.data()));
  FBlock blk{std::move(y), {}, {}, _watch_id, _rs_shift, {b.t, t_in}, nano_540p90};
  if (_two) {  // on to antenna B's resampler (resample_b_loop), which queues it for the front end
    {
      std::unique_lock<std::mutex> l(_bm);
      _bcv.wait(l, [&] { return _bq.size() < kBQueue || _stop; });
      blk.iq_b = std::move(_hiq_b);
      if (!_bpool.empty()) {
        _hiq_b = std::move(_bpool.back());
        _bpool.pop_back();
      }
      _bq.push_back(std::move(blk));
    }
    _bcv.notify_all();
    return;
  }
  queue_block(blk);
}

void Radio::queue_block(FBlock &blk) {
  {
    std::lock_guard<std::mutex> l(_fqm);
    if (_fq.size() >= kFrontEndQueue) {  // the front end is behind: drop the oldest block (it re-locks), never wait
      recycle(_fq.front());
      _fq.pop_front();
      _fdropped++;
    }
    blk.ts[2] = Clock::now();
    _fq.push_back(std::move(blk));
  }
  _fqcv.notify_one();
}

void Radio::recycle(FBlock &f) {
  if (_fpool.size() >= 2 * kFrontEndQueue) return;
  _fpool.push_back(std::move(f.y));
  if (f.y_b.capacity()) _fpool.push_back(std::move(f.y_b));
}

// Antenna B's half of handle_watch: each block's bank of B through the delay and B's resampler, then the block to
// the front end's queue. A's resampler and this one are built for the same watch and see the same banks, so the two
// halves of a block come out the same length.
void Radio::resample_b_loop() {
  boost_thread("dsp b");
  std::unique_ptr<hdz::Resampler> rs;
  hdz::AntennaPrep prep;
  uint64_t watch = 0;
  std::unique_lock<std::mutex> l(_bm);
  for (;;) {
    _bcv.wait(l, [&] { return !_bq.empty() || _b_quit; });
    if (_bq.empty()) return;
    FBlock blk = std::move(_bq.front());
    _bq.pop_front();
    l.unlock();
    _bcv.notify_all();  // room for the DSP thread
    const auto t0 = Clock::now();
    if (!rs || blk.watch != watch) {
      rs = std::make_unique<hdz::Resampler>(blk.shift, _correct_hdz_dc_notch);
      rs->remove_dc();
      prep = {};
      watch = blk.watch;
    }
    {
      std::lock_guard<std::mutex> f(_fqm);
      if (!_fpool.empty()) {
        blk.y_b = std::move(_fpool.back());
        _fpool.pop_back();
      }
    }
    const size_t pairs = blk.iq_b.size() / 2;
    prep.process(blk.iq_b.data(), pairs);
    blk.y_b.resize(pairs * hdz::Resampler::UP / hdz::Resampler::DOWN + 2);
    rs->process(blk.iq_b.data(), pairs, blk.y_b.data());
    blk.y_b.resize(blk.y.size());  // (the same count by construction; the front end reads this many of both)
    std::vector<int16_t> iq_b = std::move(blk.iq_b);
    queue_block(blk);
    const double s = std::chrono::duration<double>(Clock::now() - t0).count();
    const double cpu = thread_cpu_s();
    l.lock();
    _bpool.push_back(std::move(iq_b));
    _b_busy_s += s, _b_cpu_s = cpu;
  }
}

void Radio::gain_bank() {
  // shortcut: every 16th sample and no DC removal (the chip's DC is ~2.4 of 2048, far under kLow)
  for (size_t i = 0; i + 1 < _hiq.size(); i += 32) {
    const double a = _hiq[i] / 16.0, q = _hiq[i + 1] / 16.0;
    _lv_power += a * a + q * q;
  }
  if (_two || _best)
    for (size_t i = 0; i + 1 < _hiq_b.size(); i += 32) {
      const double a = _hiq_b[i] / 16.0, q = _hiq_b[i + 1] / 16.0;
      _lv_power_b += a * a + q * q;
    }
  if (++_lv_banks < kGainBanks) return;
  // two antennas share the gain: it follows the stronger one, or that one would be pushed into overload
  const double n = kGainBanks * (_hiq.size() / 32), rms_a = std::sqrt(_lv_power / n), rms_b = std::sqrt(_lv_power_b / n);
  const double rms = std::max(rms_a, rms_b);
  _lv_power = _lv_power_b = 0;
  _lv_banks = 0;
  bool follow;
  {
    std::lock_guard<std::mutex> l(_m);
    _level_rms = rms, _level_a = rms_a, _level_b = rms_b;
    follow = _gain_db >= kGainAuto && _gain_max > 0;
  }
  if (!follow) return;
  const double before = _agc.gain(), g = _agc.update(rms);
  if (g == before) return;
  // the gain alone: the stream applies it while it runs (wifi-sdr FINDINGS "Gain changes while streaming")
  wsdr::RxSettings s = _rx->settings();
  s.gain_db = g;
  _rx->set(s);
  KP_LOGD("gain: level %.0f, %.0f -> %.0f dB", rms, before, g);
  std::lock_guard<std::mutex> l(_m);
  _gain_now = g;
}

void Radio::frontend_loop() {
  boost_thread("front end");
  // One core faster than the rest (a phone's X925, the only one with margin for the front end: dsp/hdz/README.md):
  // the front end stays on it. Cores alike (a Quest 3S): the scheduler's choice. Pinned to one of four there, the
  // thread stood still for milliseconds whenever that core was given to something else.
  bool alone = false;
  const int fastest = fastest_core(&alone);
  int core = -2;  // where it is kept: -1 nowhere, -2 not decided yet
  std::shared_ptr<hdz::FrontEnd> fe;  // shared with the batches the equalizer thread still holds
  uint64_t watch = 0;
  double busy = 0;
  int64_t t0 = now_ms(), t_pin = t0;
  auto t_prev = Clock::now();  // the block before: when it was taken, the cpu time then
  double cpu_prev = thread_cpu_s(), cpu_t0 = cpu_prev;
  bool deep = false;  // the queue is half full and that was logged
  while (!_stop) {
    FBlock blk;
    bool have = false;
    size_t depth = 0;
    {
      std::unique_lock<std::mutex> l(_fqm);
      _fqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_fq.empty() || _stop; });
      if (!_fq.empty()) {
        blk = std::move(_fq.front());
        _fq.pop_front();
        have = true;
        depth = _fq.size();
      }
    }
    if (!have && fe) {  // 200 ms without samples: not watching (or the stream stalled): drop the old status
      fe.reset();
      _fe_locked = false, _fe_reading = 0;
      std::lock_guard<std::mutex> l(_m);
      _vstat = {};
    }
    if (have) {
      const auto ta = Clock::now();
      // A stall, for reading after a flight: a block 20 ms after the one before (they come every 0.2 ms), or the queue
      // half full. Long with the cpu = a slow path here; long without = this thread did not run (queue deep) or no
      // samples came (queue empty); deep without a long block = every block slow (see the load).
      const double gap = std::chrono::duration<double>(ta - t_prev).count(), cpu = thread_cpu_s();
      const bool was_deep = deep;
      deep = depth >= (deep ? kFrontEndQueue / 8 : kFrontEndQueue / 2);
      if (fe && blk.watch == watch && (gap >= 0.020 || (deep && !was_deep)))
        KP_LOGW("stall: front end: %.1f ms since the block before, %.1f ms of it on the cpu, queue %zu of %zu, busy "
                "%.0f of the last %lld ms, dropped front end %llu",
                gap * 1e3, (cpu - cpu_prev) * 1e3, depth, kFrontEndQueue, busy * 1e3, (long long)(now_ms() - t0),
                (unsigned long long)_fdropped.load());
      t_prev = ta;
      cpu_prev = cpu;
      if (!fe || blk.watch != watch) {
        fe = std::make_shared<hdz::FrontEnd>(blk.shift, kAvgCycles, blk.y_b.empty() ? 1 : 2, false, blk.nano_540p90);
        watch = blk.watch;
      }
      std::vector<hdz::EqIn> syms;
      {
        std::lock_guard<std::mutex> l(_eqm);
        if (!_epool.empty()) {
          syms = std::move(_epool.back());
          _epool.pop_back();
        }
      }
      syms.clear();
      fe->push_sync(blk.y.data(), blk.y.size(), syms, blk.y_b.empty() ? nullptr : blk.y_b.data());
      {  // for Best's selector on the DSP thread: is the antenna in use weak?
        const hdz::Status st = fe->status();
        _fe_locked = st.locked, _fe_reading = st.ant_snr_db[0];
      }
      busy += std::chrono::duration<double>(Clock::now() - ta).count();
      {
        std::lock_guard<std::mutex> l(_eqm);
        if (syms.empty()) {
          _epool.push_back(std::move(syms));
        } else {
          if (_eq.size() >= kEqQueue) {  // the equalizer is behind: drop the oldest batch, never wait
            _epool.push_back(std::move(_eq.front().syms));
            _eq.pop_front();
            _edropped++;
            _eq.front().gap = true;  // the batch after the drop
          }
          blk.ts[3] = Clock::now();
          _eq.push_back(EBatch{fe, std::move(syms), false, blk.ts, blk.watch});
        }
      }
      _eqcv.notify_one();
      std::lock_guard<std::mutex> l(_fqm);
      recycle(blk);
    }
    const int64_t t = now_ms();
    if (t - t_pin >= 100) {  // Android resets the affinity as often as every second (vivo X200 Pro): check often
      t_pin = t;
      const int mode = _pin, want = mode > 0 || (mode < 0 && alone) ? fastest : -1;
      if (want != core) {
        core = want;
        if (core < 0) any_core(), KP_LOGI("radio: front end thread not pinned");
        else KP_LOGI("radio: front end thread pinned to cpu%d: %s", core, keep_on_core(core) ? "ok" : "not pinned");
      } else if (keep_on_core(core) && _repins++ == 0) {
        KP_LOGW("radio: front end thread moved off cpu%d by Android: re-pinned (counted in status)", core);
      }
    }
    if (t - t0 >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      if (fe) _vstat = fe->status();
      _fload = busy / ((t - t0) / 1000.0);
      _fcpu = (cpu_prev - cpu_t0) / ((t - t0) / 1000.0);
      cpu_t0 = cpu_prev;
      busy = 0;
      t0 = t;
    }
  }
}

void Radio::equalize_loop() {
  boost_thread("equalizer");
  double busy = 0;
  uint64_t link_packets = 0;  // of the front end whose data link _osd holds
  const void *link_fe = nullptr;
  std::vector<std::vector<hdz::EqIn>> done;  // batches the front end's equalizer side gave back
  int64_t t0 = now_ms();
  double cpu_t0 = thread_cpu_s();
  while (!_stop) {
    EBatch b;
    {
      std::unique_lock<std::mutex> l(_eqm);
      _eqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_eq.empty() || _stop; });
      if (!_eq.empty()) {
        b = std::move(_eq.front());
        _eq.pop_front();
      }
    }
    if (b.fe) {
      const auto ta = Clock::now();
      done.clear();
      _eq_ts = b.ts;
      _eq_watch = b.watch;
      _eq_nano_540p90 = b.fe->nano_540p90();
      if (b.gap) b.fe->equalize_gap(_on_cells);
      b.fe->set_strips(_eq_nano_540p90 ? kNanoPrepareRows : (_strips ? _hdz_rows.load() : 0));
      b.fe->set_nano_progressive(_nano_progressive);
      b.fe->set_nano_chroma_repair(_nano_chroma_repair && !_nano_progressive);
      b.fe->equalize(std::move(b.syms), _on_cells, done);  // (it keeps the batch a few rounds: hdz::EqIn)
      if (const hdz::Osd &o = b.fe->osd(); o.packets != link_packets || b.fe.get() != link_fe) {
        std::lock_guard<std::mutex> l(_m);
        if (o.serial != _osd.serial || b.fe.get() != link_fe) _osd_gen++;
        _osd = o, link_packets = o.packets, link_fe = b.fe.get();
      }
      busy += std::chrono::duration<double>(Clock::now() - ta).count();
      b.fe.reset();
      std::lock_guard<std::mutex> l(_eqm);
      for (auto &v : done)
        if (_epool.size() < kEqQueue) _epool.push_back(std::move(v));
    }
    const int64_t t = now_ms();
    if (t - t0 >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      const double cpu = thread_cpu_s();
      _eload = busy / ((t - t0) / 1000.0);
      _ecpu = (cpu - cpu_t0) / ((t - t0) / 1000.0);
      cpu_t0 = cpu;
      busy = 0;
      t0 = t;
    }
  }
}

void Radio::on_cells(const uint8_t *cells, size_t n, int row0, int row1) {
  if (!cells) {
    {
      std::lock_guard<std::mutex> l(_hdqm);
      _nano_cancelled = _nano_picture_id;
      if (!_hdq.empty() && _hdq.front().is_nano_prefix() && _hdq.front().picture_id == _nano_picture_id) {
        _hdpool.push_back(std::move(_hdq.front().cells));
        _hdq.pop_front();
      }
    }
    _hdqcv.notify_one();
    return;
  }
  if (_eq_nano_540p90 && row0 == 0) {
    ++_nano_picture_id;
    _nano_picture_denoise = _nano_chroma_denoise;
  }
  HFrame frame{{}, _eq_ts, row0, row1, _eq_nano_540p90, _nano_picture_id, _eq_watch, _nano_picture_denoise};
  {
    std::lock_guard<std::mutex> l(_hdqm);
    // Keep an optional prefix only while there are no completed pictures to decode. A new job can replace it
    // if the decoder has yet to start it, since the final Nano 90 job always carries the complete stream.
    if (!_hdq.empty() && _hdq.front().is_nano_prefix()) {
      frame.cells = std::move(_hdq.front().cells);
      _hdq.pop_front();
    } else if (frame.is_nano_prefix() && !_hdq.empty()) {
      return;
    } else if (!_hdpool.empty()) {
      frame.cells = std::move(_hdpool.back());
      _hdpool.pop_back();
    }
  }
  // Other HDZero layouts only need the new rows from each strip.
  const size_t from = frame.nano_540p90 ? 0 : std::min(n, size_t(row0) * hdz::UNITS * hdz::UNIT);
  frame.cells.resize(n);
  std::copy(cells + from, cells + n, frame.cells.begin() + from);
  {
    std::lock_guard<std::mutex> l(_hdqm);
    size_t rows = 0;
    for (const HFrame &h : _hdq) rows += h.row1 - (h.nano_540p90 ? 0 : h.row0);
    if (rows >= kDecodeQueue * hdz::ROWS) {  // the decoder is behind: drop the oldest frame (or strip), never wait
      _hdpool.push_back(std::move(_hdq.front().cells));
      _hdq.pop_front();
      _ddropped++;
    }
    frame.ts[4] = Clock::now();
    _hdq.push_back(std::move(frame));
  }
  _hdqcv.notify_one();
}

void Radio::decode_hdz_loop() {
  boost_thread("decode");
  std::vector<uint8_t> rgbx(size_t(hdz::W) * hdz::H * 4);
  // Two threads decode each frame: this one and a helper each take the next picture row not yet taken, so the
  // split follows whichever core is faster at the moment and a helper that wakes late costs nothing (whole frames
  // kept one Quest 3S core at 1.65 GHz 82-88 % busy).
  std::mutex hm;
  std::condition_variable hcv;
  using DecodeRows = decltype(&hdz::decode_rows);
  struct Job { const std::vector<uint8_t> *cells; DecodeRows decode; };
  Job job{};                                // under hm: a frame the helper has not joined yet
  bool helping = false, quit = false;         // under hm
  std::atomic<int> next_row{0}, end_row{0};  // of the rows in hand: the next not taken, and where they end
  const auto rows = [&](Job task) {
    const int end = end_row;
    for (int r; (r = next_row.fetch_add(2, std::memory_order_relaxed)) < end;)
      task.decode(task.cells->data(), task.cells->size(), rgbx.data(), r, std::min(r + 2, end), nullptr);
  };
  std::thread helper([&] {
    boost_thread("decode helper");
    std::unique_lock<std::mutex> l(hm);
    for (;;) {
      hcv.wait(l, [&] { return job.cells || quit; });
      if (!job.cells) return;
      const Job task = job;
      job = {}, helping = true;
      l.unlock();
      rows(task);
      l.lock();
      helping = false;
      hcv.notify_all();
    }
  });
  double busy = 0, cpu_t0 = thread_cpu_s();
  int64_t t0 = now_ms();
  uint64_t decoded_at_last = _decoded;
  double lat_sum[7] = {};  // this second's frames (or strips): usb_q, resample, front_end, equalize, decode_q, decode, frame
  int lat_n = 0;
  const auto &nano_layout = hdz::NANO_540P90;
  const size_t nano_row_bytes = size_t(nano_layout.width) * 4;
  const size_t nano_bytes = nano_row_bytes * nano_layout.height;
  std::vector<uint8_t> last_nano;
  std::vector<uint8_t> repaired_nano;
  Clock::time_point last_nano_at{};
  bool have_nano = false;
  uint64_t nano_watch = 0, preview_id = 0;
  int preview_lines = 0;
  Clock::time_point preview_until{};
  uint64_t prepared_id = 0;
  int prepared_rows = 0;
  while (!_stop) {
    HFrame frame{};
    {
      std::unique_lock<std::mutex> l(_hdqm);
      const auto deadline = preview_lines ? preview_until : Clock::now() + std::chrono::milliseconds(200);
      _hdqcv.wait_until(l, deadline, [&] {
        return !_hdq.empty() || _stop || (preview_lines && _nano_cancelled >= preview_id);
      });
      if (!_hdq.empty()) {
        frame = std::move(_hdq.front());
        _hdq.pop_front();
      }
    }
    const bool finishing_preview = frame.nano_540p90 && frame.picture_id == preview_id && frame.row1 == hdz::NANO90_ROWS;
    if (preview_lines && (_nano_cancelled >= preview_id || (!finishing_preview && Clock::now() >= preview_until))) {
      if (!_stop && _live == static_cast<int>(Kind::Hdz) && nano_watch == _watch_id)
        _frames(Frame{last_nano.data(), nano_layout.width, nano_layout.height, nullptr, 0, nano_layout.height, {}, 90, true});
      preview_lines = 0;
    }
    if (!frame.cells.empty()) {
      const auto ta = Clock::now();
      const bool nano = frame.nano_540p90, prepare = frame.is_nano_prefix();
      if (nano && frame.watch != _watch_id) continue;
      if (nano && nano_watch != frame.watch) {
        nano_watch = frame.watch;
        preview_lines = 0;
        have_nano = false;
      }
      DecodeRows decode = hdz::decode_rows;
      if (nano) decode = frame.denoise ? hdz::decode_nano90_denoised_rows : nano_layout.decode_rows;
      const Job task{&frame.cells, decode};
      const int row0 = nano ? (frame.picture_id == prepared_id ? prepared_rows : 0) : frame.row0;
      const int row1 = frame.row1;
      next_row = row0, end_row = row1;
      if (!prepare && row1 - row0 > kHdzStripRows) {  // the optional prefix has time to run on one thread
        {
          std::lock_guard<std::mutex> l(hm);
          job = task;
        }
        hcv.notify_all();
      }
      rows(task);
      {
        std::unique_lock<std::mutex> l(hm);
        job = {};  // if the helper never woke, this thread did every row
        hcv.wait(l, [&] { return !helping; });
      }
      const bool live = _live == static_cast<int>(Kind::Hdz) && (!nano || nano_watch == _watch_id);
      if (prepare) {
        prepared_id = frame.picture_id;
        prepared_rows = frame.row1;
        const bool same_preview = preview_id == frame.picture_id;
        if (live && have_nano && _nano_progressive && frame.is_nano_preview() && frame.picture_id > _nano_cancelled &&
            (!same_preview || Clock::now() < preview_until)) {
          const int y0 = same_preview ? preview_lines : 0;
          const int y1 = 8 * frame.row1;
          const size_t end = nano_row_bytes * y1;
          std::copy(last_nano.data() + end, last_nano.data() + nano_bytes, rgbx.data() + end);
          // Restore even if USB stops delivering banks and the equalizer cannot report an interrupted picture.
          if (!y0) preview_until = Clock::now() + std::chrono::milliseconds(12);
          preview_id = frame.picture_id;
          preview_lines = y1;
          _frames(Frame{rgbx.data(), nano_layout.width, nano_layout.height, nullptr, y0, y1, {}, 90});
        }
      } else {
        prepared_id = 0;
        if (nano) {
          const int y0 = preview_id == frame.picture_id ? preview_lines : 0;
          preview_lines = 0;
          const bool progressive = _nano_progressive;
          const bool repair = _nano_chroma_repair && !progressive;
          const auto history_age = frame.ts[0] - last_nano_at;
          const uint8_t *picture = rgbx.data();
          // Use the preceding accepted picture before block repair. Repairs cannot become their own reference.
          if (live && repair && have_nano && history_age > Clock::duration::zero() &&
              history_age < std::chrono::milliseconds(17) &&
              hdz::repair_nano_chroma(frame.cells.data(), frame.cells.size(), picture, last_nano.data(), repaired_nano))
            picture = repaired_nano.data();
          if (live) _frames(Frame{picture, nano_layout.width, nano_layout.height, nullptr, y0, nano_layout.height, {}, 90});
          have_nano = live && (progressive || repair);
          if (have_nano) {
            last_nano.assign(rgbx.data(), rgbx.data() + nano_bytes);
            last_nano_at = frame.ts[0];
          }
        } else if (live) {
          _frames(Frame{rgbx.data(), hdz::W, hdz::H, nullptr, 8 * row0, 8 * row1, {}, 60});
        }
        if (nano || row1 == hdz::ROWS) {  // a frame is done: with its last strip
          _decoded++;
          _last_frame_ms = now_ms();
        }
      }
      const auto tb = Clock::now();
      if (!prepare) {
        const auto &ts = frame.ts;
        for (int i = 0; i < 4; i++) lat_sum[i] += ms_between(ts[i], ts[i + 1]);
        lat_sum[4] += ms_between(ts[4], ta);
        lat_sum[5] += ms_between(ta, tb);
        lat_sum[6] += nano ? (500.0 / 90 + 15 * hdz::T / 27e3) : rows_age_ms(row1 - row0);
        lat_n++;
      }
      busy += std::chrono::duration<double>(tb - ta).count();
      std::lock_guard<std::mutex> l(_hdqm);
      if (_hdpool.size() < 2 * kDecodeQueue) _hdpool.push_back(std::move(frame.cells));
    }
    const int64_t t = now_ms();
    if (t - t0 >= 1000) {
      const uint64_t d = _decoded;
      std::lock_guard<std::mutex> l(_m);
      _hfps = static_cast<float>((d - decoded_at_last) * 1000.0 / (t - t0));
      decoded_at_last = d;
      for (int i = 0; i < 7; i++) _hlat[i] = lat_n ? static_cast<float>(lat_sum[i] / lat_n) : 0, lat_sum[i] = 0;
      lat_n = 0;
      const double cpu = thread_cpu_s();
      _hdload = busy / ((t - t0) / 1000.0);
      _hdcpu = (cpu - cpu_t0) / ((t - t0) / 1000.0);
      cpu_t0 = cpu;
      busy = 0;
      t0 = t;
    }
  }
  {
    std::lock_guard<std::mutex> l(hm);
    quit = true;
  }
  hcv.notify_all();
  helper.join();
}

void Radio::scan_hdz(Bank &b) {
  const double req = _plan[_step].hz;
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3 || b.fs != kFs) return;
  if (_settle < 0) {
    _settle = kSettleBanks;
    _hcap.clear();
  }
  if (_settle > 0) {
    _settle--;
    _cap_last_seq = b.seq;
    return;
  }
  if (!_hcap.empty() && b.seq != _cap_last_seq + 1) _hcap.clear();  // a gap: start the capture over
  _cap_last_seq = b.seq;
  _cap_centre = b.centre_hz;
  _cap_shift = b.shift_hz;
  const size_t need = 2 * static_cast<size_t>(kScanCapture * kFs);
  unpack16(b.data, _hiq);
  _hcap.insert(_hcap.end(), _hiq.begin(), _hiq.begin() + std::min(_hiq.size(), need - _hcap.size()));
  if (_hcap.size() >= need) scan_hdz_done();
}

void Radio::scan_hdz_done() {
  const ScanStep ch = scan_next();
  hdz::FrontEnd fe(_cap_shift, 8, 1, _correct_hdz_dc_notch);
  fe.push(_hcap.data(), _hcap.size() / 2, [](const uint8_t *, size_t, int, int) {});
  const hdz::Status st = fe.status();
  KP_LOGI("scan: %s %.0f MHz centre %.1f -> %s evm %.1f dB", ch.name, ch.hz / 1e6, _cap_centre / 1e6,
          st.locked ? "HDZERO" : "no lock", st.evm_db);
  _hcap.clear();
  std::vector<Pilot> found;
  if (st.locked) {
    Pilot pl;
    pl.kind = Kind::Hdz;
    pl.hz = ch.hz;
    pl.name = ch.name;
    pl.std_name = "HDZero";
    pl.evm_db = static_cast<float>(st.evm_db);
    pl.seen_ms = now_ms();
    found.push_back(pl);
  }
  scan_found(found);
}

uint32_t Radio::osd(hdz::Osd &out) {
  std::lock_guard<std::mutex> l(_m);
  out = _osd;
  return _osd_gen;
}

void Radio::log_status_hdz() {
  KP_LOGI("status: watch %.1f MHz, antennas %d%s, cpu resample %.0f%% resample b %.0f%% front end %.0f%% equalize %.0f%% decode %.0f%%, dropped "
          "usb %llu front end %llu equalize %llu decode %llu, restarts %llu, late banks %llu, missing packets %llu, reopens %llu, gain retries %u, re-pins %llu, %s carrier %.0f Hz "
          "clock %.1f ppm evm %.1f dB, frames %llu dropped %llu, fps %.0f, gain %.0f dB level %.0f (a %.0f b %.0f), cpu time: "
          "resample %.0f%% b %.0f%% front end %.0f%% equalize %.0f%% decode %.0f%%, usb gaps 2/5/8 ms: %llu/%llu/%llu, "
          "latency usb queue %.1f resample %.1f front end %.1f equalize %.1f decode queue %.1f decode %.1f frame %.1f "
          "display %.1f screen %.1f = %.1f ms",
          _watch_hz / 1e6, _ants.load(), _ant_active < 0 ? "" : _ant_active ? " (best, receiving B)" : " (best, receiving A)",
          _load * 100, _load_b * 100, _fload * 100, _eload * 100, _hdload * 100,
          (unsigned long long)_dropped.load(), (unsigned long long)_fdropped.load(),
          (unsigned long long)_edropped.load(), (unsigned long long)_ddropped.load(),
          (unsigned long long)(_rx ? _rx->status().restarts : 0), (unsigned long long)(_rx ? _rx->status().late_banks : 0),
          (unsigned long long)(_rx ? _rx->status().missing_packets : 0),
          (unsigned long long)_reopens.load(), _rx ? _rx->status().gain_retries : 0u, (unsigned long long)_repins.load(),
          _vstat.locked ? "locked" : "searching", _vstat.carrier_hz, _vstat.clock_ppm, _vstat.evm_db,
          (unsigned long long)_vstat.frames, (unsigned long long)_vstat.dropped, _hfps, _gain_now, _level_rms, _level_a, _level_b,
          _cpu * 100, _cpu_b * 100, _fcpu * 100, _ecpu * 100, _hdcpu * 100, (unsigned long long)_usb_gaps[0].load(),
          (unsigned long long)_usb_gaps[1].load(), (unsigned long long)_usb_gaps[2].load(), _hlat[0], _hlat[1], _hlat[2],
          _hlat[3], _hlat[4], _hlat[5], _hlat[6], _display_ms.load(), _screen_ms.load(), now_hdz().latency_ms);
}

Radio::WatchNow Radio::now_hdz() {
  WatchNow w;
  // the front end's lock is its timing alone: on a transmitter a channel away it comes and goes with no frame
  // ever decoded. Here locked is a picture: frames in the last second too.
  w.locked = _vstat.locked && _hfps > 0;
  w.fps = _hfps;
  w.bars = w.locked ? evm_bars(static_cast<float>(_vstat.evm_db)) : 0;
  w.load = std::max({_load, _load_b, _fload, _eload, _hdload});
  w.latency_ms = 0;
  if (_hlat[6] > 0) {
    for (float v : _hlat) w.latency_ms += v;
    w.latency_ms += _display_ms + _screen_ms;
  }
  return w;
}

void Radio::status_hdz(std::ostream &o) {
  o << ",\"fe_dropped\":" << _fdropped.load() << ",\"eq_dropped\":" << _edropped.load() << ",\"repins\":" << _repins.load()
    << ",\"resample_b\":" << _load_b << ",\"level_a\":" << _level_a << ",\"level_b\":" << _level_b
    << ",\"fe_load\":" << _fload << ",\"eq_load\":" << _eload << ",\"decode_load\":" << _hdload
    << ",\"level\":" << _level_rms;
  if (_mode == Mode::Watch && _hlat[6] > 0) {
    o << ",\"latency\":{\"usb_q\":" << _hlat[0] << ",\"resample\":" << _hlat[1] << ",\"front_end\":" << _hlat[2]
      << ",\"equalize\":" << _hlat[3] << ",\"decode_q\":" << _hlat[4] << ",\"decode\":" << _hlat[5]
      << ",\"frame\":" << _hlat[6] << ",\"display\":" << _display_ms.load();
    if (_screen_ms > 0) o << ",\"screen\":" << _screen_ms.load();
    o << ",\"total\":" << now_hdz().latency_ms << "}";
  }
  if (const int act = _ant_active; _mode == Mode::Watch && _vstat.ants > 0 && act >= 0) {
    // Best: the front end reads the antenna in use alone. The idle one's figure is an estimate: that reading
    // moved by the two levels' ratio (what the selector compares). None without a reading or a level (no nan).
    const double r = _vstat.ant_snr_db[0], lv[2] = {_level_a, _level_b};
    const double idle = r > 0 && lv[0] > 0 && lv[1] > 0 ? r + 20 * std::log10(lv[!act] / lv[act]) : 0;
    o << ",\"ant_snr_db\":[" << (act ? idle : r) << "," << (act ? r : idle) << "]";
  } else if (_mode == Mode::Watch && _vstat.ants > 0) {
    o << ",\"ant_snr_db\":[" << _vstat.ant_snr_db[0];
    if (_vstat.ants == 2) o << "," << _vstat.ant_snr_db[1];
    o << "]";
  }
  o << ",\"video\":{\"locked\":" << (_vstat.locked ? "true" : "false") << ",\"carrier_hz\":" << _vstat.carrier_hz
    << ",\"clock_ppm\":" << _vstat.clock_ppm << ",\"evm_db\":" << _vstat.evm_db << ",\"frames\":" << _vstat.frames
    << ",\"timing_unlocks\":" << _vstat.timing_unlocks << ",\"missed_headers_90\":" << _vstat.missed_headers_90
    << ",\"dropped\":" << _vstat.dropped << ",\"fps\":" << _hfps << ",\"frame_age_ms\":"
    << (_last_frame_ms < 0 ? -1 : now_ms() - _last_frame_ms) << "}";
  std::string fc;  // the flight controller's name as the VTX sends it ("BTFL"; ff ff ff ff without one): bytes off the air
  for (int i = 1; i < 5 && _osd.have_status; i++)
    if (_osd.status[i] > 0x20 && _osd.status[i] < 0x7f) fc += char(_osd.status[i]);
  o << ",\"link\":{\"packets\":" << _osd.packets << ",\"bad\":" << _osd.bad << ",\"fc\":\"" << fc
    << "\",\"cols\":" << _osd.cols << ",\"rows\":" << _osd.rows << ",\"vtx_temp\":" << int(_osd.status[6]) << "}";
}

}  // namespace kp
