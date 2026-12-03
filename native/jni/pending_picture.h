// The picture between the decoder and the screen: the newest frame posted, and which of its lines the screen has
// not been given yet. Frames come whole or as strips (Frame::y0, y1: the lines new since the frame before).
// Not thread-safe: its owner's lock (the app's Renderer).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "video.h"

namespace kp {

class PendingPicture {
public:
  bool have() const { return _have; }

  // A frame from the decoder. Of a strip its lines only are copied: the rest is here from the frames before
  // (unless the last take left another buffer here: then all of it, once).
  void put(const Frame &f) {
    const size_t rowb = static_cast<size_t>(f.width) * 4;
    const bool whole = f.y1 - f.y0 == f.height || f.width != _w || f.height != _h;
    if (whole || _stale) _px.assign(f.data, f.data + rowb * f.height);
    else std::memcpy(_px.data() + f.y0 * rowb, f.data + f.y0 * rowb, (f.y1 - f.y0) * rowb);
    _stale = false;
    if (whole) {
      _w = f.width;
      _h = f.height;
      _y0 = 0, _y1 = f.height;
    } else {
      _y0 = _have ? std::min(_y0, f.y0) : f.y0;  // with strips not taken yet: all from the first's top to the last's bottom
      _y1 = _have ? std::max(_y1, f.y1) : f.y1;
    }
    _have = true;
  }

  // What came since the last take, into px, the taker's whole picture (the one it passed the last time): w x h
  // RGBX with lines y0 <= y < y1 new. Only when have().
  void take(std::vector<uint8_t> &px, int &w, int &h, int &y0, int &y1) {
    w = _w, h = _h, y0 = _y0, y1 = _y1;
    const size_t rowb = static_cast<size_t>(w) * 4;
    // a whole picture changes hands (what is left here is an older one: _stale); strips are copied
    if (y1 - y0 == h) px.swap(_px), _stale = true;
    else std::memcpy(px.data() + y0 * rowb, _px.data() + y0 * rowb, (y1 - y0) * rowb);
    _have = false;
  }

private:
  std::vector<uint8_t> _px;
  int _w = 0, _h = 0, _y0 = 0, _y1 = 0;
  bool _have = false, _stale = false;  // _stale: _px is not the newest picture (take gave that away)
};

}  // namespace kp
