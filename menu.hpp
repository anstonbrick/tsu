// menu.hpp — main menu after lazer's ButtonSystem / MainMenu: the cookie in the centre, click it
// to slide it left and reveal the Play / Edit / Browse / Exit strip, Play -> Solo opens song select.
#pragma once
#include "multi.hpp"
#include "settings.hpp"

enum class MenuResult { Play, Exit };

namespace menu {
enum { ID_LOGO = 1, ID_PLAY, ID_EDIT, ID_BROWSE, ID_EXIT, ID_SOLO, ID_MULTI, ID_LIST, ID_BACKBTN, ID_PREV, ID_PAUSE, ID_NEXT };
enum class St { Initial, Top, Play };

}  // namespace menu

inline MenuResult MainMenu(App& app) {
  using namespace menu;
  St st = St::Initial;
  Smooth logoX, open;
  double t = 0, lastU = 1;
  BgFade bgf;
  std::vector<Hot> lastHot;
  int hover = -1;
  std::string toast;
  double toastT = 0;
  int tip = rand() % 6;
  // ── music player: the menu plays the previews of your maps; ◀◀ / ▶▶ / pause or the arrow keys steer it ──
  int musicIdx = app.maps.empty() ? 0 : std::min<int>(std::max(0, g_selMem.mapIdx), (int)app.maps.size() - 1);
  std::vector<int> hist;
  bool paused = false;
  double trackT = 0;
  auto setTrack = [&](int mi) { musicIdx = mi; g_selMem.mapIdx = mi; trackT = 0; paused = false; };
  auto nextTrack = [&]() {
    if (app.sets.size() < 2) return;
    const int curSet = app.maps[musicIdx].set;
    int s;
    do s = rand() % (int)app.sets.size(); while (s == curSet);
    hist.push_back(musicIdx);
    if (hist.size() > 50) hist.erase(hist.begin());
    setTrack(app.sets[s].maps.front());
  };
  auto prevTrack = [&]() {
    if (hist.empty()) { trackT = 0; if (!paused) { app.preview.Stop(); } return; }  // nothing earlier: start this one over
    const int mi = hist.back();
    hist.pop_back();
    setTrack(mi);
  };
  auto togglePause = [&]() { paused = !paused; if (paused) app.preview.Stop(); else trackT = 0; };
  // 4 = multiplayer lobby
  auto multi = [&]() -> int {
    MultiOut mo = MultiScreen(app);
    app.input.SetFast(nullptr);
    app.input.Clear();
    app.pres.Invalidate();
    app.lastFrame = 0;
    return mo == MultiOut::Quit ? 2 : 0;
  };
  // 5 = settings
  auto openSettings = [&]() -> int {
    const Beatmap* cur = app.maps.empty() ? nullptr : &app.maps[std::min<int>(g_selMem.mapIdx, (int)app.maps.size() - 1)].bm;
    const bool quit = SettingsScreen(app, cur);
    app.input.SetFast(nullptr);
    app.input.Clear();
    app.pres.Invalidate();
    app.lastFrame = 0;
    return quit ? 2 : 0;
  };
  // 3 = the user asked for the beatmap browser
  auto browse = [&]() -> int {
    BrowseResult br = BrowseScreen(app);
    app.input.SetFast(nullptr);
    app.input.Clear();
    app.pres.Invalidate();
    app.lastFrame = 0;
    if (br.out == BrowseOut::Quit) return 2;
    if (br.out == BrowseOut::OpenInSelect) return 1;
    return 0;
  };
  static const char* tips[] = {
      "Tip: type to search in song select — artist, title, mapper, tags or difficulty name.",
      "Tip: F1 opens mod select. Easy, Hard Rock, Hidden and Autoplay are available.",
      "Tip: Z and X are your keys. With a kitty terminal, key releases are tracked for sliders.",
      "Tip: Options (the gear, or O) has volume, background dim and the audio offset. Ctrl+Up/Down changes the volume anywhere.",
      "Tip: your pointer position is read in real window pixels — no cell snapping.",
      "Tip: Left / Right skip to the previous / next song while you are in the menu, Space pauses the music.",
  };
  app.input.SetFast(nullptr);
  app.input.Clear();
  app.pres.Invalidate();
  app.lastFrame = 0;
  auto toastMsg = [&](const std::string& s) { toast = s; toastT = 2.4; };
  while (true) {
    const double fs0 = NowS();
    const double dt = app.Tick();
    t += dt;
    toastT -= dt;
    app.CheckResize();
    auto activate = [&](int id) -> int {  // 1 = Play, 2 = Exit
      switch (id) {
        case ID_LOGO:
          if (st == St::Initial) st = St::Top;
          else if (st == St::Top) st = St::Play;
          break;
        case ID_PLAY: st = St::Play; break;
        case ID_EDIT: toastMsg("The beatmap editor isn't available in the terminal (yet)."); break;
        case ID_BROWSE: return 3;
        case ID_EXIT: return 2;
        case ID_SOLO: return 1;
        case ID_MULTI: return 4;
        case ID_GEAR: return 5;
        case ID_PREV: prevTrack(); break;
        case ID_NEXT: nextTrack(); break;
        case ID_PAUSE: togglePause(); break;
        case ID_BACKBTN: st = st == St::Play ? St::Top : St::Initial; break;
        default: break;
      }
      return 0;
    };
    InEvent e;
    while (app.Pop(e)) {
      if (e.kind == InEvent::MOUSE) {
        app.MousePx(e, app.mx, app.my);
        if (!e.motion && !e.wheel && e.down && e.btn == 0) {
          int id = HitTestHot(lastHot, lastU, app.mx, app.my);
          int r = id > 0 ? activate(id) : 0;
          if (r == 3) r = browse();
          if (r == 4) r = multi();
          if (r == 5) r = openSettings();
          if (r == 1) return MenuResult::Play;
          if (r == 2) return MenuResult::Exit;
        }
        continue;
      }
      if (e.ev == 3) continue;
      const int k = e.key;
      if ((e.mods & 4) && k == 'c') return MenuResult::Exit;
      int r = 0;
      if (k == K_RIGHT && !app.maps.empty()) { nextTrack(); continue; }
      if (k == K_LEFT && !app.maps.empty()) { prevTrack(); continue; }
      if (k == K_SPACE && st != St::Initial && !app.maps.empty()) { togglePause(); continue; }
      if (st == St::Initial) {
        if (k == K_ENTER || k == K_SPACE || k == 'p' || k == 'P') st = St::Top;
        else if (k == K_ESC || k == 'q') return MenuResult::Exit;
      } else if (st == St::Top) {
        if (k == K_ENTER || k == 'p' || k == 'P') st = St::Play;
        else if (k == 'e' || k == 'E') r = activate(ID_EDIT);
        else if (k == 'b' || k == 'B') r = activate(ID_BROWSE);
        else if (k == 'o' || k == 'O' || k == K_F3) r = 5;
        else if (k == 'q' || k == 'Q') return MenuResult::Exit;
        else if (k == K_ESC) st = St::Initial;
      } else if (st == St::Play) {
        if (k == K_ENTER || k == 's' || k == 'S' || k == 'p' || k == 'P') return MenuResult::Play;
        else if (k == 'm' || k == 'M') r = 4;
        else if (k == K_ESC) st = St::Top;
      }
      if (r == 3) r = browse();
      if (r == 4) r = multi();
      if (r == 5) r = openSettings();
      if (r == 1) return MenuResult::Play;
      if (r == 2) return MenuResult::Exit;
    }

    const bool wide = st != St::Initial;
    Frame f(app.cv, *app.scr, app.avg, app.L);
    const Beatmap* cur = nullptr;
    if (!app.maps.empty()) cur = &app.maps[std::min<int>(musicIdx, (int)app.maps.size() - 1)].bm;
    if (!paused && app.preview.Enabled()) {
      trackT += dt;
      if (trackT > 38) nextTrack();  // a preview clip is ~40 s: move on to the next song
    }
    app.PaintBackdrop(f, bgf, cur, dt, 0.42f, {20, 24, 34}, {10, 12, 18});
    f.BoxPaint(0, 0, f.wu, f.hu, [&](double, double y) { return Paint{col::Black, (float)(0.1 + 0.25 * y / f.hu)}; });

    const double cx = logoX.To(wide ? f.wu * 0.30 : f.wu / 2, dt, 8), cy = f.hu / 2;
    const double o = open.To(wide ? 1 : 0, dt, 10);
    const double lr = std::min(150.0, f.hu * 0.2);
    if (cur && !paused) app.preview.Request(*cur);
    const double beat = cur && !paused ? BeatPulse(*cur, app.preview.SongMs(), t) : 0;

    // button strip
    if (o > 0.02) {
      const double sy0 = cy - 52, sy1 = cy + 52;
      f.BoxPaint(0, sy0, f.wu, sy1, [&](double x, double) {
        float k = (float)Clamp01((x - cx) / (f.wu * 0.4));
        return Paint{col::Black, (float)(0.55 * o) * (0.25f + 0.75f * (1 - k))};
      });
      struct B { int id; const char* icon; const char* label; RGB c; bool en; };
      std::vector<B> bs;
      if (st == St::Play) bs = {{ID_SOLO, "◉", "Solo", Hex(0x6644cc), true}, {ID_MULTI, "◎", "Multi", Hex(0x5e3fba), true}, {ID_EDIT + 100, "≡", "Playlists", Hex(0x5e3fba), false}, {ID_EDIT + 101, "★", "Daily Challenge", Hex(0x5e3fba), false}};
      else bs = {{ID_PLAY, "▶", "Play", Hex(0x6644cc), true}, {ID_EDIT, "✎", "Edit", Hex(0xeeaa00), true}, {ID_BROWSE, "≡", "Browse", Hex(0xa5cc00), true}, {ID_EXIT, "✕", "Exit", Hex(0xee3399), true}};
      const double bw = std::min(190.0, (f.wu - cx - lr - 90) / 4.0), bh = 92;
      double bx = cx + lr * 0.98 + (1 - o) * 80;
      for (auto& b : bs) {
        const bool sel = hover == b.id && b.en;
        const double y0 = cy - bh / 2, y1 = cy + bh / 2;
        f.Shadow(bx, y0, bx + bw, y1, 8, kShear, 10, b.c, (float)(0.25 * o));
        f.Shape(bx, y0, bx + bw, y1, 8, kShear, [&](double, double y) {
          float k = (float)((y - y0) / (y1 - y0));
          RGB base = b.en ? b.c : RGB{64, 68, 80};
          return Paint{Mix(base * (sel ? 1.15f : 0.85f), base * (sel ? 0.9f : 0.62f), k), (float)o};
        });
        if (sel) f.Shape(bx, y0, bx + bw, y1, 8, kShear, [&](double, double) { return Paint{col::White, 0.85f}; }, 2);
        f.Text(bx + bw / 2, cy - 14, b.icon, col::White, T_BOLD | T_CENTER);
        f.Text(bx + bw / 2, cy + 16, b.label, b.en ? col::White : RGB{150, 154, 166}, T_BOLD | T_CENTER, bw - 12);
        f.AddHot(bx - 6, y0, bx + bw + 6, y1, b.id);
        bx += bw + 3;
      }
    }

    DrawLogo(f, cx, cy, lr, beat, hover == ID_LOGO);
    f.AddHot(cx - lr, cy - lr, cx + lr, cy + lr, ID_LOGO);
    if (st == St::Initial) {
      f.Text(cx, cy + lr + 34, "click the logo or press Enter", col::White, T_CENTER | T_DIM);
    }

    // now playing ticker with the player buttons
    if (cur) {
      const double y = f.UY(3) + 26, cw = f.CellW();
      const std::string s = cur->artist + " - " + cur->title;
      const double w = (Frame::TextCells(s) + 24) * cw;
      f.Shape(-20, y - 15, w, y + 15, 8, kShear, [&](double, double) { return Paint{col::Black, 0.5f}; });
      f.Text(24, y, paused ? "♪ " : "♫ ", app.pal.Highlight1(), T_BOLD);
      f.Text(24 + 2 * cw, y, s, paused ? app.pal.Light3() : col::White, T_BOLD);
      double bx = 24 + (2 + Frame::TextCells(s) + 2) * cw;
      auto pb = [&](const char* g, int id) {
        const bool hv = hover == id;
        f.Text(bx, y, g, hv ? col::White : app.pal.Light2(), T_BOLD);
        f.AddHot(bx - cw, y - 15, bx + (Frame::TextCells(g) + 1) * cw, y + 15, id);
        bx += (Frame::TextCells(g) + 2.5) * cw;
      };
      pb("◀◀", ID_PREV);
      pb(paused ? "▶" : "▮▮", ID_PAUSE);
      pb("▶▶", ID_NEXT);
    }

    // footer tip + back button
    {
      const double y0 = f.hu - 50;
      f.BoxPaint(0, y0, f.wu, f.hu, [&](double, double y) { return Paint{col::Black, (float)(0.35 + 0.3 * (y - y0) / 50)}; });
      f.Text(f.wu / 2, y0 + 27, tips[tip], app.pal.Light2(), T_CENTER | T_DIM, f.wu - 340);
      if (st != St::Initial) {
        RGB a = Hex(0xde31ae);
        const bool h = hover == ID_BACKBTN;
        f.Shape(-30, y0 + 8, 112, f.hu - 4, 9, kShear, [&](double, double) { return Paint{Mix(a, Hex(0xff86dd), h ? 0.5f : 0.1f), 1}; });
        f.Text(36, y0 + 27, "◀ Back", col::White, T_BOLD);
        f.AddHot(-30, y0, 122, f.hu, ID_BACKBTN);
      }
    }
    DrawToolbar(app, f, "guest", true);
    if (toastT > 0) {
      const double w = (Frame::TextCells(toast) + 8) * f.CellW(), x = f.wu / 2 - w / 2, y = f.hu - 120;
      f.Shadow(x, y - 20, x + w, y + 20, 10, 0, 8, col::Black, 0.5f);
      f.ShapeSolid(x, y - 20, x + w, y + 20, 10, 0, app.pal.Background4(), 0.98f);
      f.ShapeSolid(x, y - 20, x + w, y + 20, 10, 0, app.pal.Highlight1(), 0.9f, 1.4);
      f.Text(f.wu / 2, y, toast, col::White, T_BOLD | T_CENTER);
    }
    f.End();
    lastHot = f.hot;
    lastU = f.u;
    int h = app.mx >= 0 ? HitTestHot(f.hot, f.u, app.mx, app.my) : -1;
    hover = (h == ID_LIST) ? -1 : h;
    app.Present();
    app.Sleep(fs0);
  }
}
