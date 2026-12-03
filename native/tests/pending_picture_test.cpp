// kp_pending_picture_test: the picture between the decoder and the screen (jni/pending_picture.h). Whole frames,
// strips and size changes posted in a random order, taken at random moments by a screen that draws only the
// lines it is told are new: after every take the screen shows the decoder's newest picture.
#include <cstdio>
#include <random>
#include <vector>

#include "jni/pending_picture.h"

using namespace kp;

int main() {
  std::mt19937 rng(1);
  const auto upto = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
  PendingPicture pending;
  std::vector<uint8_t> src, px, screen;  // the decoder's frame, the renderer's copy, what was drawn
  int w = 0, h = 0, sw = 0, sh = 0, takes = 0, partial = 0, merged = 0, posted = 0;
  const auto change = [&](int y0, int y1) {
    for (size_t i = static_cast<size_t>(y0) * w * 4; i < static_cast<size_t>(y1) * w * 4; i++) src[i] = static_cast<uint8_t>(rng());
  };
  for (int step = 0; step < 200000; step++) {
    const int op = upto(100);
    if (op < 2 || !w) {  // another size (NTSC, PAL, HDZero in small): a whole frame
      w = 4 + upto(3), h = 2 * (8 + upto(3));
      src.assign(static_cast<size_t>(w) * h * 4, 0);
      change(0, h);
      pending.put(Frame{src.data(), w, h, nullptr});
    } else if (op < 8) {  // a whole frame
      change(0, h);
      pending.put(Frame{src.data(), w, h, nullptr});
    } else if (op < 70) {  // a strip
      const int y0 = upto(h), y1 = y0 + 1 + upto(h - y0);
      change(y0, y1);
      pending.put(Frame{src.data(), w, h, nullptr, y0, y1});
    } else if (pending.have()) {
      int tw, th, y0, y1;
      pending.take(px, tw, th, y0, y1);
      if (tw != sw || th != sh) y0 = 0, y1 = th;  // as FrontBuffer::draw: a new size is drawn whole
      sw = tw, sh = th;
      screen.resize(px.size());
      std::copy(px.begin() + static_cast<size_t>(y0) * tw * 4, px.begin() + static_cast<size_t>(y1) * tw * 4,
                screen.begin() + static_cast<size_t>(y0) * tw * 4);
      if (tw != w || th != h || screen != src || px != src) {
        std::printf("FAIL: step %d: after a take of lines %d to %d the screen is not the newest picture\n", step, y0, y1);
        return 1;
      }
      takes++, partial += y1 - y0 < th, merged += posted > 1;
      posted = 0;
      continue;
    }
    posted++;
  }
  if (partial < 1000 || merged < 1000) return std::printf("FAIL: only %d takes of strips, %d of several frames\n", partial, merged), 1;
  std::printf("ok: %d takes, %d of strips alone, %d of several frames\n", takes, partial, merged);
  return 0;
}
