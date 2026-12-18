// ui.hpp — immediate-mode UI frame: everything is composed on the sub-cell RGB raster in lazer's
// 1024x768 "layout units" (so proportions match osu!lazer at any terminal size), quantised to sextant
// glyphs, then text is drawn on top with each cell's background taken from the raster underneath.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <ftxui/screen/string.hpp>

#include "gfx.hpp"

struct Paint {
  RGB c;
  float a = 1;
};

struct Img {
  int W = 0, H = 0;
  std::string key;
  std::vector<RGB> px;
  bool ok() const { return W > 0 && !px.empty(); }
};

// Decodes an image with ffmpeg, scaled to cover W x H (centre-cropped), lightly blurred.
// `par` = height/width of one raster sub-pixel in real pixels (>1 when cells are tall): the cover-crop is
// done in square-pixel space, then squeezed to the raster so the picture keeps its true aspect ratio.
inline bool LoadImg(const std::string& path, int W, int H, Img& im, int blur = 1, double par = 1) {
  im = Img{};
  std::string q;
  for (char c : path) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
  char vf[200];
  const int Hs = std::max(1, (int)std::lround(H * par));  // raster height in square-pixel space
  snprintf(vf, sizeof vf, "scale=%d:%d:force_original_aspect_ratio=increase,crop=%d:%d,scale=%d:%d:flags=area%s", W, Hs, W, Hs, W, H,
           blur > 0 ? (",boxblur=" + std::to_string(blur) + ":1").c_str() : "");
  std::string cmd = "ffmpeg -v error -nostdin -i '" + q + "' -vf '" + vf + "' -frames:v 1 -f rawvideo -pix_fmt rgb24 - 2>/dev/null";
  FILE* p = popen(cmd.c_str(), "r");
  if (!p) return false;
  std::vector<unsigned char> buf((size_t)W * H * 3);
  size_t n = fread(buf.data(), 1, buf.size(), p);
  pclose(p);
  if (n != buf.size()) return false;
  im.W = W; im.H = H; im.key = path;
  im.px.resize((size_t)W * H);
  for (size_t i = 0; i < im.px.size(); i++) im.px[i] = {(float)buf[i * 3], (float)buf[i * 3 + 1], (float)buf[i * 3 + 2]};
  return true;
}

// Time-based exponential smoothing (frame-rate independent).
struct Smooth {
  double v = 0;
  bool init = false;
  double To(double target, double dt, double rate = 14) {
    if (!init) { v = target; init = true; return v; }
    v += (target - v) * (1 - std::exp(-dt * rate));
    return v;
  }
  void Set(double x) { v = x; init = true; }
};

enum TextFlags : int { T_BOLD = 1, T_DIM = 2, T_ITALIC = 4, T_RIGHT = 8, T_CENTER = 16, T_UNDER = 32 };

struct Hot {
  double x0, y0, x1, y1;
  int id;
};

class Frame {
 public:
  Raster& cv;
  Screen& scr;
  std::vector<RGB>& avg;
  const Layout& L;
  double u = 1, wu = 1024, hu = 768;  // px per layout unit; window size in units
  std::vector<Hot> hot;

  Frame(Raster& c, Screen& s, std::vector<RGB>& a, const Layout& l) : cv(c), scr(s), avg(a), L(l) {
    const double pxW = L.cols * L.cw, pxH = L.rows * L.ch;
    u = std::min(pxW / 1024.0, pxH / 768.0);
    wu = pxW / u;
    hu = pxH / u;
    scr.Clear();
  }

  // ── geometry helpers ──
  double CellW() const { return L.cw / u; }  // one terminal cell, in units
  double CellH() const { return L.ch / u; }
  int CX(double ux) const { return (int)std::floor(ux * u / L.cw + 0.5); }
  int CY(double uy) const { return (int)std::floor(uy * u / L.ch); }
  double UX(int cellX) const { return cellX * L.cw / u; }  // left edge of a cell
  double UY(int cellY) const { return cellY * L.ch / u; }

  // ── raster primitives (all in units) ──
  template <class F>
  void Region(double x0, double y0, double x1, double y1, F f) {
    int ix0 = std::max(0, (int)std::floor(x0 * u / cv.pw)), ix1 = std::min(cv.W - 1, (int)std::ceil(x1 * u / cv.pw));
    int iy0 = std::max(0, (int)std::floor(y0 * u / cv.ph)), iy1 = std::min(cv.H - 1, (int)std::ceil(y1 * u / cv.ph));
    for (int y = iy0; y <= iy1; y++)
      for (int x = ix0; x <= ix1; x++) f(cv.px[(size_t)y * cv.W + x], (x + 0.5) * cv.pw / u, (y + 0.5) * cv.ph / u);
  }

  // Solid / painted axis-aligned box with sub-pixel AA edges.
  void Box(double x0, double y0, double x1, double y1, RGB c, float a = 1) {
    cv.Rect(x0 * u, y0 * u, x1 * u, y1 * u, c, a);
  }
  template <class P>
  void BoxPaint(double x0, double y0, double x1, double y1, P paint) {
    Region(x0, y0, x1, y1, [&](RGB& p, double ux, double uy) {
      if (ux < x0 || ux > x1 || uy < y0 || uy > y1) return;
      Paint k = paint(ux, uy);
      p = Mix(p, k.c, Clamp01(k.a));
    });
  }

  // Rounded rectangle sheared like lazer's panels (x shifts by -shear*(y - cy)). `outline` > 0 draws a
  // border band of that thickness (units) just inside the edge instead of a fill.
  template <class P>
  void Shape(double x0, double y0, double x1, double y1, double r, double shear, P paint, double outline = 0) {
    const double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2, hy = (y1 - y0) / 2;
    r = std::min(r, std::min(hx, hy));
    const double ext = std::fabs(shear) * hy + 1;
    const double soft = cv.soft / u;
    Region(x0 - ext, y0 - 1, x1 + ext, y1 + 1, [&](RGB& p, double ux, double uy) {
      const double sx = ux + shear * (uy - cy);
      const double qx = std::fabs(sx - cx) - (hx - r), qy = std::fabs(uy - cy) - (hy - r);
      const double sd = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) + std::min(std::max(qx, qy), 0.0) - r;
      float cov;
      if (outline > 0) cov = Clamp01((outline / 2 - std::fabs(sd + outline / 2)) / soft + 0.5);
      else cov = Clamp01(0.5 - sd / soft);
      if (cov <= 0.002f) return;
      Paint k = paint(ux, uy);
      p = Mix(p, k.c, cov * Clamp01(k.a));
    });
  }
  void ShapeSolid(double x0, double y0, double x1, double y1, double r, double shear, RGB c, float a = 1, double outline = 0) {
    Shape(x0, y0, x1, y1, r, shear, [&](double, double) { return Paint{c, a}; }, outline);
  }

  // Soft drop shadow / glow around a (sheared) rounded rect.
  void Shadow(double x0, double y0, double x1, double y1, double r, double shear, double blur, RGB c, float a) {
    const double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2, hy = (y1 - y0) / 2;
    r = std::min(r, std::min(hx, hy));
    const double ext = std::fabs(shear) * hy + blur * 2.5;
    Region(x0 - ext, y0 - blur * 2.5, x1 + ext, y1 + blur * 2.5, [&](RGB& p, double ux, double uy) {
      const double sx = ux + shear * (uy - cy);
      const double qx = std::fabs(sx - cx) - (hx - r), qy = std::fabs(uy - cy) - (hy - r);
      const double sd = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) + std::min(std::max(qx, qy), 0.0) - r;
      const float k = a * (float)std::exp(-std::max(sd, 0.0) / blur * 1.6);
      if (k > 0.003f) p = Mix(p, c, k);
    });
  }

  void Disc(double cx, double cy, double r, RGB c, float a = 1) { cv.Disc(cx * u, cy * u, r * u, c, a); }
  void Ring(double cx, double cy, double r, double th, RGB c, float a = 1) { cv.Ring(cx * u, cy * u, r * u, th * u, c, a); }
  // Radial gradient disc: paint(t) with t = 0 at centre .. 1 at the edge.
  template <class P>
  void Radial(double cx, double cy, double r, P paint) {
    Region(cx - r - 1, cy - r - 1, cx + r + 1, cy + r + 1, [&](RGB& p, double ux, double uy) {
      double d = std::hypot(ux - cx, uy - cy);
      float cov = Clamp01((r - d) * u / cv.soft + 0.5);
      if (cov <= 0.002f) return;
      Paint k = paint(Clamp01(d / r));
      p = Mix(p, k.c, cov * Clamp01(k.a));
    });
  }

  void Fill(RGB c) { cv.Clear(c); }
  void Backdrop(const Img& im, float dim, RGB fallbackA, RGB fallbackB) {
    if (im.ok() && im.W == cv.W && im.H == cv.H) {
      for (size_t i = 0; i < cv.px.size(); i++) cv.px[i] = im.px[i] * dim;
    } else {
      for (int y = 0; y < cv.H; y++) {
        RGB c = Mix(fallbackA, fallbackB, (float)y / std::max(1, cv.H - 1));
        for (int x = 0; x < cv.W; x++) cv.px[(size_t)y * cv.W + x] = c;
      }
    }
  }

  // Crossfade between two backdrops (either may be null = the gradient fallback); t = 0 shows `from`, 1 shows `to`.
  void BackdropMix(const Img* from, const Img* to, float t, float dim, RGB fallbackA, RGB fallbackB) {
    auto good = [&](const Img* i) { return i && i->ok() && i->W == cv.W && i->H == cv.H; };
    const bool hf = good(from), ht = good(to);
    if (t >= 1.f || (!hf && !ht)) { Backdrop(ht ? *to : Img{}, dim, fallbackA, fallbackB); return; }
    for (int y = 0; y < cv.H; y++) {
      const RGB fb = Mix(fallbackA, fallbackB, (float)y / std::max(1, cv.H - 1));
      for (int x = 0; x < cv.W; x++) {
        const size_t i = (size_t)y * cv.W + x;
        cv.px[i] = Mix(hf ? from->px[i] * dim : fb, ht ? to->px[i] * dim : fb, t);
      }
    }
  }

  // ── text (cell grid; drawn in End()) ──
  struct Txt {
    int cx, cy;
    std::vector<std::string> glyphs;
    int width;
    RGB fg;
    int flags;
  };
  std::vector<Txt> txt;
  static int TextCells(const std::string& s) { return ftxui::string_width(s); }

  // (ux, uy) = left (or right/centre per flags) anchor and vertical centre of the line, in units.
  // Returns the text's left edge in units so callers can chain.
  double Text(double ux, double uy, const std::string& s, RGB fg, int flags = 0, double maxU = 0) {
    Txt t;
    t.glyphs = ftxui::Utf8ToGlyphs(s);
    t.fg = fg;
    t.flags = flags;
    int w = 0;
    for (auto& g : t.glyphs) w += std::max(1, ftxui::string_width(g));
    int maxC = maxU > 0 ? (int)(maxU * u / L.cw) : 1 << 20;
    if (w > maxC) {  // truncate with an ellipsis
      int keep = std::max(0, maxC - 1), acc = 0;
      std::vector<std::string> g2;
      for (auto& g : t.glyphs) {
        int gw = std::max(1, ftxui::string_width(g));
        if (acc + gw > keep) break;
        g2.push_back(g);
        acc += gw;
      }
      if (maxC >= 1) g2.push_back("…"), acc += 1;
      t.glyphs = g2;
      w = acc;
    }
    t.width = w;
    int cx = CX(ux);
    if (flags & T_RIGHT) cx = CX(ux) - w;
    else if (flags & T_CENTER) cx = (int)std::floor(ux * u / L.cw - w / 2.0 + 0.5);
    t.cx = cx;
    t.cy = CY(uy);
    txt.push_back(std::move(t));
    return cx * L.cw / u;
  }
  // Text anchored on a cell grid position directly.
  void TextCell(int cx, int cy, const std::string& s, RGB fg, int flags = 0) {
    Txt t;
    t.glyphs = ftxui::Utf8ToGlyphs(s);
    int w = 0;
    for (auto& g : t.glyphs) w += std::max(1, ftxui::string_width(g));
    t.width = w; t.fg = fg; t.flags = flags;
    t.cx = (flags & T_CENTER) ? cx - w / 2 : (flags & T_RIGHT) ? cx - w : cx;
    t.cy = cy;
    txt.push_back(std::move(t));
  }

  // Remove already-queued text inside a rectangle (units) — for panels/modals drawn on top of it.
  void CutText(double ux0, double uy0, double ux1, double uy1) {
    const int cx0 = (int)std::floor(ux0 * u / L.cw), cx1 = (int)std::ceil(ux1 * u / L.cw);
    const int cy0 = (int)std::floor(uy0 * u / L.ch), cy1 = (int)std::ceil(uy1 * u / L.ch);
    for (auto& t : txt) {
      if (t.cy < cy0 || t.cy >= cy1) continue;
      int x = t.cx;
      for (auto& g : t.glyphs) {
        int gw = std::max(1, ftxui::string_width(g));
        if (x >= cx0 && x < cx1) g = "";
        x += gw;
      }
    }
  }
  // Dim text queued so far (behind a translucent overlay).
  void DimText(float k) {
    for (auto& t : txt) t.fg = t.fg * k;
  }

  // ── hit regions ──
  void AddHot(double x0, double y0, double x1, double y1, int id) { hot.push_back({x0, y0, x1, y1, id}); }
  // Shear-aware: a panel's region is wider at the top/bottom depending on its slant; we use its bounding box.
  int HitTest(double px, double py) const {
    const double ux = px / u, uy = py / u;
    for (size_t i = hot.size(); i-- > 0;)
      if (ux >= hot[i].x0 && ux <= hot[i].x1 && uy >= hot[i].y0 && uy <= hot[i].y1) return hot[i].id;
    return -1;
  }

  void End() {
    Quantize(cv, scr, avg);
    ApplyText();
  }
  // Used by screens that draw a custom raster (e.g. the playfield) and want text on top.
  void ApplyText() {
    const int cols = scr.dimx(), rows = scr.dimy();
    for (auto& t : txt) {
      if (t.cy < 0 || t.cy >= rows) continue;
      int x = t.cx;
      for (auto& g : t.glyphs) {
        int gw = std::max(1, ftxui::string_width(g));
        if (g.empty()) { x += 1; continue; }
        if (x >= 0 && x < cols) {
          Pixel& p = scr.PixelAt(x, t.cy);
          p.character = g;
          p.foreground_color = ToColor(t.fg);
          p.background_color = ToColor(avg[(size_t)t.cy * cols + x]);
          p.bold = t.flags & T_BOLD;
          p.dim = t.flags & T_DIM;
          p.italic = t.flags & T_ITALIC;
          p.underlined = t.flags & T_UNDER;
          if (gw == 2 && x + 1 < cols) {
            Pixel& q = scr.PixelAt(x + 1, t.cy);
            q.character = "";
            q.background_color = p.background_color;
          }
        }
        x += gw;
      }
    }
  }
};

inline int HitTestHot(const std::vector<Hot>& hot, double u, double px, double py) {
  const double ux = px / u, uy = py / u;
  for (size_t i = hot.size(); i-- > 0;)
    if (ux >= hot[i].x0 && ux <= hot[i].x1 && uy >= hot[i].y0 && uy <= hot[i].y1) return hot[i].id;
  return -1;
}
