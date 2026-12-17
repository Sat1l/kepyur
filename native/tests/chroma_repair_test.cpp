#include "blocks.h"
#include "hdz.h"

#include <cassert>
#include <cstdlib>
#include <vector>

int main() {
  const auto &layout = hdz::NANO_540P90;
  const size_t bytes = size_t(layout.width) * layout.height * 4;
  std::vector<uint8_t> cells(hdz::NANO90_CELLS), previous(bytes), current(bytes), output;
  layout.decode(cells.data(), cells.size(), previous.data());

  // Give the second unit a spurious Cr DC coefficient and flag one of its bits as uncertain.
  auto *cr = cells.data() + 66 + 56;
  const auto set_bit = [cr](int bit) { cr[(bit / 2) % 10] |= 1u << (bit % 2 + 2 * (bit / 20)); };
  for (int bit : {2, 3, 14}) set_bit(bit);
  layout.decode(cells.data(), cells.size(), current.data());
  assert(current != previous);
  assert(!hdz::repair_nano_chroma(cells.data(), cells.size(), current.data(), previous.data(), output));

  cr[7] |= 0x10;
  output.resize(bytes);
  layout.decode(cells.data(), cells.size(), output.data());
  assert(output == current);
  assert(hdz::repair_nano_chroma(cells.data(), cells.size(), current.data(), previous.data(), output));
  assert(output.size() == bytes);
  int changed = 0;
  for (size_t i = 0; i < bytes; ++i) {
    const size_t x = (i / 4) % layout.width, y = (i / 4) / layout.width;
    if (output[i] == current[i]) continue;
    assert(y < 8 && x >= 16 && x < 32 && i % 4 != 3);
    ++changed;
  }
  assert(changed > 0);
  assert(std::abs(int(output[16 * 4]) - previous[16 * 4]) <
         std::abs(int(current[16 * 4]) - previous[16 * 4]));
  // A persistent feature, moving background or truncated unit is left alone.
  assert(!hdz::repair_nano_chroma(cells.data(), cells.size(), current.data(), current.data(), output));
  for (auto &v : previous) v = 0;
  assert(!hdz::repair_nano_chroma(cells.data(), cells.size(), current.data(), previous.data(), output));
  assert(!hdz::repair_nano_chroma(cells.data(), 66 + 56, current.data(), previous.data(), output));
}
