// audio.hpp — the audio device IS the game clock.
// One PulseAudio playback stream; a mixer thread writes the song + hitsound voices in small
// chunks. Game time = (frames written - device latency) / rate, smoothed against the wall clock.
#pragma once
#include <pulse/error.h>
#include <pulse/simple.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "clock.hpp"

// Decode any audio file to 48 kHz stereo s16 via ffmpeg.
// `tempo` != 1 time-stretches without changing pitch (DT / HT); atempo accepts 0.5..2.
// `pitch` (Nightcore / Daycore): speed the audio up or down with its pitch instead of time-stretching it.
inline bool LoadPcm(const std::string& path, std::vector<int16_t>& out, double tempo = 1.0, bool pitch = false) {
  std::string cmd = "ffmpeg -v error -nostdin -i '";
  for (char c : path) { if (c == '\'') cmd += "'\\''"; else cmd += c; }
  cmd += "' ";
  if (tempo != 1.0) {
    char b[96];
    if (pitch) snprintf(b, sizeof b, "-af aresample=48000,asetrate=%d,aresample=48000 ", (int)std::lround(48000 * tempo));
    else snprintf(b, sizeof b, "-af atempo=%.4f ", tempo);
    cmd += b;
  }
  cmd += "-f s16le -ac 2 -ar 48000 - 2>/dev/null";
  FILE* p = popen(cmd.c_str(), "r");
  if (!p) return false;
  out.clear();
  std::vector<int16_t> buf(1 << 16);
  size_t n;
  while ((n = fread(buf.data(), sizeof(int16_t), buf.size(), p)) > 0) out.insert(out.end(), buf.begin(), buf.begin() + n);
  pclose(p);
  return !out.empty();
}

inline std::vector<int16_t> SynthClick(double freq, double ms, double decayMs, double amp) {
  const int n = (int)(48.0 * ms);
  std::vector<int16_t> v(n * 2);
  for (int i = 0; i < n; i++) {
    double t = i / 48000.0;
    double s = amp * std::sin(2 * M_PI * freq * t) * std::exp(-t * 1000 / decayMs) +
               amp * 0.4 * std::sin(2 * M_PI * freq * 2.01 * t) * std::exp(-t * 1000 / (decayMs * 0.5));
    v[2 * i] = v[2 * i + 1] = (int16_t)(std::max(-1.0, std::min(1.0, s)) * 32000);
  }
  return v;
}

class Audio {
 public:
  ~Audio() { Stop(); }

  // `hit` may be empty -> synthetic click. Returns true if a real audio device is in use.
  bool Start(std::vector<int16_t> music, double leadInMs, std::vector<int16_t> hit, bool enableDevice = true) {
    Stop();
    music_ = std::move(music);
    leadMs_ = leadInMs;
    hit_ = hit.empty() ? SynthClick(1500, 45, 9, 0.5) : std::move(hit);
    tick_ = SynthClick(2600, 22, 4, 0.35);
    paused_ = false;
    frames_ = 0;
    haveOff_ = false;
    stop_ = false;
    wall0_ = NowS();
    frozen_ = (-leadInMs + userOffset_) * rate_;
    dev_ = nullptr;
    if (enableDevice) {
      pa_sample_spec ss{PA_SAMPLE_S16LE, 48000, 2};
      pa_buffer_attr ba;
      ba.maxlength = (uint32_t)-1;
      ba.tlength = (uint32_t)(48000 * 4 * 0.030);  // ~30 ms target latency
      ba.prebuf = (uint32_t)-1;
      ba.minreq = (uint32_t)-1;
      ba.fragsize = (uint32_t)-1;
      int err = 0;
      dev_ = pa_simple_new(nullptr, "tsu", PA_STREAM_PLAYBACK, nullptr, "game", &ss, nullptr, &ba, &err);
      if (!dev_) fprintf(stderr, "audio: %s (running silent)\n", pa_strerror(err));
    }
    thread_ = std::thread(&Audio::Loop, this);
    if (dev_) {  // wait until the clock has settled
      for (int i = 0; i < 400 && !stable_; i++) usleep(5000);
    }
    return dev_ != nullptr;
  }

  void Stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    if (dev_) { pa_simple_free(dev_); dev_ = nullptr; }
    stable_ = false;
  }

  void Pause(bool p) {
    if (p == paused_) return;
    const double now = NowS();
    if (p) {
      frozen_ = TimeMs(now);
      pauseWall_ = now;
      flushReq_ = true;  // mixer thread drops queued audio and rewinds to the audible position
    } else {
      flushReq_ = false;
      wall0_ = wall0_ + (now - pauseWall_);  // silent clock: skip the time spent paused
      haveOff_ = false;                      // device clock: re-sync from the next write
    }
    paused_ = p;
  }
  bool Paused() const { return paused_; }

  void SetOffsetMs(double ms) { userOffset_ = ms; }
  // Gameplay clock rate (DT 1.5 / HT 0.75): TimeMs() reports song-time ms; the PCM must be time-stretched to match.
  void SetRate(double r) { rate_ = r; }
  void SetMusicGain(float g) { musicGain_ = g; }
  void SetEffectGain(float g) { effectGain_ = g; }

  // Jump `songDeltaMs` of song time forward (or back) while playing — used by "skip intro".
  void SeekBy(double songDeltaMs) {
    const bool wasPaused = paused_;
    const int done0 = flushDone_;
    if (!wasPaused) Pause(true);  // freezes the clock and has the mixer thread drop its queued audio
    for (int i = 0; i < 100 && flushDone_ == done0; i++) usleep(2000);
    const double r = rate_ > 0 ? rate_ : 1.0;
    frames_ += (long)std::lround(songDeltaMs / r * 48.0);
    frozen_ = frozen_ + songDeltaMs;
    if (!dev_) wall0_ = wall0_ - songDeltaMs / r / 1000.0;  // silent clock
    if (!wasPaused) Pause(false);
  }

  // Game time (ms) at wall-clock time `wall` (NowS()).
  double TimeMs(double wall) const {
    if (paused_) return frozen_;
    if (!dev_) return ((wall - wall0_) * 1000.0 - leadMs_ + userOffset_) * rate_;
    if (!haveOff_) return frozen_;  // device clock not synced yet (just started / just resumed)
    return ((wall + off_) * 1000.0 - leadMs_ + userOffset_) * rate_;
  }

  // Play an arbitrary sample (48 kHz stereo s16) once; the shared_ptr keeps it alive while it mixes.
  void PlaySample(std::shared_ptr<const std::vector<int16_t>> d, float gain) {
    if (!d || d->empty()) return;
    std::lock_guard<std::mutex> l(vmu_);
    if (voices_.size() > 32) return;
    const std::vector<int16_t>* raw = d.get();
    voices_.push_back({raw, 0, gain, std::move(d)});
  }

  enum { HIT = 0, TICK = 1, SOFT = 2 };
  void Click(int kind) {
    std::lock_guard<std::mutex> l(vmu_);
    if (voices_.size() > 24) return;
    if (kind == TICK) voices_.push_back({&tick_, 0, 0.55f});
    else voices_.push_back({&hit_, 0, kind == SOFT ? 0.45f : 0.9f});
  }

 private:
  struct Voice {
    const std::vector<int16_t>* d;
    size_t pos;
    float gain;
    std::shared_ptr<const std::vector<int16_t>> keep = nullptr;
  };

  void Loop() {
    constexpr int CH = 256;  // frames per chunk (~5.3 ms)
    std::vector<int16_t> buf(CH * 2);
    std::vector<float> mix(CH * 2);
    const long leadFrames = (long)(leadMs_ * 48);
    int written = 0;
    double nextWall = NowS();
    while (!stop_) {
      if (paused_) {
        if (flushReq_.exchange(false)) {
          if (dev_) {
            int err;
            pa_usec_t lat = pa_simple_get_latency(dev_, &err);
            pa_simple_flush(dev_, &err);
            frames_ = std::max(0L, frames_.load() - (long)(lat * 48 / 1000));
          }
          flushDone_++;
        }
        usleep(4000);
        nextWall = NowS();
        continue;
      }
      std::fill(mix.begin(), mix.end(), 0.f);
      // song
      for (int i = 0; i < CH; i++) {
        long f = frames_ + i - leadFrames;
        if (f >= 0 && (size_t)(f * 2 + 1) < music_.size()) {
          mix[2 * i] += music_[f * 2] * musicGain_;
          mix[2 * i + 1] += music_[f * 2 + 1] * musicGain_;
        }
      }
      // voices
      {
        const float eg = effectGain_;
        std::lock_guard<std::mutex> l(vmu_);
        for (auto it = voices_.begin(); it != voices_.end();) {
          const auto& d = *it->d;
          int i = 0;
          for (; i < CH && it->pos * 2 + 1 < d.size(); i++, it->pos++) {
            mix[2 * i] += d[it->pos * 2] * it->gain * eg;
            mix[2 * i + 1] += d[it->pos * 2 + 1] * it->gain * eg;
          }
          if (it->pos * 2 + 1 >= d.size()) it = voices_.erase(it); else ++it;
        }
      }
      for (int i = 0; i < CH * 2; i++) buf[i] = (int16_t)std::max(-32768.f, std::min(32767.f, mix[i]));
      frames_ += CH;
      if (dev_) {
        int err;
        if (pa_simple_write(dev_, buf.data(), buf.size() * 2, &err) < 0) { fprintf(stderr, "audio write: %s\n", pa_strerror(err)); break; }
        pa_usec_t lat = pa_simple_get_latency(dev_, &err);
        double audible = (double)frames_ / 48000.0 - lat / 1e6;
        double sample = audible - NowS();
        if (!haveOff_) { off_ = sample; haveOff_ = true; written = 0; }
        else off_ = off_ + 0.03 * (sample - off_);
        if (++written > 120) stable_ = true;
      } else {  // silent fallback: pace by wall clock
        nextWall += CH / 48000.0;
        double d = nextWall - NowS();
        if (d > 0) std::this_thread::sleep_for(std::chrono::duration<double>(d));
        stable_ = true;
      }
    }
  }

  std::vector<int16_t> music_, hit_, tick_;
  double leadMs_ = 2000;
  pa_simple* dev_ = nullptr;
  std::thread thread_;
  std::atomic<bool> stop_{false}, paused_{false}, stable_{false}, haveOff_{false}, flushReq_{false};
  std::atomic<long> frames_{0};
  std::atomic<double> off_{0}, frozen_{0}, userOffset_{0};
  std::atomic<float> musicGain_{0.55f}, effectGain_{1.f};
  std::atomic<int> flushDone_{0};
  double rate_ = 1.0;
  std::atomic<double> wall0_{0}, pauseWall_{0};
  std::mutex vmu_;
  std::vector<Voice> voices_;
};
