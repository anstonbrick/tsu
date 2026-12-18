// play.hpp — gameplay rendering: dimmed beatmap background, playfield, and the Argon-style HUD
// (wireframe seven-segment counters, white health bar with glow, hit-error meter, key counters,
// song progress). Layout follows osu!lazer's ArgonSkin default component placement.
#pragma once
#include "app.hpp"
#include "online.hpp"
#include "video.hpp"
#include "sim.hpp"

struct PlayOpts {
  unsigned mods = 0;
  bool autoplay = false;
  bool replay = false;  // watching a recorded play
  double offsetMs = 0;
  const Img* bg = nullptr;
  VideoBg* video = nullptr;
  double pixAspect = 1;
  double mult = 1;
  double bgDim = 0.2;  // picture brightness (1 - the dim setting)
  bool showHitErr = true;
  mutable double flRadius = 0;  // Flashlight: smoothed radius
  bool skipAvail = false;       // "Space: skip" button (intro, or the outro once every object is done)
  bool skipIsOutro = false;
  float retryProgress = 0;      // quick retry: 0..1 while the key is held
  const std::vector<online::LiveRow>* live = nullptr;  // multiplayer scoreboard (null in solo play)
};

// ── seven-segment "wireframe" counters drawn directly on the sub-pixel raster ──
inline void SevenSeg(Raster& cv, int sx, int sy, int dw, int dh, int digit, RGB c, float lit, float unlit, bool forceUnlit = false) {
  static const int masks[10] = {0b0111111, 0b0000110, 0b1011011, 0b1001111, 0b1100110, 0b1101101, 0b1111101, 0b0000111, 0b1111111, 0b1101111};
  const int mid = (dh - 1) / 2;
  auto put = [&](int x, int y, float a) {
    if (x < 0 || y < 0 || x >= cv.W || y >= cv.H) return;
    RGB& p = cv.px[(size_t)y * cv.W + x];
    p = Mix(p, c, a);
  };
  auto hseg = [&](int y, float a) { for (int x = 1; x < dw - 1; x++) put(sx + x, sy + y, a); };
  auto vseg = [&](int x, int y0, int y1, float a) { for (int y = y0; y <= y1; y++) put(sx + x, sy + y, a); };
  const int m = (digit >= 0 && digit <= 9) ? masks[digit] : 0;
  for (int pass = 0; pass < 2; pass++) {
    for (int s = 0; s < 7; s++) {
      const bool on = (m >> s) & 1;
      if ((pass == 1) != (on && !forceUnlit)) continue;
      const float a = pass == 1 ? lit : unlit;
      switch (s) {
        case 0: hseg(0, a); break;                          // a
        case 1: vseg(dw - 1, 1, mid - 1, a); break;         // b
        case 2: vseg(dw - 1, mid + 1, dh - 2, a); break;    // c
        case 3: hseg(dh - 1, a); break;                     // d
        case 4: vseg(0, mid + 1, dh - 2, a); break;         // e
        case 5: vseg(0, 1, mid - 1, a); break;              // f
        case 6: hseg(mid, a); break;                        // g
      }
    }
  }
}
// Draws digits / '.' / ',' ; returns the x (sub-pixels) after the last glyph. Leading zeros are "unlit".
inline int DrawNumber(Raster& cv, int sx, int sy, int dw, int dh, const std::string& s, RGB c, bool dimLeadingZeros = true) {
  bool seen = !dimLeadingZeros;
  for (size_t i = 0; i < s.size(); i++) {
    char ch = s[i];
    if (ch >= '0' && ch <= '9') {
      const bool last = i + 1 == s.size();
      if (ch != '0' || last) seen = true;
      SevenSeg(cv, sx, sy, dw, dh, ch - '0', c, 1.f, 0.14f, !seen);
      sx += dw + 1;
    } else if (ch == '.') {
      for (int x = 0; x < 2; x++) { if (sx + x < cv.W && sy + dh - 1 < cv.H) cv.px[(size_t)(sy + dh - 1) * cv.W + sx + x] = Mix(cv.px[(size_t)(sy + dh - 1) * cv.W + sx + x], c, 1.f); }
      sx += 3;
    } else {
      sx += dw + 1;
    }
  }
  return sx;
}
inline int NumberWidth(const std::string& s, int dw) {
  int w = 0;
  for (char ch : s) w += ch == '.' ? 3 : dw + 1;
  return w;
}

inline RGB ComboRGB(const Beatmap& bm, int idx) {
  auto& c = bm.colors[idx % bm.colors.size()];
  return {(float)c[0], (float)c[1], (float)c[2]};
}

// Renders one gameplay frame into `f` (call f.End() afterwards).
inline void DrawPlay(Frame& f, const Sim& sim, double t, const PlayOpts& po, const std::vector<Vec2>* trail = nullptr) {
  Raster& cv = f.cv;
  const Layout& L = f.L;
  const Beatmap& bm = sim.map();
  const auto& O = sim.objs();
  const double R = bm.radius * L.scale;
  const RGB white{255, 255, 255};
  const bool hd = po.mods & M_HD;
  if (po.bg) f.Backdrop(*po.bg, (float)po.bgDim, {9, 10, 16}, {9, 10, 16});
  else f.Fill({9, 10, 16});
  if (po.video) po.video->Blend(cv, t, (float)po.bgDim, po.pixAspect);
  // break period (lazer: breaks of 650 ms or more get an overlay with the remaining time and your stats)
  const std::pair<double, double>* brk = nullptr;
  for (auto& b : bm.breaks)
    if (b.second - b.first >= 650 && t >= b.first && t <= b.second - 500) brk = &b;
  if (brk) cv.Rect(0, 0, cv.W * cv.pw, cv.H * cv.ph, {0, 0, 0}, 0.30f);

  auto cellOf = [&](Vec2 ph, int& cx, int& cy) { cx = (int)std::floor(ph.x / L.cw); cy = (int)std::floor(ph.y / L.ch); };
  size_t lo = sim.FirstAlive(), hi = lo;
  while (lo > 0 && sim.state(lo - 1).done && t - std::max(sim.state(lo - 1).resultTime, O[lo - 1].endTime) < 400) lo--;
  while (hi < O.size() && O[hi].time - bm.preempt <= t) hi++;

  auto hdFade = [&](const HitObject& o) -> float {
    if (!hd) return 1.f;
    return Clamp01(1.0 - (t - (o.time - bm.preempt * 0.55)) / (bm.preempt * 0.3));
  };
  auto discObj = [&](Vec2 pos, double sc, float a, RGB col, bool flash) {
    Vec2 P = L.ToPhys(pos);
    double r = R * sc;
    cv.Disc(P.x, P.y, r, flash ? white : white * 0.94f, a);
    cv.Disc(P.x, P.y, r * 0.87, flash ? Mix(col, white, 0.65f) : col * 0.5f + RGB{16, 16, 24}, a);
    if (!flash) {
      cv.Disc(P.x, P.y, r * 0.62, col * 0.7f + RGB{22, 22, 30}, a * 0.55f);
      cv.Disc(P.x, P.y, r * 0.3, col * 0.9f + RGB{30, 30, 36}, a * 0.35f);
    }
  };
  auto approach = [&](const HitObject& o, float a, RGB col) {
    if (t >= o.time || hd) return;
    double p = Clamp01((t - (o.time - bm.preempt)) / bm.preempt);
    Vec2 P = L.ToPhys(o.pos);
    cv.Ring(P.x, P.y, R * (1 + 3 * (1 - p)), std::max(R * 0.06, 6.0), Mix(col, white, 0.6f), a * 0.9f);
  };
  auto number = [&](const HitObject& o, float a) {
    if (a < 0.5f) return;
    int cx, cy;
    cellOf(L.ToPhys(o.pos), cx, cy);
    f.TextCell(cx, cy, std::to_string(o.comboNumber), white, T_BOLD | T_CENTER);
  };

  for (size_t k = hi; k-- > lo;) {
    const HitObject& o = O[k];
    const ObjState& s = sim.state(k);
    const double appear = o.time - bm.preempt;
    if (t < appear) continue;
    const float fade = Clamp01((t - appear) / bm.fadeIn) * hdFade(o);
    const RGB col = ComboRGB(bm, o.comboColor);

    if (o.kind == HitObject::Circle) {
      if (!s.done) {
        discObj(o.pos, 1, fade, col, false);
        approach(o, fade, col);
        number(o, fade);
      } else {
        double u = (t - s.resultTime) / (s.result > 0 ? 240.0 : 160.0);
        if (u > 1) continue;
        if (s.result > 0) discObj(o.pos, 1 + 0.35 * u, Clamp01(1 - u), col, true);
        else discObj(o.pos, 1, Clamp01(1 - u) * 0.7f, Mix(col, {255, 40, 40}, 0.6f), false);
      }
    } else if (o.kind == HitObject::Slider) {
      float a = fade;
      if (hd && t >= o.time) a = Clamp01(1.0 - (t - o.time) / std::max(200.0, o.duration)) * 0.9f;
      if (s.done) {
        double u = (t - o.endTime) / 220.0;
        if (u > 1) continue;
        a = std::min(a, Clamp01(1 - u));
      }
      cv.CovBegin();
      for (auto& p : o.drawPts) { Vec2 P = L.ToPhys(p); cv.CovDisc(P.x, P.y, R); }
      cv.CovApply(white * 0.85f, a * 0.95f);
      for (auto& p : o.drawPts) { Vec2 P = L.ToPhys(p); cv.CovDisc(P.x, P.y, R * 0.86); }
      cv.CovApply(col * 0.30f + RGB{10, 10, 16}, a);
      if (o.slides > 1 && !s.done) {
        const double spanDur = o.duration / o.slides;
        int span = t < o.time ? 0 : std::min(o.slides - 1, (int)((t - o.time) / spanDur));
        auto marker = [&](Vec2 p) { Vec2 P = L.ToPhys(p); cv.Ring(P.x, P.y, R * 0.45, 8, white, a); };
        if (span < o.slides - 1 && span % 2 == 0) marker(o.path->pts.back());
        if (span < o.slides - 1 && span % 2 == 1) marker(o.path->pts.front());
        if (span < o.slides - 2 && span % 2 == 0) marker(o.path->pts.front());
        if (span < o.slides - 2 && span % 2 == 1) marker(o.path->pts.back());
      }
      if (!s.headResolved) {
        discObj(o.pos, 1, a, col, false);
        approach(o, a, col);
        number(o, a);
      } else if (s.headHit && t - s.headTime < 240) {
        double u = (t - s.headTime) / 240.0;
        discObj(o.pos, 1 + 0.35 * u, Clamp01(1 - u), col, true);
      }
      if (!s.done && t >= o.time && t <= o.endTime) {
        Vec2 B = L.ToPhys(o.BallPos(t));
        cv.Ring(B.x, B.y, R * (s.tracking ? 2.3 : 1.5), 6, s.tracking ? white : RGB{255, 80, 80}, s.tracking ? 0.65f : 0.45f);
        cv.Disc(B.x, B.y, R * 0.9, Mix(col, white, 0.35f), 1);
      }
    } else {  // spinner
      if (s.done || t > o.endTime) continue;
      Vec2 C = L.ToPhys({256, 192});
      const double rr = 120 * L.scale;
      float a = Clamp01((t - (o.time - 300)) / 300.0);
      if (t < o.time - 300) continue;
      double req = sim.SpinnerRequired(o), prog = std::min(1.0, s.rot / req);
      cv.Ring(C.x, C.y, rr, 9, white, a * 0.55f);
      cv.Disc(C.x, C.y, rr * prog, RGB{255, 120, 200}, a * 0.4f);
      if (t < o.time) cv.Ring(C.x, C.y, rr * (1 + 2 * (o.time - t) / 300.0), 7, white, a * 0.5f);
      int cx, cy;
      cellOf(C, cx, cy);
      f.TextCell(cx, cy - 2, "SPIN!", {255, 220, 240}, T_BOLD | T_CENTER);
      char b[24];
      snprintf(b, sizeof b, "%d%%", (int)(prog * 100));
      f.TextCell(cx, cy + 1, b, {255, 220, 240}, T_BOLD | T_CENTER);
    }
  }

  // Flashlight: everything outside a soft circle around the cursor goes dark; the circle shrinks as the combo grows
  if (po.mods & M_FL) {
    const int combo = sim.stats().combo;
    const double target = (combo >= 200 ? 0.625 : combo >= 100 ? 0.8125 : 1.0) * 180.0 * L.scale;
    if (po.flRadius <= 0) po.flRadius = target;
    po.flRadius += (target - po.flRadius) * 0.12;
    const Vec2 C = L.ToPhys(sim.cursor());
    const double r0 = po.flRadius, band = r0 * 0.28;
    for (int y = 0; y < cv.H; y++) {
      const double dy = (y + 0.5) * cv.ph - C.y;
      for (int x = 0; x < cv.W; x++) {
        const double dx = (x + 0.5) * cv.pw - C.x, d = std::sqrt(dx * dx + dy * dy);
        if (d <= r0 - band) continue;
        const float k = (float)Clamp01((d - (r0 - band)) / (2 * band)) * 0.94f;
        RGB& p = cv.px[(size_t)y * cv.W + x];
        p = Mix(p, RGB{0, 0, 0}, k);
      }
    }
  }

  // cursor (trail + ring + dot)
  {
    if (trail)
      for (size_t i = 0; i < trail->size(); i++) {
        Vec2 P = L.ToPhys((*trail)[i]);
        float k = (float)(i + 1) / (trail->size() + 1);
        cv.Disc(P.x, P.y, 6 + 5 * k, {255, 140, 200}, 0.10f * k);
      }
    Vec2 C = L.ToPhys(sim.cursor());
    const bool down = sim.mask() != 0;
    cv.Disc(C.x, C.y, down ? 34 : 26, {255, 120, 190}, down ? 0.22f : 0.10f);
    cv.Ring(C.x, C.y, down ? 20 : 15, 4, down ? RGB{255, 140, 200} : RGB{235, 235, 245}, 1);
    cv.Disc(C.x, C.y, 6, white, 1);
  }

  // ───────── HUD (raster part) ─────────
  const Stats& S = sim.stats();
  const int cols = L.cols, rows = L.rows;
  const double cw = L.cw, ch = L.ch;
  // health bar (top-left): white fill, cyan glow at the tip, red when low
  {
    const double x0 = 1.5 * cw, x1 = x0 + std::min(0.22 * cols, 44.0) * cw, y0 = 1 * ch + ch * 0.22, y1 = 1 * ch + ch * 0.78;
    cv.Rect(x0 - 3, y0 - 3, x1 + 3, y1 + 3, {0, 0, 0}, 0.45f);
    cv.Rect(x0, y0, x1, y1, {255, 255, 255}, 0.10f);
    const double hp = Clamp01(S.hp);
    const double fx = x0 + (x1 - x0) * hp;
    const bool low = hp < 0.25;
    for (double x = x0; x < fx; x += cv.pw * 0.5) {
      float k = (float)((x - x0) / std::max(1.0, x1 - x0));
      RGB c = low ? Mix({255, 90, 90}, {255, 190, 190}, k) : Mix({200, 215, 230}, {255, 255, 255}, k);
      cv.Rect(x, y0, std::min(fx, x + cv.pw * 0.5), y1, c, 1);
    }
    cv.Disc(fx, (y0 + y1) / 2, ch * 0.9, low ? RGB{255, 80, 80} : RGB{126, 215, 253}, 0.22f);
  }
  // score (top-left, under health)
  {
    char b[32];
    snprintf(b, sizeof b, "%08ld", (long)(S.score * po.mult));
    DrawNumber(cv, 3 * 2, 4 * 3 + 1, 6, 9, b, white);
  }
  // accuracy (top-right)
  {
    char b[16];
    snprintf(b, sizeof b, "%.2f", S.Accuracy() * 100);
    const int dw = 5, dh = 9, wsub = NumberWidth(b, dw);
    const int sx = (cols - 4) * 2 - wsub, sy = 2 * 3 + 1;
    DrawNumber(cv, sx, sy, dw, dh, b, white, false);
  }
  // combo (bottom-left)
  {
    char b[16];
    snprintf(b, sizeof b, "%d", S.combo);
    DrawNumber(cv, 3 * 2, (rows - 9) * 3 + 1, 6, 9, b, white, false);
  }
  // song progress (bottom row)
  {
    const double total = std::max(1.0, bm.LengthMs());
    const double y = (rows - 1) * ch + ch * 0.55;
    cv.Rect(6 * cw, y, (cols - 6) * cw, y + 3, {255, 255, 255}, 0.14f);
    cv.Rect(6 * cw, y, 6 * cw + (cols - 12) * cw * Clamp01(t / total), y + 3, {255, 255, 255}, 0.9f);
  }
  // hit-error meter (bottom centre)
  if (po.showHitErr) {
    const double range = bm.w50 + 12;
    const double half = std::min(0.17 * cols, 34.0) * cw, cx = cols * cw / 2, cyp = (rows - 4.5) * ch, hh = ch * 0.45;
    auto X = [&](double ms) { return cx + std::max(-range, std::min(range, ms)) / range * half; };
    cv.Rect(X(-bm.w50), cyp - hh * 0.5, X(bm.w50), cyp + hh * 0.5, JudgeColour(50), 0.20f);
    cv.Rect(X(-bm.w100), cyp - hh * 0.5, X(bm.w100), cyp + hh * 0.5, JudgeColour(100), 0.28f);
    cv.Rect(X(-bm.w300), cyp - hh * 0.5, X(bm.w300), cyp + hh * 0.5, JudgeColour(300), 0.40f);
    const auto& errs = sim.hitErrors();
    const int n = (int)errs.size(), shown = std::min(n, 24);
    double avgE = 0;
    for (int i = 0; i < shown; i++) {
      const double e = errs[n - 1 - i];
      const double ae = std::fabs(e);
      RGB c = JudgeColour(ae <= bm.w300 ? 300 : ae <= bm.w100 ? 100 : 50);
      const float a = 1.0f - (float)i / (shown + 6);
      cv.Rect(X(e) - 1.5, cyp - hh, X(e) + 1.5, cyp + hh, c, a);
      avgE += e / shown;
    }
    cv.Rect(cx - 1.5, cyp - hh * 1.25, cx + 1.5, cyp + hh * 1.25, white, 0.9f);
    if (shown) f.TextCell((int)std::floor(X(avgE) / cw), (int)std::floor((cyp - hh * 1.8) / ch), "▼", white, T_CENTER | T_BOLD);
  }
  // key counters (bottom-right)
  {
    const char* names[4] = {"K1", "K2", "M1", "M2"};
    const int bits[4] = {0, 1, 2, 3};
    const int bw = 6;
    for (int i = 0; i < 4; i++) {
      const int cx0 = cols - 2 - (4 - i) * (bw + 1) + 1, row0 = rows - 6;
      const bool down = sim.mask() & (1 << bits[i]);
      cv.Rect(cx0 * cw, row0 * ch + 2, (cx0 + bw) * cw, (row0 + 3) * ch - 2, down ? RGB{255, 255, 255} : RGB{255, 255, 255}, down ? 0.85f : 0.10f);
      f.TextCell(cx0 + bw / 2, row0, names[i], down ? RGB{20, 20, 30} : RGB{200, 205, 220}, T_CENTER | T_BOLD);
      f.TextCell(cx0 + bw / 2, row0 + 1, std::to_string(sim.keyCount(bits[i])), down ? RGB{20, 20, 30} : RGB{255, 255, 255}, T_CENTER | T_BOLD);
    }
  }

  // ───────── HUD (text part) ─────────
  f.TextCell(3, 3, "SCORE", {170, 180, 200}, T_BOLD);
  f.TextCell(cols - 4 - 1, 1, "ACCURACY", {170, 180, 200}, T_BOLD | T_RIGHT);
  {
    char b[16];
    snprintf(b, sizeof b, "%.2f", S.Accuracy() * 100);
    const int dw = 5, wsub = NumberWidth(b, dw);
    f.TextCell((cols - 4) + 0, 4, "%", white, T_BOLD);
    (void)wsub;
  }
  f.TextCell(3, rows - 10, "COMBO", {170, 180, 200}, T_BOLD);
  f.TextCell(3 + (int)((NumberWidth(std::to_string(S.combo), 6) + 3) / 2), rows - 7, "x", white, T_BOLD);
  f.TextCell(1, rows - 1, Mmss(t), {200, 205, 220}, T_BOLD);
  f.TextCell(cols - 2, rows - 1, "-" + Mmss(std::max(0.0, bm.LengthMs() - t)), {200, 205, 220}, T_BOLD | T_RIGHT);
  {
    std::string m = ModString(po.mods | (po.autoplay ? M_AUTO : 0));
    if (!m.empty()) f.TextCell(cols - 2, 6, m, col::Yellow, T_BOLD | T_RIGHT);
  }
  if (po.autoplay) f.TextCell(cols / 2, 1, "AUTOPLAY", {255, 140, 200}, T_BOLD | T_CENTER);
  if (po.replay) f.TextCell(cols / 2, 1, "REPLAY", {255, 140, 200}, T_BOLD | T_CENTER);

  // hit popups on the field
  for (auto& p : sim.popups()) {
    double age = t - p.time;
    if (age < 0 || age > 450) continue;
    int cx, cy;
    cellOf(L.ToPhys(p.pos), cx, cy);
    float k = Clamp01(1.2 - age / 450.0);
    RGB c = JudgeColour(p.kind) * (0.45f + 0.55f * k);
    f.TextCell(cx, cy - 1, p.kind == 0 ? "x" : std::to_string(p.kind), c, T_BOLD | T_CENTER);
  }

  if (brk) {
    const int mid = rows / 2 - 4, ccx = cols / 2;
    const double left = std::max(0.0, brk->second - 500 - t), span = std::max(1.0, brk->second - 500 - brk->first);
    const double bx0 = (ccx - 14) * cw, bx1 = (ccx + 14) * cw, by = (mid + 3) * ch + ch * 0.5;
    cv.Rect(bx0 - 8, mid * ch - 6, bx1 + 8, (mid + 9) * ch + 6, {0, 0, 0}, 0.45f);
    cv.Rect(bx0, by, bx1, by + 4, {255, 255, 255}, 0.18f);
    cv.Rect(bx0, by, bx0 + (bx1 - bx0) * Clamp01(left / span), by + 4, {255, 255, 255}, 0.9f);
    f.TextCell(ccx, mid, "BREAK", col::Yellow, T_BOLD | T_CENTER);
    char b[48];
    snprintf(b, sizeof b, "%.0f s", std::ceil(left / 1000.0));
    f.TextCell(ccx, mid + 1, b, white, T_BOLD | T_CENTER);
    snprintf(b, sizeof b, "Accuracy  %.2f%%", sim.stats().Accuracy() * 100);
    f.TextCell(ccx, mid + 5, b, {200, 205, 220}, T_CENTER);
    snprintf(b, sizeof b, "Rank  %s", sim.stats().Rank(sim.anyMiss()));
    f.TextCell(ccx, mid + 6, b, {200, 205, 220}, T_CENTER);
    snprintf(b, sizeof b, "Max combo  %dx", sim.stats().maxCombo);
    f.TextCell(ccx, mid + 7, b, {200, 205, 220}, T_CENTER);
  }
  if (po.skipAvail) {
    const int w = 22, cx0 = cols - 2 - w, row0 = rows - 11;
    cv.Rect(cx0 * cw, row0 * ch + 2, (cx0 + w) * cw, (row0 + 2) * ch - 2, {255, 255, 255}, 0.16f);
    cv.Rect(cx0 * cw, row0 * ch + 2, cx0 * cw + 4, (row0 + 2) * ch - 2, col::Pink, 1);
    f.TextCell(cx0 + w / 2, row0, po.skipIsOutro ? "Space  continue" : "Space  skip intro", white, T_BOLD | T_CENTER);
    f.AddHot(cx0 * cw / f.u, row0 * ch / f.u, (cx0 + w) * cw / f.u, (row0 + 2) * ch / f.u, 20);
  }
  if (po.retryProgress > 0) {
    const int ccx = cols / 2, row0 = rows / 2;
    cv.Rect((ccx - 10) * cw, row0 * ch + ch * 0.3, (ccx + 10) * cw, row0 * ch + ch * 0.8, {0, 0, 0}, 0.5f);
    cv.Rect((ccx - 10) * cw, row0 * ch + ch * 0.3, (ccx - 10 + 20 * po.retryProgress) * cw, row0 * ch + ch * 0.8, col::Yellow, 0.95f);
    f.TextCell(ccx, row0 - 1, "hold to retry", col::Yellow, T_BOLD | T_CENTER);
  }

  // multiplayer scoreboard, right edge under the accuracy readout
  if (po.live && !po.live->empty()) {
    const int n = (int)std::min<size_t>(po.live->size(), 8), row0 = 9, w = 30;
    f.Box(f.wu - (w + 2) * f.CellW(), f.UY(row0) - 4, f.wu - 6, f.UY(row0 + n) + 4, col::Black, 0.38f);
    for (int i = 0; i < n; i++) {
      const online::LiveRow& r = (*po.live)[i];
      char sc[24];
      snprintf(sc, sizeof sc, "%ld", r.score);
      const RGB c = r.me ? col::Yellow : (r.fin ? RGB{150, 160, 180} : white);
      std::string nm = r.name;
      while (ftxui::string_width(nm) > 14) { nm.pop_back(); while (!nm.empty() && ((unsigned char)nm.back() & 0xC0) == 0x80) nm.pop_back(); }
      f.TextCell(cols - 1 - w, row0 + i, std::to_string(i + 1) + " " + nm, c, r.me ? T_BOLD : 0);
      f.TextCell(cols - 3, row0 + i, sc, c, T_BOLD | T_RIGHT);
    }
  }
}

// Pause / retry menu (lazer's PauseOverlay: dim, yellow title, Continue / Retry / Quit).
inline void DrawPause(App& app, Frame& f, int sel, int hover, const std::string& info, bool failed = false) {
  f.Box(0, 0, f.wu, f.hu, failed ? RGB{40, 0, 0} : col::Black, failed ? 0.72f : 0.62f);
  f.DimText(0.45f);
  const double cx = f.wu / 2;
  f.CutText(cx - 260, f.UY(13), cx + 260, f.UY(39));
  f.Text(cx, f.UY(14) + 6, failed ? "failed" : "paused", failed ? Hex(0xff4444) : col::Yellow, T_BOLD | T_CENTER);
  f.Text(cx, f.UY(16), info, app.pal.Light3(), T_CENTER);
  const char* labels[3] = {"Continue", "Retry", "Quit"};
  const RGB cols3[3] = {Hex(0x66b30a), Hex(0xe6a800), Hex(0xcc2244)};
  const double bw = 330, bh = f.UY(5) - f.UY(0) - 6;
  int slot = 0;
  for (int i = failed ? 1 : 0; i < 3; i++, slot++) {
    const double y0 = f.UY(19 + slot * 6);
    DrawBigButton(f, cx - bw / 2, y0, cx + bw / 2, y0 + bh, cols3[i], labels[i], sel == i || hover == 10 + i);
    f.AddHot(cx - bw / 2, y0, cx + bw / 2, y0 + bh, 10 + i);
  }
  f.Text(cx, f.UY(19 + 18) + 4, failed ? "↑↓ choose · Enter confirm · Esc back" : "↑↓ choose · Enter confirm · Esc continue", app.pal.Light4(), T_CENTER);
}
