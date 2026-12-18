// select.hpp — song select, modelled on osu!lazer's SongSelect (Screens/SelectV2 + Screens/Select):
// beatmap wedge + details + local ranking on the left, sheared carousel panels on the right,
// search / sort header, and the footer with Mods / Random / Options.
#pragma once
#include <cctype>

#include "app.hpp"
#include "lb.hpp"
#include "osuapi.hpp"
#include "replay.hpp"
#include "settings.hpp"

struct SelMem {
  int mapIdx = 0;
  std::string query;
  int sort = 0, group = 0;
};
inline SelMem g_selMem;

struct SelResult {
  int mapIdx = -1;
  bool back = false, quit = false;
  std::string replay;  // non-empty: watch this replay file of the selected map
};

namespace sel {

enum Ids : int { ID_BACK = 1, ID_MODS, ID_RANDOM, ID_OPTIONS, ID_LOGO, ID_SORT, ID_SEARCH, ID_GROUP, ID_FAV, ID_DELYES, ID_DELNO, ID_SET = 1000, ID_DIFF = 2000, ID_MODCARD = 3000, ID_MODCLOSE = 3900, ID_SCORE = 4000 };

inline const char* kSortNames[] = {"Artist", "Title", "Difficulty", "Mapper", "Date Added", "BPM", "Length", "Rank"};
inline const char* kGroupNames[] = {"None", "Artist", "Title", "Mapper", "Difficulty", "BPM", "Length", "Date Added", "Rank", "Favourites"};
inline constexpr int kNumSorts = 8, kNumGroups = 10;

inline std::string Lower(std::string s) {
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  return s;
}

struct Moded {
  double cs, ar, od, hp;
};
inline Moded ModedDiff(const Beatmap& b, unsigned mods) {
  Moded m{b.cs, b.ar, b.od, b.hp};
  if (mods & M_EZ) { m.cs *= .5; m.ar *= .5; m.od *= .5; m.hp *= .5; }
  if (mods & M_HR) { m.cs = std::min(10.0, m.cs * 1.3); m.ar = std::min(10.0, m.ar * 1.4); m.od = std::min(10.0, m.od * 1.4); m.hp = std::min(10.0, m.hp * 1.4); }
  const double rate = ModRate(mods);
  if (rate != 1.0) {  // DT/HT: show AR / OD as they effectively play in real time
    const double pre = (m.ar > 5 ? 1200 - 150 * (m.ar - 5) : 1200 + 120 * (5 - m.ar)) / rate;
    m.ar = pre > 1200 ? (1800 - pre) / 120 : 5 + (1200 - pre) / 150;
    const double w = (80 - 6 * m.od) / rate;
    m.od = (80 - w) / 6;
  }
  return m;
}

// ── search: plain words plus filters such as  stars>5  ar=9  bpm>=180  length<120  is:fav  rank=s  artist=camellia ──
enum class Fld { Stars, Ar, Cs, Od, Hp, Bpm, Length, Is, Rank, Artist, Title, Creator, Diff, Source, Tag };
struct Cond {
  Fld f = Fld::Stars;
  int op = 0;  // 0 =  1 <  2 <=  3 >  4 >=  5 !=
  double num = 0, tol = 0.005;
  std::string str;
};
struct Query {
  std::vector<std::string> words;
  std::vector<Cond> conds;
};

inline bool ParseNum(const std::string& v, Fld f, double& out, double& tol) {
  if (v.empty()) return false;
  size_t dot = v.find('.');
  tol = 0.5 * std::pow(10.0, dot == std::string::npos ? 0 : -(double)(v.size() - dot - 1));
  if (f == Fld::Length) {  // 3:20, 200, 200s, 3m
    const size_t c = v.find(':');
    char* end = nullptr;
    if (c != std::string::npos) { out = atof(v.substr(0, c).c_str()) * 60 + atof(v.substr(c + 1).c_str()); tol = 0.5; return true; }
    out = strtod(v.c_str(), &end);
    if (end == v.c_str()) return false;
    if (*end == 'm') out *= 60;
    tol = 0.5;
    return true;
  }
  char* end = nullptr;
  out = strtod(v.c_str(), &end);
  return end != v.c_str() && *end == 0;
}

inline Query ParseQuery(const std::string& text) {
  Query q;
  std::vector<std::string> toks;
  std::string cur;
  bool quoted = false;
  for (char c : text) {
    if (c == '"') { quoted = !quoted; continue; }
    if (c == ' ' && !quoted) { if (!cur.empty()) toks.push_back(cur); cur.clear(); }
    else cur += c;
  }
  if (!cur.empty()) toks.push_back(cur);
  static const std::map<std::string, Fld> keys = {
      {"stars", Fld::Stars}, {"star", Fld::Stars}, {"sr", Fld::Stars}, {"ar", Fld::Ar}, {"cs", Fld::Cs}, {"od", Fld::Od}, {"hp", Fld::Hp},
      {"bpm", Fld::Bpm}, {"length", Fld::Length}, {"len", Fld::Length}, {"is", Fld::Is}, {"rank", Fld::Rank},
      {"artist", Fld::Artist}, {"title", Fld::Title}, {"creator", Fld::Creator}, {"mapper", Fld::Creator}, {"author", Fld::Creator},
      {"diff", Fld::Diff}, {"difficulty", Fld::Diff}, {"version", Fld::Diff}, {"source", Fld::Source}, {"tag", Fld::Tag}, {"tags", Fld::Tag}};
  for (const std::string& raw : toks) {
    const std::string t = Lower(raw);
    const size_t p = t.find_first_of("<>=!:");
    if (p == std::string::npos || p == 0) { q.words.push_back(t); continue; }
    auto kit = keys.find(t.substr(0, p));
    if (kit == keys.end()) { q.words.push_back(t); continue; }
    size_t e = p;
    int op = 0;
    if (t[e] == '<') { op = 1; e++; if (e < t.size() && t[e] == '=') { op = 2; e++; } }
    else if (t[e] == '>') { op = 3; e++; if (e < t.size() && t[e] == '=') { op = 4; e++; } }
    else if (t[e] == '!') { if (e + 1 < t.size() && t[e + 1] == '=') { op = 5; e += 2; } else { q.words.push_back(t); continue; } }
    else if (t[e] == '=') { e++; if (e < t.size() && t[e] == '=') e++; }
    else e++;  // ':'
    const std::string val = t.substr(e);
    if (val.empty()) continue;  // still typing "stars>" — do not filter yet
    Cond c;
    c.f = kit->second;
    c.op = op;
    const bool numeric = c.f <= Fld::Length;
    if (numeric) { if (!ParseNum(val, c.f, c.num, c.tol)) continue; }
    else c.str = val;
    q.conds.push_back(c);
  }
  return q;
}

inline bool HasText(const Query& q, const MapSet& s, const App& app) {
  if (q.words.empty()) return true;
  std::string hay = Lower(s.title + " " + s.artist + " " + s.creator + " " + s.source + " " + s.tags);
  for (int mi : s.maps) hay += " " + Lower(app.maps[mi].bm.version);
  for (auto& w : q.words)
    if (hay.find(w) == std::string::npos) return false;
  return true;
}

// Does this difficulty satisfy every filter? (AR/CS/OD/HP/stars/BPM/length are shown as they play with the chosen mods.)
inline bool MapPasses(const Query& q, const App& app, const MapSet& set, const MapEntry& m) {
  const Beatmap& b = m.bm;
  const double rate = ModRate(app.mods);
  for (const Cond& c : q.conds) {
    if (c.f <= Fld::Length) {
      double v = 0;
      switch (c.f) {
        case Fld::Stars: v = StarsFor(m, app.mods); break;
        case Fld::Ar: v = ModedDiff(b, app.mods).ar; break;
        case Fld::Cs: v = ModedDiff(b, app.mods).cs; break;
        case Fld::Od: v = ModedDiff(b, app.mods).od; break;
        case Fld::Hp: v = ModedDiff(b, app.mods).hp; break;
        case Fld::Bpm: v = b.bpm * rate; break;
        default: v = b.LengthMs() / 1000.0 / rate; break;
      }
      bool ok = true;
      switch (c.op) {
        case 0: ok = std::fabs(v - c.num) <= c.tol; break;
        case 1: ok = v < c.num; break;
        case 2: ok = v <= c.num + c.tol; break;
        case 3: ok = v > c.num; break;
        case 4: ok = v >= c.num - c.tol; break;
        default: ok = std::fabs(v - c.num) > c.tol; break;
      }
      if (!ok) return false;
      continue;
    }
    bool ok = true;
    if (c.f == Fld::Is) {
      const bool played = BestScores().count(ScoreKey(b)) > 0;
      if (c.str == "fav" || c.str == "favourite" || c.str == "favorite" || c.str == "favourites") ok = app.IsFav(set);
      else if (c.str == "played") ok = played;
      else if (c.str == "unplayed" || c.str == "new") ok = !played;
    } else if (c.f == Fld::Rank) {
      auto it = BestScores().find(ScoreKey(b));
      ok = it != BestScores().end() && Lower(it->second.rank) == c.str;
    } else {
      const std::string& hay = c.f == Fld::Artist ? b.artist : c.f == Fld::Title ? b.title : c.f == Fld::Creator ? b.creator
                               : c.f == Fld::Diff ? b.version : c.f == Fld::Source ? b.source : b.tags;
      ok = Lower(hay).find(c.str) != std::string::npos;
    }
    if (c.op == 5) ok = !ok;
    if (!ok) return false;
  }
  return true;
}

inline std::string Commas(long v) {
  std::string s = std::to_string(v), o;
  int n = 0;
  for (int i = (int)s.size() - 1; i >= 0; i--) {
    o.insert(o.begin(), s[i]);
    if (++n % 3 == 0 && i > 0) o.insert(o.begin(), ',');
  }
  return o;
}

struct View {
  std::vector<int> sets;          // filtered + sorted + grouped indices into App::sets
  std::vector<int> firstDiff;     // per entry: the first difficulty that passes the filters
  std::vector<std::string> group; // per entry: its group heading ("" = ungrouped)
};

}  // namespace sel

struct SelectScreenState {
  sel::View view;
  int vSet = 0, diff = 0;  // selected position in view / difficulty within set
  std::string query;
  int sortMode = 0, groupMode = 0;
  sel::Query q;      // parsed search
  int matchMaps = 0; // difficulties passing the filters
  bool confirmDel = false;  // asking before deleting the selected beatmap
  std::string toast; double toastT = 0;
  Smooth scroll;
  bool modsOpen = false;
  int modCursor = 0;
  std::vector<Hot> lastHot;
  int hover = -1;
  std::string boardKey;
  std::vector<ScoreRec> board;
  std::vector<char> boardReplay;  // board[i] has a replay file
  int boardSrc = 0;  // ranking panel source: 0 local, 1 tsu server, 2 osu! (official, read-only)
  double t = 0;
  BgFade bgf;
};

inline void RebuildView(App& app, SelectScreenState& st, int keepMapIdx) {
  const sel::Query q = sel::ParseQuery(st.query);
  st.q = q;
  st.matchMaps = 0;
  struct Row { int si, fd; std::string gk, gl, sk; };
  std::vector<Row> rows;
  const long now = (long)time(nullptr);
  auto num = [](double v, bool desc = false) {  // sortable text for a number
    char b[40];
    snprintf(b, sizeof b, "%016.4f", desc ? 1e11 - v : v);
    return std::string(b);
  };
  auto initial = [](const std::string& t) {
    const char c = t.empty() ? '#' : (char)toupper((unsigned char)t[0]);
    return std::string(1, isalpha((unsigned char)c) ? c : '#');
  };
  auto rankIdx = [](const std::string& r) { return r == "SS" || r == "SSH" ? 0 : r == "S" || r == "SH" ? 1 : r == "A" ? 2 : r == "B" ? 3 : r == "C" ? 4 : r == "D" ? 5 : 9; };
  static const char* kRankNames[] = {"SS", "S", "A", "B", "C", "D", "", "", "", "Unplayed"};
  for (int i = 0; i < (int)app.sets.size(); i++) {
    const MapSet& s = app.sets[i];
    if (!sel::HasText(q, s, app)) continue;
    int fd = -1;
    for (int d = 0; d < (int)s.maps.size() && fd < 0; d++)
      if (sel::MapPasses(q, app, s, app.maps[s.maps[d]])) fd = d;
    if (fd < 0) continue;
    for (int d = fd; d < (int)s.maps.size(); d++) st.matchMaps += sel::MapPasses(q, app, s, app.maps[s.maps[d]]);
    // set-level numbers (hardest difficulty / first BPM / longest map / best rank)
    const double stars = app.maps[s.maps.back()].stars, bpm = app.maps[s.maps.front()].bm.bpm;
    double len = 0;
    int best = 9;
    for (int mi : s.maps) {
      len = std::max(len, app.maps[mi].bm.LengthMs() / 1000.0);
      auto it = BestScores().find(ScoreKey(app.maps[mi].bm));
      if (it != BestScores().end()) best = std::min(best, rankIdx(it->second.rank));
    }
    Row r{i, fd, "", "", ""};
    switch (st.sortMode) {
      case 1: r.sk = sel::Lower(s.title); break;
      case 2: r.sk = num(stars); break;
      case 3: r.sk = sel::Lower(s.creator) + sel::Lower(s.title); break;
      case 4: r.sk = num((double)s.added, true); break;
      case 5: r.sk = num(bpm); break;
      case 6: r.sk = num(len); break;
      case 7: r.sk = num(best); break;
      default: r.sk = sel::Lower(s.artist) + sel::Lower(s.title);
    }
    char b[64];
    switch (st.groupMode) {
      case 1: r.gl = initial(s.artist); r.gk = r.gl; break;
      case 2: r.gl = initial(s.title); r.gk = r.gl; break;
      case 3: r.gl = s.creator; r.gk = sel::Lower(s.creator); break;
      case 4: { const int n = (int)std::floor(stars); snprintf(b, sizeof b, n >= 10 ? "10+ stars" : "%d - %d stars", n, n + 1); r.gl = b; r.gk = num(n); break; }
      case 5: { const int n = bpm < 60 ? 0 : bpm >= 300 ? 12 : (int)((bpm - 60) / 20) + 1;
                if (n == 0) r.gl = "Under 60 BPM"; else if (n == 12) r.gl = "300+ BPM"; else { snprintf(b, sizeof b, "%d - %d BPM", 40 + n * 20, 60 + n * 20); r.gl = b; }
                r.gk = num(n); break; }
      case 6: { const int n = len < 60 ? 0 : len < 120 ? 1 : len < 180 ? 2 : len < 240 ? 3 : len < 300 ? 4 : len < 600 ? 5 : 6;
                static const char* nm[] = {"Under 1 minute", "1 - 2 minutes", "2 - 3 minutes", "3 - 4 minutes", "4 - 5 minutes", "5 - 10 minutes", "10+ minutes"};
                r.gl = nm[n]; r.gk = num(n); break; }
      case 7: { const long age = now - s.added; const int n = age < 86400 ? 0 : age < 7 * 86400 ? 1 : age < 30 * 86400 ? 2 : age < 90 * 86400 ? 3 : 4;
                static const char* nm[] = {"Today", "Last week", "Last month", "Last 3 months", "Older"};
                r.gl = nm[n]; r.gk = num(n); break; }
      case 8: r.gl = kRankNames[best]; r.gk = num(best); break;
      case 9: { const bool fav = app.IsFav(s); r.gl = fav ? "Favourites" : "Everything else"; r.gk = fav ? "0" : "1"; break; }
      default: break;
    }
    rows.push_back(std::move(r));
  }
  std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.gk != b.gk ? a.gk < b.gk : a.sk < b.sk; });
  st.view.sets.clear(); st.view.firstDiff.clear(); st.view.group.clear();
  for (auto& r : rows) { st.view.sets.push_back(r.si); st.view.firstDiff.push_back(r.fd); st.view.group.push_back(r.gl); }
  st.vSet = 0; st.diff = st.view.firstDiff.empty() ? 0 : st.view.firstDiff[0];
  if (keepMapIdx >= 0 && keepMapIdx < (int)app.maps.size()) {
    const int si = app.maps[keepMapIdx].set;
    for (int v = 0; v < (int)st.view.sets.size(); v++)
      if (st.view.sets[v] == si) {
        st.vSet = v;
        const auto& mm = app.sets[si].maps;
        for (int d = 0; d < (int)mm.size(); d++) if (mm[d] == keepMapIdx) st.diff = d;
        // keep the same difficulty only while it still passes the filters
        if (!sel::MapPasses(q, app, app.sets[si], app.maps[mm[st.diff]])) st.diff = st.view.firstDiff[v];
      }
  } else if (!rows.empty()) {
    st.diff = st.view.firstDiff[0];
  }
}

inline bool DiffOk(const App& app, const SelectScreenState& st, int setIdx, int d) {
  const MapSet& s = app.sets[setIdx];
  return d >= 0 && d < (int)s.maps.size() && sel::MapPasses(st.q, app, s, app.maps[s.maps[d]]);
}

inline int SelectedMap(const App& app, const SelectScreenState& st) {
  if (st.view.sets.empty()) return -1;
  const MapSet& s = app.sets[st.view.sets[st.vSet]];
  return s.maps[std::min<int>(st.diff, (int)s.maps.size() - 1)];
}

// ───────────────────────── drawing pieces ─────────────────────────

namespace sel {

inline void StarPill(Frame& f, double xr, double yc, double stars, bool draw = true) {
  char b[24];
  snprintf(b, sizeof b, "★ %.2f", stars);
  const double w = (Frame::TextCells(b) + 2) * f.CellW(), h = f.CellH() * 1.15;
  if (!draw) return;
  f.ShapeSolid(xr - w, yc - h / 2, xr, yc + h / 2, h / 2, 0, StarColour(stars), 1);
  f.Text(xr - w / 2, yc, b, StarTextColour(stars), T_BOLD | T_CENTER);
}

inline void Chip(Frame& f, double& x, double yc, const std::string& label, const std::string& value, const Palette& pal, RGB accent) {
  const double cw = f.CellW();
  const double w = (Frame::TextCells(label) + Frame::TextCells(value) + 4) * cw, h = f.CellH() * 1.2;
  f.ShapeSolid(x, yc - h / 2, x + w, yc + h / 2, h / 2, 0, pal.Background3(), 0.95f);
  f.Text(x + cw * 1.2, yc, label, pal.Light4(), 0);
  f.Text(x + cw * (1.2 + Frame::TextCells(label) + 1), yc, value, col::White, T_BOLD);
  (void)accent;
  x += w + 6;
}

inline void StatBar(Frame& f, const Palette& pal, double x0, double x1, double yc, const char* label, double v, double vmax, RGB fill, double labelW) {
  char b[16];
  snprintf(b, sizeof b, "%.1f", v);
  f.Text(x0, yc, label, pal.Light3(), 0);
  const double bx0 = x0 + labelW, bx1 = x1 - 6 * f.CellW(), h = f.CellH() * 0.5;
  f.ShapeSolid(bx0, yc - h / 2, bx1, yc + h / 2, h / 2, 0, pal.Background6(), 0.95f);
  const double fw = std::max(h, (bx1 - bx0) * std::min(1.0, v / vmax));
  f.Shape(bx0, yc - h / 2, bx0 + fw, yc + h / 2, h / 2, 0, [&](double x, double) { return Paint{Mix(fill * 0.75f, fill, (float)((x - bx0) / std::max(1.0, fw))), 1}; });
  f.Text(x1, yc, b, col::White, T_BOLD | T_RIGHT);
}

}  // namespace sel

inline void DrawSelect(App& app, SelectScreenState& st, Frame& f, double dt) {
  using namespace sel;
  const Palette& pal = app.pal;
  const int rows = app.L.rows;
  const int mi = SelectedMap(app, st);
  const MapEntry* cur = mi >= 0 ? &app.maps[mi] : nullptr;

  app.PaintBackdrop(f, st.bgf, cur ? &cur->bm : nullptr, dt, 0.5f, {18, 22, 30}, {10, 12, 18});
  // lazer's side gradients: black 0.3->0 over the left 60%, 0->0.5 over the right
  f.BoxPaint(0, 0, f.wu, f.hu, [&](double x, double) {
    float l = x < f.wu * 0.6 ? 0.3f * (float)(1 - x / (f.wu * 0.6)) : 0.f;
    float r = x > f.wu * 0.5 ? 0.5f * (float)((x - f.wu * 0.5) / (f.wu * 0.5)) : 0.f;
    return Paint{col::Black, l + r};
  });

  const int footRow = (int)std::floor((f.hu - 50) / f.CellH());  // first row of the footer
  const int vp0 = 11, vp1 = footRow;  // carousel viewport rows [vp0, vp1)
  auto rowY = [&](double r) { return f.UY(0) + r * f.CellH(); };
  auto rowC = [&](double r) { return rowY(r) + f.CellH() / 2; };

  // ── carousel ──
  {
    struct It { bool isSet; int v, d, rows, at; bool hdr = false; };
    std::vector<It> items;
    int acc = 0, selRow = 0, selRows = 4;
    for (int v = 0; v < (int)st.view.sets.size(); v++) {
      if (!st.view.group[v].empty() && (v == 0 || st.view.group[v] != st.view.group[v - 1])) {
        items.push_back({false, v, 0, 3, acc, true});  // group heading
        acc += 3;
      }
      items.push_back({true, v, 0, 6, acc});
      if (v == st.vSet) selRow = acc;
      acc += 6;
      if (v == st.vSet) {
        const MapSet& s = app.sets[st.view.sets[v]];
        for (int d = 0; d < (int)s.maps.size(); d++) {
          if (d != st.diff && !DiffOk(app, st, st.view.sets[v], d)) continue;  // hidden by the filters
          if (d == st.diff) { selRow = acc; selRows = 4; }
          items.push_back({false, v, d, 4, acc});
          acc += 4;
        }
      }
    }
    const double vpC = (vp0 + vp1) / 2.0;
    const double target = selRow + selRows / 2.0;
    double sc = st.scroll.To(target, dt, 11);
    const double panelW = std::min(600.0, f.wu * 0.47);
    const double rightEdge = f.wu + 22;
    for (const It& it : items) {
      int r0 = (int)std::floor(vpC + (it.at - sc) + 0.5);
      if (r0 + it.rows <= vp0 - 1 || r0 >= vp1 + 1) continue;
      if (it.hdr) {  // group heading: label + count + a rule, right-aligned like the cards
        int n = 0;
        for (int w = it.v; w < (int)st.view.sets.size() && st.view.group[w] == st.view.group[it.v]; w++) n++;
        const double dn2 = (r0 + 1.5 - vpC) / ((vp1 - vp0) / 2.0), hx1 = rightEdge + 40 * dn2 * dn2 - 40, hx0 = hx1 - panelW + 60;
        char cnt[24];
        snprintf(cnt, sizeof cnt, "%d", n);
        if (r0 + 1 >= vp0 && r0 + 1 < vp1) {
          f.Text(hx0, rowC(r0 + 1), st.view.group[it.v], pal.Highlight1(), T_BOLD, hx1 - hx0 - 80);
          f.Text(std::min(hx1, f.wu - 24), rowC(r0 + 1), cnt, pal.Light4(), T_RIGHT);
          f.BoxPaint(hx0, rowY(r0 + 2) - 2, std::min(hx1, f.wu - 24), rowY(r0 + 2), [&](double, double) { return Paint{pal.Highlight1(), 0.35f}; });
        }
        continue;
      }
      const bool isSelSet = it.isSet && it.v == st.vSet;
      const bool isSelDiff = !it.isSet && it.d == st.diff;
      const double cc = r0 + it.rows / 2.0;
      const double dn = (cc - vpC) / ((vp1 - vp0) / 2.0);
      double xoff = 40 * dn * dn;
      if (it.isSet) xoff += isSelSet ? 0 : 26;
      else xoff += isSelDiff ? 8 : 22;
      const int id = it.isSet ? ID_SET + it.v : ID_DIFF + it.d;
      const bool hov = st.hover == id;
      if (hov) xoff -= 8;
      const double y0 = rowY(r0) + 3, y1 = rowY(r0 + it.rows) - 3;
      const double x1 = rightEdge + xoff, x0 = x1 - (it.isSet ? panelW : panelW - 26);
      const double cr = std::min(x1 - 30, f.wu - 18 + (hov ? -8 : 0));  // content right edge stays on-screen
      auto put = [&](int row, double ux, const std::string& s, RGB c, int fl = 0, double maxU = 0) {
        if (row < vp0 || row >= vp1) return;
        f.Text(ux, rowC(row), s, c, fl, maxU);
      };
      const double cy = (y0 + y1) / 2;
      if (it.isSet) {
        const MapSet& s = app.sets[st.view.sets[it.v]];
        const Beatmap& b0 = app.maps[s.maps.front()].bm;
        const Img* sbg = app.BackdropIf(b0);  // null while a worker thread is still decoding it
        const float sfade = (float)Clamp01(app.BackdropAge(b0) / 0.35);
        RGB edge = isSelSet ? Hex(0x4ebfff) : col::Black;
        f.Shadow(x0, y0, x1, y1, 10, kShear, isSelSet ? 10 : 5, edge, isSelSet ? 0.75f : 0.35f);
        f.Shape(x0, y0, x1, y1, 10, kShear, [&](double ux, double uy) {
          float a = (float)Clamp01((ux - x0) / (x1 - x0));
          RGB base = Mix(pal.Background5(), pal.Background4(), a);
          if (sbg && sbg->ok()) {
            int ix = std::min(sbg->W - 1, std::max(0, (int)(ux * f.u / f.cv.pw))), iy = std::min(sbg->H - 1, std::max(0, (int)(uy * f.u / f.cv.ph)));
            RGB im = sbg->px[(size_t)iy * sbg->W + ix] * 0.8f;
            base = Mix(base, im, Clamp01(a * 1.25 - 0.2) * 0.92f * sfade);
          }
          if (hov || isSelSet) base = Mix(base, col::White, hov ? 0.10f : 0.06f);
          return Paint{base, 1};
        });
        if (isSelSet) f.Shape(x0, y0, x1, y1, 10, kShear, [&](double, double) { return Paint{Hex(0x4ebfff), 0.9f}; }, 2);
        const double tx = x0 + 34;
        put(r0 + 1, x0 + 14, isSelSet ? "▼" : "▶", pal.Background1(), T_BOLD);
        put(r0 + 1, tx, s.title, col::White, T_BOLD, cr - tx - 20);
        put(r0 + 2, tx, s.artist, pal.Light1(), 0, cr - tx - 20);
        put(r0 + 4, tx, "mapped by " + s.creator, pal.Light2(), 0, (cr - tx) * 0.5);
        const bool fav = app.IsFav(s);
        if (fav || isSelSet) put(r0 + 1, cr - 3 * f.CellW(), fav ? "♥" : "♡", fav ? Hex(0xff6699) : pal.Light4(), T_BOLD);
        double dx = cr - 2 * f.CellW() * (double)s.maps.size();
        for (int k = (int)s.maps.size() - 1; k >= 0; k--) {
          put(r0 + 4, dx, "●", StarColour(StarsFor(app.maps[s.maps[k]], app.mods)), T_BOLD);
          dx += 2 * f.CellW();
        }
        if (r0 + 1 >= vp0 && r0 < vp1) f.AddHot(x0, std::max(y0, rowY(vp0)), x1, std::min(y1, rowY(vp1)), id);
        if (isSelSet && r0 + 1 >= vp0 && r0 + 1 < vp1) f.AddHot(cr - 5 * f.CellW(), rowY(r0 + 1), cr, rowY(r0 + 2), ID_FAV);
      } else {
        const MapSet& s = app.sets[st.view.sets[it.v]];
        const MapEntry& m = app.maps[s.maps[it.d]];
        const double mst = StarsFor(m, app.mods);
        const RGB dc = StarColour(mst);
        f.Shadow(x0, y0, x1, y1, 10, kShear, isSelDiff ? 10 : 4, isSelDiff ? dc : col::Black, isSelDiff ? 0.6f : 0.3f);
        f.Shape(x0, y0, x1, y1, 10, kShear, [&](double ux, double uy) {
          float a = (float)Clamp01((ux - x0) / (x1 - x0));
          RGB base = Mix(pal.Background3(), pal.Background4(), a);
          base = Mix(base, dc, 0.25f * (1 - a));
          if (isSelDiff) base = Mix(base, dc, 0.5f * a + 0.1f);
          if (hov) base = Mix(base, col::White, 0.08f);
          const double edgeL = x0 - kShear * (uy - cy);
          if (ux - edgeL < 6) base = dc;
          return Paint{base, 1};
        });
        if (isSelDiff) f.Shape(x0, y0, x1, y1, 10, kShear, [&](double, double) { return Paint{Mix(dc, col::White, 0.5f), 0.95f}; }, 2);
        const double tx = x0 + 34;
        put(r0 + 1, tx, m.bm.version, col::White, T_BOLD, cr - tx - 150);
        put(r0 + 2, tx, "mapped by " + m.bm.creator, RGB{205, 210, 222}, 0, cr - tx - 150);
        if (r0 + 1 >= vp0 && r0 + 2 < vp1) {
          StarPill(f, cr, rowC(r0 + 1.5), mst, true);
          // best local rank
          auto bs = BestScores().find(ScoreKey(m.bm));
          if (bs != BestScores().end()) {
            const std::string& rk = bs->second.rank;
            const double bw = (rk.size() + 2) * f.CellW(), bx1 = cr - (Frame::TextCells("★ 0.00") + 2) * f.CellW() - 10;
            f.ShapeSolid(bx1 - bw, rowC(r0 + 1.5) - f.CellH() * 0.58, bx1, rowC(r0 + 1.5) + f.CellH() * 0.58, 6, 0, RankColour(rk), 1);
            f.Text(bx1 - bw / 2, rowC(r0 + 1.5), rk, {15, 15, 20}, T_BOLD | T_CENTER);
          }
        }
        if (r0 + 1 >= vp0 && r0 < vp1) f.AddHot(x0, std::max(y0, rowY(vp0)), x1, std::min(y1, rowY(vp1)), id);
      }
    }
    if (st.view.sets.empty()) {
      f.Text(f.wu - 330, rowC(vp0 + 6), "No matching beatmaps", pal.Light3(), T_BOLD | T_CENTER);
      f.Text(f.wu - 330, rowC(vp0 + 8), st.query.empty() ? "no maps yet — go Back and open Browse to download some" : "try a different search", pal.Light4(), T_CENTER);
    }
  }

  // ── left column ──
  if (cur) {
    const Beatmap& b = cur->bm;
    const double lw = std::min(f.wu * 0.47, 640.0);
    // title wedge
    {
      const int r0 = 4, r1 = 16;
      const double y0 = rowY(r0), y1 = rowY(r1) - 2;
      f.Shadow(-30, y0, lw, y1, 10, kShear, 8, col::Black, 0.4f);
      f.Shape(-30, y0, lw, y1, 10, kShear, [&](double, double y) {
        float t = (float)((y - y0) / (y1 - y0));
        return Paint{Mix(pal.Background5(), pal.Background6(), t), 0.97f};
      });
      const double lx = 30;
      f.ShapeSolid(lx, rowC(5) - f.CellH() * 0.6, lx + 9 * f.CellW(), rowC(5) + f.CellH() * 0.6, f.CellH() * 0.6, 0, pal.Background3(), 1);
      f.Text(lx + 4.5 * f.CellW(), rowC(5), "LOCAL", pal.Light3(), T_BOLD | T_CENTER);
      f.Text(lx, rowC(6) + 2, b.title, col::White, T_BOLD, lw - lx - 40);
      f.Text(lx, rowC(7) + 2, b.artist, pal.Light1(), 0, lw - lx - 40);
      // difficulty row
      {
        StarPill(f, lx + (Frame::TextCells("★ 0.00") + 2) * f.CellW(), rowC(9) + 4, StarsFor(*cur, app.mods));
        double dx = lx + (Frame::TextCells("★ 0.00") + 3) * f.CellW();
        f.Text(dx, rowC(9) + 4, b.version, col::White, T_BOLD, lw - dx - 40);
        f.Text(lx, rowC(10) + 6, "mapped by " + b.creator, pal.Light3(), 0, lw - lx - 40);
      }
      double x = lx;
      char buf[48];
      sel::Chip(f, x, rowC(12) + 2, "Length", Mmss(b.LengthMs() / ModRate(app.mods)), pal, col::Pink);
      snprintf(buf, sizeof buf, "%.0f", b.bpm * ModRate(app.mods));
      sel::Chip(f, x, rowC(12) + 2, "BPM", buf, pal, col::Pink);
      snprintf(buf, sizeof buf, "%zu", b.objs.size());
      sel::Chip(f, x, rowC(12) + 2, "Objects", buf, pal, col::Pink);
      x = lx;
      snprintf(buf, sizeof buf, "%d", b.CountKind(HitObject::Circle));
      sel::Chip(f, x, rowC(14), "Circles", buf, pal, col::Pink);
      snprintf(buf, sizeof buf, "%d", b.CountKind(HitObject::Slider));
      sel::Chip(f, x, rowC(14), "Sliders", buf, pal, col::Pink);
      snprintf(buf, sizeof buf, "%d", b.CountKind(HitObject::Spinner));
      sel::Chip(f, x, rowC(14), "Spinners", buf, pal, col::Pink);
    }
    // details wedge (difficulty bars)
    int nextRow = 17;
    if (rows >= 40) {
      const int r0 = nextRow, r1 = r0 + 9;
      const double y0 = rowY(r0), y1 = rowY(r1) - 2;
      f.Shape(-30, y0, lw, y1, 10, kShear, [&](double, double) { return Paint{pal.Background5(), 0.96f}; });
      const double lx = 30;
      f.Text(lx, rowC(r0 + 1), "Difficulty", pal.Light1(), T_BOLD);
      f.Text(lw - 50, rowC(r0 + 1), "~ = estimate", pal.Dark1(), T_RIGHT | T_DIM);
      Moded md = sel::ModedDiff(b, app.mods);
      const RGB hl = pal.Highlight1();
      const double lab = 16 * f.CellW();
      sel::StatBar(f, pal, lx, lw - 50, rowC(r0 + 3), "Circle Size", md.cs, 10, hl, lab);
      sel::StatBar(f, pal, lx, lw - 50, rowC(r0 + 4), "Approach Rate", md.ar, 10, hl, lab);
      sel::StatBar(f, pal, lx, lw - 50, rowC(r0 + 5), "Accuracy", md.od, 10, hl, lab);
      sel::StatBar(f, pal, lx, lw - 50, rowC(r0 + 6), "HP Drain", md.hp, 10, hl, lab);
      sel::StatBar(f, pal, lx, lw - 50, rowC(r0 + 7), "~ Star Rating", StarsFor(*cur, app.mods), 10, StarColour(StarsFor(*cur, app.mods)), lab);
      nextRow = r1 + 1;
    }
    // local ranking wedge
    if (footRow - nextRow >= 5) {
      const int r0 = nextRow, r1 = footRow - 1;
      const double y0 = rowY(r0), y1 = rowY(r1) - 2;
      f.Shape(-30, y0, lw, y1, 10, kShear, [&](double, double) { return Paint{pal.Background5(), 0.96f}; });
      const double lx = 30;
      f.Text(lx, rowC(r0 + 1), st.boardSrc == 2 ? "osu! Ranking" : st.boardSrc == 1 ? "tsu Server Ranking" : "Local Ranking", pal.Light1(), T_BOLD);
      f.Text(lw - 50, rowC(r0 + 1), std::string("F4 ") + (st.boardSrc == 0 ? "tsu" : st.boardSrc == 1 ? "osu!" : "local"), pal.Light4(), T_RIGHT);
      lb::Board ob;
      if (st.boardSrc && !st.boardKey.empty() && st.boardKey.compare(0, 4, "md5:") == 0)
        ob = st.boardSrc == 1 ? lb::Boards().Get(st.boardKey.substr(4)) : osuapi::Boards().Get(st.boardKey.substr(4));
      const int maxRows = (r1 - r0 - 2) / 3;
      if (st.boardSrc) {
        if (ob.state == lb::Board::Loading) f.Text(lx, rowC(r0 + 3), "loading…", pal.Light4(), 0);
        else if (ob.state == lb::Board::Failed) f.Text(lx, rowC(r0 + 3), ob.err, Hex(0xff8888), 0, lw - 60);
        else if (ob.top.empty()) f.Text(lx, rowC(r0 + 3), st.boardSrc == 1 ? "No scores on the server yet." : "No scores on osu! for this map.", pal.Light4(), 0);
        for (int i = 0; ob.state == lb::Board::Ready && i < std::min<int>(maxRows, (int)ob.top.size()); i++) {
          const lb::Entry& e = ob.top[i];
          const int rr = r0 + 2 + i * 3;
          const double ry0 = rowY(rr), ry1 = rowY(rr + 3) - 3;
          f.Shape(lx - 12, ry0, lw - 28, ry1, 8, kShear, [&](double, double) { return Paint{pal.Background3(), 0.95f}; });
          f.Text(lx, rowC(rr + 1), "#" + std::to_string(i + 1), pal.Light4(), T_BOLD);
          f.Text(lx + 5 * f.CellW(), rowC(rr + 1), e.name, col::White, T_BOLD, lw * 0.4);
          f.Text(lw - 50, rowC(rr + 1), Commas(e.score), col::White, T_BOLD | T_RIGHT);
          char b2[64];
          snprintf(b2, sizeof b2, "%s  %.2f%%  %dx", e.rank.c_str(), e.acc * 100, e.combo);
          f.Text(lx + 5 * f.CellW(), rowC(rr + 2) - 3, b2, pal.Light3(), 0);
          if (e.mods) f.Text(lw - 50, rowC(rr + 2) - 3, ModString(e.mods), pal.Highlight1(), T_BOLD | T_RIGHT);
        }
      } else if (st.board.empty()) {
        f.Text(lx, rowC(r0 + 3), "No scores yet — be the first!", pal.Light4(), 0);
      } else {
        for (int i = 0; i < std::min<int>(maxRows, (int)st.board.size()); i++) {
          const ScoreRec& sr = st.board[i];
          const int rr = r0 + 2 + i * 3;
          const double ry0 = rowY(rr), ry1 = rowY(rr + 3) - 3;
          f.Shape(lx - 12, ry0, lw - 28, ry1, 8, kShear, [&](double, double) { return Paint{pal.Background3(), 0.95f}; });
          f.Text(lx, rowC(rr + 1), "#" + std::to_string(i + 1), pal.Light4(), T_BOLD);
          RGB rc = RankColour(sr.rank);
          f.ShapeSolid(lx + 4 * f.CellW(), rowC(rr + 1) - f.CellH() * 0.6, lx + 4 * f.CellW() + (sr.rank.size() + 2) * f.CellW(), rowC(rr + 1) + f.CellH() * 0.6, 6, 0, rc, 1);
          f.Text(lx + 4 * f.CellW() + (sr.rank.size() + 2) * f.CellW() / 2, rowC(rr + 1), sr.rank, {15, 15, 20}, T_BOLD | T_CENTER);
          f.Text(lx + 12 * f.CellW(), rowC(rr + 1), Commas(sr.score), col::White, T_BOLD);
          if (i < (int)st.boardReplay.size() && st.boardReplay[i]) {  // a replay of this play is on disk: click to watch it
            f.Text(lw - 50, rowC(rr + 2) - 3, "▶ replay", st.hover == ID_SCORE + i ? col::White : pal.Light4(), T_RIGHT | T_BOLD);
            f.AddHot(lx - 12, ry0, lw - 28, ry1, ID_SCORE + i);
          }
          char b2[64];
          snprintf(b2, sizeof b2, "%.2f%%  %dx", sr.acc * 100, sr.combo);
          f.Text(lx + 12 * f.CellW(), rowC(rr + 2) - 3, b2, pal.Light3(), 0);
          if (sr.mods) f.Text(lw - 50, rowC(rr + 1), ModString(sr.mods), pal.Highlight1(), T_BOLD | T_RIGHT);
        }
      }
    }
  }

  // ── header: gradient + search + sort ──
  {
    const double hy1 = rowY(vp0 - 1) + 4;
    const double rx0 = f.wu - std::min(700.0, f.wu * 0.5);
    f.BoxPaint(rx0 - 40, f.UY(3), f.wu, hy1, [&](double x, double y) {
      float t = (float)((y - f.UY(3)) / (hy1 - f.UY(3)));
      return Paint{col::Black, 0.55f * (1 - 0.4f * t)};
    });
    // search box
    const double sx0 = rx0, sx1 = f.wu - 28, sy0 = rowY(4) + 3, sy1 = rowY(7) - 3;
    f.Shape(sx0, sy0, sx1, sy1, 8, kShear, [&](double, double) { return Paint{pal.Background6(), 0.95f}; });
    f.Shape(sx0, sy0, sx1, sy1, 8, kShear, [&](double, double) { return Paint{pal.Highlight1(), 0.8f}; }, 1.6);
    std::string q = st.query;
    const bool caret = std::fmod(st.t, 1.0) < 0.55;
    if (q.empty()) f.Text(sx0 + 28, rowC(5) + 3, "type to search  -  stars>5  bpm>180  length<120  ar=9  is:fav  rank=s", pal.Dark1(), T_DIM, sx1 - sx0 - 150);
    else f.Text(sx0 + 28, rowC(5) + 3, q + (caret ? "▏" : " "), col::White, T_BOLD, sx1 - sx0 - 140);
    char cnt[48];
    snprintf(cnt, sizeof cnt, "%d matches", st.matchMaps);
    f.Text(sx1 - 14, rowC(5) + 3, cnt, pal.Light4(), T_RIGHT);
    f.AddHot(sx0, sy0, sx1, sy1, ID_SEARCH);
    // sort / group
    const double dy = rowC(8) + 6;
    double x = sx0 + 6;
    auto chip = [&](const std::string& label, const std::string& val, int id) {
      const double w = (Frame::TextCells(label) + Frame::TextCells(val) + 5) * f.CellW(), h = f.CellH() * 1.5;
      bool hv = st.hover == id && id > 0;
      f.Shape(x, dy - h / 2, x + w, dy + h / 2, 8, kShear, [&](double, double) { return Paint{Mix(pal.Background4(), pal.Background2(), hv ? 0.8f : 0), 0.97f}; });
      f.Text(x + f.CellW() * 1.5, dy, label, pal.Light4(), 0);
      f.Text(x + f.CellW() * (2.5 + Frame::TextCells(label)), dy, val + " ▾", col::White, T_BOLD);
      if (id > 0) f.AddHot(x, dy - h / 2, x + w, dy + h / 2, id);
      x += w + 10;
    };
    chip("Sort", sel::kSortNames[st.sortMode], ID_SORT);
    chip("Group", sel::kGroupNames[st.groupMode], ID_GROUP);
    char mm[32];
    snprintf(mm, sizeof mm, "%.2fx", ModMultiplier(app.mods));
    {
      const std::string mt = "Mods: " + ModString(app.mods) + "  " + mm;
      if (app.mods && sx1 - 6 - Frame::TextCells(mt) * f.CellW() > x) f.Text(sx1 - 6, dy, mt, col::Yellow, T_BOLD | T_RIGHT);
    }
  }

  // ── footer ──
  {
    std::vector<FooterBtn> btns = {{"⇄", "Mods", Hex(0xb2ff66), ID_MODS, app.mods != 0}, {"⚄", "Random", Hex(0x66ccff), ID_RANDOM}, {"⚙", "Options", Hex(0x8866ee), ID_OPTIONS}};
    DrawFooter(app, f, btns, ID_BACK, st.hover);
  }
  // ── logo (acts as the play button, like lazer's song select) ──
  {
    const double lr = 58, lcx = f.wu - 92, lcy = f.hu - 70;
    double beat = cur ? BeatPulse(cur->bm, app.preview.SongMs(), st.t) : 0;
    bool hv = st.hover == ID_LOGO;
    DrawLogo(f, lcx, lcy, lr, beat, hv);
    f.Text(lcx - lr - 18, f.hu - 26, "Enter ▸ play", pal.Light3(), T_RIGHT);
    f.AddHot(lcx - lr, lcy - lr, lcx + lr, lcy + lr, ID_LOGO);
  }

  DrawToolbar(app, f, std::string(), true);

  // ── toast (favourite added, beatmap deleted, ...) ──
  if (!st.toast.empty() && st.t - st.toastT < 2.2) {
    const double w = (Frame::TextCells(st.toast) + 6) * f.CellW(), x0 = (f.wu - w) / 2, y0 = rowY(footRow - 4), y1 = y0 + f.CellH() * 2;
    f.ShapeSolid(x0, y0, x0 + w, y1, f.CellH(), 0, pal.Background6(), 0.96f);
    f.Text(f.wu / 2, (y0 + y1) / 2, st.toast, col::White, T_BOLD | T_CENTER);
  }

  // ── delete confirmation ──
  if (st.confirmDel && cur) {
    f.Box(0, 0, f.wu, f.hu, col::Black, 0.6f);
    const double pw = std::min(560.0, f.wu - 60), x0 = (f.wu - pw) / 2, y0 = f.UY(20), y1 = y0 + f.CellH() * 9;
    f.CutText(x0 - 40, y0, x0 + pw + 40, y1);
    f.Shadow(x0, y0, x0 + pw, y1, 12, kShear, 14, col::Black, 0.7f);
    f.Shape(x0, y0, x0 + pw, y1, 12, kShear, [&](double, double) { return Paint{pal.Background5(), 0.98f}; });
    f.Text(f.wu / 2, y0 + f.CellH() * 1.6, "Delete this beatmap?", col::White, T_BOLD | T_CENTER);
    f.Text(f.wu / 2, y0 + f.CellH() * 3.0, cur->bm.artist + " - " + cur->bm.title, pal.Light1(), T_CENTER, pw - 40);
    f.Text(f.wu / 2, y0 + f.CellH() * 4.2, "All difficulties are removed from disk. Scores are kept.", pal.Light3(), T_CENTER, pw - 40);
    auto btn = [&](double bx, const char* label, RGB c, int id) {
      const double bw = 14 * f.CellW(), by0 = y0 + f.CellH() * 6, by1 = by0 + f.CellH() * 1.8;
      const bool hv = st.hover == id;
      f.ShapeSolid(bx, by0, bx + bw, by1, 8, kShear, hv ? Mix(c, col::White, 0.25f) : c, 1);
      f.Text(bx + bw / 2, (by0 + by1) / 2, label, {15, 15, 20}, T_BOLD | T_CENTER);
      f.AddHot(bx, by0, bx + bw, by1, id);
    };
    btn(f.wu / 2 - 14 * f.CellW() - 14, "Y  Delete", Hex(0xff6677), ID_DELYES);
    btn(f.wu / 2 + 14, "N  Cancel", Hex(0x66ccff), ID_DELNO);
  }

  // ── mod select overlay ──
  if (st.modsOpen) {
    f.Box(0, 0, f.wu, f.hu, col::Black, 0.72f);
    const double pw = std::min(1000.0, f.wu - 60), px0 = (f.wu - pw) / 2;
    const double py0 = f.UY(5), py1 = f.hu - 66;
    f.DimText(0.4f);
    f.CutText(px0 - 40, py0, px0 + pw + 40, py1);
    f.Shadow(px0, py0, px0 + pw, py1, 12, kShear, 14, col::Black, 0.7f);
    f.Shape(px0, py0, px0 + pw, py1, 12, kShear, [&](double, double y) { return Paint{Mix(pal.Background5(), pal.Background6(), (float)((y - py0) / (py1 - py0))), 0.98f}; });
    f.Text(px0 + 40, py0 + 30, "Mod Select", col::White, T_BOLD);
    f.Text(px0 + 40, py0 + 50, "Mods provide different ways to enjoy the game. Click or Space to toggle.", pal.Light3(), 0);
    int n;
    const ModInfo* mods = ModList(n);
    struct ColDef { const char* name; RGB c; std::vector<int> idx; };
    std::vector<ColDef> cols = {{"Difficulty Reduction", Hex(0xb2ff66), {}}, {"Difficulty Increase", Hex(0xff6666), {}}, {"Automation", Hex(0x66ccff), {}}};
    for (int i = 0; i < n; i++) cols[mods[i].col].idx.push_back(i);
    const double pitch = 58, chh = 50;
    const double cwid = (pw - 100) / 3;
    for (int c = 0; c < 3; c++) {
      const double cx0 = px0 + 40 + c * (cwid + 10);
      f.Text(cx0, py0 + 92, cols[c].name, col::White, T_BOLD);
      f.Box(cx0, py0 + 104, cx0 + cwid - 14, py0 + 106, cols[c].c, 0.9f);
      for (size_t k = 0; k < cols[c].idx.size(); k++) {
        const ModInfo& m = mods[cols[c].idx[k]];
        const double cy0 = py0 + 122 + k * pitch, cy1 = cy0 + chh;
        const bool on = app.mods & m.bit, cur2 = st.modCursor == cols[c].idx[k], hv = st.hover == ID_MODCARD + cols[c].idx[k];
        f.Shape(cx0, cy0, cx0 + cwid - 14, cy1, 10, kShear, [&](double, double) { return Paint{Mix(pal.Background4(), cols[c].c, on ? 0.42f : (hv || cur2) ? 0.12f : 0), 0.98f}; });
        f.Shape(cx0, cy0, cx0 + cwid - 14, cy1, 10, kShear, [&](double, double) { return Paint{on ? cols[c].c : (cur2 ? col::White : pal.Background2()), on || cur2 ? 0.9f : 0.8f}; }, 1.8);
        f.ShapeSolid(cx0 + 10, cy0 + 8, cx0 + 60, cy1 - 8, 8, 0, cols[c].c, on ? 1.f : 0.7f);
        f.Text(cx0 + 35, (cy0 + cy1) / 2, m.acr, {15, 15, 20}, T_BOLD | T_CENTER);
        f.Text(cx0 + 74, cy0 + 17, m.name, col::White, T_BOLD, cwid - 100);
        f.Text(cx0 + 74, cy0 + 35, m.desc, on ? RGB{235, 245, 225} : pal.Light3(), 0, cwid - 100);
        f.AddHot(cx0, cy0, cx0 + cwid - 14, cy1, ID_MODCARD + cols[c].idx[k]);
      }
    }
    char b[64];
    snprintf(b, sizeof b, "Score multiplier  %.2fx", ModMultiplier(app.mods));
    f.Text(px0 + 40, py1 - 36, b, col::Yellow, T_BOLD);
    f.Text(px0 + pw - 40, py1 - 36, "Backspace: deselect all · Esc / F1: close", pal.Light4(), T_RIGHT);
    // hot regions: catch-all (click outside = close), the panel (swallows), then the cards on top
    f.AddHot(0, 0, f.wu, f.hu, ID_MODCLOSE);
    f.AddHot(px0, py0, px0 + pw, py1, -2);
    for (int c = 0; c < 3; c++) {
      const double cx0 = px0 + 40 + c * (cwid + 10);
      for (size_t k = 0; k < cols[c].idx.size(); k++) {
        const double cy0 = py0 + 122 + k * pitch;
        f.AddHot(cx0, cy0, cx0 + cwid - 14, cy0 + chh, ID_MODCARD + cols[c].idx[k]);
      }
    }
  }
}

// ───────────────────────── interaction loop ─────────────────────────

inline void StepDiff(App& app, SelectScreenState& st, int dir) {
  if (st.view.sets.empty()) return;
  const int ns = (int)st.view.sets.size();
  for (int guard = 0; guard < 4000; guard++) {  // next difficulty that passes the filters (wraps over sets)
    int nd = (int)app.sets[st.view.sets[st.vSet]].maps.size();
    st.diff += dir;
    if (st.diff >= nd) { st.vSet = (st.vSet + 1) % ns; st.diff = 0; }
    else if (st.diff < 0) {
      st.vSet = (st.vSet + ns - 1) % ns;
      st.diff = (int)app.sets[st.view.sets[st.vSet]].maps.size() - 1;
    }
    if (DiffOk(app, st, st.view.sets[st.vSet], st.diff)) return;
  }
}
// Moves the difficulty selection to the nearest one that passes the filters.
inline void FixDiff(const App& app, SelectScreenState& st) {
  if (st.view.sets.empty()) return;
  const int si = st.view.sets[st.vSet], n = (int)app.sets[si].maps.size();
  st.diff = std::max(0, std::min(st.diff, n - 1));
  for (int off = 0; off < n; off++)
    for (int sg : {-1, 1}) {
      if (DiffOk(app, st, si, st.diff + sg * off)) { st.diff += sg * off; return; }
    }
}

inline void StepSet(App& app, SelectScreenState& st, int dir) {
  if (st.view.sets.empty()) return;
  const int ns = (int)st.view.sets.size();
  const double frac = (double)st.diff / std::max<size_t>(1, app.sets[st.view.sets[st.vSet]].maps.size());
  st.vSet = (st.vSet + dir + ns) % ns;
  st.diff = std::min<int>((int)app.sets[st.view.sets[st.vSet]].maps.size() - 1, (int)(frac * app.sets[st.view.sets[st.vSet]].maps.size()));
  FixDiff(app, st);
}

inline void ToggleMod(App& app, unsigned bit) {
  app.mods ^= bit;
  if (app.mods & bit) app.mods &= ~ModConflicts(bit);
}

inline SelResult SelectScreen(App& app) {
  using namespace sel;
  SelectScreenState st;
  st.query = g_selMem.query;
  st.sortMode = g_selMem.sort;
  st.groupMode = g_selMem.group;
  RebuildView(app, st, g_selMem.mapIdx);
  app.input.SetFast(nullptr);
  app.input.Clear();
  app.pres.Invalidate();
  app.lastFrame = 0;
  double lastU = 1;
  auto commit = [&]() {
    int mi = SelectedMap(app, st);
    if (mi >= 0) g_selMem.mapIdx = mi;
    g_selMem.query = st.query;
    g_selMem.sort = st.sortMode;
    g_selMem.group = st.groupMode;
  };
  auto setQuery = [&](const std::string& q) {
    int keep = SelectedMap(app, st);
    st.query = q;
    RebuildView(app, st, keep);
  };
  auto toast = [&](const std::string& t) { st.toast = t; st.toastT = st.t; };
  auto toggleFav = [&]() {
    const int mi = SelectedMap(app, st);
    if (mi < 0) return;
    const MapSet& s = app.sets[app.maps[mi].set];
    app.ToggleFav(s);
    toast(app.IsFav(s) ? "Added to favourites" : "Removed from favourites");
    RebuildView(app, st, mi);
  };
  auto deleteSelected = [&]() {
    const int mi = SelectedMap(app, st);
    st.confirmDel = false;
    if (mi < 0) return;
    const int si = app.maps[mi].set, v = st.vSet;
    const std::string name = app.sets[si].title;
    std::string err;
    app.preview.Stop();  // the song file is about to vanish
    if (!app.DeleteSet(si, &err)) { toast("Could not delete: " + err); return; }
    g_selMem.mapIdx = 0;
    RebuildView(app, st, -1);
    if (!st.view.sets.empty()) { st.vSet = std::min(v, (int)st.view.sets.size() - 1); st.diff = st.view.firstDiff[st.vSet]; }
    st.boardKey = "~";
    toast("Deleted " + name);
  };
  auto cycleGroup = [&](int dir) { st.groupMode = (st.groupMode + dir + kNumGroups) % kNumGroups; setQuery(st.query); };
  auto openSettings = [&]() -> bool {  // true = quit the program
    commit();
    const int mi = SelectedMap(app, st);
    const bool quit = SettingsScreen(app, mi >= 0 ? &app.maps[mi].bm : nullptr);
    app.input.SetFast(nullptr);
    app.input.Clear();
    app.pres.Invalidate();
    app.lastFrame = 0;
    return quit;
  };
  auto play = [&]() -> bool {
    int mi = SelectedMap(app, st);
    if (mi < 0) return false;
    commit();
    return true;
  };
  while (true) {
    const double fs = NowS();
    const double dt = app.Tick();
    st.t += dt;
    app.CheckResize();
    InEvent e;
    while (app.Pop(e)) {
      if (e.kind == InEvent::MOUSE) {
        app.MousePx(e, app.mx, app.my);
        if (e.wheel && e.down) {
          if (!st.modsOpen && !st.confirmDel) StepDiff(app, st, (e.btn & 1) ? 1 : -1);
        } else if (!e.motion && !e.wheel && e.down && e.btn == 0) {
          int id = HitTestHot(st.lastHot, lastU, app.mx, app.my);
          if (st.confirmDel) { if (id == ID_DELYES) deleteSelected(); else if (id == ID_DELNO || id < 0) st.confirmDel = false; }
          else if (id == ID_MODCLOSE) { st.modsOpen = false; app.SaveConf(); }
          else if (id >= ID_MODCARD && id < ID_MODCLOSE) { int n; ToggleMod(app, ModList(n)[id - ID_MODCARD].bit); st.modCursor = id - ID_MODCARD; }
          else if (id == ID_BACK) { commit(); return {-1, true, false}; }
          else if (id == ID_MODS) st.modsOpen = true;
          else if (id == ID_OPTIONS || id == ID_GEAR) { if (openSettings()) return {-1, false, true}; }
          else if (id == ID_RANDOM && !st.view.sets.empty()) {
            st.vSet = rand() % st.view.sets.size();
            st.diff = rand() % app.sets[st.view.sets[st.vSet]].maps.size();
            FixDiff(app, st);
          }
          else if (id == ID_LOGO) { if (play()) return {SelectedMap(app, st), false, false}; }
          else if (id == ID_SORT) { st.sortMode = (st.sortMode + 1) % kNumSorts; setQuery(st.query); }
          else if (id == ID_GROUP) cycleGroup(1);
          else if (id == ID_FAV) toggleFav();
          else if (id >= ID_SCORE && id < ID_SCORE + 100) {  // watch the replay of a local score
            const int i = id - ID_SCORE, mi = SelectedMap(app, st);
            if (mi >= 0 && i < (int)st.board.size() && !app.maps[mi].bm.md5.empty()) {
              commit();
              return {mi, false, false, ReplayPath(app.maps[mi].bm.md5, st.board[i].when)};
            }
          }
          else if (id >= ID_SET && id < ID_DIFF) {
            int v = id - ID_SET;
            if (v == st.vSet) { /* already selected */ } else { st.vSet = v; st.diff = 0; FixDiff(app, st); }
          } else if (id >= ID_DIFF && id < ID_MODCARD) {
            int d = id - ID_DIFF;
            if (d == st.diff) { if (play()) return {SelectedMap(app, st), false, false}; }
            else st.diff = d;
          }
        }
        continue;
      }
      if (e.ev == 3) continue;
      const int k = e.key;
      if ((e.mods & 4) && (k == 'c' || k == 'C')) { commit(); return {-1, false, true}; }
      if (st.confirmDel) {
        if (k == 'y' || k == 'Y') deleteSelected();
        else if (k == 'n' || k == 'N' || k == K_ESC) st.confirmDel = false;
        continue;
      }
      if (st.modsOpen) {
        int n;
        ModList(n);
        if (k == K_ESC || k == K_F1) { st.modsOpen = false; app.SaveConf(); }
        else if (k == K_LEFT || k == K_UP) st.modCursor = (st.modCursor + n - 1) % n;
        else if (k == K_RIGHT || k == K_DOWN || k == K_TAB) st.modCursor = (st.modCursor + 1) % n;
        else if (k == K_ENTER || k == K_SPACE) ToggleMod(app, ModList(n)[st.modCursor].bit);
        else if (k == K_BACKSPACE) app.mods = 0;
        continue;
      }
      if (k == K_ESC) {
        if (!st.query.empty()) setQuery("");
        else { commit(); return {-1, true, false}; }
      } else if (k == K_ENTER) { if (play()) return {SelectedMap(app, st), false, false}; }
      else if (k == K_UP) StepDiff(app, st, -1);
      else if (k == K_DOWN) StepDiff(app, st, 1);
      else if (k == K_LEFT) StepSet(app, st, -1);
      else if (k == K_RIGHT) StepSet(app, st, 1);
      else if (k == K_PGUP) { for (int i = 0; i < 5; i++) StepSet(app, st, -1); }
      else if (k == K_PGDN) { for (int i = 0; i < 5; i++) StepSet(app, st, 1); }
      else if (k == K_HOME) { st.vSet = 0; st.diff = 0; FixDiff(app, st); }
      else if (k == K_F1) st.modsOpen = true;
      else if (k == K_F2) {
        if (!st.view.sets.empty()) {
          st.vSet = rand() % st.view.sets.size();
          st.diff = rand() % app.sets[st.view.sets[st.vSet]].maps.size();
          FixDiff(app, st);
        }
      } else if (k == K_F3) { if (openSettings()) return {-1, false, true}; }
      else if (k == K_F4) st.boardSrc = (st.boardSrc + 1) % 3;
      else if (k == K_TAB) { st.sortMode = (st.sortMode + 1) % kNumSorts; setQuery(st.query); }
      else if ((e.mods & 4) && (k == 'g' || k == 'G')) cycleGroup((e.mods & 1) ? -1 : 1);
      else if ((e.mods & 4) && (k == 'f' || k == 'F')) toggleFav();
      else if (k == K_DEL) { if (SelectedMap(app, st) >= 0) st.confirmDel = true; }
      else if (k == K_BACKSPACE) { if (!st.query.empty()) { std::string q = st.query; q.pop_back(); setQuery(q); } }
      else if (k >= 32 && k < 127 && !(e.mods & 6)) { setQuery(st.query + (char)k); }
    }

    int mi = SelectedMap(app, st);
    if (mi >= 0) {
      app.preview.Request(app.maps[mi].bm);
      // Warm up the neighbours: pictures for a window around the selection (far to near, so the nearest are
      // decoded first), previews for the next few sets, so stepping onto them is instant.
      const int ns = (int)st.view.sets.size();
      for (int dd = 9; dd >= 1; dd--)
        for (int sg : {1, -1}) {
          const int v = st.vSet + sg * dd;
          if (v >= 0 && v < ns) app.BackdropIf(app.maps[app.sets[st.view.sets[v]].maps.front()].bm);
        }
      for (int dd = 1; dd <= 2; dd++)
        for (int sg : {1, -1}) {
          const int v = st.vSet + sg * dd;
          if (v >= 0 && v < ns) app.preview.Prefetch(app.maps[app.sets[st.view.sets[v]].maps.front()].bm);
        }
    }
    std::string key = mi >= 0 ? ScoreKey(app.maps[mi].bm) : "";
    if (key != st.boardKey) {
      st.boardKey = key;
      st.board = key.empty() ? std::vector<ScoreRec>{} : LoadScores(key);
      st.boardReplay.assign(st.board.size(), 0);
      std::error_code ec;
      if (mi >= 0 && !app.maps[mi].bm.md5.empty())
        for (size_t i = 0; i < st.board.size(); i++) st.boardReplay[i] = std::filesystem::exists(ReplayPath(app.maps[mi].bm.md5, st.board[i].when), ec);
    }

    const double tp0 = NowS();
    Frame f(app.cv, *app.scr, app.avg, app.L);
    DrawSelect(app, st, f, dt);
    f.End();
    const double tp1 = NowS();
    st.lastHot = f.hot;
    lastU = f.u;
    int h = app.mx >= 0 ? HitTestHot(f.hot, f.u, app.mx, app.my) : -1;
    st.hover = h < 0 ? -1 : h;
    app.Present();
    static FILE* prof = getenv("TSU_PROF") ? fopen(getenv("TSU_PROF"), "a") : nullptr;  // dev aid: per-frame timings
    if (prof) { fprintf(prof, "draw %.1f present %.1f total %.1f ms %zu bytes\n", (tp1 - tp0) * 1000, (NowS() - tp1) * 1000, (NowS() - fs) * 1000, app.lastBytes); fflush(prof); }
    app.Sleep(fs);
  }
}
