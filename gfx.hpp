// gfx.hpp — software rasteriser into a sub-cell RGB canvas, sextant quantiser, FTXUI HUD,
// and a diffing terminal presenter.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/screen.hpp>

#include "layout.hpp"
#include "theme.hpp"

using namespace ftxui;

inline Color ToColor(RGB c) {
  auto q = [](float v) { return (uint8_t)std::max(0.f, std::min(255.f, v + 0.5f)); };
  return Color::RGB(q(c.r), q(c.g), q(c.b));
}

// ───────────────────────── layout ─────────────────────────

// ───────────────────────── canvas ─────────────────────────

class Raster {
 public:
  int W = 0, H = 0;
  double pw = 7, ph = 9.67, soft = 8;
  std::vector<RGB> px;
  std::vector<float> cov;

  void Resize(const Layout& L) {
    W = L.cols * 2;
    H = L.rows * 3;
    pw = L.cw / 2;
    ph = L.ch / 3;
    soft = std::sqrt(pw * ph);
    px.assign((size_t)W * H, {});
    cov.assign((size_t)W * H, 0.f);
  }
  void Clear(RGB c) { std::fill(px.begin(), px.end(), c); }

  void Disc(double cx, double cy, double r, RGB c, float a) {
    if (a <= 0.004f || r <= 0) return;
    Loop(cx, cy, r + soft, [&](RGB& p, double d) { p = Mix(p, c, Clamp01((r - d) / soft + 0.5) * a); });
  }
  void Ring(double cx, double cy, double r, double th, RGB c, float a) {
    if (a <= 0.004f || r <= 0) return;
    Loop(cx, cy, r + th / 2 + soft, [&](RGB& p, double d) { p = Mix(p, c, Clamp01((th / 2 - std::fabs(d - r)) / soft + 0.5) * a); });
  }
  void Rect(double x0, double y0, double x1, double y1, RGB c, float a) {
    int ix0 = std::max(0, (int)std::floor(x0 / pw)), ix1 = std::min(W - 1, (int)std::floor(x1 / pw));
    int iy0 = std::max(0, (int)std::floor(y0 / ph)), iy1 = std::min(H - 1, (int)std::floor(y1 / ph));
    for (int y = iy0; y <= iy1; y++)
      for (int x = ix0; x <= ix1; x++) {
        double ox = std::min(x1, (x + 1) * pw) - std::max(x0, x * pw), oy = std::min(y1, (y + 1) * ph) - std::max(y0, y * ph);
        if (ox <= 0 || oy <= 0) continue;
        float k = Clamp01(ox / pw) * Clamp01(oy / ph) * a;
        px[(size_t)y * W + x] = Mix(px[(size_t)y * W + x], c, k);
      }
  }

  // Union-of-discs layer (used for slider bodies so alpha doesn't accumulate).
  void CovBegin() { bx0 = W; by0 = H; bx1 = by1 = -1; }
  void CovDisc(double cx, double cy, double r) {
    const double R = r + soft;
    int ix0 = std::max(0, (int)std::floor((cx - R) / pw)), ix1 = std::min(W - 1, (int)std::ceil((cx + R) / pw));
    int iy0 = std::max(0, (int)std::floor((cy - R) / ph)), iy1 = std::min(H - 1, (int)std::ceil((cy + R) / ph));
    if (ix0 > ix1 || iy0 > iy1) return;
    bx0 = std::min(bx0, ix0); bx1 = std::max(bx1, ix1); by0 = std::min(by0, iy0); by1 = std::max(by1, iy1);
    for (int y = iy0; y <= iy1; y++)
      for (int x = ix0; x <= ix1; x++) {
        double dx = (x + 0.5) * pw - cx, dy = (y + 0.5) * ph - cy;
        float v = Clamp01((r - std::sqrt(dx * dx + dy * dy)) / soft + 0.5);
        float& c = cov[(size_t)y * W + x];
        if (v > c) c = v;
      }
  }
  void CovApply(RGB c, float a) {
    for (int y = by0; y <= by1; y++)
      for (int x = bx0; x <= bx1; x++) {
        float& v = cov[(size_t)y * W + x];
        if (v > 0) px[(size_t)y * W + x] = Mix(px[(size_t)y * W + x], c, v * a);
        v = 0;
      }
  }

 private:
  int bx0 = 0, by0 = 0, bx1 = -1, by1 = -1;
  template <class F>
  void Loop(double cx, double cy, double R, F f) {
    int ix0 = std::max(0, (int)std::floor((cx - R) / pw)), ix1 = std::min(W - 1, (int)std::ceil((cx + R) / pw));
    int iy0 = std::max(0, (int)std::floor((cy - R) / ph)), iy1 = std::min(H - 1, (int)std::ceil((cy + R) / ph));
    for (int y = iy0; y <= iy1; y++)
      for (int x = ix0; x <= ix1; x++) {
        double dx = (x + 0.5) * pw - cx, dy = (y + 0.5) * ph - cy;
        f(px[(size_t)y * W + x], std::sqrt(dx * dx + dy * dy));
      }
  }
};

// ───────────────────────── sextant quantiser ─────────────────────────

inline const std::string& SextantGlyph(int n) {
  static std::string g[64];
  static bool init = false;
  if (!init) {
    init = true;
    auto utf8 = [](uint32_t cp) {
      std::string s;
      s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F));
      s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F));
      return s;
    };
    for (int i = 0; i < 64; i++) {
      if (i == 0) g[i] = " ";
      else if (i == 63) g[i] = "█";
      else if (i == 21) g[i] = "▌";
      else if (i == 42) g[i] = "▐";
      else g[i] = utf8(0x1FB00 + (i - 1) - (i > 21) - (i > 42));
    }
  }
  return g[n];
}

// canvas (W=2*cols, H=3*rows) -> screen cells; bit i of a glyph = sub-pixel (i%2, i/2).
inline void Quantize(const Raster& cv, Screen& scr, std::vector<RGB>& avg) {
  const int cols = scr.dimx(), rows = scr.dimy();
  avg.assign((size_t)cols * rows, {});
  for (int cy = 0; cy < rows; cy++)
    for (int cx = 0; cx < cols; cx++) {
      const RGB* s[6];
      float luma[6], mn = 1e9f, mx = -1e9f;
      RGB mean{};
      for (int i = 0; i < 6; i++) {
        s[i] = &cv.px[(size_t)(cy * 3 + i / 2) * cv.W + cx * 2 + (i % 2)];
        luma[i] = 0.299f * s[i]->r + 0.587f * s[i]->g + 0.114f * s[i]->b;
        mn = std::min(mn, luma[i]); mx = std::max(mx, luma[i]);
        mean = mean + *s[i] * (1.f / 6);
      }
      Pixel& p = scr.PixelAt(cx, cy);
      avg[(size_t)cy * cols + cx] = mean;
      if (mx - mn < 10.f) {
        p.character = " ";
        p.foreground_color = p.background_color = ToColor(mean);
        continue;
      }
      const float thr = (mn + mx) * 0.5f;
      int bits = 0, nf = 0, nb = 0;
      RGB fg{}, bg{};
      for (int i = 0; i < 6; i++) {
        if (luma[i] >= thr) { bits |= 1 << i; fg = fg + *s[i]; nf++; }
        else { bg = bg + *s[i]; nb++; }
      }
      fg = fg * (1.f / std::max(1, nf));
      bg = bg * (1.f / std::max(1, nb));
      p.character = SextantGlyph(bits);
      p.foreground_color = ToColor(fg);
      p.background_color = ToColor(bg);
    }
}

// ───────────────────────── presenter (diffing) ─────────────────────────

class Presenter {
 public:
  void Invalidate() { pc_ = pr_ = 0; }
  // Returns bytes to write to the terminal to turn the previous frame into `s`.
  std::string Diff(Screen& s) {
    const int cols = s.dimx(), rows = s.dimy();
    bool full = (cols != pc_ || rows != pr_);
    if (full) { prev_.assign((size_t)cols * rows, Pixel()); pc_ = cols; pr_ = rows; }
    std::string out;
    out.reserve(full ? (size_t)cols * rows * 24 : 32768);
    out += "\x1b[?2026h";
    if (full) out += "\x1b[2J";
    int lr = -1, lc = -2;
    bool have = false;
    Pixel last;
    for (int y = 0; y < rows; y++)
      for (int x = 0; x < cols; x++) {
        Pixel& p = s.PixelAt(x, y);
        if (p.character.empty()) p.character = " ";
        Pixel& q = prev_[(size_t)y * cols + x];
        if (!full && Same(p, q)) continue;
        if (y != lr || x != lc + 1) {
          char b[24];
          int n = snprintf(b, sizeof b, "\x1b[%d;%dH", y + 1, x + 1);
          out.append(b, n);
        }
        if (!have || Attr(p) != Attr(last)) {
          out += "\x1b[0m";
          if (p.bold) out += "\x1b[1m";
          if (p.dim) out += "\x1b[2m";
          if (p.italic) out += "\x1b[3m";
          if (p.underlined) out += "\x1b[4m";
          if (p.inverted) out += "\x1b[7m";
          Sgr(out, p.foreground_color, false);
          Sgr(out, p.background_color, true);
        } else {
          if (!(p.foreground_color == last.foreground_color)) Sgr(out, p.foreground_color, false);
          if (!(p.background_color == last.background_color)) Sgr(out, p.background_color, true);
        }
        out += p.character;
        last = p; have = true;
        lr = y; lc = x;
        q = p;
      }
    out += "\x1b[0m\x1b[?2026l";
    return out;
  }

 private:
  // Color::Print() returns only the SGR parameters (e.g. "38;2;1;2;3"); wrap them.
  static void Sgr(std::string& out, const Color& c, bool bg) {
    out += "\x1b[";
    out += c.Print(bg);
    out += 'm';
  }
  static int Attr(const Pixel& p) { return p.bold | p.dim << 1 | p.italic << 2 | p.underlined << 3 | p.inverted << 4; }
  static bool Same(const Pixel& a, const Pixel& b) {
    return a.character == b.character && Attr(a) == Attr(b) && a.foreground_color == b.foreground_color &&
           a.background_color == b.background_color;
  }
  std::vector<Pixel> prev_;
  int pc_ = 0, pr_ = 0;
};

