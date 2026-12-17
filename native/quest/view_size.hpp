#pragma once
// The Quest's two head-locked layers from Settings › Quest view: the picture (4:3) is size_deg wide at
// distance_m; the overlay (the phone's screen, 16:9) is as tall as the picture and 4/3 as wide, so the
// picture is its middle three quarters (MainActivity's 4:3 frame in a 16:9 root). A 16:9 picture (wide:
// an HDZero VTX says so) is as tall as that and fills the overlay, as MainActivity's frame then does.
#include <cmath>

namespace quest {

struct Quads { float pic_w, pic_h, ov_w, ov_h; };   // metres

inline Quads quads(float size_deg, float distance_m, bool wide = false) {
    const float w = 2 * distance_m * std::tan(size_deg * 3.14159265f / 360);
    return {wide ? w * 4 / 3 : w, w * 3 / 4, w * 4 / 3, w * 3 / 4};
}

}  // namespace quest
