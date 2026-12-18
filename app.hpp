// app.hpp — application state, beatmap library (sets / difficulties), and the chrome shared by the
// menu screens: toolbar, footer, logo, buttons.
#pragma once
#include <unistd.h>

#include <condition_variable>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>

#include "audio.hpp"
#include "meta.hpp"
#include "net.hpp"
#include "preview.hpp"
#include "term.hpp"
#include "ui.hpp"

namespace fs = std::filesystem;

struct MapEntry {
  Beatmap bm;
  double stars = 0;
  mutable double stars15 = -1, stars075 = -1;  // lazily computed star estimates under DT / HT
  int set = 0;
};
inline double StarsFor(const MapEntry& m, unsigned mods) {
  if (ModRate(mods) > 1) { if (m.stars15 < 0) m.stars15 = StarRating(m.bm, 1.5); return m.stars15; }
  if (ModRate(mods) < 1) { if (m.stars075 < 0) m.stars075 = StarRating(m.bm, 0.75); return m.stars075; }
  return m.stars;
}
struct MapSet {
  std::string dir, title, artist, creator, source, tags;
  std::vector<int> maps;  // indices into App::maps, ascending star rating
  long added = 0;         // when the folder appeared (its modification time), for "Date Added"
};

// User settings (settings screen); persisted in the conf file next to the visual offset.
struct Settings {
  float master = 1.f, music = 1.f, effects = 1.f;  // volumes, 0..1
  float dim = 0.8f;                                // background dim while playing (0 = full picture)
  bool hitError = true;                            // hit-error meter
  bool trail = true;                               // cursor trail
  bool video = true;                               // video backgrounds
  bool menuMusic = true;                           // preview music in the menus
  int fps = 60;                                    // render rate
};

// Crossfading backdrop state (one per screen). lazer: the old picture fades out over 250 ms, the new one in over 500 ms.
struct BgFade {
  std::string from, to;
  double t = 1;
  bool init = false;
};

struct App {
  ~App() {
    {
      std::lock_guard<std::mutex> l(bgMu_);
      bgQuit_ = true;
    }
    bgCv_.notify_all();
    for (auto& t : bgTh_) t.join();
  }
  term::Caps caps;
  term::Size size;
  term::Input input;
  Presenter pres;
  Layout L;
  Raster cv;
  std::unique_ptr<Screen> scr;
  std::vector<RGB> avg;
  std::vector<MapEntry> maps;
  std::vector<MapSet> sets;
  std::string mapsDir, confPath;
  std::set<std::string> favs;  // favourite beatmap folders (names)
  Palette pal;
  Preview preview;
  double offsetMs = 0;
  unsigned mods = 0;
  bool noVideo = false;
  bool noAudio = false;
  int fps = 60;
  double mx = -1, my = -1;  // last pointer position, window pixels
  std::map<std::string, Img> bgCache;
  std::map<std::string, double> bgArrive;
  double lastFrame = 0;
  size_t lastBytes = 0;  // size of the last presented diff (dev aid)

  Settings set;
  double volShownAt = -10;  // when the volume toast was last triggered

  void LoadConf() {
    std::ifstream f(confPath);
    std::string k;
    double v;
    auto vol = [](double x) { return (float)std::max(0.0, std::min(1.0, x)); };
    while (f >> k >> v) {
      if (k == "offset") offsetMs = v;
      else if (k == "mods") mods = (unsigned)v;
      else if (k == "vol_master") set.master = vol(v);
      else if (k == "vol_music") set.music = vol(v);
      else if (k == "vol_effects") set.effects = vol(v);
      else if (k == "dim") set.dim = vol(v);
      else if (k == "hit_error") set.hitError = v != 0;
      else if (k == "trail") set.trail = v != 0;
      else if (k == "video") set.video = v != 0;
      else if (k == "menu_music") set.menuMusic = v != 0;
      else if (k == "fps") set.fps = (int)std::max(15.0, std::min(240.0, v));
    }
    fps = set.fps;
    ApplyAudio();
  }
  void SaveConf() {
    fs::create_directories(fs::path(confPath).parent_path());
    std::ofstream f(confPath);
    f << "offset " << offsetMs << "\nmods " << (unsigned)(mods & ~M_AUTO) << "\n"
      << "vol_master " << set.master << "\nvol_music " << set.music << "\nvol_effects " << set.effects << "\n"
      << "dim " << set.dim << "\nhit_error " << set.hitError << "\ntrail " << set.trail << "\nvideo " << set.video
      << "\nmenu_music " << set.menuMusic << "\nfps " << set.fps << "\n";
  }
  float MusicVol() const { return set.master * set.music; }
  float EffectVol() const { return set.master * set.effects; }
  // Pushes the volume settings to the menu-music mixer (gameplay reads them when it starts).
  void ApplyAudio() { preview.SetVolume(MusicVol()); }
  bool VideoOn() const { return !noVideo && set.video; }
  void SetMenuMusic(bool on) {
    if (!on) preview.Stop();
    preview.Enable(on && !noAudio);
  }
  // Master volume nudge (Ctrl+Up/Down, mouse wheel in play); shows the volume toast.
  void AdjustMaster(float d) {
    set.master = std::max(0.f, std::min(1.f, std::round((set.master + d) * 20.f) / 20.f));
    volShownAt = NowS();
    ApplyAudio();
    SaveConf();
  }
  // Pops the next input event, handling the global volume keys (Ctrl+Up / Ctrl+Down) on the way.
  bool Pop(InEvent& e) {
    while (input.Pop(e)) {
      if (e.kind == InEvent::KEY && e.ev != 3 && (e.mods & 4) && (e.key == K_UP || e.key == K_DOWN)) {
        AdjustMaster(e.key == K_UP ? 0.05f : -0.05f);
        continue;
      }
      return true;
    }
    return false;
  }

  void Resize() {
    size = term::GetSize();
    L.cols = size.cols; L.rows = size.rows; L.cw = size.cw; L.ch = size.ch;
    L.pixelMouse = caps.pixelMouse && size.havePixels;
    L.hudTop = 3; L.hudBottom = 3;
    L.Compute();
    cv.Resize(L);
    scr = std::make_unique<Screen>(L.cols, L.rows);
    avg.assign((size_t)L.cols * L.rows, {});
    bgCache.clear();
    bgArrive.clear();
    {
      std::lock_guard<std::mutex> l(bgMu_);
      bgGen_++;  // drop decodes made for the old size
      bgWant_.clear();
      bgDone_.clear();
      bgW_ = cv.W; bgH_ = cv.H; bgPar_ = SubPixelAspect();
    }
    pres.Invalidate();
  }
  void CheckResize() {
    if (term::g_winch.exchange(false) || !scr) Resize();
  }
  void Present() {
    std::string d = pres.Diff(*scr);
    lastBytes = d.size();
    size_t off = 0;
    while (off < d.size()) {
      ssize_t n = write(STDOUT_FILENO, d.data() + off, d.size() - off);
      if (n <= 0) break;
      off += (size_t)n;
    }
  }
  // Pointer position of a mouse event in window pixels.
  void MousePx(const InEvent& e, double& px, double& py) const {
    if (L.pixelMouse) { px = e.x; py = e.y; }
    else { px = (e.x - 0.5) * L.cw; py = (e.y - 0.5) * L.ch; }
  }
  // Paces the loop to ~fps and returns dt (seconds) since the previous frame.
  double Tick() {
    double now = NowS();
    double dt = lastFrame > 0 ? std::min(0.1, now - lastFrame) : 1.0 / fps;
    lastFrame = now;
    return dt;
  }
  void Sleep(double frameStart) {
    double want = 1.0 / fps, spent = NowS() - frameStart;
    if (spent < want) usleep((useconds_t)((want - spent) * 1e6));
  }

  double SubPixelAspect() const { return (L.ch / 3.0) / (L.cw / 2.0); }

  // Backdrop for a beatmap (decoded once per terminal size). Blocks while decoding: use for gameplay / results
  // where the picture is needed anyway. Menus use BackdropIf() so scrolling never stalls on ffmpeg.
  const Img& Backdrop(const Beatmap& bm) {
    std::string key = bm.dir + "/" + bm.bgFile;
    auto it = bgCache.find(key);
    if (it != bgCache.end()) return it->second;
    {
      std::lock_guard<std::mutex> l(bgMu_);
      auto d = bgDone_.find(key);
      if (d != bgDone_.end()) { Img& r = bgCache[key] = std::move(d->second); bgDone_.erase(d); return r; }
    }
    Img im;
    if (!bm.bgFile.empty()) LoadImg(key, cv.W, cv.H, im, 2, SubPixelAspect());
    return bgCache[key] = std::move(im);
  }
  // Non-blocking: the decoded backdrop, or null while a worker thread is still loading it (queued on first call;
  // the most recently asked-for picture is decoded first). Pointers stay valid until the next resize.
  const Img* BackdropIf(const Beatmap& bm) {
    const std::string key = bm.dir + "/" + bm.bgFile;
    auto it = bgCache.find(key);
    if (it != bgCache.end()) return &it->second;
    if (bm.bgFile.empty()) return &(bgCache[key] = Img{});
    std::lock_guard<std::mutex> l(bgMu_);
    auto d = bgDone_.find(key);
    if (d != bgDone_.end()) {
      bgArrive[key] = NowS();
      Img& r = bgCache[key] = std::move(d->second);
      bgDone_.erase(d);
      return &r;
    }
    if (!bgInflight_.count(key)) {
      bgWant_[key] = ++bgTouch_;
      if (bgTh_.empty()) {
        if (bgW_ == 0) { bgW_ = cv.W; bgH_ = cv.H; bgPar_ = SubPixelAspect(); }
        for (int i = 0; i < 2; i++) bgTh_.emplace_back([this] { BgLoop(); });
      }
      bgCv_.notify_one();
    }
    return nullptr;
  }
  // Seconds since the picture for this beatmap finished loading (large when it was cached from the start).
  double BackdropAge(const Beatmap& bm) const {
    auto it = bgArrive.find(bm.dir + "/" + bm.bgFile);
    return it == bgArrive.end() ? 1e9 : NowS() - it->second;
  }
  // Paints the screen backdrop for `bm` (may be null), loading on a worker thread and crossfading between pictures.
  void PaintBackdrop(Frame& f, BgFade& fd, const Beatmap* bm, double dt, float dim, RGB a, RGB b) {
    const Beatmap none;
    const Beatmap& m = bm ? *bm : none;
    const std::string key = m.dir + "/" + m.bgFile;
    if (BackdropIf(m)) {
      if (!fd.init) { fd.from = fd.to = key; fd.t = 1; fd.init = true; }
      else if (key != fd.to) { fd.from = fd.to; fd.to = key; fd.t = 0; }
    }
    fd.t = std::min(1.0, fd.t + dt / 0.5);
    auto look = [&](const std::string& k) -> const Img* {
      auto it = bgCache.find(k);
      return it == bgCache.end() ? nullptr : &it->second;
    };
    // OutCubic (close to lazer's OutQuint), in 5 steps: every step repaints the whole screen, so a smooth 60 fps
    // fade would push ~15 MB/s through the terminal for a half-second effect.
    const float e = std::round((float)(1 - std::pow(1 - fd.t, 3)) * 5.f) / 5.f;
    f.BackdropMix(fd.init ? look(fd.from) : nullptr, fd.init ? look(fd.to) : nullptr, e, dim, a, b);
  }

  void Rebuild() {  // group difficulties into sets
    for (auto& m : maps) if (m.stars <= 0) m.stars = StarRating(m.bm);  // new entries only (keeps imports quick)
    std::sort(maps.begin(), maps.end(), [](const MapEntry& a, const MapEntry& b) {
      if (a.bm.dir != b.bm.dir) return a.bm.dir < b.bm.dir;
      return a.stars < b.stars;
    });
    sets.clear();
    for (int i = 0; i < (int)maps.size(); i++) {
      if (sets.empty() || sets.back().dir != maps[i].bm.dir) {
        MapSet s;
        s.dir = maps[i].bm.dir; s.title = maps[i].bm.title; s.artist = maps[i].bm.artist;
        s.creator = maps[i].bm.creator; s.source = maps[i].bm.source; s.tags = maps[i].bm.tags;
        std::error_code ec;
        const auto ft = fs::last_write_time(s.dir, ec);
        if (!ec) s.added = (long)std::chrono::duration_cast<std::chrono::seconds>(
            (ft - fs::file_time_type::clock::now()) + std::chrono::system_clock::now().time_since_epoch()).count();
        sets.push_back(s);
      }
      maps[i].set = (int)sets.size() - 1;
      sets.back().maps.push_back(i);
    }
  }
  // ── favourites: a plain list of folder names ──
  static std::string FavPath() {
    const char* h = getenv("HOME");
    return std::string(h ? h : ".") + "/.local/share/terminal-osu/favourites.txt";
  }
  bool IsFav(const MapSet& s) const { return favs.count(fs::path(s.dir).filename().string()) > 0; }
  void ToggleFav(const MapSet& s) {
    const std::string n = fs::path(s.dir).filename().string();
    if (!favs.erase(n)) favs.insert(n);
    std::error_code ec;
    fs::create_directories(fs::path(FavPath()).parent_path(), ec);
    std::ofstream o(FavPath(), std::ios::trunc);
    for (auto& f : favs) o << f << '\n';
  }
  void LoadFavs() {
    favs.clear();
    std::ifstream in(FavPath());
    for (std::string l; std::getline(in, l);) if (!l.empty()) favs.insert(l);
  }
  // Deletes a beatmap folder from disk (only ever inside the maps directory) and drops it from the library.
  bool DeleteSet(int setIdx, std::string* err = nullptr) {
    if (setIdx < 0 || setIdx >= (int)sets.size()) return false;
    std::error_code ec;
    const fs::path dir = fs::weakly_canonical(sets[setIdx].dir, ec), root = fs::weakly_canonical(mapsDir, ec);
    const std::string d = dir.string(), r = root.string();
    if (r.empty() || d.size() <= r.size() + 1 || d.compare(0, r.size(), r) != 0 || d[r.size()] != '/') {
      if (err) *err = "refusing to delete outside the maps folder";
      return false;
    }
    fs::remove_all(dir, ec);
    if (ec) { if (err) *err = ec.message(); return false; }
    const std::string gone = sets[setIdx].dir;
    maps.erase(std::remove_if(maps.begin(), maps.end(), [&](const MapEntry& m) { return m.bm.dir == gone; }), maps.end());
    Rebuild();
    return true;
  }
  void ScanMaps() {
    LoadFavs();
    maps.clear();
    if (fs::exists(mapsDir))
      for (auto& d : fs::recursive_directory_iterator(mapsDir)) {
        if (!d.is_regular_file() || d.path().extension() != ".osu") continue;
        if (d.path().string().find("/.tsu-import-") != std::string::npos) continue;  // half-installed download
        MapEntry m;
        std::string err;
        if (!LoadBeatmap(d.path().string(), m.bm, &err)) continue;
        maps.push_back(std::move(m));
      }
    Rebuild();
  }
  // Adds one freshly installed folder to the library without a full rescan. `selIdx` (optional) is an index into
  // `maps` that must keep pointing at the same difficulty, because Rebuild() reorders the list.
  int AddSetFromDir(const std::string& dir, int* selIdx = nullptr) {
    std::string keep;
    if (selIdx && *selIdx >= 0 && *selIdx < (int)maps.size()) keep = maps[*selIdx].bm.file;
    std::error_code ec;
    std::set<std::string> have;
    for (auto& m : maps) have.insert(m.bm.file);
    int added = 0;
    for (auto& d : fs::recursive_directory_iterator(dir, ec)) {
      if (!d.is_regular_file(ec) || d.path().extension() != ".osu" || have.count(d.path().string())) continue;
      MapEntry m;
      std::string err;
      if (!LoadBeatmap(d.path().string(), m.bm, &err)) continue;
      maps.push_back(std::move(m));
      added++;
    }
    if (added) {
      Rebuild();
      if (selIdx && !keep.empty())
        for (int i = 0; i < (int)maps.size(); i++)
          if (maps[i].bm.file == keep) { *selIdx = i; break; }
    }
    return added;
  }
  bool ImportOsz(const std::string& osz) {
    std::string dir, err;
    return net::InstallOsz(osz, mapsDir, 0, "", fs::path(osz).stem().string(), dir, err);
  }

 private:
  void BgLoop() {
    std::unique_lock<std::mutex> lk(bgMu_);
    while (!bgQuit_) {
      if (bgWant_.empty()) { bgCv_.wait(lk); continue; }
      auto best = bgWant_.begin();
      for (auto it = bgWant_.begin(); it != bgWant_.end(); ++it)
        if (it->second > best->second) best = it;
      const std::string key = best->first;
      bgWant_.erase(best);
      bgInflight_.insert(key);
      const int W = bgW_, H = bgH_, gen = bgGen_;
      const double par = bgPar_;
      lk.unlock();
      Img im;
      LoadImg(key, W, H, im, 2, par);  // failure leaves an empty image: cached so it isn't retried
      lk.lock();
      bgInflight_.erase(key);
      if (gen == bgGen_) bgDone_[key] = std::move(im);
    }
  }
  std::mutex bgMu_;
  std::condition_variable bgCv_;
  std::map<std::string, long> bgWant_;  // pending path -> recency stamp
  std::map<std::string, Img> bgDone_;
  std::set<std::string> bgInflight_;
  std::vector<std::thread> bgTh_;
  long bgTouch_ = 0;
  int bgGen_ = 0, bgW_ = 0, bgH_ = 0;
  double bgPar_ = 1;
  bool bgQuit_ = false;
};

// ───────────────────────── shared drawing ─────────────────────────

inline std::string Clock() {
  time_t t = time(nullptr);
  struct tm tmv;
  localtime_r(&t, &tmv);
  char b[16];
  snprintf(b, sizeof b, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
  return b;
}
inline std::string Mmss(double ms) {
  int s = (int)std::max(0.0, ms / 1000);
  char b[16];
  snprintf(b, sizeof b, "%d:%02d", s / 60, s % 60);
  return b;
}

// The osu! cookie: pink disc, light ring, beat pulse. `beat` in 0..1 (1 = just hit the beat).
// ── Logo ── an original "tsu!" mark drawn in code: a pink disc with a white ring and rounded stroke lettering.
// The lettering is rasterised once into an alpha mask from stroked polylines (glyph units: y down, baseline 1).
struct LogoMask {
  static constexpr double X0 = -0.2, X1 = 3.75, Y0 = -0.2, Y1 = 1.2, PPU = 150;
  int W = 0, H = 0;
  std::vector<float> a;
  using Pts = std::vector<std::pair<double, double>>;
  static void Arc(Pts& p, double cx, double cy, double rx, double ry, double a0, double a1, int n = 24) {
    for (int i = 0; i <= n; i++) {
      double t = (a0 + (a1 - a0) * i / n) * M_PI / 180.0;
      p.push_back({cx + rx * std::cos(t), cy + ry * std::sin(t)});
    }
  }
  void Build() {
    W = (int)((X1 - X0) * PPU); H = (int)((Y1 - Y0) * PPU);
    std::vector<std::pair<Pts, double>> st;  // polyline, half thickness
    const double hw = 0.095;
    // t
    { Pts p; p.push_back({0.40, 0.0}); p.push_back({0.40, 0.70}); Arc(p, 0.66, 0.70, 0.26, 0.26, 180, 90, 10); p.push_back({0.78, 0.96}); st.push_back({p, hw}); }
    { Pts p; p.push_back({0.06, 0.30}); p.push_back({0.80, 0.30}); st.push_back({p, hw}); }
    // s
    { Pts p; const double ox = 0.95; Arc(p, ox + 0.5, 0.46, 0.20, 0.18, -25, -270, 30); Arc(p, ox + 0.5, 0.82, 0.20, 0.18, -90, 155, 30); for (auto& q : p) (void)q; st.push_back({p, hw}); }
    // u
    { Pts p; const double ox = 1.95; p.push_back({ox + 0.14, 0.28}); p.push_back({ox + 0.14, 0.70}); Arc(p, ox + 0.46, 0.70, 0.32, 0.27, 180, 0, 28); p.push_back({ox + 0.78, 0.28}); st.push_back({p, hw}); }
    { Pts p; const double ox = 1.95; p.push_back({ox + 0.78, 0.70}); p.push_back({ox + 0.78, 0.97}); st.push_back({p, hw}); }
    // !
    { Pts p; p.push_back({3.18, 0.0}); p.push_back({3.18, 0.60}); st.push_back({p, hw * 1.05}); }
    { Pts p; p.push_back({3.18, 0.93}); p.push_back({3.18, 0.93}); st.push_back({p, hw * 1.25}); }
    a.assign((size_t)W * H, 0.f);
    const double soft = 1.0 / PPU * 1.2;
    for (int y = 0; y < H; y++)
      for (int x = 0; x < W; x++) {
        const double gx = X0 + (x + 0.5) / PPU, gy = Y0 + (y + 0.5) / PPU;
        double best = 1e9;
        for (auto& [p, w] : st)
          for (size_t i = 0; i + 1 < p.size() || (p.size() == 2 && i == 0); i++) {
            auto [x0, y0] = p[i];
            auto [x1, y1] = p[std::min(i + 1, p.size() - 1)];
            double dx = x1 - x0, dy = y1 - y0, l2 = dx * dx + dy * dy;
            double t = l2 > 0 ? std::max(0.0, std::min(1.0, ((gx - x0) * dx + (gy - y0) * dy) / l2)) : 0;
            double d = std::hypot(gx - (x0 + t * dx), gy - (y0 + t * dy)) - w;
            best = std::min(best, d);
          }
        a[(size_t)y * W + x] = (float)std::max(0.0, std::min(1.0, 0.5 - best / soft));
      }
  }
  float Sample(double gx, double gy) const {  // glyph units
    double x = (gx - X0) * PPU - 0.5, y = (gy - Y0) * PPU - 0.5;
    if (x < 0 || y < 0 || x >= W - 1 || y >= H - 1) return 0;
    int x0 = (int)x, y0 = (int)y;
    float fx = (float)(x - x0), fy = (float)(y - y0);
    const float* p = &a[(size_t)y0 * W + x0];
    return (p[0] * (1 - fx) + p[1] * fx) * (1 - fy) + (p[W] * (1 - fx) + p[W + 1] * fx) * fy;
  }
};
inline LogoMask& LogoText() {
  static LogoMask m;
  if (m.W == 0) m.Build();
  return m;
}

inline void DrawLogo(Frame& f, double cx, double cy, double r, double beat, bool hover) {
  r *= 1 + 0.035 * beat + (hover ? 0.02 : 0);
  f.Radial(cx, cy, r * 1.55, [&](float t) { return Paint{col::Pink, (float)(0.22 * (1 - t) * (1 - t) * (0.8 + 0.5 * beat))}; });
  f.Disc(cx, cy, r * 1.04, col::White, 0.10f + 0.12f * (float)beat);
  f.Radial(cx, cy, r, [&](float t) { return Paint{Mix(Hex(0xff86c4), Hex(0xff4a9f), t * t), 1}; });
  f.Ring(cx, cy, r * 0.96, r * 0.06, col::White, 0.95f);
  f.Ring(cx, cy, r * 0.84, r * 0.012, col::White, 0.35f);
  // lettering, centred and scaled to ~1.4r wide
  const LogoMask& m = LogoText();
  const double k = 1.4 * r / 3.6;  // units per glyph unit
  const double gcx = 1.725, gcy = 0.5;
  const double tx = cx - gcx * k, ty = cy - gcy * k + 0.02 * r;
  const double bx0 = tx + LogoMask::X0 * k, bx1 = tx + LogoMask::X1 * k, by0 = ty + LogoMask::Y0 * k, by1 = ty + LogoMask::Y1 * k;
  f.Region(bx0, by0 + 0.0, bx1, by1 + 0.08 * r, [&](RGB& p, double ux, double uy) {
    float sh = m.Sample((ux - tx) / k, (uy - 0.035 * r - ty) / k);
    if (sh > 0.002f) p = Mix(p, RGB{120, 20, 70}, sh * 0.35f);
    float c = m.Sample((ux - tx) / k, (uy - ty) / k);
    if (c > 0.002f) p = Mix(p, RGB{255, 255, 255}, c);
  });
}

// Volume readout (Ctrl+Up/Down, mouse wheel in play), shown for a moment under the toolbar.
inline void DrawVolumeToast(App& app, Frame& f) {
  const double age = NowS() - app.volShownAt;
  if (age > 1.5) return;
  const double w = 300, x1 = f.wu - 24, x0 = x1 - w, y0 = f.UY(4), y1 = y0 + 46;
  f.Shadow(x0, y0, x1, y1, 10, 0, 8, col::Black, 0.5f);
  f.ShapeSolid(x0, y0, x1, y1, 10, 0, app.pal.Background4(), 0.97f);
  f.Text(x0 + 18, (y0 + y1) / 2, "Volume", col::White, T_BOLD);
  const double bx0 = x0 + 18 + 9 * f.CellW(), bx1 = x1 - 62, yc = (y0 + y1) / 2;
  f.ShapeSolid(bx0, yc - 4, bx1, yc + 4, 4, 0, app.pal.Background6(), 1);
  f.ShapeSolid(bx0, yc - 4, std::max(bx0 + 8, bx0 + (bx1 - bx0) * app.set.master), yc + 4, 4, 0, app.pal.Highlight1(), 1);
  f.Text(x1 - 16, yc, std::to_string((int)std::lround(app.set.master * 100)) + "%", col::White, T_BOLD | T_RIGHT);
}

enum { ID_GEAR = 9100 };

inline void DrawToolbar(App& app, Frame& f, const std::string& right = "", bool gear = false) {
  const double h = f.UY(3);
  f.BoxPaint(0, 0, f.wu, h, [&](double, double y) { return Paint{{8, 10, 14}, (float)(0.86 - 0.2 * y / h)}; });
  f.Box(0, h - 1, f.wu, h, app.pal.Dark3(), 0.9f);
  f.Disc(26, h / 2, 11, col::Pink, 1);
  f.Ring(26, h / 2, 6, 2.2, col::White, 1);
  f.Text(48, h / 2, "tsu!", col::White, T_BOLD);
  // ruleset selector: only osu!standard is implemented
  const char* rs[] = {"standard", "taiko", "catch", "mania"};
  double x = 48 + 8 * f.CellW();
  for (int i = 0; i < 4; i++) {
    double w = (std::string(rs[i]).size() + 2) * f.CellW();
    if (i == 0) {
      f.Box(x - 4, 0, x + w - 4, h - 1, col::Pink, 0.18f);
      f.Box(x - 4, h - 4, x + w - 4, h - 1, col::Pink, 1);
      f.Text(x + f.CellW() - 4, h / 2, rs[i], col::White, T_BOLD);
    } else {
      f.Text(x + f.CellW() - 4, h / 2, rs[i], app.pal.Dark1(), T_DIM);
    }
    x += w + 6;
  }
  std::string r = right.empty() ? Clock() : right + "   " + Clock();
  f.Text(f.wu - 16, h / 2, r, app.pal.Light2(), T_RIGHT);
  if (gear) {
    const double gx = f.wu - 16 - (Frame::TextCells(r) + 3) * f.CellW();
    f.Text(gx, h / 2, "⚙", app.pal.Light2(), T_BOLD);
    f.AddHot(gx - 12, 0, gx + 2 * f.CellW() + 8, h, ID_GEAR);
  }
  DrawVolumeToast(app, f);
}

struct FooterBtn {
  const char* icon;
  const char* label;
  RGB accent;
  int id;
  bool lit = false;
};

// Bottom bar: Back button + accent buttons. Returns nothing; registers hot regions with the given ids.
inline void DrawFooter(App& app, Frame& f, const std::vector<FooterBtn>& btns, int backId, int hover, const std::string& rightText = "") {
  const double y0 = f.hu - 50;
  f.BoxPaint(0, y0, f.wu, f.hu, [&](double, double y) { return Paint{app.pal.Dark6(), (float)(0.88 + 0.1 * (y - y0) / 50)}; });
  f.Box(0, y0, f.wu, y0 + 1.5, app.pal.Dark3(), 0.9f);
  // back
  {
    bool h = hover == backId;
    RGB a = Hex(0xde31ae), b = Hex(0xff86dd);
    f.Shape(-30, y0 + 8, 112, f.hu - 4, 9, kShear, [&](double x, double) { return Paint{Mix(a, b, h ? 0.55f : (float)Clamp01((x + 30) / 142.0) * 0.25f), 1}; });
    f.Text(36, y0 + 27, "◀ Back", col::White, T_BOLD);
    f.AddHot(-30, y0, 122, f.hu, backId);
  }
  double x = 140;
  for (auto& b : btns) {
    const double w = std::max(118.0, (Frame::TextCells(b.label) + 6) * f.CellW());
    bool h = hover == b.id;
    f.Shape(x, y0 + 8, x + w, f.hu - 4, 9, kShear, [&](double, double y) {
      return Paint{Mix(app.pal.Background4(), app.pal.Background2(), h || b.lit ? 0.7f : 0.0f), 0.97f};
    });
    f.Box(x + w / 2 - 36, f.hu - 9, x + w / 2 + 36, f.hu - 5, b.accent, 1);
    f.Text(x + 14, y0 + 24, b.icon, b.accent, T_BOLD);
    f.Text(x + 14 + 2 * f.CellW(), y0 + 24, b.label, col::White, T_BOLD);
    f.AddHot(x - 10, y0 + 6, x + w + 10, f.hu - 2, b.id);
    x += w + 8;
  }
  if (!rightText.empty()) f.Text(f.wu - 200, y0 + 27, rightText, app.pal.Light4(), T_RIGHT);
}

// A coloured sheared button (main menu / pause menu).
inline void DrawBigButton(Frame& f, double x0, double y0, double x1, double y1, RGB c, const std::string& label, bool sel, bool enabled = true) {
  RGB base = enabled ? c : RGB{70, 74, 86};
  f.Shadow(x0, y0, x1, y1, 10, kShear, sel ? 14 : 8, base, sel ? 0.7f : 0.3f);
  f.Shape(x0, y0, x1, y1, 10, kShear, [&](double, double y) {
    float t = (float)((y - y0) / (y1 - y0));
    return Paint{Mix(base * (sel ? 1.05f : 0.78f), base * (sel ? 0.8f : 0.55f), t), 1};
  });
  if (sel) f.Shape(x0, y0, x1, y1, 10, kShear, [&](double, double) { return Paint{col::White, 0.85f}; }, 2.2);
  f.Text((x0 + x1) / 2, (y0 + y1) / 2, label, enabled ? col::White : RGB{150, 154, 166}, T_BOLD | T_CENTER);
}
