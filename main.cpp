// terminal-osu — osu!standard in a terminal, with an osu!lazer-style UI.
// Kitty pixel-mouse + key-release events for input, PulseAudio as the game clock; every screen is
// composed on a sub-cell RGB raster in lazer's layout units and shown through sextant glyphs.
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>

#include <ftxui/screen/terminal.hpp>

#include "hitsound.hpp"
#include "online.hpp"
#include "playinput.hpp"
#include "results.hpp"
#include "select.hpp"
#include "menu.hpp"

// ───────────────────────── gameplay ─────────────────────────

struct Session {
  Sim* sim;
  Audio* audio;
  Layout* L;
  bool autoplay;
  bool kitty;
  std::atomic<bool> paused{false};
  double releaseAt[2] = {-1, -1};  // key-release emulation when the terminal can't report releases
  bool lockCursor = false;         // Autopilot moves the cursor itself
};
static std::mutex g_sessMu;
static Session* g_sess = nullptr;

static void Loading(App& app, const Beatmap& bm, const std::string& msg) {
  app.pres.Invalidate();
  Frame f(app.cv, *app.scr, app.avg, app.L);
  f.Backdrop(app.Backdrop(bm), 0.3f, {14, 16, 24}, {8, 10, 16});
  f.Text(f.wu / 2, f.hu / 2 - 8, bm.artist + " - " + bm.title, col::White, T_BOLD | T_CENTER);
  f.Text(f.wu / 2, f.hu / 2 + 14, msg, app.pal.Light3(), T_CENTER);
  f.End();
  app.Present();
}

static RunResult RunGame(App& app, const Beatmap& orig, unsigned mods, online::MultiCtx* mc = nullptr, const Replay* rp = nullptr) {
  RunResult res;
  const bool replay = rp != nullptr;  // watching a recorded play: inputs come from the log, nothing is saved
  if (replay) mods = rp->mods;
  res.replay = replay;
  res.mods = mods & ~M_AUTO;
  res.autoplay = mods & M_AUTO;
  const bool autoplay = res.autoplay;
  app.preview.Stop();
  Loading(app, orig, "loading [" + orig.version + "] …");
  const Beatmap bm = ApplyMods(orig, mods);
  const double rate = ModRate(mods);  // DT / HT: the song is time-stretched and the clock reports song time
  std::vector<int16_t> music;
  if (!LoadPcm(bm.dir + "/" + bm.audioFile, music, rate, ModPitch(mods))) {
    Loading(app, bm, "couldn't decode audio: " + bm.audioFile);
    usleep(1500000);
    return res;
  }
  HitSounds hs;
  Loading(app, orig, "loading hitsounds …");
  hs.Prepare(bm);

  if (mc) {  // multiplayer: everyone starts together, at the server's go time
    for (double left; (left = mc->startAt - NowS()) > 0;) {
      char b[48];
      snprintf(b, sizeof b, "starting in %d …  (Esc to leave)", (int)std::ceil(left));
      Loading(app, orig, b);
      InEvent ev;
      while (app.Pop(ev))
        if (ev.kind == InEvent::KEY && ev.ev != 3 && ev.key == K_ESC) {
          res.out = Outcome::Quit;
          mc->report(Stats{}, true);
          return res;
        }
      usleep(50000);
    }
  }
  const double lead = std::max(2000.0, (bm.preempt + 600 - bm.objs[0].time) / rate);
  Audio audio;
  audio.SetMusicGain(0.55f * app.MusicVol());
  audio.SetEffectGain(app.EffectVol());
  float appliedMaster = app.set.master;
  audio.SetOffsetMs(replay ? rp->offsetMs : app.offsetMs);
  audio.SetRate(rate);
  audio.Start(std::move(music), lead, {}, !app.noAudio);

  Sim sim(bm);
  Autopilot ap(bm);
  Relax relax;
  sim.SetNoFail((mods & M_NF) || autoplay || mc || replay);  // multiplayer: everybody finishes
  std::vector<ReplayEvt> rec;
  if (!autoplay && !replay && !mc) sim.SetRecorder(&rec);
  static const std::vector<ReplayEvt> kNoEvents;
  ReplayDriver replayDrv(replay ? rp->ev : kNoEvents);
  if (!mc && !replay) sim.SetFailMode((mods & M_PF) ? 2 : (mods & M_SD) ? 1 : 0);
  sim.SetSpunOut(mods & M_SO);
  sim.SetSound([&](const SoundEvt& e) { hs.Play(audio, e); });

  app.Resize();
  Session sess{&sim, &audio, &app.L, autoplay || replay, app.caps.kittyKeys};  // (autoplay / replay: real input is swallowed)
  sess.lockCursor = mods & M_AP;
  {
    std::lock_guard<std::mutex> g(g_sessMu);
    g_sess = &sess;
  }
  app.input.Clear();
  app.input.SetFast([&](const InEvent& e) -> bool {
    std::lock_guard<std::mutex> g(g_sessMu);
    Session* s = g_sess;
    if (!s) return false;
    const bool mouse = e.kind == InEvent::MOUSE;
    int k = e.key;
    if (k >= 'A' && k <= 'Z') k += 32;
    if (!mouse && k != 'z' && k != 'x') return false;
    if (s->paused) return !mouse;  // pause menu wants the pointer; swallow gameplay keys
    if (s->autoplay) return true;
    double gt = s->audio->TimeMs(e.t);
    std::lock_guard<std::mutex> sl(s->sim->mu);
    return ApplyGameInput(*s->sim, *s->L, e, gt, s->kitty, s->releaseAt, s->lockCursor);
  });

  PlayOpts po;
  po.mods = res.mods;
  po.autoplay = autoplay;
  po.replay = replay;
  po.offsetMs = replay ? rp->offsetMs : app.offsetMs;
  po.mult = ModMultiplier(mods);
  po.bg = &app.Backdrop(orig);
  po.bgDim = 1.0 - app.set.dim;
  po.showHitErr = app.set.hitError;
  std::vector<online::LiveRow> live;
  double lastReport = 0;
  if (mc) po.live = &live;
  VideoBg video;
  if (!orig.videoFile.empty() && app.VideoOn() && video.Open(orig.dir + "/" + orig.videoFile, orig.videoOffset)) po.video = &video;
  po.pixAspect = app.SubPixelAspect();
  std::deque<Vec2> trail;
  std::vector<Vec2> trailv;
  std::vector<Hot> lastHot;
  double lastU = 1;
  int pauseSel = 0, hover = -1;

  // skip intro: lazer starts gameplay max(2 s, approach time) before the first object and skips to 1 s ahead of that
  const double skipTarget = bm.objs[0].time - std::max(2000.0, bm.preempt) - 1000;
  const bool kittyKeys = app.caps.kittyKeys;
  double retryHeld = 0, retryLast = 0;  // quick retry: hold ` for half a second

  const double frameDur = 1.0 / app.fps;
  double next = NowS();
  bool paused = false, failed = false;
  const double endT = bm.LengthMs() + 800;
  auto setPause = [&](bool p) {
    if (failed && !p) return;  // a failed run can't be resumed
    paused = p;
    sess.paused = p;
    audio.Pause(p);
    pauseSel = 0;
    if (p) {  // release anything held so it can't leak across the pause
      std::lock_guard<std::mutex> sl(sim.mu);
      for (int b = 0; b < 4; b++) sim.SetKey(sim.now(), b, false);
    }
  };
  while (true) {
    if (term::g_winch.exchange(false)) {
      std::lock_guard<std::mutex> sl(sim.mu);
      app.Resize();
      po.bg = &app.Backdrop(orig);
      po.pixAspect = app.SubPixelAspect();
    }
    InEvent e;
    while (app.Pop(e)) {
      if (e.kind == InEvent::MOUSE) {
        app.MousePx(e, app.mx, app.my);
        if (e.wheel && e.down) app.AdjustMaster((e.btn & 1) ? -0.05f : 0.05f);  // wheel = volume, like lazer
        if (paused && !e.motion && !e.wheel && e.down && e.btn == 0) {
          int id = HitTestHot(lastHot, lastU, app.mx, app.my);
          if (id == 10 && !failed) setPause(false);
          else if (id == 11) { res.out = Outcome::Retry; goto done; }
          else if (id == 12) { res.out = Outcome::Quit; goto done; }
        } else if (!paused && !failed && !mc && !e.motion && !e.wheel && e.down && e.btn == 0 &&
                   HitTestHot(lastHot, lastU, app.mx, app.my) == 20) {  // the on-screen skip button
          const double now = audio.TimeMs(NowS());
          if (now < skipTarget) audio.SeekBy(skipTarget - now);
          else { std::lock_guard<std::mutex> sl(sim.mu); if (sim.AllDone()) { res.out = Outcome::Finished; goto done; } }
        }
        continue;
      }
      if (e.key == '`' && !mc && !paused) {  // quick retry: hold the key
        if (e.ev == 3) retryHeld = 0;
        else { if (retryHeld == 0) retryHeld = NowS(); retryLast = NowS(); }
        continue;
      }
      if (e.ev == 3) continue;
      if ((e.mods & 4) && e.key == 'c') { res.out = Outcome::Quit; goto done; }
      if (e.key == K_SPACE && !paused && !failed && !mc) {
        const double now = audio.TimeMs(NowS());
        if (now < skipTarget) audio.SeekBy(skipTarget - now);
        else { std::lock_guard<std::mutex> sl(sim.mu); if (sim.AllDone()) { res.out = Outcome::Finished; goto done; } }
        continue;
      }
      if (e.key == K_ESC) {
        if (mc) { res.out = Outcome::Quit; goto done; }  // no pausing in multiplayer: Esc forfeits
        if (failed) { res.out = Outcome::Quit; goto done; }
        setPause(!paused);
      } else if (paused) {
        const int lo = failed ? 1 : 0;  // failed: only Retry / Quit
        if (e.key == K_UP) pauseSel = pauseSel - 1 < lo ? 2 : pauseSel - 1;
        else if (e.key == K_DOWN || e.key == K_TAB) pauseSel = pauseSel + 1 > 2 ? lo : pauseSel + 1;
        else if (e.key == K_ENTER || e.key == K_SPACE) {
          if (pauseSel == 0) setPause(false);
          else { res.out = pauseSel == 1 ? Outcome::Retry : Outcome::Quit; goto done; }
        } else if (e.key == 'q' || e.key == 'Q') { res.out = Outcome::Quit; goto done; }
        else if (e.key == 'r' || e.key == 'R') { res.out = Outcome::Retry; goto done; }
      }
    }
    if (app.set.master != appliedMaster) {  // volume changed (Ctrl+Up/Down, wheel)
      appliedMaster = app.set.master;
      audio.SetMusicGain(0.55f * app.MusicVol());
      audio.SetEffectGain(app.EffectVol());
    }
    if (retryHeld > 0) {
      if (!kittyKeys && NowS() - retryLast > 0.3) retryHeld = 0;  // no key releases: repeats stopped = let go
      else if (NowS() - retryHeld >= 0.5) { res.out = Outcome::Retry; goto done; }
    }
    bool needFreeze = false;
    {
      const double gt = audio.TimeMs(NowS());
      std::lock_guard<std::mutex> sl(sim.mu);
      po.skipAvail = !paused && !failed && !mc && (gt < skipTarget || (sim.AllDone() && gt < endT));
      po.skipIsOutro = gt >= skipTarget;
      po.retryProgress = retryHeld > 0 ? (float)std::min(1.0, (NowS() - retryHeld) / 0.5) : 0.f;
      if (!paused) {
        if (autoplay) ap.Drive(sim, gt);
        else if (replay) replayDrv.Drive(sim, gt);
        else {
          if (mods & M_RX) relax.Drive(sim, gt, (mods & M_AP) ? &ap : nullptr);
          else if (mods & M_AP) ap.DriveCursor(sim, gt);
        }
        for (int b = 0; b < 2; b++)
          if (sess.releaseAt[b] > 0 && gt >= sess.releaseAt[b]) { sim.SetKey(gt, b, false); sess.releaseAt[b] = -1; }
        sim.Advance(gt);
        if (sim.Failed() && !failed) { failed = true; needFreeze = true; }  // health hit zero
        trail.push_back(sim.cursor());
        if (trail.size() > 7) trail.pop_front();
        if (mc && NowS() - lastReport > 0.25) {
          lastReport = NowS();
          mc->report(sim.stats(), false);
        }
      }
      if (mc) live = mc->board();
      trailv.assign(trail.begin(), trail.end());
      Frame f(app.cv, *app.scr, app.avg, app.L);
      DrawPlay(f, sim, gt, po, app.set.trail ? &trailv : nullptr);
      DrawVolumeToast(app, f);
      if (paused) {
        char b[96];
        snprintf(b, sizeof b, "%s [%s]", bm.title.c_str(), bm.version.c_str());
        DrawPause(app, f, pauseSel, hover, b, failed);
      }
      f.End();
      lastHot = f.hot;
      lastU = f.u;
      hover = paused && app.mx >= 0 ? HitTestHot(f.hot, f.u, app.mx, app.my) : -1;
      if (!paused && sim.AllDone() && gt > endT) { res.out = Outcome::Finished; break; }
    }
    if (needFreeze) { setPause(true); pauseSel = 1; }  // outside the sim lock: setPause takes it itself
    app.Present();
    next += frameDur;
    double now = NowS();
    if (next < now - frameDur) next = now;
    else if (next > now) std::this_thread::sleep_for(std::chrono::duration<double>(next - now));
  }
done:
  {
    std::lock_guard<std::mutex> g(g_sessMu);
    g_sess = nullptr;
  }
  app.input.SetFast(nullptr);
  {
    std::lock_guard<std::mutex> sl(sim.mu);
    res.stats = sim.stats();
    res.anyMiss = sim.anyMiss();
    res.total = (int)bm.objs.size();
    res.errs = sim.hitErrors();
  }
  res.w300 = bm.w300; res.w100 = bm.w100; res.w50 = bm.w50;
  res.rec = std::move(rec);
  res.offsetMs = (float)app.offsetMs;
  res.score = (long)(res.stats.score * po.mult);
  if (mc) { Stats fin = res.stats; fin.score = res.score; mc->report(fin, true); }
  audio.Stop();
  return res;
}

// ───────────────────────── headless dump / bench (tests) ─────────────────────────

static int Dump(const std::string& mapPath, double tms, int cols, int rows, double cw, double ch, const std::string& ppm) {
  Beatmap bm;
  std::string err;
  if (!LoadBeatmap(mapPath, bm, &err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
  const unsigned dmods = getenv("MODS") ? (unsigned)atoi(getenv("MODS")) : 0;  // e.g. MODS=2048 for Flashlight
  bm = ApplyMods(bm, dmods);
  Layout L;
  L.cols = cols; L.rows = rows; L.cw = cw; L.ch = ch;
  L.hudTop = 3; L.hudBottom = 3;
  L.Compute();
  Raster cv;
  cv.Resize(L);
  Sim sim(bm);
  Autopilot ap(bm);
  for (double t = -2000; t <= tms; t += 1.0) { ap.Drive(sim, t); sim.Advance(t); }
  Screen scr(cols, rows);
  std::vector<RGB> avg;
  PlayOpts po;
  po.autoplay = true;
  po.mods = dmods;
  Img bg;
  if (!bm.bgFile.empty() && LoadImg(bm.dir + "/" + bm.bgFile, cv.W, cv.H, bg, 1, (L.ch / 3.0) / (L.cw / 2.0))) po.bg = &bg;
  Frame f(cv, scr, avg, L);
  DrawPlay(f, sim, tms, po);
  f.End();
  if (!ppm.empty()) {  // the raster the sextant cells were quantised from
    FILE* fp = fopen(ppm.c_str(), "wb");
    fprintf(fp, "P6\n%d %d\n255\n", cv.W, cv.H);
    for (int y = 0; y < cv.H; y++)
      for (int x = 0; x < cv.W; x++) {
        const RGB& c = cv.px[(size_t)y * cv.W + x];
        unsigned char o[3] = {(unsigned char)std::max(0.f, std::min(255.f, c.r)), (unsigned char)std::max(0.f, std::min(255.f, c.g)),
                              (unsigned char)std::max(0.f, std::min(255.f, c.b))};
        fwrite(o, 1, 3, fp);
      }
    fclose(fp);
  }
  printf("%s\n", scr.ToString().c_str());
  return 0;
}

static int Bench(const std::string& mapPath, double fromMs, int frames, int cols, int rows, double cw, double ch) {
  Beatmap bm;
  std::string err;
  if (!LoadBeatmap(mapPath, bm, &err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
  bm = ApplyMods(bm, 0);
  Layout L;
  L.cols = cols; L.rows = rows; L.cw = cw; L.ch = ch;
  L.hudTop = 3; L.hudBottom = 3;
  L.Compute();
  Raster cv;
  cv.Resize(L);
  Sim sim(bm);
  Autopilot ap(bm);
  for (double t = -2000; t < fromMs; t += 1.0) { ap.Drive(sim, t); sim.Advance(t); }
  Screen scr(cols, rows);
  Presenter pres;
  std::vector<RGB> avg;
  PlayOpts po;
  po.autoplay = true;
  Img bg;
  if (!bm.bgFile.empty() && LoadImg(bm.dir + "/" + bm.bgFile, cv.W, cv.H, bg, 1, (L.ch / 3.0) / (L.cw / 2.0))) po.bg = &bg;
  double tDraw = 0, tDiff = 0, worst = 0;
  size_t bytes = 0;
  for (int fr = 0; fr < frames; fr++) {
    double t = fromMs + fr * (1000.0 / 60);
    ap.Drive(sim, t);
    sim.Advance(t);
    double a = NowS();
    Frame f(cv, scr, avg, L);
    DrawPlay(f, sim, t, po);
    f.End();
    double b = NowS();
    bytes += pres.Diff(scr).size();
    double c = NowS();
    tDraw += b - a; tDiff += c - b; worst = std::max(worst, c - a);
  }
  printf("%dx%d cells, %d frames: draw %.2f ms, diff %.2f ms, worst %.2f ms per frame; %.1f KB/frame (%.1f MB/s @60fps)\n", cols, rows, frames,
         tDraw / frames * 1e3, tDiff / frames * 1e3, worst * 1e3, bytes / 1024.0 / frames, bytes / 1048576.0 / frames * 60);
  return 0;
}

// ───────────────────────── main ─────────────────────────

int main(int argc, char** argv) {
  Terminal::SetColorSupport(Terminal::Color::TrueColor);  // we emit 24-bit colour ourselves
  srand((unsigned)time(nullptr));
  App app;
  std::string exeDir = fs::path(fs::read_symlink("/proc/self/exe")).parent_path().string();
  app.mapsDir = exeDir + "/maps";
  const char* home = getenv("HOME");
  app.confPath = std::string(home ? home : ".") + "/.config/terminal-osu.conf";
  app.LoadConf();

  std::string playPath, dumpPpm;
  double dumpT = -1, benchT = -1;
  int dcols = 120, drows = 40;
  double dcw = 10, dch = 20;
  std::vector<std::string> imports;
  bool autoFlag = false;
  bool startBrowse = false, startMulti = false, startSelect = false;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto need = [&]() -> std::string {
      if (i + 1 >= argc) { fprintf(stderr, "missing value for %s\n", a.c_str()); exit(2); }
      return argv[++i];
    };
    if (a == "-h" || a == "--help") {
      printf("usage: %s [map.osu | pack.osz] [options]\n"
             "  --maps DIR        beatmap library (default: <exe dir>/maps)\n"
             "  --auto            start with autoplay on\n"
             "  --select          skip the main menu, open song select\n"
             "  --browse          open the online beatmap browser first\n"
             "  --multi           open the multiplayer lobby first\n"
             "  --no-audio        silent (wall-clock timing)\n"
             "  --fps N           render rate (default 60)\n"
             "  --offset MS       visual offset\n"
             "  --dump MS [--size CxR] [--cell WxH] [--ppm file]   headless frame render\n"
             "Drop .osz packs on the command line to import them into the library.\n", argv[0]);
      return 0;
    } else if (a == "--maps") app.mapsDir = need();
    else if (a == "--auto") autoFlag = true;
    else if (a == "--select") startSelect = true;
    else if (a == "--browse") startBrowse = true;
    else if (a == "--multi") startMulti = true;
    else if (a == "--no-audio") app.noAudio = true;
    else if (a == "--no-video") app.noVideo = true;
    else if (a == "--fps") app.fps = std::max(10, atoi(need().c_str()));
    else if (a == "--offset") app.offsetMs = atof(need().c_str());
    else if (a == "--dump") dumpT = atof(need().c_str());
    else if (a == "--bench") benchT = atof(need().c_str());
    else if (a == "--size") sscanf(need().c_str(), "%dx%d", &dcols, &drows);
    else if (a == "--cell") sscanf(need().c_str(), "%lfx%lf", &dcw, &dch);
    else if (a == "--ppm") dumpPpm = need();
    else if (a.size() > 4 && a.substr(a.size() - 4) == ".osz") imports.push_back(a);
    else if (!a.empty() && a[0] == '-') { fprintf(stderr, "unknown option %s (try --help)\n", a.c_str()); return 2; }
    else playPath = a;
  }
  for (auto& o : imports) {
    if (!app.ImportOsz(o)) { fprintf(stderr, "failed to import %s (is unzip installed?)\n", o.c_str()); return 1; }
    fprintf(stderr, "imported %s\n", o.c_str());
  }
  if (benchT >= 0) return Bench(playPath, benchT, 600, dcols, drows, dcw, dch);
  if (dumpT >= 0) {
    if (playPath.empty()) { fprintf(stderr, "--dump needs a .osu path\n"); return 2; }
    return Dump(playPath, dumpT, dcols, drows, dcw, dch, dumpPpm);
  }

  app.ScanMaps();
  {
    std::vector<const Beatmap*> lib;
    for (auto& m : app.maps) lib.push_back(&m.bm);
    MigrateScoreKeys(lib);
  }
  RefreshBestScores();
  if (!term::Enter(app.caps)) {
    fprintf(stderr, "tsu needs an interactive terminal (kitty recommended).\n");
    return 1;
  }
  app.Resize();
  app.input.Start();
  app.SetMenuMusic(app.set.menuMusic);
  if (autoFlag) app.mods |= M_AUTO;

  bool direct = false;
  if (!playPath.empty()) {
    MapEntry m;
    std::string err;
    if (!LoadBeatmap(playPath, m.bm, &err)) {
      app.input.Stop();
      term::RestoreNow();
      fprintf(stderr, "%s\n", err.c_str());
      return 1;
    }
    bool known = false;
    for (auto& e : app.maps) {
      std::error_code ec;
      if (fs::equivalent(e.bm.file, playPath, ec)) known = true;
    }
    if (!known) { app.maps.push_back(std::move(m)); app.Rebuild(); }
    for (int i = 0; i < (int)app.maps.size(); i++) {
      std::error_code ec;
      if (fs::equivalent(app.maps[i].bm.file, playPath, ec)) { g_selMem.mapIdx = i; break; }
    }
    direct = true;
  }

  bool quit = false;
  bool inSelect = startSelect || direct;
  g_playHook = [](App& a, const Beatmap& bm, unsigned mods, online::MultiCtx* mc) { return RunGame(a, bm, mods, mc); };
  if (startMulti) {
    if (MultiScreen(app) == MultiOut::Quit) quit = true;
  }
  if (startBrowse) {
    BrowseResult br = BrowseScreen(app);
    if (br.out == BrowseOut::Quit) quit = true;
    else if (br.out == BrowseOut::OpenInSelect) inSelect = true;
  }
  while (!quit) {
    if (!inSelect) {
      MenuResult mr = MainMenu(app);
      if (mr == MenuResult::Exit) break;
      inSelect = true;
      continue;
    }
    SelResult c;
    if (direct) { c.mapIdx = g_selMem.mapIdx; direct = false; }
    else c = SelectScreen(app);
    if (c.quit) break;
    if (c.back) { inSelect = false; continue; }
    g_selMem.mapIdx = c.mapIdx;
    bool retry;
    Replay rep;  // the replay on offer: the one just recorded, or one picked in song select
    bool haveRep = false, watch = false;
    if (!c.replay.empty()) {
      if (!LoadReplay(c.replay, rep) || rep.md5 != app.maps[c.mapIdx].bm.md5) { inSelect = true; continue; }  // missing / damaged replay: back to song select, never a surprise normal play
      haveRep = watch = true;
    }
    do {
      retry = false;
      const Beatmap& bm = app.maps[c.mapIdx].bm;
      { std::lock_guard<std::mutex> l(lb::Last().mu); lb::Last().text.clear(); }
      const bool wasWatch = watch;
      watch = false;
      RunResult r = RunGame(app, bm, wasWatch ? rep.mods : app.mods, nullptr, wasWatch ? &rep : nullptr);
      if (r.out == Outcome::Quit) break;
      if (r.out == Outcome::Retry) { retry = true; watch = wasWatch; continue; }
      int localRank = 0;
      if (!r.autoplay && !wasWatch) {
        auto prev = LoadScores(ScoreKey(bm));
        localRank = 1;
        for (auto& p : prev) if (p.score > r.score) localRank++;
        ScoreRec sr;
        sr.key = ScoreKey(bm); sr.score = r.score; sr.acc = r.stats.Accuracy(); sr.combo = r.stats.maxCombo;
        sr.n300 = r.stats.n300; sr.n100 = r.stats.n100; sr.n50 = r.stats.n50; sr.nMiss = r.stats.nMiss;
        sr.rank = r.stats.Rank(r.anyMiss); sr.mods = r.mods; sr.when = (long)time(nullptr); sr.ur = ComputeUR(r.errs).ur;
        SaveScore(sr);
        RefreshBestScores();
        if (!(r.mods & M_AUTO)) lb::Submit(bm.md5, sr);  // tsu server only, if one is configured
        haveRep = false;
        if (!bm.md5.empty() && !r.rec.empty()) {  // keep the input log so the play can be watched again
          Replay out;
          out.md5 = bm.md5; out.mods = r.mods; out.score = r.score; out.acc = sr.acc; out.combo = sr.combo;
          out.n300 = sr.n300; out.n100 = sr.n100; out.n50 = sr.n50; out.nMiss = sr.nMiss; out.rank = sr.rank; out.when = sr.when;
          out.offsetMs = r.offsetMs;
          out.ev = std::move(r.rec);
          if (SaveReplay(out, ReplayPath(bm.md5, sr.when))) { rep = std::move(out); haveRep = true; }
          PruneReplays(bm.md5, LoadScores(ScoreKey(bm)));
        }
      }
      const int act = ResultsScreen(app, bm, r, localRank, haveRep);
      retry = act != RES_BACK;
      if (act == RES_REPLAY) watch = true;
    } while (retry);
  }
  app.input.Stop();
  term::RestoreNow();
  return 0;
}
