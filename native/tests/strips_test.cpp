// kp_strips_test REC.cs16 FS SHIFT_HZ: the analog decoder's strips (PictureOpts::strips) on a recording. The
// strips of a field, put together, are the frame the decoder gives for that field without them, and the frame
// each strip comes in already is that picture so far.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "video.h"

using namespace kp;

#define CHECK(c, ...) \
  do { \
    if (!(c)) { \
      std::printf("FAIL %s:%d: ", __FILE__, __LINE__), std::printf(__VA_ARGS__), std::printf("\n"); \
      return 1; \
    } \
  } while (0)

int main(int argc, char **argv) {
  if (argc < 4) return std::printf("usage: kp_strips_test REC.cs16 FS SHIFT_HZ\n"), 2;
  const double fs = std::atof(argv[2]), shift = std::atof(argv[3]);
  std::vector<int16_t> raw(2 * static_cast<size_t>(1.5 * fs));
  FILE *f = std::fopen(argv[1], "rb");
  CHECK(f, "cannot open %s", argv[1]);
  const size_t n = std::fread(raw.data(), 4, raw.size() / 2, f);
  std::fclose(f);
  std::vector<cf> x(n);
  for (size_t i = 0; i < n; i++) x[i] = cf(raw[2 * i] / 16.f, raw[2 * i + 1] / 16.f);

  for (const bool comb : {false, true}) {  // (the comb draws a line one line late)
    const DecoderOpts o;
    PictureOpts sw;
    sw.comb = comb;
    std::vector<std::vector<uint8_t>> whole;
    {
      FrontEnd fe(fs, shift, [&](const Frame &fr) {
        whole.emplace_back(fr.data, fr.data + static_cast<size_t>(fr.width) * fr.height * 4);
      }, o, sw);
      fe.feed(x.data(), n);
    }
    // strips throughout, then switched on and off every 4.7 ms as Settings' Low latency can be, anywhere in a
    // field (the decoder takes the switch at the next field's start): whole fields and fields in strips in turn
    for (const bool toggle : {false, true}) {
      std::vector<std::vector<uint8_t>> built;
      std::vector<uint8_t> pic;
      int next_y = 0, strips = 0, wholes = 0, bad = 0;
      uint64_t fields = 0;
      {
        FrontEnd fe(fs, shift, [&](const Frame &fr) {
          const size_t rowb = static_cast<size_t>(fr.width) * 4;
          const bool all = fr.y1 - fr.y0 == fr.height;
          if (pic.size() != rowb * fr.height) pic.assign(rowb * fr.height, 0), next_y = 0;
          if (fr.y0 == 0 && next_y) built.push_back(pic), next_y = 0;  // a new field: the one before is done
          bad += fr.y0 != next_y || fr.y1 <= fr.y0 || fr.y1 > fr.height || (!all && fr.y1 - fr.y0 > 2 * kStripRows);
          std::memcpy(pic.data() + fr.y0 * rowb, fr.data + fr.y0 * rowb, (fr.y1 - fr.y0) * rowb);
          bad += std::memcmp(pic.data(), fr.data, pic.size()) != 0 && !built.empty();  // (before the first whole field: not yet)
          next_y = fr.y1;
          (all ? wholes : strips)++;
        }, o, sw);
        const size_t chunk = 4096;  // 0.2 ms, a bank of the adapter's
        for (size_t at = 0, i = 0; at < n; at += chunk, i++) {
          sw.strips = !toggle || i / 23 % 2 == 0;
          fe.set_picture(sw);
          fe.feed(&x[at], std::min(chunk, n - at));
        }
        fields = fe.stats().frames;
      }
      CHECK(whole.size() >= 60, "only %zu frames in the recording's first 1.5 s", whole.size());
      CHECK(bad == 0, "%d strips out of order, too long, or in a frame that is not the picture so far", bad);
      if (!toggle) CHECK(wholes == 0 && strips >= 7 * static_cast<int>(built.size()), "%d strips, %d whole for %zu fields", strips, wholes, built.size());
      if (toggle) CHECK(wholes >= 20 && strips >= 7 * 20, "switched: only %d whole fields and %d strips", wholes, strips);
      // the last field's frame comes at the next one's start, its last strip before that: one field more or less
      CHECK(built.size() + 1 >= whole.size() && built.size() <= whole.size() + 1, "%zu fields in strips, %zu frames", built.size(), whole.size());
      CHECK(fields + 1 >= whole.size() && fields <= whole.size(), "%llu frames counted with strips, %zu without", (unsigned long long)fields, whole.size());
      size_t same = 0;
      for (size_t i = 0; i < built.size() && i < whole.size(); i++) same += built[i] == whole[i];
      CHECK(same == std::min(built.size(), whole.size()), "%zu of %zu fields the same in strips", same, std::min(built.size(), whole.size()));
      std::printf("ok: comb %d%s: %zu fields, %d strips, %d whole, the same pictures\n", comb, toggle ? ", switched on and off" : "", built.size(), strips, wholes);
    }
  }
  return 0;
}
