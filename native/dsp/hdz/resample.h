// Mixer and resampler: 40 MS/s int16 I, Q -> the band's 27 (or 17) MS/s complex with the HDZero carrier at 0 Hz.
#pragma once
#include <atomic>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "band.h"

namespace hdz {

// cr[i] + i ci[i] = exp(i (a + b i)) for i < n (n >= 32): two sin / cos, the rest by multiplying, each value from
// the one 32 before it (8 chains of 4 side by side: plain loops that vectorise). Re-seed within a few thousand
// values: float rounding grows by 6e-8 a step.
void ramp(float *cr, float *ci, int n, double a, double b);

class Resampler {
 public:
  // What the mixer and the filter count in.
  // Float: 32-bit floats, four to a vector register. Every machine has it; the PC and the browser run it.
  // Half: 16-bit floats (IEEE half precision: 11 bits and an exponent), eight to a register, on an arm64 core that
  // has the arithmetic (ARMv8.2's FP16: the Cortex-A55 and A75 and Arm's cores since; found at run time). Half the
  // multiplies and half the loads for the same samples, which is what the resampler costs a phone: its thread takes
  // 16 % less of an LG G7's core, 25 % fewer cycles on a Pixel 8 Pro. Its output is Float's within the rounding: 62 to
  // 67 dB under the signal at any level, a dead antenna's noise and an empty channel's as well as the gain's 150 to
  // 245 of the ADC's 2048 (a float's error goes with the number). Elsewhere than arm64 the same arithmetic, to the
  // bit, in plain C++: for the tests and the tools, 180 times slower than Float (docs/development.md, HDZero, "The
  // resampler in 16-bit floats").
  // Its oscillator is one table of GRID inputs made once (Float makes one a BLOCK: 3 % of a core), so Half is only
  // for an offset with a whole number of cycles in GRID inputs: a multiple of 10 kHz, as every channel is from the
  // radio's tuning (MHz both). A Resampler asked for Half at another offset, or on an arm64 core without it, is
  // Float: arithmetic() says which.
  enum class Arithmetic { Float, Half };
  static bool has_half();  // whether this machine can run Half (an arm64 core: by its own instructions)
  // What a Resampler is made with unless it is told: Half on an arm64 core that has it and Float elsewhere, until
  // set_default.
  static Arithmetic default_arithmetic();
  // For the tools and the tests (either arithmetic on any machine): the Resamplers made from now on.
  static void set_default(Arithmetic a) { default_.store(int(a), std::memory_order_relaxed); }
  // offset_hz: where the carrier sits in the input; the output has it at 0 Hz, at the band's rate (msps(band)).
  explicit Resampler(double offset_hz, Band band = Band::Wide, Arithmetic arithmetic = default_arithmetic());
  Arithmetic arithmetic() const { return half_ ? Arithmetic::Half : Arithmetic::Float; }
  size_t capacity(size_t pairs) const { return pairs * up_ / DOWN + 2; }  // the most process writes for `pairs`
  // Take the input's own offset out, shift by -offset_hz, scale by 1 / 32768, resample. `out` must hold
  // capacity(pairs) values. State carries across calls: any chunking gives the same output. Returns the number of
  // values written.
  // The offset is the adapter's (its LO leak: about 10 LSB on path A and 6 on path B in the phone's recordings), at
  // the samples' centre: on the signal's data carriers on six of the eight R channels, in its empty centre, where the
  // front end reads the noise, on the other two (fpvDROID's: docs/development.md, HDZero, "The adapter's offset").
  // What comes off is the mean of each whole BLOCK of inputs, as a running mean of the last 64, off the blocks after
  // it.
  size_t process(const int16_t *iq, size_t pairs, std::complex<float> *out);

  static constexpr int DOWN = 40, TAPS = 24;  // the input's rate, MS/s; taps per polyphase branch
  static constexpr int GRID = 4000;           // Half: inputs to its oscillator's table (so 10 kHz steps)

 private:
  template <int UP> size_t process_at(const int16_t *iq, size_t pairs, std::complex<float> *out);
  template <int UP> size_t process_half(const int16_t *iq, size_t pairs, std::complex<float> *out);
  void take_block_mean();                                   // (a BLOCK's bookkeeping: process_at has the first
  template <class T> void keep_history(T *mix_r, T *mix_i);  // written out, for g++)
  static std::atomic<int> default_;  // set_default's, or -1: the machine's
  const int up_;                             // the output's rate, MS/s (UP in the polyphase's terms)
  static constexpr int BLOCK = 4096;         // inputs per oscillator table; it is rebuilt at multiples of it
  std::vector<float> h_;                     // up_ x TAPS, branch-major, oldest input first
  // The mixer's four arrays in one block, each a quarter of a 4096-byte page further into its page than the one
  // before: the oscillator, exp(2 pi i cycles_per_sample n) for the inputs of this BLOCK (OSC_R, OSC_I), and the
  // mixed input, TAPS - 1 of history, then up to BLOCK new (RE, IM; the new ones' place is what is set apart). As
  // four vectors, which a phone's allocator starts at a page each, the mixer's stores would run TAPS - 1 floats
  // ahead of its loads at the same place of other pages, and that measures slower (4K aliasing, by the
  // measurement): on a Cortex-A75 the mixer takes 6.9 cycles an output so, 5.1 apart.
  static constexpr int STRIDE = BLOCK + 256;
  static constexpr int OSC_R = 0, OSC_I = STRIDE, RE = 2 * STRIDE - (TAPS - 1), IM = 3 * STRIDE - (TAPS - 1);
  std::vector<float> work_;
  // Half's own: the taps and the same four arrays as 16-bit floats (kept as their bits), each array again a quarter
  // page further into its page (and 8 values of room after each: the mixer works 8 at a time). The oscillator is one
  // table of GRID inputs, made once and gone round and round (osc_at_: the next input's place in it). The mixed
  // samples are the input / 2048 (full scale 16) and the taps / 16, so the filter's sums come out at the output's
  // scale with no multiply after them. A quiet antenna's products with the small taps, and the window's smallest
  // taps themselves (22 of 648, 10 of 408 narrow), are under 2^-14, where a 16-bit float keeps fewer than its 11
  // bits: measured, the output is as near Float's as with every number above it (a dead antenna -65.5 dB either
  // way), and an LG G7's Cortex-A75 and A55 take no longer over them (docs/development.md).
  static constexpr int STRIDE16 = 4096 + 512;
  static constexpr int OSC_R16 = 0, OSC_I16 = STRIDE16;
  static constexpr int RE16 = 2 * STRIDE16 - (TAPS - 1), IM16 = 3 * STRIDE16 - (TAPS - 1);
  bool half_ = false;
  int osc_at_ = 0;
  std::vector<uint16_t> h16_, work16_;
  int fill_ = TAPS - 1;                      // valid samples of the mixed input
  int64_t t_ = int64_t(up_) * (TAPS - 1);    // next output: up_ x (index of its newest input) + its phase
  double cycles_per_sample_;
  uint64_t n_ = 0;                           // input samples so far
  int32_t sum_i_ = 0, sum_q_ = 0;            // the input's offset: this BLOCK's inputs so far (4096 x 32768 fits)
  double mean_i_ = 0, mean_q_ = 0;           // what comes off now
  int dc_blocks_ = 0;                        // the BLOCKs in it, up to 64
};

// Two-antenna input (the 8812BU's path A and path B): B delayed to line up with A.
class AntennaPrep {
 public:
  static constexpr int SKEW = 6;  // samples B leads A at 40 MS/s (wifi-sdr FINDINGS: 5.9)
  // In place, int16 I, Q pairs of antenna B. State carries across calls: any chunking gives the same output.
  void process(int16_t *b, size_t pairs);
  // The same for a chunk with room for SKEW pairs ahead of it (b[-2 * SKEW] on): the pairs held go into that
  // room and the chunk stays where it is. Returns where the delayed chunk, `pairs` pairs, begins: the room's start
  // (b itself for a chunk shorter than SKEW pairs, which is moved as process() moves it). For a bank a time:
  // process() moves all 32 KiB of it, 4 % of antenna B's thread on an LG G7.
  const int16_t *process_ahead(int16_t *b, size_t pairs);

 private:
  int16_t held_[2 * SKEW] = {};  // B's last SKEW pairs, still to come out
};

}  // namespace hdz
