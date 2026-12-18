#pragma once
#include <algorithm>
#include "beatmap.hpp"

// Window-pixel <-> osu!pixel mapping for the playfield.
struct Layout {
  int cols = 80, rows = 24;
  double cw = 10, ch = 20;  // cell size in window pixels
  int hudTop = 2, hudBottom = 2;
  bool pixelMouse = false;
  double scale = 1, ox = 0, oy = 0;  // osu -> window px: (ox + x*scale, oy + y*scale)

  void Compute() {
    const double availW = cols * cw, availH = std::max(1, rows - hudTop - hudBottom) * ch;
    scale = std::min(availW / (512 + 70), availH / (384 + 70));
    ox = (availW - 512 * scale) / 2;
    oy = hudTop * ch + (availH - 384 * scale) / 2;
  }
  Vec2 ToPhys(Vec2 o) const { return {ox + o.x * scale, oy + o.y * scale}; }
  Vec2 FromPhys(Vec2 p) const { return {(p.x - ox) / scale, (p.y - oy) / scale}; }
};

