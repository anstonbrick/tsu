// meta.hpp — star-rating estimate, mods, local score storage.
// The star rating is an ESTIMATE (aim + speed strain model after the classic osu!standard calculator),
// not lazer's full difficulty calculator; the UI marks it with "~".
#pragma once
#include <sys/stat.h>

#include <ctime>
#include <filesystem>
#include <set>
#include <map>
#include <fstream>
#include <sstream>

#include "beatmap.hpp"

inline double StarRating(const Beatmap& bm, double rate = 1.0) {
  const auto& O = bm.objs;
  if (O.size() < 2) return 0;
  const double scale = 52.0 / std::max(1.0, bm.radius);
  double aim = 0, spd = 0;
  std::vector<double> aimPeaks, spdPeaks;
  double sectionEnd = O[0].time + 400 * rate, aMax = 0, sMax = 0;
  for (size_t i = 1; i < O.size(); i++) {
    const HitObject& p = O[i - 1];
    const HitObject& c = O[i];
    if (c.kind == HitObject::Spinner || p.kind == HitObject::Spinner) continue;
    const double delta = std::max(1.0, (c.time - p.time) / rate), st = std::max(delta, 50.0);
    double travel = p.kind == HitObject::Slider ? p.length * p.slides * scale * 0.5 : 0;
    double jump = Dist(p.EndPos(), c.pos) * scale;
    double aimV = std::pow(jump + travel * 0.4, 0.99) / st;
    double bonus = 1.0;
    if (st < 100) bonus += std::pow((100 - st) / 40.0, 2);
    double spdV = bonus * (1.0 + std::pow(std::min(jump, 125.0) / 125.0, 3.5) * 0.9) / st;
    aim = aim * std::pow(0.15, delta / 1000) + aimV * 26.25;
    spd = spd * std::pow(0.30, delta / 1000) + spdV * 1400;
    while (c.time > sectionEnd) {
      aimPeaks.push_back(aMax); spdPeaks.push_back(sMax);
      aMax = sMax = 0;
      sectionEnd += 400 * rate;
    }
    aMax = std::max(aMax, aim);
    sMax = std::max(sMax, spd);
  }
  aimPeaks.push_back(aMax); spdPeaks.push_back(sMax);
  auto value = [](std::vector<double> v) {
    std::sort(v.begin(), v.end(), std::greater<double>());
    double w = 1, sum = 0;
    for (double x : v) { sum += x * w; w *= 0.9; }
    return sum;
  };
  const double a = std::sqrt(value(aimPeaks)) * 0.0675, s = std::sqrt(value(spdPeaks)) * 0.0675;
  return (a + s + std::fabs(a - s) * 0.5) * 0.9;
}

// ── mods ──
enum Mod : unsigned {
  M_NF = 1, M_EZ = 2, M_HD = 4, M_HR = 8, M_AUTO = 16, M_DT = 32, M_HT = 64,
  M_SD = 128, M_PF = 256, M_NC = 512, M_DC = 1024, M_FL = 2048, M_RX = 4096, M_AP = 8192, M_SO = 16384
};
struct ModInfo {
  unsigned bit;
  const char* acr;
  const char* name;
  const char* desc;
  double mult;
  int col;  // mod-select column: 0 difficulty reduction, 1 difficulty increase, 2 automation
};
inline const ModInfo* ModList(int& n) {
  static const ModInfo m[] = {
      {M_EZ, "EZ", "Easy", "Larger circles, more forgiving timing and slower approach.", 0.5, 0},
      {M_NF, "NF", "No Fail", "You can't fail, no matter what.", 0.5, 0},
      {M_HT, "HT", "Half Time", "Less zoom... the song plays at 0.75x speed.", 0.3, 0},
      {M_DC, "DC", "Daycore", "Half time, with the pitch dropping too.", 0.3, 0},
      {M_HD, "HD", "Hidden", "Play with fading circles.", 1.06, 1},
      {M_HR, "HR", "Hard Rock", "Everything just got a bit harder... and upside down.", 1.06, 1},
      {M_SD, "SD", "Sudden Death", "Miss and fail.", 1.0, 1},
      {M_PF, "PF", "Perfect", "SS or quit.", 1.0, 1},
      {M_DT, "DT", "Double Time", "Zoom zoom... the song plays at 1.5x speed.", 1.12, 1},
      {M_NC, "NC", "Nightcore", "Uguuuuuuuu... faster, higher pitched.", 1.12, 1},
      {M_FL, "FL", "Flashlight", "Restricted view area around the cursor.", 1.12, 1},
      {M_RX, "RX", "Relax", "You don't need to click. Give your clicking/tapping fingers a break.", 0.1, 2},
      {M_AP, "AP", "Autopilot", "Automatic cursor movement - just follow the rhythm.", 0.1, 2},
      {M_SO, "SO", "Spun Out", "Spinners will be automatically completed.", 0.9, 2},
      {M_AUTO, "AT", "Autoplay", "Watch a perfect automated play through the song.", 1.0, 2}};
  n = 15;
  return m;
}
inline double ModRate(unsigned mods) { return (mods & (M_DT | M_NC)) ? 1.5 : (mods & (M_HT | M_DC)) ? 0.75 : 1.0; }
inline bool ModPitch(unsigned mods) { return mods & (M_NC | M_DC); }  // speed change shifts the pitch too
// Mods that can't be active together with `bit` (cleared when `bit` is switched on).
inline unsigned ModConflicts(unsigned bit) {
  switch (bit) {
    case M_EZ: return M_HR;
    case M_HR: return M_EZ;
    case M_DT: return M_HT | M_DC | M_NC;
    case M_NC: return M_HT | M_DC | M_DT;
    case M_HT: return M_DT | M_NC | M_DC;
    case M_DC: return M_DT | M_NC | M_HT;
    case M_NF: return M_SD | M_PF;
    case M_SD: return M_PF | M_NF;
    case M_PF: return M_SD | M_NF;
    case M_RX: return M_AP | M_AUTO;
    case M_AP: return M_RX | M_SO | M_AUTO;
    case M_SO: return M_AP | M_AUTO;
    case M_AUTO: return M_RX | M_AP | M_SO | M_SD | M_PF;
  }
  return 0;
}
inline double ModMultiplier(unsigned mods) {
  int n;
  const ModInfo* m = ModList(n);
  double k = 1;
  for (int i = 0; i < n; i++)
    if ((mods & m[i].bit) && m[i].bit != M_AUTO) k *= m[i].mult;
  return k;
}
inline std::string ModString(unsigned mods) {
  int n;
  const ModInfo* m = ModList(n);
  std::string s;
  for (int i = 0; i < n; i++)
    if (mods & m[i].bit) s += (s.empty() ? "" : " ") + std::string(m[i].acr);
  return s;
}

// Returns a copy of `bm` with difficulty mods applied (EZ halves, HR scales + flips vertically).
inline Beatmap ApplyMods(const Beatmap& src, unsigned mods) {
  Beatmap bm = src;
  if (mods & M_EZ) { bm.cs *= 0.5; bm.ar *= 0.5; bm.od *= 0.5; bm.hp *= 0.5; }
  if (mods & M_HR) {
    bm.cs = std::min(10.0, bm.cs * 1.3);
    bm.ar = std::min(10.0, bm.ar * 1.4);
    bm.od = std::min(10.0, bm.od * 1.4);
    bm.hp = std::min(10.0, bm.hp * 1.4);
    for (auto& o : bm.objs) {
      o.pos.y = 384 - o.pos.y;
      for (auto& c : o.ctrl) c.y = 384 - c.y;
      for (auto& p : o.drawPts) p.y = 384 - p.y;
      for (auto& e : o.events) e.pos.y = 384 - e.pos.y;
      if (o.path) {
        o.path = std::make_shared<SliderPath>(*o.path);
        for (auto& p : o.path->pts) p.y = 384 - p.y;
      }
    }
  }
  bm.DeriveDifficulty();
  ApplyStacking(bm);
  return bm;
}

// ── local scores (one TSV line per play) ──
struct ScoreRec {
  std::string key;
  long score = 0;
  double acc = 1;
  int combo = 0, n300 = 0, n100 = 0, n50 = 0, nMiss = 0;
  std::string rank;
  unsigned mods = 0;
  long when = 0;
  double ur = 0;
};
// Scores are keyed by the beatmap file's MD5 (osu!'s own identity). Before that they were keyed by
// "artist|title|version|creator", which collides for two maps sharing those fields.
inline std::string LegacyScoreKey(const Beatmap& b) { return b.artist + "|" + b.title + "|" + b.version + "|" + b.creator; }
inline std::string ScoreKey(const Beatmap& b) { return b.md5.empty() ? LegacyScoreKey(b) : "md5:" + b.md5; }
inline std::string ScoresPath() {
  const char* h = getenv("HOME");
  return std::string(h ? h : ".") + "/.local/share/terminal-osu/scores.tsv";
}
inline std::vector<ScoreRec> LoadScores(const std::string& key) {
  std::vector<ScoreRec> v;
  std::ifstream f(ScoresPath());
  std::string line;
  while (std::getline(f, line)) {
    std::vector<std::string> p;
    std::stringstream ss(line);
    std::string t;
    while (std::getline(ss, t, '\t')) p.push_back(t);
    if (p.size() < 12 || p[0] != key) continue;
    ScoreRec r;
    r.key = key; r.score = atol(p[1].c_str()); r.acc = atof(p[2].c_str()); r.combo = atoi(p[3].c_str());
    r.n300 = atoi(p[4].c_str()); r.n100 = atoi(p[5].c_str()); r.n50 = atoi(p[6].c_str()); r.nMiss = atoi(p[7].c_str());
    r.rank = p[8]; r.mods = (unsigned)atoi(p[9].c_str()); r.when = atol(p[10].c_str()); r.ur = atof(p[11].c_str());
    v.push_back(r);
  }
  std::sort(v.begin(), v.end(), [](const ScoreRec& a, const ScoreRec& b) { return a.score > b.score; });
  return v;
}
inline void SaveScore(const ScoreRec& r) {
  std::string path = ScoresPath();
  size_t sl = path.find_last_of('/');
  std::string dir = path.substr(0, sl), acc;
  for (size_t i = 1; i < dir.size(); i++)
    if (dir[i] == '/') mkdir(dir.substr(0, i).c_str(), 0755);
  mkdir(dir.c_str(), 0755);
  std::ofstream f(path, std::ios::app);
  f << r.key << '\t' << r.score << '\t' << r.acc << '\t' << r.combo << '\t' << r.n300 << '\t' << r.n100 << '\t' << r.n50 << '\t' << r.nMiss
    << '\t' << r.rank << '\t' << r.mods << '\t' << r.when << '\t' << r.ur << '\n';
}

// One-off, idempotent: rewrites old-style keys to MD5 keys for every library map whose old key is unambiguous
// (two library maps sharing an old key can't be told apart, so those lines are left alone). Keeps a backup.
inline int MigrateScoreKeys(const std::vector<const Beatmap*>& lib) {
  std::map<std::string, std::string> to;
  std::set<std::string> dup;
  for (const Beatmap* b : lib) {
    if (b->md5.empty()) continue;
    const std::string lk = LegacyScoreKey(*b);
    auto it = to.find(lk);
    if (it == to.end()) to[lk] = ScoreKey(*b);
    else if (it->second != ScoreKey(*b)) dup.insert(lk);
  }
  const std::string path = ScoresPath();
  std::ifstream in(path);
  if (!in) return 0;
  std::vector<std::string> lines;
  std::string line;
  int changed = 0;
  while (std::getline(in, line)) {
    const size_t t = line.find('\t');
    if (t != std::string::npos && line.compare(0, 4, "md5:") != 0) {
      const std::string k = line.substr(0, t);
      auto it = to.find(k);
      if (it != to.end() && !dup.count(k)) { line = it->second + line.substr(t); changed++; }
    }
    lines.push_back(line);
  }
  in.close();
  if (!changed) return 0;
  std::error_code ec;
  if (!std::filesystem::exists(path + ".pre-md5", ec)) std::filesystem::copy_file(path, path + ".pre-md5", ec);
  std::ofstream out(path, std::ios::trunc);
  for (auto& l : lines) out << l << '\n';
  return changed;
}

// Best local score per beatmap (for the rank badge on carousel panels).
inline std::map<std::string, ScoreRec>& BestScores() {
  static std::map<std::string, ScoreRec> best;
  return best;
}
inline void RefreshBestScores() {
  auto& b = BestScores();
  b.clear();
  std::ifstream f(ScoresPath());
  std::string line;
  while (std::getline(f, line)) {
    size_t t = line.find('\t');
    if (t == std::string::npos) continue;
    std::string key = line.substr(0, t);
    auto v = LoadScores(key);  // small files; fine
    if (!v.empty()) b[key] = v.front();
  }
}
