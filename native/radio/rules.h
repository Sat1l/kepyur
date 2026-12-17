// The radio's rules, kept apart from the hardware so they can be tested: how a scan's sightings merge into the
// list of pilots and what is watched next, when stream restarts count as an unstable USB link, signal bars from
// analog's SNR and HDZero's EVM, and the gain that follows the signal level (HDZero). (An analog watch's gain:
// analog_gain.h.)
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace kp {

enum class Kind { Analog, Hdz };
enum : int { kAnalog = 1, kHdz = 2, kBoth = 3 };  // the systems a scan looks for, a bit each
inline const char *kind_name(Kind k) { return k == Kind::Hdz ? "hdzero" : "analog"; }

// A video signal a scan found, of either system.
struct Pilot {
  Kind kind = Kind::Analog;
  double hz = 0;         // carrier (analog: as measured; HDZero: the channel's)
  std::string name;      // nearest standard channel ("R4"), "" if none
  std::string std_name;  // analog: NTSC / PAL; HDZero: "HDZero"
  float snr_db = 0;      // analog: the hump over the noise floor
  float evm_db = 0;      // HDZero: the decoder's constellation error, more negative is better
  int64_t seen_ms = 0;   // steady-clock ms of the last scan that saw it
  int bars() const;      // 1..4, comparable between the systems
};

// The channels an HDZero scan visits, by frequency: every one a VTX can be set to (fpvDROID's list, its #53: Raceband,
// the Lowband, E1, F1, F2, F4).
inline constexpr std::array<std::pair<const char *, double>, 20> kHdzChannels{{
    {"L1", 5362e6}, {"L2", 5399e6}, {"L3", 5436e6}, {"L4", 5473e6}, {"L5", 5510e6}, {"L6", 5547e6}, {"L7", 5584e6},
    {"L8", 5621e6}, {"R1", 5658e6}, {"R2", 5695e6}, {"E1", 5705e6}, {"R3", 5732e6}, {"F1", 5740e6}, {"F2", 5760e6},
    {"R4", 5769e6}, {"F4", 5800e6}, {"R5", 5806e6}, {"R6", 5843e6}, {"R7", 5880e6}, {"R8", 5917e6},
}};

// Merge sightings into `list`. The same pilot (same kind, within 4 MHz) is replaced by the newer sighting unless
// that is much worse (analog: over 3 dB less SNR; HDZero: over 3 dB more EVM), then only seen_ms is updated. One
// carrier is one pilot: an analog sighting within 8 MHz of an HDZero pilot seen in the same minute is dropped
// (analog's hump finder takes humps as wide as HDZero's), and so is an HDZero sighting within 25 MHz of a better
// one of the same minute (the front end locks on the edge of a VTX 20 MHz away: F1 and F2). Sorted best first: most bars, HDZero before analog
// among equals, then each system's own measure.
void merge_pilots(std::vector<Pilot> &list, const std::vector<Pilot> &found);

// What to watch after a scan that began at scan_t0_ms; hz 0 = go idle. In order: the listed pilot of
// resume_kind within 4 MHz of resume_hz (what was watched before the scan, or asked for); the best pilot seen
// in this scan; resume_hz itself if > 0 (nothing there now, but it was asked for or being watched).
struct Next {
  double hz;
  Kind kind;
};
Next next_watch(const std::vector<Pilot> &list, double resume_hz, Kind resume_kind, int64_t scan_t0_ms);

// After a whole scan: the channel watched before it (resume_hz, resume_kind) is off the air when its system was
// scanned and nothing of that kind within 4 MHz was seen since scan_t0_ms. Then its row is dropped from `list` and
// true says not to resume it (next_watch with resume_hz 0: the best of this scan, else idle).
bool drop_gone(std::vector<Pilot> &list, double resume_hz, Kind resume_kind, int systems, int64_t scan_t0_ms);

// The chip's centre for an analog watch of a carrier at hz, streaming at fs (fpvDROID's off-centre tuning,
// Radio::offset_centre). The chip tunes on a 5 MHz grid and takes out what lies at its centre (its DC: dc_restore.h),
// which is in the video's swing with the centre nearest the carrier. At 40 MS/s: the centre whose distance from the
// carrier is nearest kBeside40, either side (4.5 to 7.5 MHz then), which keeps the swing of any transmitter clear of
// the DC and inside the stream's flat band. At 20 MS/s: the nearest one. The stream ends 10 MHz from its centre and no
// place beside it serves every transmitter: one that clears a sync 1.2 MHz deep has the DC on the tip of one 2 MHz
// deep (recorded: channel_filter.cpp tip_reach).
inline constexpr double kBeside40 = 6e6;
double analog_centre(double hz, double fs);

// Stream restarts during a watch: unstable at 3 or more within the last 5 s.
class FaultWindow {
 public:
  void add(int64_t now_ms);
  bool unstable(int64_t now_ms) const;
  void clear() { t_.clear(); }

 private:
  std::deque<int64_t> t_;
};

// 1..4 bars. HDZero's EVM: -13 dB -> 1, -16 -> 2, -19 -> 3, -22 -> 4. Analog's SNR: 15 dB -> 2, 25 -> 3, 35 -> 4.
int evm_bars(float evm_db);
int snr_bars(float snr_db);

// The gain during a watch, from the level of the samples (rms in 12-bit ADC units). Too little gain leaves a
// weak signal under the ADC's own noise, too much overloads the receiver (dsp/hdz/README.md "Gain"). Outside
// kLow..kHigh the gain moves towards kTarget in whole dB, at most kUp up and kDown down per stretch. A stretch with
// any bank the chip did not take at the gain in use (its stamps: the one a change falls in, any while a write is held
// up) is not read (Radio::gain_bank; fpvDROID e8b4baf: skipping one stretch after a change read old-gain banks when a
// write was late). MEASURED: clean at rms 411, overloaded at
// 810; an overloaded receiver limits at rms ~1250, so the level it shows is never above the true one and a
// large step down cannot overshoot (kDown is what 1250 asks for).
class GainControl {
 public:
  static constexpr double kTarget = 150, kLow = 85, kHigh = 260;  // rms
  static constexpr double kUp = 6, kDown = 18;                    // dB per change
  // The most it goes to (fpvDROID 5daa8b1): from about 30 dB up the receiver's own noise grows with the gain (VTX off:
  // 6.1 rms at 30 dB, 12 at 36, 41 at 47, against the ADC's 2.4), so more makes a weak signal no cleaner; and a weak
  // signal or an empty channel took the gain to the receiver's 49.4, where a strong signal coming back overloaded it
  // for three changes (one from 36). Gain by hand still reaches the receiver's top.
  static constexpr double kTop = 36;
  // max_db: the receiver's top gain (wifi-sdr RxCaps::gain_max); kTop when that is more.
  explicit GainControl(double gain_db = 12, double max_db = 0)
      : gain_(std::min(gain_db, std::min(kTop, max_db))), max_(std::min(kTop, max_db)) {}
  // One stretch of samples, all of them taken at gain() (the radio reads only such: their stamps); returns the gain
  // to use from now on.
  double update(double rms);
  double gain() const { return gain_; }

 private:
  double gain_, max_;
};

}  // namespace kp
