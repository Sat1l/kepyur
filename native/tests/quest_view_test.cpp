// The Quest's two head-locked layers sized from Settings › Quest view (quest/view_size.hpp).
#include <cassert>
#include <cmath>
#include <cstdio>
#include "quest/view_size.hpp"

static bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

int main() {
    const quest::Quads m = quest::quads(60, 1.0f);
    assert(near(m.pic_w, 1.1547f) && near(m.pic_h, 0.8660f));   // 4:3, 60 degrees wide at 1 m
    assert(near(m.ov_w, 1.5396f) && near(m.ov_h, 0.8660f));     // the overlay: 16:9, as tall as the picture
    assert(near(quest::quads(75, 2.0f).pic_w, 3.0693f));
    // a 16:9 picture (an HDZero VTX on a wide camera, 1080p30): as tall, and as wide as the overlay, which stays
    const quest::Quads wide = quest::quads(60, 1.0f, true);
    assert(near(wide.pic_h, m.pic_h) && near(wide.pic_w, m.ov_w) && near(wide.pic_w / wide.pic_h, 16.f / 9));
    assert(near(wide.ov_w, m.ov_w) && near(wide.ov_h, m.ov_h));
    puts("quest_view_test: ok");
}
