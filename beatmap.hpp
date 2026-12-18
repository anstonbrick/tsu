// beatmap.hpp — .osu (v14) parser, slider paths, osu!standard difficulty maths.
// Constants/formulas follow ppy/osu (MIT): OsuHitObject, OsuHitWindows,
// IBeatmapDifficultyInfo.DifficultyRange, LegacyRulesetExtensions.CalculateScaleFromCircleSize, Slider.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "md5.hpp"

struct Vec2 {
  double x = 0, y = 0;
};
inline Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
inline Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec2 operator*(Vec2 a, double k) { return {a.x * k, a.y * k}; }
inline bool operator==(Vec2 a, Vec2 b) { return a.x == b.x && a.y == b.y; }
inline double Len(Vec2 a) { return std::hypot(a.x, a.y); }
inline double Dist(Vec2 a, Vec2 b) { return Len(a - b); }
inline Vec2 Lerp(Vec2 a, Vec2 b, double t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t}; }

// ───────────────────────── slider paths ─────────────────────────

struct SliderPath {
  std::vector<Vec2> pts;    // dense polyline
  std::vector<double> cum;  // cumulative length, cum[0] = 0
  double length() const { return cum.empty() ? 0 : cum.back(); }
  Vec2 At(double d) const {
    if (pts.empty()) return {};
    if (d <= 0) return pts.front();
    if (d >= cum.back()) return pts.back();
    size_t i = std::upper_bound(cum.begin(), cum.end(), d) - cum.begin();
    double seg = cum[i] - cum[i - 1];
    return Lerp(pts[i - 1], pts[i], seg > 0 ? (d - cum[i - 1]) / seg : 0);
  }
};

namespace detail {
inline void AppendBezier(std::vector<Vec2>& out, const std::vector<Vec2>& c) {
  const size_t n = c.size();
  if (n < 2) return;
  double poly = 0;
  for (size_t i = 1; i < n; i++) poly += Dist(c[i], c[i - 1]);
  const int N = std::max(2, std::min(400, (int)std::ceil(poly / 2.0)));
  std::vector<Vec2> tmp(n);
  for (int s = 0; s <= N; s++) {
    double t = (double)s / N;
    tmp = c;
    for (size_t k = n - 1; k > 0; --k)
      for (size_t j = 0; j < k; ++j) tmp[j] = Lerp(tmp[j], tmp[j + 1], t);
    out.push_back(tmp[0]);
  }
}

inline bool AppendArc(std::vector<Vec2>& out, Vec2 a, Vec2 b, Vec2 c) {
  const double d = 2 * (a.x * (b.y - c.y) + b.x * (c.y - a.y) + c.x * (a.y - b.y));
  if (std::fabs(d) < 1e-6) return false;
  const double a2 = a.x * a.x + a.y * a.y, b2 = b.x * b.x + b.y * b.y, c2 = c.x * c.x + c.y * c.y;
  Vec2 ctr{(a2 * (b.y - c.y) + b2 * (c.y - a.y) + c2 * (a.y - b.y)) / d,
           (a2 * (c.x - b.x) + b2 * (a.x - c.x) + c2 * (b.x - a.x)) / d};
  const double r = Dist(ctr, a);
  if (r > 20000) return false;
  const double TAU = 2 * M_PI;
  auto wrap = [&](double v) { while (v < 0) v += TAU; while (v >= TAU) v -= TAU; return v; };
  const double a0 = std::atan2(a.y - ctr.y, a.x - ctr.x), a1 = std::atan2(b.y - ctr.y, b.x - ctr.x),
               a3 = std::atan2(c.y - ctr.y, c.x - ctr.x);
  const double d1 = wrap(a1 - a0), d3 = wrap(a3 - a0);
  const double sweep = d1 < d3 ? d3 : d3 - TAU;  // the direction that passes through b
  const int N = std::max(2, std::min(800, (int)std::ceil(std::fabs(sweep) * r / 2.0)));
  for (int s = 0; s <= N; s++) {
    double ang = a0 + sweep * s / N;
    out.push_back({ctr.x + r * std::cos(ang), ctr.y + r * std::sin(ang)});
  }
  return true;
}

inline void AppendCatmull(std::vector<Vec2>& out, const std::vector<Vec2>& p) {
  const size_t n = p.size();
  for (size_t i = 0; i + 1 < n; i++) {
    Vec2 p0 = i > 0 ? p[i - 1] : p[i], p1 = p[i], p2 = p[i + 1], p3 = i + 2 < n ? p[i + 2] : p[i + 1];
    for (int s = 0; s <= 24; s++) {
      double t = s / 24.0, t2 = t * t, t3 = t2 * t;
      auto f = [&](double a, double b, double c, double d) {
        return 0.5 * (2 * b + (-a + c) * t + (2 * a - 5 * b + 4 * c - d) * t2 + (-a + 3 * b - 3 * c + d) * t3);
      };
      out.push_back({f(p0.x, p1.x, p2.x, p3.x), f(p0.y, p1.y, p2.y, p3.y)});
    }
  }
}
}  // namespace detail

inline SliderPath BuildSliderPath(char type, const std::vector<Vec2>& ctrl, double expected) {
  std::vector<Vec2> poly;
  if (type == 'L') {
    poly = ctrl;
  } else if (type == 'C' && ctrl.size() >= 2) {
    detail::AppendCatmull(poly, ctrl);
  } else if (type == 'P' && ctrl.size() == 3 && detail::AppendArc(poly, ctrl[0], ctrl[1], ctrl[2])) {
    // arc done
  } else {
    // Bezier, split into segments at repeated (red) anchor points.
    std::vector<Vec2> cur;
    for (size_t i = 0; i < ctrl.size(); i++) {
      if (i > 0 && ctrl[i] == ctrl[i - 1]) {
        detail::AppendBezier(poly, cur);
        cur.clear();
      }
      cur.push_back(ctrl[i]);
    }
    detail::AppendBezier(poly, cur);
  }
  SliderPath sp;
  for (auto& p : poly)
    if (sp.pts.empty() || Dist(p, sp.pts.back()) > 1e-9) sp.pts.push_back(p);
  if (sp.pts.empty() && !ctrl.empty()) sp.pts.push_back(ctrl[0]);
  if (sp.pts.size() == 1) sp.pts.push_back(sp.pts[0] + Vec2{0.001, 0});
  auto rebuild = [&] {
    sp.cum.assign(sp.pts.size(), 0);
    for (size_t i = 1; i < sp.pts.size(); i++) sp.cum[i] = sp.cum[i - 1] + Dist(sp.pts[i], sp.pts[i - 1]);
  };
  rebuild();
  if (expected > 0 && !sp.pts.empty()) {
    double plen = sp.length();
    if (plen > expected) {  // truncate
      Vec2 endp = sp.At(expected);
      std::vector<Vec2> np;
      for (size_t i = 0; i < sp.pts.size() && sp.cum[i] < expected; i++) np.push_back(sp.pts[i]);
      np.push_back(endp);
      sp.pts = np;
      rebuild();
    } else if (plen < expected) {  // extend along the last direction
      Vec2 dir{1, 0};
      for (size_t i = sp.pts.size() - 1; i > 0; i--)
        if (Dist(sp.pts[i], sp.pts[i - 1]) > 1e-9) {
          dir = (sp.pts[i] - sp.pts[i - 1]) * (1.0 / Dist(sp.pts[i], sp.pts[i - 1]));
          break;
        }
      sp.pts.push_back(sp.pts.back() + dir * (expected - plen));
      rebuild();
    }
  }
  return sp;
}

// ───────────────────────── beatmap model ─────────────────────────

struct TimingPoint {
  double time = 0, beatLength = 500;
  bool uninherited = true;
  int sampleSet = 0, sampleIndex = 0, volume = 100;  // sampleSet: 0 = beatmap default, 1 normal, 2 soft, 3 drum
};

struct SliderEvent {
  double time;
  int type;  // 0 tick, 1 repeat, 2 tail
  Vec2 pos;
};

struct HitObject {
  enum Kind { Circle, Slider, Spinner } kind = Circle;
  Vec2 pos;
  double time = 0, endTime = 0;
  bool newCombo = false;
  int comboColor = 0, comboNumber = 1;
  // slider
  char curve = 'B';
  std::vector<Vec2> ctrl;
  int slides = 1;
  double length = 0;
  double velocity = 0, tickDist = 0, duration = 0;
  std::shared_ptr<SliderPath> path;
  std::vector<Vec2> drawPts;  // resampled path for rendering
  std::vector<SliderEvent> events;
  // hitsounds (legacy: bit 1 normal, 2 whistle, 4 finish, 8 clap); edge arrays are per slider edge (slides + 1)
  int hitSound = 0, normalSet = 0, addSet = 0, sampleIndex = 0, sampleVol = 0;
  std::string sampleFile;
  std::vector<int> edgeSounds;
  std::vector<std::array<int, 2>> edgeSets;

  Vec2 BallPos(double t) const {
    if (kind != Slider || !path) return pos;
    double prog = duration > 0 ? (t - time) / duration * slides : 0;
    prog = std::max(0.0, std::min((double)slides, prog));
    int span = std::min(slides - 1, (int)prog);
    double local = prog - span;
    if (span % 2 == 1) local = 1 - local;
    return path->At(local * path->length());
  }
  Vec2 EndPos() const {
    if (kind != Slider || !path) return pos;
    return slides % 2 == 1 ? path->pts.back() : path->pts.front();
  }
};

struct Beatmap {
  int setId = 0, mapId = 0;  // [Metadata] BeatmapSetID / BeatmapID (0 when unknown)
  std::string md5;           // MD5 of the .osu file: osu!'s beatmap identity (matches the API's `checksum`)
  std::string dir, file, audioFile, title, artist, creator, version, source, tags, bgFile, videoFile;
  double videoOffset = 0;
  double previewTime = -1;
  double stackLeniency = 0.7;
  int defaultSampleSet = 1;  // [General] SampleSet
  bool stacked = false;     // ApplyStacking has run on this copy
  double hp = 5, cs = 5, od = 5, ar = -1, sliderMult = 1.4, tickRate = 1;
  int mode = 0, audioLeadIn = 0;
  std::vector<TimingPoint> timing;
  std::vector<HitObject> objs;
  std::vector<std::pair<double, double>> breaks;
  std::vector<std::array<int, 3>> colors;
  // derived
  double radius = 36, preempt = 600, fadeIn = 400, w300 = 30, w100 = 80, w50 = 130;
  double bpm = 0;
  static constexpr double kMissWindow = 400;

  // Recomputes radius / preempt / hit windows from cs, ar, od (lazer formulas).
  void DeriveDifficulty();

  double LengthMs() const { return objs.empty() ? 0 : std::max(objs.back().endTime, objs.back().time); }
  int CountKind(HitObject::Kind k) const {
    int n = 0;
    for (auto& o : objs) n += o.kind == k;
    return n;
  }
};

namespace detail {
inline bool IsVideoExtName(std::string n) {  // lazer's SupportedExtensions.VIDEO_EXTENSIONS
  size_t d = n.rfind('.');
  if (d == std::string::npos) return false;
  std::string e = n.substr(d);
  for (auto& c : e) c = (char)tolower((unsigned char)c);
  for (const char* v : {".mp4", ".mov", ".avi", ".flv", ".mpg", ".wmv", ".m4v"}) if (e == v) return true;
  return false;
}
inline std::string Trim(std::string s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
inline std::vector<std::string> Split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == sep) { out.push_back(cur); cur.clear(); }
    else cur += c;
  }
  out.push_back(cur);
  return out;
}
inline double DiffRange(double d, double mn, double mid, double mx) {
  if (d > 5) return mid + (mx - mid) * (d - 5) / 5;
  if (d < 5) return mid + (mid - mn) * (d - 5) / 5;
  return mid;
}
}  // namespace detail

inline void Beatmap::DeriveDifficulty() {
  using namespace detail;
  radius = 64.0 * (1.0 - 0.7 * (cs - 5) / 5) / 2 * 1.00041;
  preempt = std::floor(DiffRange(ar, 1800, 1200, 450));
  fadeIn = 400 * std::min(1.0, preempt / 450);
  w300 = std::floor(DiffRange(od, 80, 50, 20)) - 0.5;
  w100 = std::floor(DiffRange(od, 140, 100, 60)) - 0.5;
  w50 = std::floor(DiffRange(od, 200, 150, 100)) - 0.5;
}

// Loads and finalizes a beatmap. Returns false (and sets err) if it isn't osu!standard / unreadable.
inline bool LoadBeatmap(const std::string& path, Beatmap& bm, std::string* err = nullptr) {
  using namespace detail;
  std::string raw;
  {
    std::ifstream in(path, std::ios::binary);
    if (!in) { if (err) *err = "cannot open " + path; return false; }
    raw.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  std::istringstream f(raw);
  bm = Beatmap{};
  bm.md5 = md5::Hex(raw);
  bm.file = path;
  bm.dir = path.substr(0, path.find_last_of('/'));
  std::string line, section;
  std::vector<std::string> hitLines;
  bool first = true;
  while (std::getline(f, line)) {
    if (first && line.size() >= 3 && (unsigned char)line[0] == 0xEF) line = line.substr(3);
    first = false;
    line = Trim(line);
    if (line.empty() || line.rfind("//", 0) == 0) continue;
    if (line[0] == '[') { section = line; continue; }
    if (section == "[HitObjects]") { hitLines.push_back(line); continue; }
    if (section == "[TimingPoints]") {
      auto p = Split(line, ',');
      if (p.size() < 2) continue;
      TimingPoint tp;
      tp.time = atof(p[0].c_str());
      tp.beatLength = atof(p[1].c_str());
      tp.uninherited = p.size() > 6 ? atoi(p[6].c_str()) != 0 : tp.beatLength > 0;
      if (p.size() > 3) tp.sampleSet = atoi(p[3].c_str());
      if (p.size() > 4) tp.sampleIndex = atoi(p[4].c_str());
      if (p.size() > 5) tp.volume = std::max(0, std::min(100, atoi(p[5].c_str())));
      bm.timing.push_back(tp);
      continue;
    }
    if (section == "[Events]") {
      auto p = Split(line, ',');
      if (p.size() >= 3 && (p[0] == "2" || p[0] == "Break")) bm.breaks.push_back({atof(p[1].c_str()), atof(p[2].c_str())});
      if (p.size() >= 3 && (p[0] == "0" || p[0] == "Background") && bm.bgFile.empty()) {
        std::string n = Trim(p[2]);
        if (n.size() >= 2 && n.front() == '"' && n.back() == '"') n = n.substr(1, n.size() - 2);
        bm.bgFile = n;
      }
      if (p.size() >= 3 && (p[0] == "1" || p[0] == "Video") && bm.videoFile.empty()) {  // first video only, like lazer's PrimaryVideo
        std::string n = Trim(p[2]);
        if (n.size() >= 2 && n.front() == '"' && n.back() == '"') n = n.substr(1, n.size() - 2);
        if (IsVideoExtName(n)) { bm.videoFile = n; bm.videoOffset = atof(p[1].c_str()); }
      }
      continue;
    }
    size_t c = line.find(':');
    if (c == std::string::npos) continue;
    std::string k = Trim(line.substr(0, c)), v = Trim(line.substr(c + 1));
    if (section == "[General]") {
      if (k == "AudioFilename") bm.audioFile = v;
      else if (k == "Mode") bm.mode = atoi(v.c_str());
      else if (k == "AudioLeadIn") bm.audioLeadIn = atoi(v.c_str());
      else if (k == "PreviewTime") bm.previewTime = atof(v.c_str());
      else if (k == "StackLeniency") bm.stackLeniency = atof(v.c_str());
      else if (k == "SampleSet") bm.defaultSampleSet = v == "Soft" ? 2 : v == "Drum" ? 3 : 1;
    } else if (section == "[Metadata]") {
      if (k == "Title") bm.title = v;
      else if (k == "Artist") bm.artist = v;
      else if (k == "Creator") bm.creator = v;
      else if (k == "Version") bm.version = v;
      else if (k == "Source") bm.source = v;
      else if (k == "Tags") bm.tags = v;
      else if (k == "BeatmapSetID") bm.setId = std::max(0, atoi(v.c_str()));
      else if (k == "BeatmapID") bm.mapId = std::max(0, atoi(v.c_str()));
    } else if (section == "[Difficulty]") {
      if (k == "HPDrainRate") bm.hp = atof(v.c_str());
      else if (k == "CircleSize") bm.cs = atof(v.c_str());
      else if (k == "OverallDifficulty") bm.od = atof(v.c_str());
      else if (k == "ApproachRate") bm.ar = atof(v.c_str());
      else if (k == "SliderMultiplier") bm.sliderMult = atof(v.c_str());
      else if (k == "SliderTickRate") bm.tickRate = atof(v.c_str());
    } else if (section == "[Colours]") {
      if (k.rfind("Combo", 0) == 0) {
        auto p = Split(v, ',');
        if (p.size() >= 3) bm.colors.push_back({atoi(p[0].c_str()), atoi(p[1].c_str()), atoi(p[2].c_str())});
      }
    }
  }
  if (bm.mode != 0) { if (err) *err = "not an osu!standard map"; return false; }
  if (bm.ar < 0) bm.ar = bm.od;
  if (bm.colors.empty()) bm.colors = {{255, 192, 0}, {0, 202, 0}, {18, 124, 255}, {242, 24, 57}};

  bm.DeriveDifficulty();

  // timing lookups
  auto beatAt = [&](double t, double& beat, double& sv) {
    beat = 500; sv = 1;
    bool seen = false;
    for (auto& tp : bm.timing)
      if (tp.uninherited) { beat = tp.beatLength; break; }  // before the first point: first red line
    for (auto& tp : bm.timing) {
      if (tp.time > t + 1e-6 && seen) break;
      if (tp.time > t + 1e-6) break;
      seen = true;
      if (tp.uninherited) { beat = tp.beatLength; sv = 1; }
      else sv = std::max(0.1, std::min(10.0, -100.0 / std::min(-1e-3, tp.beatLength)));
    }
  };
  for (auto& tp : bm.timing)
    if (tp.uninherited && tp.beatLength > 0) { bm.bpm = 60000.0 / tp.beatLength; break; }

  int colorIdx = -1, number = 0;
  for (size_t i = 0; i < hitLines.size(); i++) {
    auto p = Split(hitLines[i], ',');
    if (p.size() < 5) continue;
    HitObject o;
    o.pos = {atof(p[0].c_str()), atof(p[1].c_str())};
    o.time = atof(p[2].c_str());
    int type = atoi(p[3].c_str());
    o.newCombo = type & 4;
    int skip = (type >> 4) & 7;
    if (type & 1) o.kind = HitObject::Circle;
    else if (type & 2) o.kind = HitObject::Slider;
    else if (type & 8) o.kind = HitObject::Spinner;
    else continue;  // mania hold etc.
    if (bm.objs.empty() || o.newCombo || o.kind == HitObject::Spinner) {
      if (bm.objs.empty() || o.newCombo) {
        colorIdx = (colorIdx + 1 + skip) % (int)bm.colors.size();
        number = 0;
      }
    }
    o.comboColor = colorIdx < 0 ? 0 : colorIdx;
    o.comboNumber = ++number;
    o.endTime = o.time;
    o.hitSound = atoi(p[4].c_str());
    auto parseSample = [&](const std::string& s) {  // normalSet:addSet:index:volume:filename
      auto q = Split(s, ':');
      if (q.size() > 0) o.normalSet = atoi(q[0].c_str());
      if (q.size() > 1) o.addSet = atoi(q[1].c_str());
      if (q.size() > 2) o.sampleIndex = atoi(q[2].c_str());
      if (q.size() > 3) o.sampleVol = atoi(q[3].c_str());
      if (q.size() > 4) o.sampleFile = Trim(q[4]);
    };
    if (o.kind == HitObject::Circle && p.size() > 5) parseSample(p[5]);
    if (o.kind == HitObject::Spinner && p.size() > 6) parseSample(p[6]);
    if (o.kind == HitObject::Slider) {
      if (p.size() > 10) parseSample(p[10]);
      if (p.size() > 8) for (auto& s : Split(p[8], '|')) o.edgeSounds.push_back(atoi(s.c_str()));
      if (p.size() > 9)
        for (auto& s : Split(p[9], '|')) {
          auto q = Split(s, ':');
          o.edgeSets.push_back({q.size() > 0 ? atoi(q[0].c_str()) : 0, q.size() > 1 ? atoi(q[1].c_str()) : 0});
        }
    }
    if (o.kind == HitObject::Spinner) {
      o.pos = {256, 192};
      o.endTime = p.size() > 5 ? atof(p[5].c_str()) : o.time + 1000;
      o.duration = o.endTime - o.time;
    } else if (o.kind == HitObject::Slider && p.size() >= 8) {
      auto cp = Split(p[5], '|');
      o.curve = cp.empty() || cp[0].empty() ? 'B' : cp[0][0];
      o.ctrl.push_back(o.pos);
      for (size_t k = 1; k < cp.size(); k++) {
        size_t c = cp[k].find(':');
        if (c == std::string::npos) continue;
        o.ctrl.push_back({atof(cp[k].substr(0, c).c_str()), atof(cp[k].substr(c + 1).c_str())});
      }
      o.slides = std::max(1, atoi(p[6].c_str()));
      o.length = atof(p[7].c_str());
      o.path = std::make_shared<SliderPath>(BuildSliderPath(o.curve, o.ctrl, o.length));
      o.length = o.path->length();
      double beat, sv;
      beatAt(o.time, beat, sv);
      o.velocity = 100.0 * bm.sliderMult * sv / beat;  // osu!px per ms
      o.tickDist = bm.tickRate > 0 ? 100.0 * bm.sliderMult * sv / bm.tickRate : 1e9;
      o.duration = o.velocity > 0 ? o.slides * o.length / o.velocity : 0;
      o.endTime = o.time + o.duration;
      // events
      const double spanDur = o.duration / o.slides, minFromEnd = o.velocity * 10;
      for (int s = 0; s < o.slides; s++) {
        const double spanStart = o.time + s * spanDur;
        std::vector<SliderEvent> span;
        for (double d = o.tickDist; d < o.length - minFromEnd; d += o.tickDist) {
          double tp = d / o.length;
          if (s % 2 == 1) tp = 1 - tp;
          span.push_back({spanStart + tp * spanDur, 0, o.path->At(d)});
        }
        std::sort(span.begin(), span.end(), [](auto& a, auto& b) { return a.time < b.time; });
        for (auto& e : span) o.events.push_back(e);
        if (s < o.slides - 1)
          o.events.push_back({spanStart + spanDur, 1, s % 2 == 0 ? o.path->pts.back() : o.path->pts.front()});
      }
      o.events.push_back({std::max(o.time + o.duration / 2, o.endTime - 36), 2, o.EndPos()});
      std::stable_sort(o.events.begin(), o.events.end(), [](auto& a, auto& b) { return a.time < b.time; });
      // render polyline: ~every 0.3 * radius
      const double step = std::max(2.0, bm.radius * 0.3);
      for (double d = 0; d < o.length; d += step) o.drawPts.push_back(o.path->At(d));
      o.drawPts.push_back(o.path->At(o.length));
    }
    bm.objs.push_back(std::move(o));
  }
  std::stable_sort(bm.objs.begin(), bm.objs.end(), [](auto& a, auto& b) { return a.time < b.time; });
  if (bm.objs.empty()) { if (err) *err = "no hit objects"; return false; }
  return true;
}

// ── note stacking (port of lazer's OsuBeatmapProcessor.applyStacking, "v6+" algorithm) ──
// Overlapping objects that follow each other closely are nudged up-left so every one stays visible/clickable.
// Call once on a private copy, after difficulty (mods) are final; moves whole objects, slider paths included.
inline void ApplyStacking(Beatmap& bm) {
  if (bm.stacked) return;
  bm.stacked = true;
  const int n = (int)bm.objs.size();
  if (n == 0) return;
  auto& O = bm.objs;
  const double thr = (int)bm.preempt * bm.stackLeniency;
  const double kDist = 3;
  std::vector<int> sh(n, 0);
  auto spin = [&](int i) { return O[i].kind == HitObject::Spinner; };
  auto slider = [&](int i) { return O[i].kind == HitObject::Slider; };
  auto endT = [&](int i) { return O[i].kind == HitObject::Circle ? O[i].time : O[i].endTime; };
  for (int i = n - 1; i > 0; i--) {
    int cur = i, k = i;
    if (sh[i] != 0 || spin(i)) continue;
    if (O[i].kind == HitObject::Circle) {
      while (--k >= 0) {
        if (spin(k)) continue;
        if ((int)O[cur].time - (int)endT(k) > thr) break;
        if (slider(k) && Dist(O[k].EndPos(), O[cur].pos) < kDist) {
          const int offset = sh[cur] - sh[k] + 1;
          for (int j = k + 1; j <= i; j++)
            if (Dist(O[k].EndPos(), O[j].pos) < kDist) sh[j] -= offset;
          break;
        }
        if (Dist(O[k].pos, O[cur].pos) < kDist) { sh[k] = sh[cur] + 1; cur = k; }
      }
    } else if (slider(i)) {
      while (--k >= 0) {
        if (spin(k)) continue;
        if (O[cur].time - O[k].time > thr) break;
        if (Dist(O[k].EndPos(), O[cur].pos) < kDist) { sh[k] = sh[cur] + 1; cur = k; }
      }
    }
  }
  const double unit = bm.radius / 64.0 * -6.4;  // Scale * -6.4 (radius = 64 * Scale)
  for (int i = 0; i < n; i++) {
    if (sh[i] == 0) continue;
    const Vec2 d{sh[i] * unit, sh[i] * unit};
    HitObject& o = O[i];
    o.pos = o.pos + d;
    for (auto& c : o.ctrl) c = c + d;
    for (auto& p : o.drawPts) p = p + d;
    for (auto& e : o.events) e.pos = e.pos + d;
    if (o.path) {
      o.path = std::make_shared<SliderPath>(*o.path);
      for (auto& p : o.path->pts) p = p + d;
    }
  }
}
