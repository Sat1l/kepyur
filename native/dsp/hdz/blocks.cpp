#include "blocks.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "hdz.h"
#include "frontend.h"
#include "tables.h"
#include "vec.h"

namespace hdz {

namespace {

// A group read as one 64-bit window, with the first bit at the top.
struct BitWindow {
  uint64_t bits;
  int number(int offset, int width) const {
    return int((bits << offset) >> 1 >> (63 - width));
  }
  int signed_value(int offset, int value) const {
    return (bits >> (63 - offset) & 1) ? -value : value;
  }
};

// A block's stream bits packed into one word, the first bit at the top; reads past the end are 0 (thumb pads with
// zeros where it indexes past the end).
struct Bits {
  unsigned __int128 x;
  int n;
  BitWindow from(int p) const { return {uint64_t((x << (p & 127)) >> 64)}; }
  int num(int a, int w) const { return from(a).number(0, w); }
};

// Stream bits given one per byte (the tests' and the tool's entry points).
Bits pack(const uint8_t *bits, int n) {
  unsigned __int128 x = 0;
  for (int i = 0; i < n; i++) x = x << 1 | (bits[i] & 1);
  return {x << (128 - n), n};
}

// Eight cells -> their 16 sign bits (per cell I then Q, the first cell at the top) and, 16 bits higher, their 16
// inner/outer bits the same way: the cells as one word, each byte's two bits moved together in three halvings.
inline uint64_t gather8(const uint8_t *cells) {
  uint64_t w;
  __builtin_memcpy(&w, cells, 8);
  w = __builtin_bswap64(w);  // (little-endian) the first cell at the top
  w = (w & 0x0505050505050505u) << 1 | (w >> 1 & 0x0505050505050505u);  // I before Q, inner before outer
  const auto halve = [](uint64_t t) {
    t = (t | t >> 6) & 0x000f000f000f000fu;
    t = (t | t >> 12) & 0x000000ff000000ffu;
    return (t | t >> 24) & 0xffff;
  };
  return halve(w & 0x0303030303030303u) | halve(w >> 2 & 0x0303030303030303u) << 16;
}

// Concatenate all sign pairs, then all magnitude pairs. The last gather may overlap the
// previous one. Keep only its trailing pairs so it never reads beyond the block.
template <int N>
inline Bits block_bits(const uint8_t *cells) {
  static_assert(N >= 8 && N <= 23);
  uint64_t signs = 0, magnitudes = 0;
  for (int i = 0; i < N / 8; ++i) {
    const uint64_t a = gather8(cells + i * 8);
    signs = (signs << 16) | (a & 0xffff);
    magnitudes = (magnitudes << 16) | (a >> 16);
  }
  if constexpr (N % 8) {
    constexpr int tail = 2 * (N % 8);
    constexpr uint64_t mask = (1u << tail) - 1;
    const uint64_t a = gather8(cells + N - 8);
    signs = (signs << tail) | (a & mask);
    magnitudes = (magnitudes << tail) | ((a >> 16) & mask);
  }
  const auto bits = (static_cast<unsigned __int128>(signs) << (2 * N)) | magnitudes;
  // For the 56-cell layout, zero-extend the assembled streams to 88 / 36 bits.
  // The 66-cell layout uses all 92 / 40 bits, including the last coefficient group.
  return {bits << (128 - 4 * N), N == 20 ? 88 : N == 8 ? 36 : 4 * N};
}

// thumb._groups for one block: cnt sign bits then cnt magnitudes of width v, value sign * magnitude * step, a
// magnitude cut by the end of the stream is 0, the group is skipped if its signs do not fit, and a width of 0 means
// no group. Returns the next p. A group is at most 64 bits (8 values of 7), cut out of the stream once; no
// branches, because which groups a block has and how wide is as good as random (mispredicted branches were a
// quarter of the block decoder's time).
inline int group(const Bits &x, int p, int32_t *out, int first, int cnt, int v, int32_t step) {
  const BitWindow g = x.from(p);
  for (int k = 0; k < cnt; k++) {
    const int a = cnt + k * v;  // of this magnitude, within the group
    out[first + k] = p + a + v <= x.n ? g.signed_value(k, g.number(a, v)) * step : 0;
  }
  return v ? p + cnt + cnt * v : p;
}

// thumb's orthonormal 8-point DCT basis: d[k][n], and d2 with every value twice for full-width chroma.
struct Dct {
  float d[8][8], d2[8][16];
  Dct() {
    for (int k = 0; k < 8; k++)
      for (int n = 0; n < 8; n++)
        d[k][n] = d2[k][2 * n] = d2[k][2 * n + 1] = float(std::sqrt(2.0 / 8) * std::cos(M_PI * (n + 0.5) * k / 8) / (k ? 1 : std::sqrt(2.0)));
  }
};

const Dct DCT;

constexpr int zigzag_index(int v, int u) {
  // The IDCT only uses the first eight diagonals of ZIGZAG.
  const int diagonal = v + u;
  return diagonal * (diagonal + 1) / 2 + (diagonal % 2 ? v : u);
}

// thumb._idct of a block's first SENT zigzag coefficients (all it can carry) x scale, to 8 lines of WD values,
// `stride` apart: WD = 8, or 16 with every value twice. The coefficients sit in a corner of the block: horizontal +
// vertical frequency <= DIAG, vertical <= VMAX. Along the lines first (per vertical frequency the sum of its
// coefficients' patterns, WD values), then down: line i and line 7 - i are the even vertical frequencies' sum plus
// and minus the odd ones'. Every place of the corner is done, zero or not: about 12 (luma) and 5 (chroma)
// coefficients are nonzero, but skipping the rest costs more in mispredicted branches than doing it.
template <int WD, int SENT, int DIAG, int VMAX>
inline void idct(const int32_t *coef, float scale, float *o, ptrdiff_t stride) {
  constexpr int NV = WD / 4;
  const float *h = WD == 8 ? &DCT.d[0][0] : &DCT.d2[0][0];
  float c[64];
  for (int k = 0; k < SENT; k++) c[k] = float(coef[k]) * scale;
  for (int k = SENT; k < 64; k++) c[k] = 0;  // places of the corner past the last coefficient sent
  f4 sum[VMAX + 1][NV];
  for (int v = 0; v <= VMAX; v++)
    for (int n = 0; n < NV; n++) {
      f4 acc = load4(h + 4 * n) * c[zigzag_index(v, 0)];
      for (int u = 1; u + v <= DIAG; u++) acc += load4(h + u * WD + 4 * n) * c[zigzag_index(v, u)];
      sum[v][n] = acc;
    }
  for (int i = 0; i < 4; i++)
    for (int n = 0; n < NV; n++) {
      f4 even = sum[0][n] * DCT.d[0][i], odd = sum[1][n] * DCT.d[1][i];
      for (int v = 2; v <= VMAX; v += 2) even += sum[v][n] * DCT.d[v][i];
      for (int v = 3; v <= VMAX; v += 2) odd += sum[v][n] * DCT.d[v][i];
      const f4 top = even + odd, bottom = even - odd;  // d[v][7 - i] = d[v][i], negated for odd v
      store4(o + i * stride + 4 * n, top);
      store4(o + (7 - i) * stride + 4 * n, bottom);
    }
}

[[maybe_unused]] uint8_t clip(float v) { return uint8_t(std::clamp(v, 0.0f, 255.0f)); }  // then truncated, like astype(uint8)

}  // namespace

void unit_bits(const uint8_t *cells, uint8_t luma[2][88], uint8_t chroma[2][36]) {
  for (int j = 0; j < 2; j++)
    for (int c = 0; c < 22; c++) {
      uint8_t v = cells[22 * j + c];
      luma[j][2 * c] = v & 1, luma[j][2 * c + 1] = v >> 1 & 1;
      luma[j][44 + 2 * c] = v >> 2 & 1, luma[j][45 + 2 * c] = v >> 3 & 1;
    }
  for (int h = 0; h < 2; h++)
    for (int c = 0; c < 9; c++) {
      uint8_t v = cells[44 + 9 * h + c];
      chroma[h][2 * c] = v & 1, chroma[h][2 * c + 1] = v >> 1 & 1;
      chroma[h][18 + 2 * c] = v >> 2 & 1, chroma[h][19 + 2 * c] = v >> 3 & 1;
    }
}

namespace {

// The coefficients a block can carry, zigzag order: 32 (luma) and 16 (chroma), 0 where not sent or not read.
void luma(const Bits &x, int32_t out[32]) {
  std::memset(out, 0, 32 * sizeof(int32_t));
  const Lw lw = LUMA_TAB[x.num(0, 6)];
  int p = 99;  // thumb: a code not in the table reads nothing
  if (lw.L >= 0) {
    const BitWindow g = x.from(21);
    out[0] = g.signed_value(0, g.number(4, lw.L)) * DC_STEP * 8;
    for (int k = 0; k < 3; k++) {
      const int magnitude = 2 * g.number(4 + lw.L + k * lw.w, lw.w) + 1;
      out[1 + k] = g.signed_value(1 + k, magnitude) * (STEP1 / 2);
    }
    p = 25 + lw.L + 3 * lw.w;
  }
  p = group(x, p, out, 4, 4, x.num(6, 3), STEPS[4]);
  int nxt = 99;
  const Ab ab = CFIELD[x.num(9, 4)];
  if (ab.a >= 0 && p < x.n) {
    const int a = ab.a, b = ab.b;
    nxt = p + (a + b ? 4 + 2 * a + 2 * b : 0);
    const int off[4] = {0, a, 2 * a, 2 * a + b}, wd[4] = {a, a, b, b};
    const BitWindow g = x.from(p);
    for (int k = 0; k < 4; k++) {
      const int s = 4 + off[k];
      out[8 + k] = p + s + wd[k] <= x.n ? g.signed_value(k, g.number(s, wd[k])) * STEPS[8] : 0;
    }
  }
  nxt = group(x, nxt, out, 12, 4, x.num(13, 3), STEPS[12]);
  nxt = group(x, nxt, out, 16, 8, x.num(16, 3), STEPS[16]);
  group(x, nxt, out, 24, 8, x.num(19, 2), STEPS[24]);
}

void chroma(const Bits &x, int32_t out[16]) {
  std::memset(out, 0, 16 * sizeof(int32_t));
  const int code = x.num(0, 5);
  const Lw lw = LUMA_TAB[code];  // codes 0..31 are all in the table
  int p = 10;                    // code 0 (no colour) has no sign bits
  if (code != 0) {
    const BitWindow g = x.from(10);
    out[0] = g.signed_value(0, g.number(4, lw.L)) * CDC_STEP * 8;
    for (int k = 0; k < 3; k++)
      if (14 + lw.L + (k + 1) * lw.w <= x.n) {
        const int magnitude = 2 * g.number(4 + lw.L + k * lw.w, lw.w) + 1;
        out[1 + k] = g.signed_value(1 + k, magnitude) * (CSTEP1 / 2);
      }
    p = 14 + lw.L + 3 * lw.w;
  }
  p = group(x, p, out, 4, 4, x.num(5, 3), CSTEP2);
  group(x, p, out, 8, 8, x.num(8, 2), CSTEP2);
}

}  // namespace

void luma_coefficients(const uint8_t bits[88], int32_t out[64]) {
  std::memset(out, 0, 64 * sizeof(int32_t));
  luma(pack(bits, 88), out);
}

void chroma_coefficients(const uint8_t bits[36], int32_t out[64]) {
  std::memset(out, 0, 64 * sizeof(int32_t));
  chroma(pack(bits, 36), out);
}

void decode_frame(const uint8_t *cells, size_t n_cells, uint8_t *rgbx, Profile *prof) { decode_rows(cells, n_cells, rgbx, 0, ROWS, prof); }

namespace {

template <int W, int CW>
void filter_chroma(const float (&luma)[8][W], const float (&cb)[8][CW], const float (&cr)[8][CW],
                   float (&filtered_cb)[8][CW], float (&filtered_cr)[8][CW], int lines) {
  float guide[8][CW];
  for (int y = 0; y < lines; ++y)
    for (int x = 0; x < CW; ++x)
      guide[y][x] = W == CW ? luma[y][x] : (luma[y][2 * x] + luma[y][2 * x + 1]) * 0.5f;

  for (int y = 0; y < lines; ++y) {
    const int top = std::max(y - 1, 0), bottom = std::min(y + 1, lines - 1);
    const auto filter = [&](int x, int left, int right) {
      const float b = cb[y][x], r = cr[y][x], light = guide[y][x];
      float db = 0, dr = 0;
      const auto accumulate = [&](int ny, int nx) {
        const float u = cb[ny][nx] - b, v = cr[ny][nx] - r;
        const float dy = std::abs(guide[ny][nx] - light) * (1.0f / 18);
        const float dc = std::max(std::abs(u), std::abs(v)) * (1.0f / 32);
        const float weight = std::max(0.0f, 1.0f - std::max(dy, dc));
        db += weight * u;
        dr += weight * v;
      };
      accumulate(y, left);
      accumulate(y, right);
      accumulate(top, x);
      accumulate(bottom, x);
      // Rejected weight stays on the center. Only chroma changes, before RGB conversion.
      filtered_cb[y][x] = b + 0.20f * db;
      filtered_cr[y][x] = r + 0.20f * dr;
    };
    filter(0, 0, 1);
    for (int x = 1; x < CW - 1; ++x) filter(x, x - 1, x + 1);
    filter(CW - 1, CW - 2, CW - 1);
  }
}

template <int W, int H, int Y_CELLS, int C_CELLS, bool DENOISE = false>
void decode_grid(const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0, int row1, Profile *prof) {
  constexpr int UNITS = W / 16, UNIT = 2 * (Y_CELLS + C_CELLS);
#if defined(__aarch64__)
  constexpr int CHROMA_W = 8;   // Duplicate chroma as it enters the colour conversion.
#else
  constexpr int CHROMA_W = DENOISE ? 8 : 16;  // Use native chroma resolution for the filter.
#endif
  constexpr int CHROMA_STRIDE = CHROMA_W * UNITS;
  uint8_t pad[UNIT];
  int32_t coef[32];
  float Y[8][W], Cb[8][CHROMA_STRIDE], Cr[8][CHROMA_STRIDE];  // one picture row of 8 lines
  const auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  for (int r = row0; r < row1; r++) {
    const double t0 = prof ? now() : 0;
    for (int u = 0; u < UNITS; u++) {
      const size_t at = (size_t(r) * UNITS + u) * UNIT;
      const uint8_t *unit = pad;
      if (at + UNIT > n_cells) {  // the stream ends inside or before this unit
        std::memset(pad, 0, UNIT);
        if (at < n_cells) std::memcpy(pad, cells + at, n_cells - at);
      } else {
        unit = cells + at;
      }
      // Two luma blocks followed by Cb and Cr.
      for (int j = 0; j < 2; j++) {
        luma(block_bits<Y_CELLS>(unit + Y_CELLS * j), coef);
        idct<8, 32, 7, 6>(coef, 128.0f / 24576, &Y[0][u * 16 + 8 * j], W);
        chroma(block_bits<C_CELLS>(unit + 2 * Y_CELLS + C_CELLS * j), coef);
        idct<CHROMA_W, 16, 5, 4>(coef, 127.0f / 1920,
                                j ? &Cr[0][u * CHROMA_W] : &Cb[0][u * CHROMA_W], CHROMA_STRIDE);
      }
    }
    const double t1 = prof ? now() : 0;
    const int lines = H % 8 ? std::min(8, H - 8 * r) : 8;
    const float (*cb_rows)[CHROMA_STRIDE] = Cb, (*cr_rows)[CHROMA_STRIDE] = Cr;
    float clean_cb[8][CHROMA_STRIDE], clean_cr[8][CHROMA_STRIDE];
    if constexpr (DENOISE) {
      // Work inside the reconstructed eight-line row so the next row is never needed.
      filter_chroma(Y, Cb, Cr, clean_cb, clean_cr, lines);
      cb_rows = clean_cb;
      cr_rows = clean_cr;
    }
    for (int i = 0; i < lines; i++) {
      uint8_t *p = rgbx + (size_t(r) * 8 + i) * W * 4;
#if defined(__aarch64__)
      // Truncate to unsigned integers, then saturate to a byte.
      const auto quantize = [](float32x4_t lo, float32x4_t hi) {
        const auto pixels = vqmovn_high_u32(vqmovn_u32(vcvtq_u32_f32(lo)), vcvtq_u32_f32(hi));
        return vqmovn_u16(pixels);
      };
      for (int x = 0; x < W; x += 8) {
        const auto l0 = vaddq_f32(vld1q_f32(Y[i] + x), vdupq_n_f32(128.0f));
        const auto l1 = vaddq_f32(vld1q_f32(Y[i] + x + 4), vdupq_n_f32(128.0f));
        const auto cb = vld1q_f32(cb_rows[i] + x / 2);
        const auto cb0 = vzip1q_f32(cb, cb), cb1 = vzip2q_f32(cb, cb);
        const auto cr = vld1q_f32(cr_rows[i] + x / 2);
        const auto cr0 = vzip1q_f32(cr, cr), cr1 = vzip2q_f32(cr, cr);
        // Match the multiply-add order of the vectorized portable conversion.
        const auto red = quantize(vfmaq_n_f32(l0, cr0, 1.402f), vfmaq_n_f32(l1, cr1, 1.402f));
        const auto green = quantize(vfmaq_n_f32(vfmaq_n_f32(l0, cb0, -0.344f), cr0, -0.714f),
                                    vfmaq_n_f32(vfmaq_n_f32(l1, cb1, -0.344f), cr1, -0.714f));
        const auto blue = quantize(vfmaq_n_f32(l0, cb0, 1.772f), vfmaq_n_f32(l1, cb1, 1.772f));
        const uint8x8x4_t rgba = {{red, green, blue, vdup_n_u8(255)}};
        vst4_u8(p + 4 * x, rgba);
      }
#else
      for (int x = 0; x < W; x++) {
        const int c = DENOISE ? x / 2 : x;
        const float L = 128 + Y[i][x], cb = cb_rows[i][c], cr = cr_rows[i][c];
        const uint32_t px = uint32_t(clip(L + 1.402f * cr)) | uint32_t(clip(L - 0.344f * cb - 0.714f * cr)) << 8 |
                            uint32_t(clip(L + 1.772f * cb)) << 16 | 0xffu << 24;
        // R, G, B, 255 in memory order (little-endian). The builtin, not std::memcpy: Android builds define
        // _FORTIFY_SOURCE, whose checked memcpy keeps this loop scalar (3 x slower)
        __builtin_memcpy(p + 4 * x, &px, 4);
      }
#endif
    }
    if (prof) prof->blocks += t1 - t0, prof->colour += now() - t1;
  }
}

template <int W, int H, int Y_CELLS, int C_CELLS>
constexpr PictureLayout picture_layout() {
  constexpr int rows = (H + 7) / 8;
  return {W, H, size_t(rows) * (W / 16) * 2 * (Y_CELLS + C_CELLS),
          decode_grid<W, H, Y_CELLS, C_CELLS>};
}

}  // namespace

const PictureLayout NANO_720P60 = picture_layout<960, 720, 20, 8>();
const PictureLayout NANO_540P90 = picture_layout<720, 540, 23, 10>();
const PictureLayout NANO_540P60 = picture_layout<720, 540, 22, 9>();

void decode_nano90_denoised_rows(const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0, int row1, Profile *prof) {
  decode_grid<720, 540, 23, 10, true>(cells, n_cells, rgbx, row0, row1, prof);
}

void decode_rows(const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0, int row1, Profile *prof) {
  decode_grid<W, H, 22, 9>(cells, std::min(n_cells, STREAM), rgbx, row0, row1, prof);
}

namespace {

bool uncertain_chroma_dc(const uint8_t *cells, int code) {
  const auto uncertain = [&](int bit) { return (cells[bit / 2] >> (4 + bit % 2)) & 1; };
  for (int bit = 0; bit < 5; ++bit)
    if (uncertain(bit)) return true;
  if (code && uncertain(10)) return true;
  for (int bit = 14; bit < 14 + LUMA_TAB[code].L; ++bit)
    if (uncertain(bit)) return true;
  return false;
}

float chroma_dc(const Bits &bits, int code) {
  const BitWindow g = bits.from(10);
  return g.signed_value(0, g.number(4, LUMA_TAB[code].L)) * (CDC_STEP * 127.0f / 1920);
}

float luma_at(const uint8_t *p) { return 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]; }

}  // namespace

bool repair_nano_chroma(const uint8_t *cells, size_t n_cells, const uint8_t *current, const uint8_t *previous,
                        std::vector<uint8_t> &output) {
  constexpr int width = 720, height = 540, y_cells = 23, c_cells = 10;
  constexpr int unit = 2 * (y_cells + c_cells), units = width / 16, row_cells = unit * units;
  constexpr int stride = width * 4, rows = height / 8;
  const int full_rows = int(std::min<size_t>(rows, n_cells / row_cells));
  bool repaired = false;
  for (int r = 0; r < full_rows; ++r) {
    for (int u = 1; u < units - 1; ++u) {
      const auto *c = cells + r * row_cells + u * unit + 2 * y_cells;
      float target[2]{};
      bool candidate[2]{};
      for (int ch = 0; ch < 2; ++ch) {
        const auto *p = c + c_cells * ch;
        if (!((p[0] | p[1] | (p[2] & 16) | p[5] | p[7] | p[8] | p[9]) & 0x30)) continue;
        const auto bits = block_bits<c_cells>(p);
        const int code = bits.num(0, 5);
        if (!uncertain_chroma_dc(p, code)) continue;
        const Bits left = block_bits<c_cells>(p - unit), right = block_bits<c_cells>(p + unit);
        const float a = chroma_dc(left, left.num(0, 5)), b = chroma_dc(right, right.num(0, 5));
        target[ch] = (a + b) * 0.5f;
        candidate[ch] = std::abs(a - b) <= 20 && std::abs(chroma_dc(bits, code) - target[ch]) >= 30;
      }
      if (!candidate[0] && !candidate[1]) continue;

      const int at = r * 8 * stride + u * 16 * 4;
      float movement = 0, left_edge = 0, right_edge = 0, old_cb = 0, old_cr = 0;
      for (int y = 0; y < 8; ++y) {
        const auto *p = current + at + y * stride;
        const auto *q = previous + at + y * stride;
        left_edge += std::abs(luma_at(p - 4) - luma_at(p));
        right_edge += std::abs(luma_at(p + 15 * 4) - luma_at(p + 16 * 4));
        for (int x = 0; x < 16; x += 2) {
          const float old_y = luma_at(q + x * 4);
          movement += std::abs(luma_at(p + x * 4) - old_y);
          old_cb += (q[x * 4 + 2] - old_y) / 1.772f;
          old_cr += (q[x * 4] - old_y) / 1.402f;
        }
      }
      if (movement > 12 * 64 || std::max(left_edge, right_edge) > 28 * 8) continue;
      const float old[2] = {old_cb / 64, old_cr / 64};
      for (int ch = 0; ch < 2; ++ch)
        candidate[ch] &= std::abs(old[ch] - target[ch]) <= 16;
      if (!candidate[0] && !candidate[1]) continue;

      if (!repaired) {
        output.assign(current, current + stride * height);
        repaired = true;
      }
      for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 16; ++x) {
          const auto *p = current + at + y * stride + x * 4;
          auto *q = output.data() + at + y * stride + x * 4;
          const float light = luma_at(p);
          const float cb = (p[2] - light) / 1.772f, cr = (p[0] - light) / 1.402f;
          const float db = candidate[0] ? std::clamp(cb, target[0] - 10, target[0] + 10) - cb : 0;
          const float dr = candidate[1] ? std::clamp(cr, target[1] - 10, target[1] + 10) - cr : 0;
          q[0] = uint8_t(std::clamp(p[0] + 1.402f * dr + 0.5f, 0.0f, 255.0f));
          q[1] = uint8_t(std::clamp(p[1] - 0.344f * db - 0.714f * dr + 0.5f, 0.0f, 255.0f));
          q[2] = uint8_t(std::clamp(p[2] + 1.772f * db + 0.5f, 0.0f, 255.0f));
        }
      }
    }
  }
  return repaired;
}

}  // namespace hdz
