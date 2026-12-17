#include "blocks.h"
#include "hdz.h"

#include <cassert>
#include <vector>

int main() {
  const auto &layout = hdz::NANO_540P90;
  const size_t bytes = size_t(layout.width) * layout.height * 4;
  std::vector<uint8_t> cells(hdz::NANO90_CELLS), raw(bytes), smooth(bytes), strips(bytes);
  layout.decode(cells.data(), cells.size(), raw.data());
  hdz::decode_nano90_denoised_rows(cells.data(), cells.size(), smooth.data(), 0, hdz::NANO90_ROWS, nullptr);
  assert(smooth == raw);  // neutral chroma stays neutral

  // Two regions separated by a strong color edge. Put weak variation into neighboring blocks.
  constexpr int units = 45;
  for (int r = 0; r < 67; ++r) {
    for (int u = 0; u < units; ++u) {
      auto *cr = cells.data() + (r * units + u) * 66 + 56;
      const auto set_bit = [cr](int bit) { cr[(bit / 2) % 10] |= 1u << (bit % 2 + 2 * (bit / 20)); };
      for (int bit : {2, 3, 14}) set_bit(bit);  // code 6, Cr DC magnitude 32
      if (u < 22) set_bit(10);
      if ((r + u) % 2) set_bit(18);
    }
  }
  layout.decode(cells.data(), cells.size(), raw.data());
  hdz::decode_nano90_denoised_rows(cells.data(), cells.size(), smooth.data(), 0, hdz::NANO90_ROWS, nullptr);
  assert(smooth != raw);
  for (int y = 0; y < 536; ++y) {
    const size_t boundary = (size_t(y) * layout.width + 22 * 16) * 4;
    assert(smooth[boundary] > smooth[boundary - 4] + 100);
  }
  for (int first = 0; int last : {20, 40, hdz::NANO90_ROWS}) {
    hdz::decode_nano90_denoised_rows(cells.data(), cells.size(), strips.data(), first, last, nullptr);
    first = last;
  }
  assert(strips == smooth);
}
