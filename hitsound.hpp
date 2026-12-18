// hitsound.hpp — per-object hitsounds like osu!: sample bank (normal/soft/drum), additions
// (whistle / finish / clap), per-edge sounds on sliders, slider ticks, timing-point volume and sample
// index, and the map's own sample files. Samples the map does not ship are synthesised (we have no
// access to the default skin's recordings), so the *pattern* is right even when the timbre is generic.
#pragma once
#include <dirent.h>

#include <cstring>

#include <atomic>
#include <thread>
#include <map>

#include "audio.hpp"
#include "sim.hpp"

class HitSounds {
 public:
  using Pcm = std::shared_ptr<const std::vector<int16_t>>;

  // Loads every sample file this beatmap can trigger (in parallel); everything else is synthesised lazily.
  void Prepare(const Beatmap& bm) {
    bm_ = &bm;
    cache_.clear();
    files_.clear();
    if (DIR* d = opendir(bm.dir.c_str())) {
      while (dirent* e = readdir(d)) {
        std::string n = e->d_name, l = n;
        for (auto& c : l) c = (char)tolower((unsigned char)c);
        files_[l] = bm.dir + "/" + n;
      }
      closedir(d);
    }
    // which keys will be needed?
    std::vector<std::string> keys;
    auto need = [&](const std::string& k) { if (std::find(keys.begin(), keys.end(), k) == keys.end()) keys.push_back(k); };
    for (size_t i = 0; i < bm.objs.size(); i++) {
      const HitObject& o = bm.objs[i];
      const int edges = o.kind == HitObject::Slider ? o.slides + 1 : 1;
      for (int e = 0; e < edges; e++) {
        const double t = EdgeTime(o, e);
        Resolved r = Resolve(o, e, t);
        if (!r.file.empty()) { need("f:" + r.file); continue; }
        need(Key(r.bank, "hitnormal", r.index));
        if (r.mask & 2) need(Key(r.add, "hitwhistle", r.index));
        if (r.mask & 4) need(Key(r.add, "hitfinish", r.index));
        if (r.mask & 8) need(Key(r.add, "hitclap", r.index));
      }
      if (o.kind == HitObject::Slider && !o.events.empty()) {
        for (auto& ev : o.events)
          if (ev.type == 0) { Tp tp = TpAt(ev.time); need(Key(tp.set, "slidertick", tp.index)); }
      }
    }
    // decode on a small pool: every sample is its own ffmpeg process, so this is what keeps loading short
    std::vector<Pcm> out(keys.size());
    std::atomic<size_t> next{0};
    auto worker = [&] {
      for (size_t k; (k = next++) < keys.size();) out[k] = LoadKey(keys[k]);
    };
    std::vector<std::thread> pool;
    const size_t nt = std::min<size_t>(keys.size(), 16);
    for (size_t t = 0; t < nt; t++) pool.emplace_back(worker);
    for (auto& t : pool) t.join();
    for (size_t k = 0; k < keys.size(); k++) cache_[keys[k]] = out[k];
  }

  void Play(Audio& a, const SoundEvt& e) {
    if (!bm_ || e.obj < 0 || e.obj >= (int)bm_->objs.size()) return;
    const HitObject& o = bm_->objs[e.obj];
    if (e.kind == SoundEvt::Tick) {
      Tp tp = TpAt(e.t);
      a.PlaySample(Get(Key(tp.set, "slidertick", tp.index)), 0.7f * tp.vol / 100.f);
      return;
    }
    Resolved r = Resolve(o, e.edge, EdgeTime(o, e.edge));  // scheduled time, not the press time (lazer: sample points are looked up there)
    const float g = 0.9f * r.vol / 100.f;
    if (!r.file.empty()) { a.PlaySample(Get("f:" + r.file), g); return; }
    a.PlaySample(Get(Key(r.bank, "hitnormal", r.index)), g);
    if (r.mask & 2) a.PlaySample(Get(Key(r.add, "hitwhistle", r.index)), g);
    if (r.mask & 4) a.PlaySample(Get(Key(r.add, "hitfinish", r.index)), g);
    if (r.mask & 8) a.PlaySample(Get(Key(r.add, "hitclap", r.index)), g);
  }

 private:
  static double EdgeTime(const HitObject& o, int e) { return e == 0 ? o.time : o.time + o.duration * e / std::max(1, o.slides); }
  struct Tp { int set, index, vol; };
  struct Resolved { int mask, bank, add, index, vol; std::string file; };

  Tp TpAt(double t) const {
    const TimingPoint* pick = nullptr;
    for (auto& tp : bm_->timing) {
      if (tp.time <= t + 1) pick = &tp;  // legacy quirk: a point at the very same ms applies
      else break;
    }
    if (!pick && !bm_->timing.empty()) pick = &bm_->timing[0];
    if (!pick) return {bm_->defaultSampleSet, 0, 100};
    return {pick->sampleSet ? pick->sampleSet : bm_->defaultSampleSet, pick->sampleIndex, pick->volume};
  }

  Resolved Resolve(const HitObject& o, int edge, double t) const {
    Resolved r;
    Tp tp = TpAt(t);
    int mask = o.hitSound, nset = o.normalSet, aset = o.addSet;
    if (o.kind == HitObject::Slider) {
      if (edge < (int)o.edgeSounds.size()) mask = o.edgeSounds[edge];
      if (edge < (int)o.edgeSets.size()) {
        if (o.edgeSets[edge][0]) nset = o.edgeSets[edge][0];
        if (o.edgeSets[edge][1]) aset = o.edgeSets[edge][1];
      }
    }
    r.mask = mask;
    r.bank = nset ? nset : tp.set;
    r.add = aset ? aset : r.bank;
    r.index = o.sampleIndex ? o.sampleIndex : tp.index;
    r.vol = o.sampleVol > 0 ? o.sampleVol : tp.vol;
    r.file = o.sampleFile;
    return r;
  }

  // Custom sample bank 0 = "skin default" (never the map's files); 1 = map files, no suffix; N>=2 = suffix N.
  // Matches lazer: HitSampleInfo.UseBeatmapSamples = bank >= 1, Suffix = bank >= 2 (ConvertHitObjectParser).
  static std::string Key(int bank, const char* name, int index) {
    static const char* b[] = {"normal", "normal", "soft", "drum"};
    std::string k = std::string(b[std::max(0, std::min(3, bank))]) + "-" + name;
    if (index <= 0) return "skin:" + k;
    if (index > 1) k += std::to_string(index);
    return k;
  }

  Pcm Get(const std::string& key) {
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
    misses++;
    return cache_[key] = LoadKey(key);  // not pre-loaded (shouldn't happen): load / synth now
  }

  // Native reader for plain PCM WAVs (the common case): ~100x cheaper than spawning ffmpeg per sample.
  static bool ReadWav(const std::string& path, std::vector<int16_t>& out) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    std::vector<unsigned char> b;
    unsigned char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) b.insert(b.end(), buf, buf + n);
    fclose(fp);
    if (b.size() < 44 || memcmp(b.data(), "RIFF", 4) || memcmp(b.data() + 8, "WAVE", 4)) return false;
    auto u16 = [&](size_t p) { return (unsigned)(b[p] | b[p + 1] << 8); };
    auto u32 = [&](size_t p) { return (size_t)(b[p] | b[p + 1] << 8 | b[p + 2] << 16 | (size_t)b[p + 3] << 24); };
    unsigned fmt = 0, ch = 0, rate = 0, bits = 0;
    size_t dpos = 0, dlen = 0;
    for (size_t p = 12; p + 8 <= b.size();) {
      size_t len = u32(p + 4);
      if (!memcmp(&b[p], "fmt ", 4) && p + 24 <= b.size()) { fmt = u16(p + 8); ch = u16(p + 10); rate = (unsigned)u32(p + 12); bits = u16(p + 22); }
      else if (!memcmp(&b[p], "data", 4)) { dpos = p + 8; dlen = std::min(len, b.size() - dpos); break; }
      p += 8 + len + (len & 1);
    }
    if (fmt != 1 || (bits != 16 && bits != 8) || ch < 1 || ch > 2 || rate < 8000 || rate > 192000 || !dpos) return false;
    const size_t bps = bits / 8, frames = dlen / (bps * ch);
    auto at = [&](size_t f, unsigned c) -> double {
      const size_t q = dpos + (f * ch + c) * bps;
      return bits == 16 ? (int16_t)(b[q] | b[q + 1] << 8) : (b[q] - 128) * 256.0;
    };
    const size_t outN = (size_t)((double)frames * 48000.0 / rate);
    out.assign(outN * 2, 0);
    for (size_t i = 0; i < outN; i++) {
      const double src = (double)i * rate / 48000.0;
      const size_t f0 = (size_t)src, f1 = std::min(f0 + 1, frames - 1);
      const double fr = src - f0;
      for (unsigned c = 0; c < 2; c++) {
        const unsigned cc = ch == 1 ? 0 : c;
        out[2 * i + c] = (int16_t)(at(f0, cc) * (1 - fr) + at(f1, cc) * fr);
      }
    }
    return outN > 0;
  }
  static bool Decode(const std::string& path, std::vector<int16_t>& v) {
    return ReadWav(path, v) || LoadPcm(path, v);
  }

  Pcm Find(const std::string& base) const {  // base without extension, lower case
    for (const char* ext : {".wav", ".ogg", ".mp3"}) {
      auto f = files_.find(base + ext);
      if (f != files_.end()) {
        std::vector<int16_t> v;
        if (Decode(f->second, v) && !v.empty()) return std::make_shared<const std::vector<int16_t>>(std::move(v));
      }
    }
    return nullptr;
  }

  Pcm LoadKey(const std::string& key) const {
    if (key.rfind("f:", 0) == 0) {
      std::string n = key.substr(2);
      std::string l = n;
      for (auto& c : l) c = (char)tolower((unsigned char)c);
      auto f = files_.find(l);
      if (f != files_.end()) {
        std::vector<int16_t> v;
        if (Decode(f->second, v) && !v.empty()) return std::make_shared<const std::vector<int16_t>>(std::move(v));
      }
      size_t d = l.rfind('.');
      if (d != std::string::npos) if (Pcm p = Find(l.substr(0, d))) return p;
      if (Pcm p = Find(l)) return p;
      return Synth("normal-hitnormal");
    }
    if (key.rfind("skin:", 0) == 0) return Synth(key.substr(5));
    // lazer lookup order: bank-name+suffix, bank-name, name (all from the map's files)
    if (Pcm p = Find(key)) return p;
    size_t n = key.size();
    while (n > 0 && isdigit((unsigned char)key[n - 1])) n--;
    if (n < key.size()) if (Pcm p = Find(key.substr(0, n))) return p;
    if (Pcm p = Find(key.substr(key.find('-') + 1))) return p;
    return Synth(key.substr(0, n));
  }

  // ── synthesised stand-ins for the default samples ──
  static Pcm Synth(const std::string& key) {
    const size_t dash = key.find('-');
    const std::string bank = key.substr(0, dash), name = key.substr(dash + 1);
    const double pitch = bank == "soft" ? 0.9 : bank == "drum" ? 0.65 : 1.0;
    const double amp = bank == "soft" ? 0.75 : 1.0;
    std::vector<int16_t> v;
    if (name == "hitnormal") v = SynthClick(1500 * pitch, 45, bank == "drum" ? 14 : 9, 0.5 * amp);
    else if (name == "slidertick") v = SynthClick(2600 * pitch, 22, 4, 0.35 * amp);
    else if (name == "hitwhistle") {
      const int n = 48 * 190;
      v.assign(n * 2, 0);
      double ph = 0;
      for (int i = 0; i < n; i++) {
        double t = i / 48000.0, f = (2300 + 600 * std::min(1.0, t / 0.12)) * pitch;
        ph += 2 * M_PI * f / 48000.0;
        double env = std::min(1.0, t / 0.01) * std::exp(-t * 14);
        v[2 * i] = v[2 * i + 1] = (int16_t)(std::sin(ph) * env * 0.42 * amp * 32000);
      }
    } else if (name == "hitfinish") {
      const int n = 48 * 450;
      v.assign(n * 2, 0);
      uint32_t r = 12345;
      for (int i = 0; i < n; i++) {
        double t = i / 48000.0;
        r = r * 1664525u + 1013904223u;
        double noise = ((r >> 9) & 0xffff) / 32768.0 - 1.0;
        double s = noise * std::exp(-t * 9) * 0.55 + std::sin(2 * M_PI * 170 * pitch * t) * std::exp(-t * 18) * 0.6;
        v[2 * i] = v[2 * i + 1] = (int16_t)(std::max(-1.0, std::min(1.0, s * amp)) * 30000);
      }
    } else if (name == "hitclap") {
      const int n = 48 * 160;
      v.assign(n * 2, 0);
      uint32_t r = 777;
      double prev = 0;
      for (int i = 0; i < n; i++) {
        double t = i / 48000.0, env = 0;
        for (double off : {0.0, 0.011, 0.023}) if (t >= off) env += std::exp(-(t - off) * 70);
        r = r * 1664525u + 1013904223u;
        double noise = ((r >> 9) & 0xffff) / 32768.0 - 1.0, hp = noise - prev * 0.7;
        prev = noise;
        v[2 * i] = v[2 * i + 1] = (int16_t)(std::max(-1.0, std::min(1.0, hp * env * 0.45 * amp)) * 30000);
      }
    } else v = SynthClick(1500 * pitch, 45, 9, 0.5 * amp);
    return std::make_shared<const std::vector<int16_t>>(std::move(v));
  }

  public:
  int misses = 0;  // lookups that weren't preloaded (would block gameplay): must stay 0
  private:
  const Beatmap* bm_ = nullptr;
  std::map<std::string, std::string> files_;
  std::map<std::string, Pcm> cache_;
};
