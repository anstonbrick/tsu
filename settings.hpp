// settings.hpp — the settings screen (after lazer's SettingsOverlay): audio, gameplay and graphics options.
// Keyboard: Up/Down pick a row, Left/Right change it, Enter/Space toggles. Mouse: click a slider track or toggle.
// Every change is applied and saved straight away, so the menu music follows the volume sliders live.
#pragma once
#include "app.hpp"

namespace settings {

struct Row {
  enum Kind { Header, Slider, Toggle, Choice } kind;
  const char* label;
  const char* hint;
  // Slider / Choice: value in [lo, hi]; Toggle: 0/1
  std::function<double()> get;
  std::function<void(double)> put;
  double lo = 0, hi = 1, step = 0.05;
  std::function<std::string(double)> fmt;
};

inline std::vector<Row> Rows(App& app) {
  auto pct = [](double v) { return std::to_string((int)std::lround(v * 100)) + "%"; };
  auto onoff = [](double v) { return std::string(v != 0 ? "on" : "off"); };
  Settings& s = app.set;
  std::vector<Row> r;
  r.push_back({Row::Header, "Audio", "", nullptr, nullptr});
  r.push_back({Row::Slider, "Master volume", "Ctrl+Up / Ctrl+Down anywhere", [&] { return s.master; }, [&](double v) { s.master = (float)v; }, 0, 1, 0.05, pct});
  r.push_back({Row::Slider, "Music volume", "", [&] { return s.music; }, [&](double v) { s.music = (float)v; }, 0, 1, 0.05, pct});
  r.push_back({Row::Slider, "Effect volume", "hit sounds", [&] { return s.effects; }, [&](double v) { s.effects = (float)v; }, 0, 1, 0.05, pct});
  r.push_back({Row::Slider, "Audio offset", "negative = circles appear later; fix late hit sounds", [&] { return app.offsetMs; }, [&](double v) { app.offsetMs = v; }, -200, 200, 5,
               [](double v) { char b[24]; snprintf(b, sizeof b, "%+d ms", (int)std::lround(v)); return std::string(b); }});
  r.push_back({Row::Toggle, "Menu music", "play the selected song in the menus", [&] { return s.menuMusic ? 1.0 : 0.0; }, [&](double v) { s.menuMusic = v != 0; }, 0, 1, 1, onoff});
  r.push_back({Row::Header, "Gameplay", "", nullptr, nullptr});
  r.push_back({Row::Slider, "Background dim", "how dark the picture is while playing", [&] { return s.dim; }, [&](double v) { s.dim = (float)v; }, 0, 1, 0.05, pct});
  r.push_back({Row::Toggle, "Video backgrounds", "needs ffmpeg; costs some CPU", [&] { return s.video ? 1.0 : 0.0; }, [&](double v) { s.video = v != 0; }, 0, 1, 1, onoff});
  r.push_back({Row::Toggle, "Hit error meter", "", [&] { return s.hitError ? 1.0 : 0.0; }, [&](double v) { s.hitError = v != 0; }, 0, 1, 1, onoff});
  r.push_back({Row::Toggle, "Cursor trail", "", [&] { return s.trail ? 1.0 : 0.0; }, [&](double v) { s.trail = v != 0; }, 0, 1, 1, onoff});
  r.push_back({Row::Header, "Graphics", "", nullptr, nullptr});
  r.push_back({Row::Choice, "Frame rate", "lower it if your terminal can't keep up", [&] { return (double)s.fps; }, [&](double v) { s.fps = (int)std::lround(v); app.fps = s.fps; }, 30, 120, 30,
               [](double v) { return std::to_string((int)std::lround(v)) + " fps"; }});
  return r;
}

enum { ID_BACK = 1, ID_ROW = 100 };

}  // namespace settings

// Runs until Esc / Back. Returns true if the user asked to quit the whole program (Ctrl+C).
inline bool SettingsScreen(App& app, const Beatmap* bgMap = nullptr) {
  using namespace settings;
  std::vector<Row> rows = Rows(app);
  int sel = 1;
  double t = 0, lastU = 1;
  std::vector<Hot> lastHot;
  int hover = -1;
  bool dragging = false;
  app.input.SetFast(nullptr);
  app.input.Clear();
  app.pres.Invalidate();
  app.lastFrame = 0;
  BgFade bgf;
  const Beatmap* cur = bgMap;
  int first = 0;

  auto change = [&](int i, int dir) {  // dir: -1 / +1 (slider step, toggle flip, choice cycle)
    Row& r = rows[i];
    double v = r.get();
    if (r.kind == Row::Toggle) v = v != 0 ? 0 : 1;
    else if (r.kind == Row::Choice) {
      static const double opts[] = {30, 60, 90, 120};
      int k = 0;
      for (int q = 0; q < 4; q++) if (std::fabs(opts[q] - v) < 1) k = q;
      v = opts[(k + 4 + dir) % 4];
    } else v = std::max(r.lo, std::min(r.hi, std::round((v + dir * r.step) / r.step) * r.step));
    r.put(v);
    app.ApplyAudio();
    app.SetMenuMusic(app.set.menuMusic);
    app.SaveConf();
  };
  auto setFromX = [&](int i, double ux, double x0, double x1) {
    Row& r = rows[i];
    const double k = std::max(0.0, std::min(1.0, (ux - x0) / (x1 - x0)));
    r.put(std::max(r.lo, std::min(r.hi, std::round((r.lo + k * (r.hi - r.lo)) / r.step) * r.step)));
    app.ApplyAudio();
    app.SaveConf();
  };
  const int n = (int)rows.size();
  auto moveSel = [&](int d) {
    do sel = (sel + d + n) % n; while (rows[sel].kind == Row::Header);
  };
  double sliderX0 = 0, sliderX1 = 1;  // set by the draw code

  while (true) {
    const double fs = NowS();
    const double dt = app.Tick();
    t += dt;
    app.CheckResize();
    InEvent e;
    while (app.Pop(e)) {
      if (e.kind == InEvent::MOUSE) {
        app.MousePx(e, app.mx, app.my);
        const int id = HitTestHot(lastHot, lastU, app.mx, app.my);
        if (e.wheel && e.down) {
          if (id >= ID_ROW && id < ID_ROW + n) { sel = id - ID_ROW; change(sel, (e.btn & 1) ? -1 : 1); }
        } else if (!e.motion && !e.wheel && e.btn == 0) {
          if (e.down) {
            if (id == ID_BACK) return false;
            if (id >= ID_ROW && id < ID_ROW + n) {
              sel = id - ID_ROW;
              Row& r = rows[sel];
              const double ux = app.mx / lastU;
              if (r.kind == Row::Slider && ux >= sliderX0 - 8) { dragging = true; setFromX(sel, ux, sliderX0, sliderX1); }
              else if (r.kind != Row::Slider) change(sel, 1);
            }
          } else dragging = false;
        } else if (e.motion && dragging && rows[sel].kind == Row::Slider) {
          setFromX(sel, app.mx / lastU, sliderX0, sliderX1);
        }
        continue;
      }
      if (e.ev == 3) continue;
      const int k = e.key;
      if ((e.mods & 4) && (k == 'c' || k == 'C')) return true;
      if (k == K_ESC || k == K_F3 || k == K_BACKSPACE) return false;
      else if (k == K_UP) moveSel(-1);
      else if (k == K_DOWN || k == K_TAB) moveSel(1);
      else if (k == K_LEFT) change(sel, -1);
      else if (k == K_RIGHT) change(sel, 1);
      else if (k == K_ENTER || k == K_SPACE) { if (rows[sel].kind != Row::Slider) change(sel, 1); }
    }

    Frame f(app.cv, *app.scr, app.avg, app.L);
    app.PaintBackdrop(f, bgf, cur, dt, 0.35f, {18, 22, 30}, {10, 12, 18});
    f.Box(0, 0, f.wu, f.hu, col::Black, 0.45f);
    const Palette& pal = app.pal;
    const double pw = std::min(820.0, f.wu - 80), px0 = (f.wu - pw) / 2, px1 = px0 + pw;
    const int footRow = (int)std::floor((f.hu - 50) / f.CellH());
    const double py0 = f.UY(4), py1 = f.UY(footRow) - 6;
    f.Shadow(px0, py0, px1, py1, 12, 0, 14, col::Black, 0.55f);
    f.ShapeSolid(px0, py0, px1, py1, 12, 0, pal.Background5(), 0.97f);
    f.Text(px0 + 36, py0 + 30, "Settings", col::White, T_BOLD);
    f.Text(px0 + 36, py0 + 50, "changes apply and save immediately", pal.Light4(), 0);

    // viewport of rows (scroll so the selection stays visible)
    const double rowH = 2 * f.CellH() + 2, top = py0 + 74, bottom = py1 - 14;
    const int visible = std::max(3, (int)((bottom - top) / rowH));
    if (sel < first + 1) first = std::max(0, sel - 1);
    if (sel >= first + visible) first = sel - visible + 1;
    if (first > 0 && rows[first].kind != Row::Header && first <= 1) first = 0;
    sliderX0 = px0 + pw * 0.46;
    sliderX1 = px1 - 120;
    for (int i = first, vi = 0; i < n && vi < visible; i++, vi++) {
      const Row& r = rows[i];
      const double y0 = top + vi * rowH, y1 = y0 + rowH - 4, yc = (y0 + y1) / 2;
      if (r.kind == Row::Header) {
        f.Text(px0 + 36, yc + 4, r.label, pal.Highlight1(), T_BOLD);
        f.Box(px0 + 36 + (Frame::TextCells(r.label) + 2) * f.CellW(), yc + 6, px1 - 36, yc + 7.5, pal.Background2(), 0.9f);
        continue;
      }
      const bool on = sel == i, hv = hover == ID_ROW + i;
      if (on || hv) f.ShapeSolid(px0 + 20, y0, px1 - 20, y1, 8, 0, Mix(pal.Background4(), pal.Background2(), on ? 0.6f : 0.25f), 0.97f);
      if (on) f.ShapeSolid(px0 + 20, y0, px1 - 20, y1, 8, 0, pal.Highlight1(), 0.9f, 1.5);
      const bool hasHint = on && r.hint[0];
      f.Text(px0 + 36, hasHint ? y0 + f.CellH() * 0.5 : yc, r.label, col::White, T_BOLD, sliderX0 - px0 - 50);
      if (hasHint) f.Text(px0 + 36, y0 + f.CellH() * 1.5, r.hint, pal.Light4(), T_DIM, sliderX0 - px0 - 60);
      const double v = r.get();
      const std::string vs = r.fmt ? r.fmt(v) : "";
      if (r.kind == Row::Slider) {
        const double k = (v - r.lo) / (r.hi - r.lo), bh = 8;
        f.ShapeSolid(sliderX0, yc - bh / 2, sliderX1, yc + bh / 2, bh / 2, 0, pal.Background6(), 1);
        f.ShapeSolid(sliderX0, yc - bh / 2, std::max(sliderX0 + bh, sliderX0 + (sliderX1 - sliderX0) * k), yc + bh / 2, bh / 2, 0, pal.Highlight1(), 1);
        f.Disc(sliderX0 + (sliderX1 - sliderX0) * k, yc, 9, col::White, 1);
        f.Text(px1 - 36, yc, vs, col::White, T_BOLD | T_RIGHT);
      } else if (r.kind == Row::Toggle) {
        const bool b = v != 0;
        const double tw = 44, th = 16, tx = sliderX1 - tw + 40;
        f.ShapeSolid(tx, yc - th / 2, tx + tw, yc + th / 2, th / 2, 0, b ? pal.Highlight1() : pal.Background6(), 1);
        f.Disc(b ? tx + tw - th / 2 : tx + th / 2, yc, th / 2 - 3, col::White, 1);
        f.Text(px1 - 36, yc, vs, b ? col::White : pal.Light4(), T_BOLD | T_RIGHT);
      } else {
        f.Text(px1 - 36, yc, "◂ " + vs + " ▸", col::White, T_BOLD | T_RIGHT);
      }
      f.AddHot(px0 + 20, y0, px1 - 20, y1, ID_ROW + i);
    }
    if (first > 0) f.Text(px1 - 40, top - 6, "▲", pal.Light4(), T_RIGHT);
    if (first + visible < n) f.Text(px1 - 40, bottom + 4, "▼", pal.Light4(), T_RIGHT);

    DrawFooter(app, f, {}, ID_BACK, hover, "↑↓ select · ←→ change · Esc back");
    DrawToolbar(app, f, std::string());
    f.End();
    lastHot = f.hot;
    lastU = f.u;
    const int h = app.mx >= 0 ? HitTestHot(f.hot, f.u, app.mx, app.my) : -1;
    hover = h < 0 ? -1 : h;
    app.Present();
    app.Sleep(fs);
  }
}
