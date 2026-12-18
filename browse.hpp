// browse.hpp — in-game beatmap browser, after lazer's beatmap listing: search a public mirror, see the covers,
// listen to the preview, download and install a set, then jump straight into song select with it.
//
// All network work runs on worker threads (net.hpp); the UI thread only polls their results.
#pragma once
#include <deque>

#include "select.hpp"

enum class BrowseOut { Back, Quit, OpenInSelect };
struct BrowseResult {
  BrowseOut out = BrowseOut::Back;
};

// One download queue for the whole program (the browser and multiplayer rooms share it).
inline net::Downloader& Downloads(App& app) {
  static net::Downloader dl(app.mapsDir);
  return dl;
}

namespace br {

enum Ids : int {
  ID_BACK = 1, ID_SEARCH, ID_STATUS, ID_SORT, ID_VIDEO, ID_PREVIEW, ID_TAB_ONLINE, ID_TAB_LOCAL, ID_DOWNLOAD, ID_RETRY,
  ID_CARD = 1000, ID_DIFF = 3000, ID_LOCAL = 5000, ID_PANEL = 9000
};

struct Opt { const char* label; const char* value; };
inline const Opt kStatus[] = {{"Ranked", "1"}, {"Loved", "4"}, {"Qualified", "3"}, {"Any", ""}};
inline const Opt kSort[] = {{"Relevance", ""}, {"Most played", "play_count:desc"}, {"Favourites", "favourite_count:desc"}, {"Newest", "ranked_date:desc"}, {"Title", "title:asc"}};

inline RGB StatusColour(const std::string& s) {
  if (s == "ranked" || s == "approved") return Hex(0xb2ff66);
  if (s == "loved") return Hex(0xff66aa);
  if (s == "qualified") return Hex(0x66ccff);
  if (s == "pending") return Hex(0xffd966);
  return Hex(0x9aa0b0);
}

inline std::string Compact(int n) {
  char b[24];
  if (n >= 1000000) snprintf(b, sizeof b, "%.1fM", n / 1e6);
  else if (n >= 10000) snprintf(b, sizeof b, "%dk", n / 1000);
  else if (n >= 1000) snprintf(b, sizeof b, "%.1fk", n / 1e3);
  else snprintf(b, sizeof b, "%d", n);
  return b;
}

// ── background work ──

struct SearchJob {
  net::Proc proc;
  std::atomic<bool> done{false};
  bool ok = false;
  std::string err, mirror;
  std::vector<net::SetInfo> sets;
  int gen = 0, offset = 0;
};

// Cover art: downloaded once into ~/.cache/tsu/covers, decoded to the size a card needs on a worker thread.
class Covers {
 public:
  Covers() : pool_(3) {}
  // Returns the decoded image if ready, else queues it and returns null.
  std::shared_ptr<const Img> Get(int id, const std::string& url, int W, int H, double par) {
    if (W < 4 || H < 4) return nullptr;
    const std::string key = std::to_string(id) + ":" + std::to_string(W) + "x" + std::to_string(H);
    std::lock_guard<std::mutex> l(mu_);
    auto it = ready_.find(key);
    if (it != ready_.end()) return it->second;
    if (pending_.count(key) || failed_.count(key)) return nullptr;
    pending_.insert(key);
    pool_.Post([this, key, id, url, W, H, par] {
      auto img = std::make_shared<Img>();
      bool ok = false;
      if (AllowedUrl(url)) {
        std::error_code ec;
        const std::string dir = net::CacheDir() + "/covers", path = dir + "/" + std::to_string(id) + ".jpg";
        fs::create_directories(dir, ec);
        if (!fs::exists(path, ec) || fs::file_size(path, ec) < 200) {
          net::Mirror any{"covers", "", true, false};
          auto a = net::CurlBase(any);
          a.insert(a.end(), {"--max-time", "20", "--max-filesize", "4000000", "-o", path + ".part", url});
          if (net::Run(a) == 0 && fs::file_size(path + ".part", ec) > 200) fs::rename(path + ".part", path, ec);
          else fs::remove(path + ".part", ec);
        }
        if (fs::exists(path, ec)) ok = LoadImg(path, W, H, *img, 0, par);
      }
      std::lock_guard<std::mutex> l(mu_);
      pending_.erase(key);
      if (ok) {
        if (ready_.size() > 160) ready_.clear();
        ready_[key] = img;
      } else failed_.insert(key);
    });
    return nullptr;
  }
  void Reset() {  // terminal resized: sizes changed
    std::lock_guard<std::mutex> l(mu_);
    ready_.clear();
    failed_.clear();
  }

 private:
  static bool AllowedUrl(const std::string& u) {  // only ppy's public cover CDN, only https
    return u.rfind("https://assets.ppy.sh/", 0) == 0 && u.find('\'') == std::string::npos;
  }
  std::mutex mu_;
  std::map<std::string, std::shared_ptr<const Img>> ready_;
  std::set<std::string> pending_, failed_;
  net::Pool pool_;
};

inline std::vector<std::string> FindOsz() {
  std::vector<std::pair<fs::file_time_type, std::string>> v;
  const char* h = getenv("HOME");
  std::error_code ec;
  for (const char* d : {"/Downloads", "/Desktop"}) {
    fs::path dir = std::string(h ? h : ".") + d;
    if (!fs::exists(dir, ec)) continue;
    for (auto& e : fs::directory_iterator(dir, ec))
      if (e.is_regular_file(ec) && e.path().extension() == ".osz") v.push_back({e.last_write_time(ec), e.path().string()});
  }
  std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
  std::vector<std::string> out;
  for (auto& p : v) out.push_back(p.second);
  return out;
}

}  // namespace br

inline BrowseResult BrowseScreen(App& app, bool startLocal = false) {
  using namespace br;
  const Palette& pal = app.pal;
  BrowseResult result;

  // ── state ──
  std::string query;
  int statusIdx = 0, sortIdx = 0, sel = 0, diffSel = 0;
  bool local = startLocal, noVideo = false, autoPreview = !app.noAudio;
  std::vector<net::SetInfo> results;
  std::shared_ptr<SearchJob> job;
  net::Pool searchPool(1);
  int gen = 0;
  bool hasMore = false, dirty = true, loaded = false;
  double dirtyAt = -1, t = 0;
  std::string searchErr, toast;
  double toastT = 0;
  Smooth scroll, panelFade;
  net::Downloader& dl = Downloads(app);  // downloads keep running if you leave the browser
  std::set<int> installed;
  std::set<std::string> libMd5;
  Covers covers;
  std::vector<std::string> osz = FindOsz();
  int localSel = 0;
  std::shared_ptr<std::atomic<int>> importing;  // local import: 0 idle, 1 running
  int previewId = 0, previewPosted = 0;
  double previewSince = 0;
  std::atomic<int> previewWant{0};
  net::Pool previewPool(1);
  std::vector<Hot> lastHot;
  double lastU = 1;
  int hover = -1;
  const auto mirrors = net::Mirrors();

  auto rebuildInstalled = [&] {
    installed.clear();
    libMd5.clear();
    for (auto& m : app.maps) {
      if (m.bm.setId > 0) installed.insert(m.bm.setId);
      if (!m.bm.md5.empty()) libMd5.insert(m.bm.md5);
    }
  };
  rebuildInstalled();
  // a set counts as installed by id, or by the checksum of any of its difficulties (maps imported by hand have no id)
  auto inLib = [&](const net::SetInfo& s) {
    if (installed.count(s.id)) return true;
    for (auto& d : s.diffs) if (!d.checksum.empty() && libMd5.count(d.checksum)) return true;
    return false;
  };
  auto say = [&](const std::string& s) { toast = s; toastT = 3.2; };

  auto startSearch = [&](bool more) {
    if (job) job->proc.Cancel();
    auto j = std::make_shared<SearchJob>();
    j->gen = more ? gen : ++gen;
    j->offset = more ? (int)results.size() : 0;
    job = j;
    const std::string q = query, status = kStatus[statusIdx].value;
    std::string sort = kSort[sortIdx].value;
    if (sort.empty() && q.empty()) sort = "play_count:desc";  // nothing typed: show what people play
    searchPool.Post([j, q, status, sort, mirrors] {
      std::string firstErr;
      for (const net::Mirror& m : mirrors) {
        std::string body, err;
        if (j->proc.cancelled) break;
        if (net::Get(m, m.SearchUrl(q, j->offset, 20, status, sort), body, err, &j->proc) && net::ParseSets(body, j->sets, err)) {
          j->ok = true;
          j->mirror = m.name;
          break;
        }
        if (firstErr.empty()) firstErr = err;
        j->sets.clear();
      }
      j->err = firstErr;
      j->done = true;
    });
    if (!more) { hasMore = false; searchErr.clear(); }
    dirty = false;
    loaded = true;
  };

  auto startDownload = [&](const net::SetInfo& s) {
    if (inLib(s)) return;
    dl.Start(s, noVideo);
  };
  auto openInSelect = [&](const net::SetInfo& s) -> bool {
    for (int i = 0; i < (int)app.maps.size(); i++)
      if (app.maps[i].bm.setId == s.id || std::any_of(s.diffs.begin(), s.diffs.end(), [&](const net::Diff& d) { return !d.checksum.empty() && d.checksum == app.maps[i].bm.md5; })) { g_selMem.mapIdx = i; g_selMem.query.clear(); return true; }
    return false;
  };
  auto activateCard = [&]() {
    if (sel < 0 || sel >= (int)results.size()) return;
    const net::SetInfo& s = results[sel];
    if (inLib(s)) { if (openInSelect(s)) { result.out = BrowseOut::OpenInSelect; } }
    else startDownload(s);
  };
  app.input.SetFast(nullptr);
  app.input.Clear();
  app.pres.Invalidate();
  app.lastFrame = 0;

  // local imports run on a detached thread; this is their rendezvous
  struct LocalImport { std::atomic<int> state{0}; std::mutex mu; std::string dir, err; };
  auto li = std::make_shared<LocalImport>();
  auto runLocalImport = [&](int i) {
    if (i < 0 || i >= (int)osz.size() || li->state == 1) return;
    li->state = 1;
    const std::string path = osz[i], mapsDir = app.mapsDir;
    std::thread([li, path, mapsDir] {
      std::string dir, err;
      const bool ok = net::InstallOsz(path, mapsDir, 0, "", fs::path(path).stem().string(), dir, err);
      { std::lock_guard<std::mutex> l(li->mu); li->dir = ok ? dir : ""; li->err = err; }
      li->state = ok ? 2 : 3;
    }).detach();
  };

  while (true) {
    const double fs0 = NowS();
    const double dt = app.Tick();
    t += dt;
    toastT -= dt;
    app.CheckResize();
    if (term::g_winch.load()) covers.Reset();

    // ── input ──
    InEvent e;
    while (app.input.Pop(e)) {
      if (e.kind == InEvent::MOUSE) {
        app.MousePx(e, app.mx, app.my);
        if (e.wheel && e.down) {
          const int step = (e.btn & 1) ? 1 : -1;
          if (local) localSel = std::max(0, std::min((int)osz.size() - 1, localSel + step));
          else if (!results.empty()) { sel = std::max(0, std::min((int)results.size() - 1, sel + step)); diffSel = 0; }
        } else if (!e.motion && !e.wheel && e.down && e.btn == 0) {
          const int id = HitTestHot(lastHot, lastU, app.mx, app.my);
          if (id == ID_BACK) { result.out = BrowseOut::Back; goto done; }
          else if (id == ID_TAB_ONLINE) local = false;
          else if (id == ID_TAB_LOCAL) { local = true; osz = FindOsz(); localSel = 0; }
          else if (id == ID_STATUS) { statusIdx = (statusIdx + 1) % 4; dirty = true; dirtyAt = t; }
          else if (id == ID_SORT) { sortIdx = (sortIdx + 1) % 5; dirty = true; dirtyAt = t; }
          else if (id == ID_VIDEO) noVideo = !noVideo;
          else if (id == ID_PREVIEW) { autoPreview = !autoPreview; if (!autoPreview) { previewWant = 0; app.preview.Stop(); } previewPosted = 0; }
          else if (id == ID_RETRY) { startSearch(false); }
          else if (id == ID_DOWNLOAD) activateCard();
          else if (id >= ID_CARD && id < ID_DIFF) { int i = id - ID_CARD; if (i == sel) activateCard(); else { sel = i; diffSel = 0; } }
          else if (id >= ID_DIFF && id < ID_LOCAL) diffSel = id - ID_DIFF;
          else if (id >= ID_LOCAL && id < ID_PANEL) { localSel = id - ID_LOCAL; runLocalImport(localSel); }
          if (result.out == BrowseOut::OpenInSelect) goto done;
        }
        continue;
      }
      if (e.ev == 3) continue;
      const int k = e.key;
      if ((e.mods & 4) && (k == 'c' || k == 'C')) { result.out = BrowseOut::Quit; goto done; }
      if (k == K_ESC) {
        if (!local && !query.empty()) { query.clear(); dirty = true; dirtyAt = t; }
        else { result.out = BrowseOut::Back; goto done; }
      } else if (k == K_F4) {
        local = !local;
        if (local) { osz = FindOsz(); localSel = 0; }
      } else if (local) {
        if (k == K_UP && !osz.empty()) localSel = (localSel + (int)osz.size() - 1) % (int)osz.size();
        else if (k == K_DOWN && !osz.empty()) localSel = (localSel + 1) % (int)osz.size();
        else if (k == K_ENTER) runLocalImport(localSel);
      } else if (k == K_ENTER) {
        if (dirty || results.empty()) startSearch(false);
        else { activateCard(); if (result.out == BrowseOut::OpenInSelect) goto done; }
      } else if (k == K_UP) { if (sel > 0) { sel--; diffSel = 0; } }
      else if (k == K_DOWN) { if (sel + 1 < (int)results.size()) { sel++; diffSel = 0; } }
      else if (k == K_PGUP) { sel = std::max(0, sel - 5); diffSel = 0; }
      else if (k == K_PGDN) { sel = std::max(0, std::min((int)results.size() - 1, sel + 5)); diffSel = 0; }
      else if (k == K_HOME) { sel = 0; diffSel = 0; }
      else if (k == K_LEFT) { if (sel < (int)results.size() && diffSel > 0) diffSel--; }
      else if (k == K_RIGHT) { if (sel < (int)results.size() && diffSel + 1 < (int)results[sel].diffs.size()) diffSel++; }
      else if (k == K_TAB) { sortIdx = (sortIdx + 1) % 5; dirty = true; dirtyAt = t; }
      else if (k == K_F1) { statusIdx = (statusIdx + 1) % 4; dirty = true; dirtyAt = t; }
      else if (k == K_F2) noVideo = !noVideo;
      else if (k == K_F3) { autoPreview = !autoPreview; if (!autoPreview) { previewWant = 0; app.preview.Stop(); } previewPosted = 0; }
      else if (k == K_BACKSPACE) {
        if (!query.empty()) {  // remove one UTF-8 character
          do query.pop_back(); while (!query.empty() && ((unsigned char)query.back() & 0xC0) == 0x80);
          dirty = true; dirtyAt = t;
        }
      } else if (!(e.mods & 6) && query.size() < 120 && ((k >= 32 && k < 127) || (k >= 0xA0 && k < 0x110000 && !(k >= 1001 && k <= 1030)))) {
        if (k < 128) query += (char)k;
        else if (k < 0x800) { query += (char)(0xC0 | (k >> 6)); query += (char)(0x80 | (k & 63)); }
        else if (k < 0x10000) { query += (char)(0xE0 | (k >> 12)); query += (char)(0x80 | ((k >> 6) & 63)); query += (char)(0x80 | (k & 63)); }
        else { query += (char)(0xF0 | (k >> 18)); query += (char)(0x80 | ((k >> 12) & 63)); query += (char)(0x80 | ((k >> 6) & 63)); query += (char)(0x80 | (k & 63)); }
        dirty = true; dirtyAt = t;
      }
    }

    // ── background results ──
    if (!local && dirty && dirtyAt >= 0 && t - dirtyAt > 0.45) startSearch(false);
    if (!local && !loaded) startSearch(false);
    if (job && job->done) {
      auto j = job;
      job.reset();
      if (j->gen == gen) {
        if (j->ok) {
          if (j->offset == 0) { results.clear(); sel = 0; diffSel = 0; }
          for (auto& s : j->sets) results.push_back(std::move(s));
          hasMore = j->sets.size() >= 15 || (j->offset == 0 && false);
          searchErr.clear();
        } else {
          if (j->offset == 0) results.clear();
          searchErr = j->err.empty() ? "search failed" : j->err;
          hasMore = false;
        }
      }
    }
    if (!local && hasMore && !job && !results.empty() && sel + 6 >= (int)results.size()) startSearch(true);
    if (local && li->state >= 2) {
      std::string d, er;
      { std::lock_guard<std::mutex> l(li->mu); d = li->dir; er = li->err; }
      const int st = li->state;
      li->state = 0;
      if (st == 2) {
        int n = app.AddSetFromDir(d, &g_selMem.mapIdx);
        rebuildInstalled();
        say("Imported " + std::to_string(n) + " difficulties");
      } else say("Import failed: " + er);
    }
    // finished downloads join the library (also ones that completed while the browser was closed)
    for (auto& d : dl.All()) {
      if (d->imported) continue;
      if (d->state == net::Download::Done) {
        d->imported = true;
        int n = app.AddSetFromDir(d->Dir(), &g_selMem.mapIdx);
        rebuildInstalled();
        installed.insert(d->setId);
        say(n ? "Installed " + d->artist + " - " + d->title : "Installed, but no playable osu!standard difficulties were found");
      } else if (d->state == net::Download::Failed) {
        d->imported = true;
        say(d->Err());
      }
    }

    // ── preview of the selected set ──
    if (!local && autoPreview && sel < (int)results.size()) {
      const net::SetInfo& s = results[sel];
      if (s.id != previewId) { previewId = s.id; previewSince = t; }
      if (t - previewSince > 0.7 && previewPosted != s.id) {
        previewPosted = s.id;
        previewWant = s.id;
        std::string url = mirrors[0].PreviewUrl(s.id);
        if (url.empty() && s.previewUrl.rfind("https://b.ppy.sh/preview/", 0) == 0) url = s.previewUrl;
        const net::Mirror m0 = mirrors[0];
        const int id = s.id;
        previewPool.Clear();
        previewPool.Post([&app, &previewWant, id, url, m0] {
          if (url.empty() || previewWant != id) return;
          std::error_code ec;
          const std::string dir = net::CacheDir() + "/preview", path = dir + "/" + std::to_string(id) + ".mp3";
          fs::create_directories(dir, ec);
          if (!fs::exists(path, ec) || fs::file_size(path, ec) < 1000) {
            auto a = net::CurlBase(m0);
            a.insert(a.end(), {"--max-time", "20", "--max-filesize", "6000000", "-o", path + ".part", url});
            if (net::Run(a) == 0 && fs::file_size(path + ".part", ec) > 1000) fs::rename(path + ".part", path, ec);
            else { fs::remove(path + ".part", ec); return; }
          }
          if (previewWant == id) app.preview.RequestFile(path);
        });
      }
    }

    // ── draw ──
    Frame f(app.cv, *app.scr, app.avg, app.L);
    const double cw = f.CellW(), chh = f.CellH();
    const double par = app.SubPixelAspect();
    const double listTop = f.UY(9), listBot = f.hu - 56;
    const bool wide = f.wu >= 1100;
    const double panelX0 = wide ? f.wu * 0.60 : f.wu + 10;

    std::shared_ptr<const Img> bigBg;
    if (!local && sel < (int)results.size())
      bigBg = covers.Get(results[sel].id, results[sel].cover, app.cv.W, app.cv.H, par);
    if (bigBg) f.Backdrop(*bigBg, 0.33f, {18, 22, 30}, {10, 12, 18});
    else f.Backdrop(Img{}, 1, {20, 24, 34}, {10, 12, 18});
    f.BoxPaint(0, 0, f.wu, f.hu, [&](double, double y) { return Paint{col::Black, (float)(0.25 + 0.3 * y / f.hu)}; });

    // header: tabs + search + filters
    {
      const double ty = f.UY(3) + chh * 1.1;
      auto tab = [&](double x, const char* label, bool on, int id) {
        const double w = (Frame::TextCells(label) + 4) * cw;
        f.Shape(x, ty - chh * 0.8, x + w, ty + chh * 0.8, 8, 0, [&](double, double) { return Paint{on ? pal.Colour3() : pal.Background4(), on ? 1.f : 0.9f}; });
        f.Text(x + w / 2, ty, label, col::White, (on ? T_BOLD : T_DIM) | T_CENTER);
        f.AddHot(x, ty - chh * 0.8, x + w, ty + chh * 0.8, id);
        return x + w + 8;
      };
      double x = 24;
      x = tab(x, "Online", !local, ID_TAB_ONLINE);
      x = tab(x, "Downloads folder", local, ID_TAB_LOCAL);
      f.Text(x + 14, ty, local ? "Import .osz packs you already have" : "Search public mirrors, download, play", pal.Light4(), T_DIM);
    }
    if (!local) {
      const double sy0 = f.UY(5) + 2, sy1 = f.UY(8) - 2, sx0 = 24, sx1 = std::min(f.wu * 0.58, 760.0);
      f.Shape(sx0, sy0, sx1, sy1, 8, 0, [&](double, double) { return Paint{pal.Background6(), 0.95f}; });
      f.Shape(sx0, sy0, sx1, sy1, 8, 0, [&](double, double) { return Paint{pal.Highlight1(), 0.8f}; }, 1.6);
      const bool caret = std::fmod(t, 1.0) < 0.55;
      if (query.empty()) f.Text(sx0 + 24, (sy0 + sy1) / 2, "type to search — title, artist, mapper, tags…", pal.Dark1(), T_DIM);
      else f.Text(sx0 + 24, (sy0 + sy1) / 2, query + (caret ? "▏" : " "), col::White, T_BOLD, sx1 - sx0 - 60);
      f.AddHot(sx0, sy0, sx1, sy1, ID_SEARCH);
      double x = sx1 + 14;
      auto chip = [&](const std::string& label, const std::string& val, int id) {
        const double w = (Frame::TextCells(label) + Frame::TextCells(val) + 5) * cw, h = chh * 1.5, yc = (sy0 + sy1) / 2;
        const bool hv = hover == id;
        f.Shape(x, yc - h / 2, x + w, yc + h / 2, 8, 0, [&](double, double) { return Paint{Mix(pal.Background4(), pal.Background2(), hv ? 0.8f : 0), 0.97f}; });
        f.Text(x + cw * 1.5, yc, label, pal.Light4(), 0);
        f.Text(x + cw * (2.5 + Frame::TextCells(label)), yc, val + " ▾", col::White, T_BOLD);
        f.AddHot(x, yc - h / 2, x + w, yc + h / 2, id);
        x += w + 8;
      };
      chip("Status", kStatus[statusIdx].label, ID_STATUS);
      chip("Sort", kSort[sortIdx].label, ID_SORT);
      char cnt[48];
      snprintf(cnt, sizeof cnt, "%zu loaded%s", results.size(), job ? "  ⟳" : "");
      f.Text(f.wu - 24, (sy0 + sy1) / 2, cnt, pal.Light4(), T_RIGHT);
    }

    if (!local) {
      // ── result cards ──
      const double cardH = chh * 5, pitch = cardH + 7;
      const double cardX1 = wide ? panelX0 - 26 : f.wu - 18, cardX0 = 8;
      const double half = (listBot - listTop) / 2, total = (double)results.size() * pitch;
      const double want = std::max(half, std::min(std::max(half, total - half), sel * pitch + pitch / 2));
      const double sc = scroll.To(want, dt, 12);
      for (int i = 0; i < (int)results.size(); i++) {
        const double y0 = listTop + 6 + i * pitch - (sc - half), y1 = y0 + cardH;
        if (y1 < listTop - 4 || y0 > listBot + 4) continue;
        const net::SetInfo& s = results[i];
        const bool isSel = i == sel, hov = hover == ID_CARD + i;
        const double xo = isSel ? 0 : 22 + (hov ? -8 : 0);
        const double x0 = cardX0 + xo, x1 = cardX1 + xo * 0.2;
        const int cardW = std::max(8, (int)((x1 - x0) * f.u / app.cv.pw)), cardHpx = std::max(4, (int)(cardH * f.u / app.cv.ph));
        auto cov = covers.Get(s.id, s.cover, cardW, cardHpx, par);
        RGB edge = isSel ? Hex(0x4ebfff) : col::Black;
        f.Shadow(x0, y0, x1, y1, 10, 0, isSel ? 10 : 5, edge, isSel ? 0.7f : 0.3f);
        f.Shape(x0, y0, x1, y1, 10, 0, [&](double ux, double uy) {
          float a = (float)Clamp01((ux - x0) / (x1 - x0));
          RGB base = Mix(pal.Background5(), pal.Background4(), a);
          if (cov && cov->ok()) {
            int ix = std::min(cov->W - 1, std::max(0, (int)((ux - x0) / (x1 - x0) * cov->W)));
            int iy = std::min(cov->H - 1, std::max(0, (int)((uy - y0) / (y1 - y0) * cov->H)));
            base = Mix(base, cov->px[(size_t)iy * cov->W + ix] * (isSel ? 0.62f : 0.5f), Clamp01(a * 1.3 - 0.25) * 0.95f);
          }
          if (hov || isSel) base = Mix(base, col::White, hov ? 0.10f : 0.06f);
          return Paint{base, 1};
        });
        if (isSel) f.Shape(x0, y0, x1, y1, 10, 0, [&](double, double) { return Paint{Hex(0x4ebfff), 0.9f}; }, 2);
        f.Box(x0 + 8, y0 + 12, x0 + 12, y1 - 12, StatusColour(s.status), 0.95f);
        auto rowC = [&](double r) { return y0 + (r + 0.5) * chh; };
        auto vis = [&](double r) { return rowC(r) - chh * 0.5 >= listTop && rowC(r) + chh * 0.5 <= listBot; };  // text must not spill over the header / footer
        const double tx = x0 + 28, cr = x1 - 22;
        if (vis(1)) f.Text(tx, rowC(1), s.title, col::White, T_BOLD, cr - tx - 140);
        if (vis(2)) f.Text(tx, rowC(2), s.artist, pal.Light1(), 0, cr - tx - 140);
        if (vis(3.7)) f.Text(tx, rowC(3.7), "mapped by " + s.creator, pal.Light2(), 0, (cr - tx) * 0.45);
        if (vis(1)) sel::StarPill(f, cr, rowC(1), s.MaxStars());
        double dx = cr - 2 * cw * (double)s.diffs.size();
        for (auto& d : s.diffs) { if (vis(2.3)) f.Text(dx, rowC(2.3), "●", StarColour(d.stars), T_BOLD); dx += 2 * cw; }
        // state, bottom right
        std::string st;
        RGB sc2 = pal.Light3();
        auto d = dl.Find(s.id);
        if (inLib(s)) { st = "✓ installed"; sc2 = Hex(0xb2ff66); }
        else if (d && d->state != net::Download::Failed) {
          const long long tot = d->total, got = d->got;
          if (d->state == net::Download::Extracting) st = "installing…";
          else if (tot > 0) { char b[48]; snprintf(b, sizeof b, "%d%%  %.1f / %.1f MB", (int)(100.0 * got / tot), got / 1e6, tot / 1e6); st = b; }
          else st = "starting…";
          sc2 = Hex(0xffd966);
          if (tot > 0 && d->state == net::Download::Fetching) {
            const double bw = 170, bx1 = cr, bx0 = bx1 - bw, by = rowC(4.1), bh = 5;
            f.ShapeSolid(bx0, by - bh / 2, bx1, by + bh / 2, bh / 2, 0, pal.Background6(), 0.95f);
            f.ShapeSolid(bx0, by - bh / 2, bx0 + std::max(bh, bw * (double)got / tot), by + bh / 2, bh / 2, 0, Hex(0xffd966), 1);
          }
        } else if (d) { st = "✗ failed — Enter to retry"; sc2 = Hex(0xff6666); }
        else { char b[64]; snprintf(b, sizeof b, "%s  ·  %s plays", s.status.c_str(), Compact(s.plays).c_str()); st = b; }
        if (vis(3.4)) f.Text(cr, rowC(3.4), st, sc2, T_RIGHT | (inLib(s) ? T_BOLD : 0), (cr - tx) * 0.55);
        f.AddHot(x0, std::max(y0, listTop), x1, std::min(y1, listBot), ID_CARD + i);
      }
      if (results.empty()) {
        const double cy = (listTop + listBot) / 2;
        if (!searchErr.empty()) {
          f.Text(f.wu * (wide ? 0.3 : 0.5), cy - 10, "Couldn't load beatmaps", col::White, T_BOLD | T_CENTER);
          f.Text(f.wu * (wide ? 0.3 : 0.5), cy + 14, searchErr, Hex(0xff8888), T_CENTER, f.wu * 0.55);
          f.Text(f.wu * (wide ? 0.3 : 0.5), cy + 38, "Check your connection, then click here or press Enter to retry.", pal.Light4(), T_CENTER | T_DIM, f.wu * 0.55);
          f.AddHot(f.wu * 0.1, cy - 30, f.wu * (wide ? 0.5 : 0.9), cy + 50, ID_RETRY);
        } else if (job || dirty) f.Text(f.wu * (wide ? 0.3 : 0.5), cy, "Searching…", pal.Light3(), T_CENTER);
        else f.Text(f.wu * (wide ? 0.3 : 0.5), cy, "No beatmaps found.", pal.Light3(), T_CENTER);
      }
      // fade list edges under the header / footer
      f.BoxPaint(0, listTop - 6, panelX0 - 10, listTop + 24, [&](double, double y) { return Paint{{10, 12, 18}, (float)(0.8 * (1 - (y - (listTop - 6)) / 30))}; });

      // ── detail panel ──
      if (wide && sel < (int)results.size()) {
        const net::SetInfo& s = results[sel];
        const double px0 = panelX0, px1 = f.wu - 22, py0 = listTop + 4, py1 = listBot;
        f.Shadow(px0, py0, px1, py1, 12, 0, 12, col::Black, 0.5f);
        f.Shape(px0, py0, px1, py1, 12, 0, [&](double, double) { return Paint{pal.Background5(), 0.96f}; });
        const double ix0 = px0 + 22, ix1 = px1 - 22, imH = std::min(150.0, (py1 - py0) * 0.28);
        const int dW = std::max(8, (int)((ix1 - ix0) * f.u / app.cv.pw)), dH = std::max(4, (int)(imH * f.u / app.cv.ph));
        auto big = covers.Get(s.id, s.cover, dW, dH, par);
        f.Shape(ix0, py0 + 18, ix1, py0 + 18 + imH, 10, 0, [&](double ux, double uy) {
          RGB base = pal.Background3();
          if (big && big->ok()) {
            int x = std::min(big->W - 1, std::max(0, (int)((ux - ix0) / (ix1 - ix0) * big->W)));
            int y = std::min(big->H - 1, std::max(0, (int)((uy - (py0 + 18)) / imH * big->H)));
            base = big->px[(size_t)y * big->W + x];
          }
          float fade = (float)Clamp01(((py0 + 18 + imH) - uy) / (imH * 0.5));
          return Paint{Mix(base * 0.55f, base, fade), 1};
        });
        double y = py0 + 18 + imH + chh * 1.1;
        const double tw = ix1 - ix0;
        f.Text(ix0, y, s.title, col::White, T_BOLD, tw);
        y += chh * 1.05;
        f.Text(ix0, y, s.artist, pal.Light1(), 0, tw);
        y += chh * 1.15;
        f.Text(ix0, y, "mapped by " + s.creator, pal.Light2(), 0, tw);
        y += chh * 1.5;
        {
          double cx = ix0;
          const double cyc = y;
          const double bw = (Frame::TextCells(s.status) + 3) * cw, bh = chh * 1.15;
          f.ShapeSolid(cx, cyc - bh / 2, cx + bw, cyc + bh / 2, bh / 2, 0, StatusColour(s.status), 1);
          f.Text(cx + bw / 2, cyc, s.status, RGB{15, 15, 20}, T_BOLD | T_CENTER);
          cx += bw + 10;
          char b[96];
          snprintf(b, sizeof b, "♥ %s   ▶ %s   %.0f bpm   %s%s", Compact(s.fav).c_str(), Compact(s.plays).c_str(), s.bpm, Mmss(s.Length() * 1000.0).c_str(), s.video ? "   ▣ video" : "");
          f.Text(cx, cyc, b, pal.Light3(), 0, ix1 - cx);
        }
        y += chh * 1.9;
        if (!s.source.empty()) { f.Text(ix0, y, "from " + s.source, pal.Light4(), T_DIM, tw); y += chh * 1.7; }
        // difficulties
        f.Text(ix0, y + chh * 0.4, "Difficulties", pal.Light2(), T_BOLD);
        f.Box(ix0, y + chh * 1.0, ix1, y + chh * 1.0 + 1.5, pal.Dark3(), 0.9f);
        y += chh * 1.8;
        const double dlBtnH = chh * 2.4, listEnd = py1 - dlBtnH - 28;
        const int maxRows = std::max(1, (int)((listEnd - y) / (chh * 2)));
        const int nd = (int)s.diffs.size();
        int first = std::max(0, std::min(diffSel - maxRows / 2, nd - maxRows));
        for (int i = first; i < nd && i < first + maxRows; i++) {
          const net::Diff& d = s.diffs[i];
          const double ry = y + (i - first) * chh * 2 + chh * 0.6;
          const bool on = i == diffSel;
          if (on) f.ShapeSolid(ix0 - 6, ry - chh * 0.7, ix1 + 6, ry + chh * 0.7, 6, 0, pal.Colour4(), 0.8f);
          f.Text(ix0 + 4, ry, "●", StarColour(d.stars), T_BOLD);
          f.Text(ix0 + 4 + 2 * cw, ry, d.version, on ? col::White : pal.Light1(), on ? T_BOLD : 0, tw * 0.5);
          char b[48];
          snprintf(b, sizeof b, "CS%.1f AR%.1f OD%.1f HP%.1f", d.cs, d.ar, d.od, d.hp);
          f.Text(ix1 - 11 * cw, ry, b, pal.Light4(), T_RIGHT | T_DIM, tw * 0.4);
          sel::StarPill(f, ix1, ry, d.stars);
          f.AddHot(ix0 - 6, ry - chh * 0.7, ix1 + 6, ry + chh * 0.7, ID_DIFF + i);
        }
        if (nd > maxRows) f.Text(ix1, listEnd + chh * 0.3, std::to_string(nd) + " difficulties — ←/→ to browse", pal.Light4(), T_RIGHT | T_DIM);
        // download / open button
        {
          auto d = dl.Find(s.id);
          std::string label = "Download";
          RGB c = Hex(0x66b30a);
          bool en = true;
          if (inLib(s)) { label = "Installed — play it"; c = Hex(0x5e3fba); }
          else if (d && d->state == net::Download::Fetching) {
            char b[48];
            const long long tot = d->total, got = d->got;
            if (tot > 0) snprintf(b, sizeof b, "Downloading… %d%%", (int)(100.0 * got / tot)); else snprintf(b, sizeof b, "Downloading…");
            label = b; c = Hex(0xe6a800); en = false;
          } else if (d && (d->state == net::Download::Queued)) { label = "Queued…"; c = Hex(0xe6a800); en = false; }
          else if (d && d->state == net::Download::Extracting) { label = "Installing…"; c = Hex(0xe6a800); en = false; }
          else if (d && d->state == net::Download::Failed) { label = "Retry download"; c = Hex(0xcc2244); }
          const double by1 = py1 - 16, by0 = by1 - dlBtnH;
          DrawBigButton(f, ix0, by0, ix1, by1, c, label, hover == ID_DOWNLOAD && en, en);
          if (en) f.AddHot(ix0, by0, ix1, by1, ID_DOWNLOAD);
          f.Text(ix0, by0 - chh * 0.55, std::string(noVideo ? "no video" : "full download incl. video") + "  ·  F2 toggles", pal.Light4(), T_DIM);
        }
        f.AddHot(px0, py0, px1, py1, ID_PANEL);
      }
    } else {
      // ── local .osz files ──
      const double pw = std::min(900.0, f.wu - 60), x0 = (f.wu - pw) / 2;
      f.Text(x0, f.UY(6) + chh * 0.5, osz.empty() ? "No .osz files found in ~/Downloads or ~/Desktop." : "Pick a downloaded pack and press Enter.", pal.Light3(), 0);
      const int maxRows = std::max(1, (int)((listBot - f.UY(8)) / 38));
      int first = std::max(0, std::min(localSel - maxRows / 2, (int)osz.size() - maxRows));
      for (int i = first; i < (int)osz.size() && i < first + maxRows; i++) {
        const double y0 = f.UY(8) + (i - first) * 38, y1 = y0 + 32;
        const bool s = i == localSel || hover == ID_LOCAL + i;
        f.Shape(x0, y0, x0 + pw, y1, 8, 0, [&](double, double) { return Paint{Mix(pal.Background3(), pal.Colour3(), s ? 0.55f : 0), 0.97f}; });
        f.Text(x0 + 24, (y0 + y1) / 2, fs::path(osz[i]).filename().string(), col::White, s ? T_BOLD : 0, pw - 60);
        f.AddHot(x0, y0, x0 + pw, y1, ID_LOCAL + i);
      }
      if (li->state == 1) f.Text(f.wu / 2, listBot - 20, "importing…", Hex(0xffd966), T_BOLD | T_CENTER);
    }

    // footer
    {
      std::vector<FooterBtn> btns;
      if (!local) {
        btns.push_back({"▣", noVideo ? "Video: off" : "Video: on", Hex(0x66ccff), ID_VIDEO, noVideo});
        btns.push_back({"♪", autoPreview ? "Preview: on" : "Preview: off", Hex(0xb2ff66), ID_PREVIEW, autoPreview});
      }
      char right[96];
      snprintf(right, sizeof right, "%s", local ? "F4 online" : (std::string("via ") + mirrors[0].name + "  ·  F1 status · Tab sort · F4 local").c_str());
      DrawFooter(app, f, btns, ID_BACK, hover, right);
    }
    DrawToolbar(app, f, "browse");
    if (toastT > 0) {
      const double w = (Frame::TextCells(toast) + 8) * cw, x = f.wu / 2 - w / 2, y = f.hu - 100;
      f.Shadow(x, y - 20, x + w, y + 20, 10, 0, 8, col::Black, 0.5f);
      f.ShapeSolid(x, y - 20, x + w, y + 20, 10, 0, pal.Background4(), 0.98f);
      f.ShapeSolid(x, y - 20, x + w, y + 20, 10, 0, pal.Highlight1(), 0.9f, 1.4);
      f.Text(f.wu / 2, y, toast, col::White, T_BOLD | T_CENTER);
    }
    f.End();
    lastHot = f.hot;
    lastU = f.u;
    int h = app.mx >= 0 ? HitTestHot(f.hot, f.u, app.mx, app.my) : -1;
    hover = (h == ID_PANEL || h == ID_SEARCH) ? -1 : h;
    app.Present();
    app.Sleep(fs0);
  }
done:
  if (job) job->proc.Cancel();
  previewWant = 0;
  previewPool.Clear();
  app.preview.Stop();
  return result;
}
