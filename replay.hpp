// replay.hpp — local replay files: the recorded input log of a play, stored next to the scores
// (~/.local/share/terminal-osu/replays/<md5>_<when>.tsur). Playback feeds it back into the Sim (ReplayDriver).
// Format (little endian): "TSUR", u8 version, u8 md5 length + md5, u32 mods, i64 score, f64 accuracy, i32 maxCombo,
// i32 n300 n100 n50 nMiss, u8 rank length + rank, i64 when, f32 audio offset, u32 event count, then per event
// i32 time-us, u8 kind, u8 key bit, f32 x, f32 y. Loading is bounds-checked: a replay is untrusted input.
#pragma once
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "meta.hpp"
#include "sim.hpp"

struct Replay {
  std::string md5;
  unsigned mods = 0;
  long score = 0;
  double acc = 1;
  int combo = 0, n300 = 0, n100 = 0, n50 = 0, nMiss = 0;
  std::string rank;
  long when = 0;
  float offsetMs = 0;
  std::vector<ReplayEvt> ev;
};

inline std::string ReplayDir() {
  const char* h = getenv("HOME");
  return std::string(h ? h : ".") + "/.local/share/terminal-osu/replays";
}
inline std::string ReplayPath(const std::string& md5, long when) { return ReplayDir() + "/" + md5 + "_" + std::to_string(when) + ".tsur"; }

inline bool SaveReplay(const Replay& r, const std::string& path) {
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
  std::string b;
  auto put = [&](const void* p, size_t n) { b.append((const char*)p, n); };
  auto u8 = [&](uint8_t v) { put(&v, 1); };
  auto u32 = [&](uint32_t v) { put(&v, 4); };
  auto i32 = [&](int32_t v) { put(&v, 4); };
  auto i64 = [&](int64_t v) { put(&v, 8); };
  auto f32 = [&](float v) { put(&v, 4); };
  auto f64 = [&](double v) { put(&v, 8); };
  put("TSUR", 4);
  u8(1);
  u8((uint8_t)r.md5.size()); put(r.md5.data(), r.md5.size());
  u32(r.mods); i64(r.score); f64(r.acc); i32(r.combo); i32(r.n300); i32(r.n100); i32(r.n50); i32(r.nMiss);
  u8((uint8_t)std::min<size_t>(255, r.rank.size())); put(r.rank.data(), std::min<size_t>(255, r.rank.size()));
  i64(r.when); f32(r.offsetMs);
  u32((uint32_t)r.ev.size());
  for (const ReplayEvt& e : r.ev) { i32(e.tUs); u8(e.kind); u8(e.bit); f32(e.x); f32(e.y); }
  const std::string tmp = path + ".part";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(b.data(), (std::streamsize)b.size());
    if (!f) return false;
  }
  std::filesystem::rename(tmp, path, ec);
  return !ec;
}

inline bool LoadReplay(const std::string& path, Replay& out) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return false;
  const std::streamoff size = f.tellg();
  if (size < 16 || size > 200 * 1024 * 1024) return false;
  std::string b((size_t)size, '\0');
  f.seekg(0);
  f.read(b.data(), size);
  if (!f) return false;
  size_t pos = 0;
  bool bad = false;
  auto get = [&](void* p, size_t n) {
    if (bad || pos + n > b.size()) { bad = true; return; }
    memcpy(p, b.data() + pos, n);
    pos += n;
  };
  auto u8 = [&]() { uint8_t v = 0; get(&v, 1); return v; };
  auto u32 = [&]() { uint32_t v = 0; get(&v, 4); return v; };
  auto i32 = [&]() { int32_t v = 0; get(&v, 4); return v; };
  auto i64 = [&]() { int64_t v = 0; get(&v, 8); return v; };
  auto f32 = [&]() { float v = 0; get(&v, 4); return v; };
  auto f64 = [&]() { double v = 0; get(&v, 8); return v; };
  auto str = [&](size_t n) {
    std::string s;
    if (bad || pos + n > b.size()) { bad = true; return s; }
    s.assign(b.data() + pos, n);
    pos += n;
    return s;
  };
  if (b.compare(0, 4, "TSUR") != 0) return false;
  pos = 4;
  if (u8() != 1) return false;
  Replay r;
  r.md5 = str(u8());
  r.mods = u32(); r.score = (long)i64(); r.acc = f64(); r.combo = i32(); r.n300 = i32(); r.n100 = i32(); r.n50 = i32(); r.nMiss = i32();
  r.rank = str(u8());
  r.when = (long)i64(); r.offsetMs = f32();
  const uint32_t n = u32();
  if (bad || n > 20000000 || pos + (size_t)n * 14 != b.size()) return false;  // exact size: no trailing junk, no lies
  r.ev.resize(n);
  int32_t last = INT32_MIN;
  for (uint32_t i = 0; i < n; i++) {
    ReplayEvt& e = r.ev[i];
    e.tUs = i32(); e.kind = u8(); e.bit = u8(); e.x = f32(); e.y = f32();
    if (e.kind > 2 || e.tUs < last || !std::isfinite(e.x) || !std::isfinite(e.y)) return false;  // must be time-ordered and sane
    last = e.tUs;
  }
  if (bad) return false;
  out = std::move(r);
  return true;
}

// Replays are ~0.5 MB each: keep only those of the 5 best scores of a beatmap.
inline void PruneReplays(const std::string& md5, const std::vector<ScoreRec>& scoresBestFirst) {
  std::error_code ec;
  for (size_t i = 5; i < scoresBestFirst.size(); i++) std::filesystem::remove(ReplayPath(md5, scoresBestFirst[i].when), ec);
}
