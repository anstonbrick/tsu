// results.hpp — classic results screen (lazer's live ScorePanel layout: expanded score panel with
// the animated accuracy circle, rank, total score and statistics) plus the statistics panel
// (hit-event histogram, unstable rate). Shown on the dimmed beatmap background.
#pragma once
#include "lb.hpp"
#include "play.hpp"
#include "replay.hpp"

enum class Outcome { Finished, Quit, Retry };
struct RunResult {
  Outcome out = Outcome::Quit;
  Stats stats;
  bool anyMiss = false;
  int total = 0;
  std::vector<float> errs;
  unsigned mods = 0;
  bool autoplay = false;
  bool replay = false;               // this was a replay playback: nothing is saved
  std::vector<ReplayEvt> rec;        // the recorded input log of a human play
  float offsetMs = 0;                // audio offset in force during the play
  double w300 = 0, w100 = 0, w50 = 0;
  long score = 0;  // after mod multiplier
};

// 5x7 bitmap letters for the rank badge.
inline const char* RankGlyph(char c) {
  switch (c) {
    case 'S': return " ####"
                     "#    "
                     "#    "
                     " ### "
                     "    #"
                     "    #"
                     "#### ";
    case 'A': return " ### "
                     "#   #"
                     "#   #"
                     "#####"
                     "#   #"
                     "#   #"
                     "#   #";
    case 'B': return "#### "
                     "#   #"
                     "#   #"
                     "#### "
                     "#   #"
                     "#   #"
                     "#### ";
    case 'C': return " ####"
                     "#    "
                     "#    "
                     "#    "
                     "#    "
                     "#    "
                     " ####";
    default: return "#### "
                    "#   #"
                    "#   #"
                    "#   #"
                    "#   #"
                    "#   #"
                    "#### ";
  }
}

struct UR {
  double ur = 0, mean = 0, meanAbs = 0;
};
inline UR ComputeUR(const std::vector<float>& e) {
  UR r;
  if (e.empty()) return r;
  double s = 0, sa = 0;
  for (float v : e) { s += v; sa += std::fabs(v); }
  r.mean = s / e.size();
  r.meanAbs = sa / e.size();
  double var = 0;
  for (float v : e) var += (v - r.mean) * (v - r.mean);
  r.ur = std::sqrt(var / e.size()) * 10;
  return r;
}

namespace resdraw {
enum { ID_BACK = 1, ID_RETRY, ID_STATS, ID_PANEL, ID_REPLAY };

// Lazer's AccuracyCircle grade segments (classic colours); thresholds as fractions of the ring.
inline void Circle(Frame& f, double cx, double cy, double R, double th, double prog, const std::string& rank, double letterAlpha) {
  struct Seg { double a0, a1; RGB c; };
  const double gap = 2.0 / 360;
  const Seg segs[] = {{0, 0.70, RankClassic("D")}, {0.70, 0.80, RankClassic("C")}, {0.80, 0.90, RankClassic("B")},
                      {0.90, 0.95, RankClassic("A")}, {0.95, 0.99, RankClassic("S")}, {0.99, 1.0, RankClassic("SS")}};
  f.Disc(cx, cy, R + th, col::Black, 0.35f);
  f.Region(cx - R - th - 2, cy - R - th - 2, cx + R + th + 2, cy + R + th + 2, [&](RGB& p, double ux, double uy) {
    const double dx = ux - cx, dy = uy - cy, d = std::hypot(dx, dy);
    const float cov = Clamp01((th / 2 - std::fabs(d - R)) * f.u / f.cv.soft + 0.5);
    if (cov <= 0.002f) return;
    double a = std::atan2(dx, -dy) / (2 * M_PI);
    if (a < 0) a += 1;
    for (const Seg& s : segs)
      if (a >= s.a0 + gap / 2 && a < s.a1 - gap / 2) {
        const float k = a <= prog ? 1.0f : 0.22f;
        p = Mix(p, s.c, cov * k);
        return;
      }
  });
  // inner dark disc + rank letter
  f.Disc(cx, cy, R - th / 2 - 4, col::Black, 0.45f);
  if (letterAlpha > 0.01) {
    const RGB c = RankClassic(rank);
    const int n = (int)rank.size();
    const double dot = R * 0.17;
    const double tw = n * 5 * dot + (n - 1) * dot, x0 = cx - tw / 2, y0 = cy - 3.5 * dot;
    for (int g = 0; g < n; g++) {
      const char* gl = RankGlyph(rank[g]);
      for (int r = 0; r < 7; r++)
        for (int q = 0; q < 5; q++)
          if (gl[r * 5 + q] == '#') f.Box(x0 + g * 6 * dot + q * dot, y0 + r * dot, x0 + g * 6 * dot + (q + 1) * dot, y0 + (r + 1) * dot, c, letterAlpha);
    }
  }
}
}  // namespace resdraw

inline void DrawResults(App& app, Frame& f, const Beatmap& bm, const RunResult& r, bool statsOpen, Smooth& panelX, double t, double dt, int hover, int localRank,
                        const Img& bg, bool hasReplay = false) {
  using namespace resdraw;
  const Palette& pal = app.pal;
  const Stats& S = r.stats;
  const std::string rank = S.Rank(r.anyMiss);
  f.Backdrop(bg, 0.32f, {20, 22, 30}, {10, 12, 18});
  f.Box(0, 0, f.wu, f.hu, col::Black, 0.18f);
  const int footRow = (int)std::floor((f.hu - 50) / f.CellH());
  const int rowsAvail = footRow - 1;
  const int pr = std::min(46, rowsAvail - 1);          // panel rows
  const int top = std::max(0, (rowsAvail - pr) / 2);   // first row
  const double pw = std::min(360.0, f.wu * 0.45);
  const double cxTarget = statsOpen ? std::max(pw / 2 + 36, f.wu * 0.22) : f.wu / 2;
  const double cx = panelX.To(cxTarget, dt, 9);
  const double x0 = cx - pw / 2, x1 = cx + pw / 2;
  const double y0 = f.UY(top), y1 = f.UY(top + pr);
  auto row = [&](double rr) { return f.UY(0) + (top + rr) * f.CellH() + f.CellH() / 2; };

  f.Shadow(x0, y0, x1, y1, 16, 0, 14, col::Black, 0.6f);
  f.Shape(x0, y0, x1, y1, 16, 0, [&](double, double y) {
    float k = (float)((y - y0) / (y1 - y0));
    return Paint{Mix(Hex(0x555555), Hex(0x333333), k), 0.97f};
  });
  // top layer
  const double ty1 = f.UY(top + 3);
  f.Shape(x0, y0, x1, ty1, 16, 0, [&](double, double y) { return Paint{Mix(Hex(0x444444), Hex(0x333333), (float)((y - y0) / (ty1 - y0))), 1}; });
  f.Box(x0, ty1 - 1, x1, ty1, col::Black, 0.35f);
  f.Disc(x0 + 30, (y0 + ty1) / 2, 11, col::Pink, 1);
  f.Ring(x0 + 30, (y0 + ty1) / 2, 5.5, 2, col::White, 1);
  f.Text(x0 + 52, row(0.5) - 6, r.autoplay ? "Autoplay" : "guest", col::White, T_BOLD);
  {
    std::lock_guard<std::mutex> l(lb::Last().mu);
    if (!r.autoplay && !lb::Last().text.empty()) f.Text(x0 + 52, row(2.5) - 6, lb::Last().text, pal.Light3(), 0);
  }
  f.Text(x0 + 52, row(1.5) - 6, (r.autoplay || r.replay) ? (r.replay ? "replay - score not saved" : "score not saved") : (localRank > 0 ? "local rank #" + std::to_string(localRank) : "local rank —"), pal.Light3(), 0);
  if (r.mods) f.Text(x1 - 20, row(1.0) - 6, ModString(r.mods), col::Yellow, T_BOLD | T_RIGHT);

  // title / artist
  f.Text(cx, row(4), bm.title, col::White, T_BOLD | T_CENTER, pw - 30);
  f.Text(cx, row(5), bm.artist, Hex(0xdddddd), T_CENTER, pw - 30);

  // accuracy circle (animated)
  const double anim = Clamp01(t / 2.4);
  const double ease = 1 - std::pow(1 - anim, 3);
  const double acc = S.Accuracy();
  const double circleCy = row(14.2), R = std::min(pw * 0.30, f.CellH() * 6.2);
  Circle(f, cx, circleCy, R, R * 0.16, std::min(acc, 1.0 - 1e-4) * ease + (acc >= 0.9999 ? ease * 1e-3 : 0), rank, Clamp01((t - 1.3) / 0.5));

  // total score (wireframe digits, count-up)
  {
    const long shown = (long)(r.score * ease);
    char b[24];
    snprintf(b, sizeof b, "%08ld", shown);
    const int dw = 6, dh = 9, wsub = NumberWidth(b, dw);
    const int sx = (int)(cx * f.u / f.cv.pw) - wsub / 2, sy = (int)(f.UY(top + 25) * f.u / f.cv.ph);
    DrawNumber(f.cv, sx, sy, dw, dh, b, col::White, true);
    f.Text(cx, row(24.2), "TOTAL SCORE", Hex(0xaaaaaa), T_BOLD | T_CENTER);
  }

  // difficulty + mapper
  f.Text(cx, row(29.5), bm.version, col::White, T_BOLD | T_CENTER, pw - 30);
  f.Text(cx, row(30.5), "mapped by " + bm.creator, Hex(0xbbbbbb), T_CENTER, pw - 30);

  // accuracy / combo
  {
    char b[32];
    snprintf(b, sizeof b, "%.2f%%", acc * 100);
    f.Text(x0 + pw * 0.25, row(33), "Accuracy", Hex(0xaaaaaa), T_CENTER);
    f.Text(x0 + pw * 0.25, row(34), b, col::White, T_BOLD | T_CENTER);
    snprintf(b, sizeof b, "%dx", S.maxCombo);
    f.Text(x0 + pw * 0.75, row(33), "Max Combo", Hex(0xaaaaaa), T_CENTER);
    f.Text(x0 + pw * 0.75, row(34), b, col::White, T_BOLD | T_CENTER);
  }
  // judgements
  {
    struct J { const char* name; int n; RGB c; };
    const J js[4] = {{"Great", S.n300, JudgeColour(300)}, {"Ok", S.n100, JudgeColour(100)}, {"Meh", S.n50, JudgeColour(50)}, {"Miss", S.nMiss, JudgeColour(0)}};
    const double cw4 = (pw - 40) / 4;
    for (int i = 0; i < 4; i++) {
      const double jx = x0 + 20 + cw4 * (i + 0.5);
      f.ShapeSolid(jx - cw4 / 2 + 4, row(37) - f.CellH() * 0.5 - 2, jx + cw4 / 2 - 4, row(38) + f.CellH() * 0.5 + 2, 8, 0, col::Black, 0.28f);
      f.Text(jx, row(37), js[i].name, js[i].c, T_BOLD | T_CENTER);
      f.Text(jx, row(38), std::to_string(js[i].n), col::White, T_BOLD | T_CENTER);
    }
  }
  // unstable rate
  {
    UR u = ComputeUR(r.errs);
    char b[64];
    snprintf(b, sizeof b, "Unstable rate %.1f   Avg error %+.1f ms", u.ur, u.mean);
    f.Text(cx, row(41), r.errs.empty() ? "no hit data" : b, Hex(0xbbbbbb), T_CENTER, pw - 20);
  }
  {
    time_t tt = time(nullptr);
    struct tm tmv;
    localtime_r(&tt, &tmv);
    char b[64];
    strftime(b, sizeof b, "Played on %d %b %Y, %H:%M", &tmv);
    f.Text(cx, row(pr - 2), b, Hex(0x888888), T_CENTER | T_DIM);
  }
  f.AddHot(x0, y0, x1, y1, ID_PANEL);

  // statistics panel
  if (statsOpen || cx < f.wu / 2 - 4) {
    const double sx0 = std::max(x1 + 30, f.wu * 0.5 - 0), sx1 = f.wu - 40;
    const double a = Clamp01((f.wu / 2 - cx) / std::max(1.0, f.wu / 2 - cxTarget));
    if (statsOpen && sx1 - sx0 > 200 && a > 0.3) {
      f.Shadow(sx0, y0, sx1, y1, 16, 0, 12, col::Black, 0.5f);
      f.Shape(sx0, y0, sx1, y1, 16, 0, [&](double, double) { return Paint{Hex(0x2a2a2e), 0.95f}; });
      f.Text(sx0 + 30, row(1.2), "Statistics", col::White, T_BOLD);
      f.Text(sx0 + 30, row(2.2), "Hit timing distribution", Hex(0xaaaaaa), 0);
      // histogram
      const double hx0 = sx0 + 30, hx1 = sx1 - 30, hy0 = row(5), hy1 = row(17);
      const int bins = 41;
      const double range = r.w50 + 14;
      std::vector<int> cnt(bins, 0);
      int mx = 1;
      for (float e : r.errs) {
        int bi = (int)std::floor((e + range) / (2 * range) * bins);
        bi = std::max(0, std::min(bins - 1, bi));
        mx = std::max(mx, ++cnt[bi]);
      }
      f.ShapeSolid(hx0 - 10, hy0 - 12, hx1 + 10, hy1 + 24, 10, 0, col::Black, 0.25f);
      auto X = [&](double ms) { return hx0 + (ms + range) / (2 * range) * (hx1 - hx0); };
      f.Box(X(-r.w50), hy0, X(r.w50), hy1, JudgeColour(50), 0.08f);
      f.Box(X(-r.w100), hy0, X(r.w100), hy1, JudgeColour(100), 0.10f);
      f.Box(X(-r.w300), hy0, X(r.w300), hy1, JudgeColour(300), 0.14f);
      const double bwid = (hx1 - hx0) / bins;
      for (int i = 0; i < bins; i++) {
        const double ms = -range + (i + 0.5) * 2 * range / bins;
        const double ae = std::fabs(ms);
        RGB c = JudgeColour(ae <= r.w300 ? 300 : ae <= r.w100 ? 100 : 50);
        const double h = (hy1 - hy0) * cnt[i] / mx * ease;
        if (cnt[i]) f.Box(hx0 + i * bwid + 1, hy1 - h, hx0 + (i + 1) * bwid - 1, hy1, c, 0.95f);
      }
      f.Box(X(0) - 0.8, hy0, X(0) + 0.8, hy1, col::White, 0.6f);
      f.Text(hx0, hy1 + 14, "early", Hex(0x999999), 0);
      f.Text(hx1, hy1 + 14, "late", Hex(0x999999), T_RIGHT);
      char b[96];
      snprintf(b, sizeof b, "%+d ms", (int)-range);
      f.Text(X(0), hy1 + 14, "0", Hex(0x999999), T_CENTER);
      UR u = ComputeUR(r.errs);
      const double gx = sx0 + 30;
      struct KV { const char* k; std::string v; };
      char v1[32], v2[32], v3[32], v4[32];
      snprintf(v1, sizeof v1, "%.2f", u.ur);
      snprintf(v2, sizeof v2, "%+.2f ms", u.mean);
      snprintf(v3, sizeof v3, "%.2f ms", u.meanAbs);
      snprintf(v4, sizeof v4, "%zu", r.errs.size());
      const KV kvs[] = {{"Unstable rate", v1}, {"Average error", v2}, {"Mean absolute error", v3}, {"Hits timed", v4}};
      for (int i = 0; i < 4; i++) {
        f.Text(gx, row(21 + i * 1.6), kvs[i].k, Hex(0xaaaaaa), 0);
        f.Text(sx1 - 30, row(21 + i * 1.6), kvs[i].v, col::White, T_BOLD | T_RIGHT);
      }
      // judgement bars
      const int total = std::max(1, S.Judged());
      struct B { const char* n; int c; RGB col; };
      const B bs[4] = {{"Great", S.n300, JudgeColour(300)}, {"Ok", S.n100, JudgeColour(100)}, {"Meh", S.n50, JudgeColour(50)}, {"Miss", S.nMiss, JudgeColour(0)}};
      for (int i = 0; i < 4; i++) {
        const double ry = row(29 + i * 2);
        f.Text(gx, ry, bs[i].n, bs[i].col, T_BOLD);
        const double bx0 = gx + 8 * f.CellW(), bx1 = sx1 - 90;
        f.ShapeSolid(bx0, ry - 5, bx1, ry + 5, 5, 0, col::Black, 0.35f);
        if (bs[i].c) f.ShapeSolid(bx0, ry - 5, bx0 + std::max(10.0, (bx1 - bx0) * bs[i].c / total * ease), ry + 5, 5, 0, bs[i].col, 1);
        f.Text(sx1 - 30, ry, std::to_string(bs[i].c), col::White, T_BOLD | T_RIGHT);
      }
    }
  }

  // footer
  std::vector<FooterBtn> btns = {{"↻", "Retry", Hex(0xffd966), ID_RETRY}, {"▤", "Statistics", Hex(0x66ccff), ID_STATS, statsOpen}};
  if (hasReplay) btns.push_back({"▶", "Watch replay", Hex(0xb2ff66), ID_REPLAY});
  DrawFooter(app, f, btns, ID_BACK, hover);
}

// 0 = back to song select, 1 = retry, 2 = watch the replay of this play.
enum { RES_BACK = 0, RES_RETRY = 1, RES_REPLAY = 2 };
inline int ResultsScreen(App& app, const Beatmap& bm, const RunResult& r, int localRank, bool hasReplay = false) {
  bool statsOpen = false;
  Smooth panelX;
  double t = 0, lastU = 1;
  std::vector<Hot> lastHot;
  int hover = -1;
  app.input.SetFast(nullptr);
  app.input.Clear();
  app.pres.Invalidate();
  app.lastFrame = 0;
  while (true) {
    const double fs = NowS();
    const double dt = app.Tick();
    t += dt;
    app.CheckResize();
    InEvent e;
    while (app.Pop(e)) {
      if (e.kind == InEvent::MOUSE) {
        app.MousePx(e, app.mx, app.my);
        if (!e.motion && !e.wheel && e.down && e.btn == 0) {
          const double ux = app.mx / lastU, uy = app.my / lastU;
          int id = -1;
          for (size_t i = lastHot.size(); i-- > 0;)
            if (ux >= lastHot[i].x0 && ux <= lastHot[i].x1 && uy >= lastHot[i].y0 && uy <= lastHot[i].y1) { id = lastHot[i].id; break; }
          if (id == resdraw::ID_BACK) return RES_BACK;
          if (id == resdraw::ID_RETRY) return RES_RETRY;
          if (id == resdraw::ID_REPLAY && hasReplay) return RES_REPLAY;
          if (id == resdraw::ID_STATS || id == resdraw::ID_PANEL) statsOpen = !statsOpen;
        }
        continue;
      }
      if (e.ev == 3) continue;
      if ((e.mods & 4) && e.key == 'c') return RES_BACK;
      if (e.key == 'r' || e.key == 'R') return RES_RETRY;
      if ((e.key == 'w' || e.key == 'W') && hasReplay) return RES_REPLAY;
      if (e.key == K_TAB || e.key == K_SPACE || e.key == 'd' || e.key == 'D') statsOpen = !statsOpen;
      else if (e.key == K_ENTER || e.key == K_ESC || e.key == 'q') { if (statsOpen && e.key == K_ESC) statsOpen = false; else return RES_BACK; }
    }
    Frame f(app.cv, *app.scr, app.avg, app.L);
    DrawResults(app, f, bm, r, statsOpen, panelX, t, dt, hover, localRank, app.Backdrop(bm), hasReplay);
    f.End();
    lastHot = f.hot;
    lastU = f.u;
    int h = app.mx >= 0 ? HitTestHot(f.hot, f.u, app.mx, app.my) : -1;
    hover = h;
    app.Present();
    app.Sleep(fs);
  }
}
