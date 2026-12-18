// preview.hpp — menu music: plays the selected song from its preview point on a worker thread, so
// opening the audio device / decoding never stalls the UI. Also provides the beat phase for the logo pulse.
#pragma once
#include <condition_variable>

#include "audio.hpp"
#include "beatmap.hpp"

class Preview {
 public:
  ~Preview() {
    {
      std::lock_guard<std::mutex> l(mu_);
      quit_ = true;
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
  }
  void Enable(bool e) { enabled_ = e; }

  // Ask for this beatmap's song (same file as what's playing = no change).
  void Request(const Beatmap& bm) {
    if (!enabled_) return;
    const std::string key = bm.dir + "/" + bm.audioFile;
    {
      std::lock_guard<std::mutex> l(mu_);
      if (want_ == key) return;
      want_ = key;
      wantPrev_ = bm.previewTime > 0 ? bm.previewTime : bm.LengthMs() * 0.4;
      if (!th_.joinable()) th_ = std::thread(&Preview::Worker, this);
    }
    cv_.notify_all();
  }
  // Play an audio file directly (a downloaded mirror preview): from its start, looping.
  void RequestFile(const std::string& path) {
    if (!enabled_) return;
    {
      std::lock_guard<std::mutex> l(mu_);
      if (want_ == path) return;
      want_ = path;
      wantPrev_ = 0;
      if (!th_.joinable()) th_ = std::thread(&Preview::Worker, this);
    }
    cv_.notify_all();
  }
  // Stop and wait until the device has been released (call before starting gameplay audio).
  void Stop() {
    if (!enabled_ || !th_.joinable()) return;
    {
      std::lock_guard<std::mutex> l(mu_);
      want_.clear();
    }
    cv_.notify_all();
    for (int i = 0; i < 1000 && (playing_ || busy_); i++) usleep(5000);
  }
  // Absolute position in the song (ms), or -1 when nothing is playing.
  double SongMs() const { return playing_ ? startMs_ + audio_.TimeMs(NowS()) : -1; }

 private:
  void StartPlay(double prevMs) {
    const size_t frames = full_.size() / 2;
    size_t f0 = (size_t)std::max(0.0, prevMs) * 48;
    if (f0 + 48000 * 6 > frames) f0 = 0;
    std::vector<int16_t> slice(full_.begin() + f0 * 2, full_.end());
    const size_t fade = 48 * 700;
    for (size_t i = 0; i < std::min(fade, slice.size() / 2); i++) {
      float k = (float)i / fade;
      slice[2 * i] = (int16_t)(slice[2 * i] * k);
      slice[2 * i + 1] = (int16_t)(slice[2 * i + 1] * k);
    }
    audio_.SetMusicGain(0.6f);
    startMs_ = f0 / 48.0;
    lenMs_ = slice.size() / 2 / 48.0;
    audio_.Start(std::move(slice), 0, {}, true);
    playing_ = true;
  }
  void Worker() {
    std::string have;
    double prev = 0;
    while (true) {
      std::string w;
      {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait_for(lk, std::chrono::milliseconds(300), [&] { return quit_ || want_ != have; });
        if (quit_) break;
        w = want_;
        prev = wantPrev_;
      }
      busy_ = true;
      if (w != have) {
        if (playing_) { playing_ = false; audio_.Stop(); }
        have = w;
        full_.clear();
        if (!w.empty() && LoadPcm(w, full_)) {
          bool still;
          {
            std::lock_guard<std::mutex> l(mu_);
            still = want_ == w;
          }
          if (still) StartPlay(prev);
        }
      } else if (playing_ && audio_.TimeMs(NowS()) > lenMs_ + 200) {  // loop the preview
        audio_.Stop();
        StartPlay(prev);
      }
      busy_ = false;
    }
    if (playing_) { playing_ = false; audio_.Stop(); }
  }

  bool enabled_ = false;
  std::mutex mu_;
  std::condition_variable cv_;
  std::string want_;
  double wantPrev_ = 0;
  bool quit_ = false;
  std::thread th_;
  Audio audio_;
  std::vector<int16_t> full_;
  std::atomic<bool> playing_{false}, busy_{false};
  std::atomic<double> startMs_{0}, lenMs_{0};
};

// 1.0 right on the beat, decaying to 0 over the first third of the beat.
inline double BeatPulse(const Beatmap& bm, double songMs, double wallS) {
  double beatLen = 500, off = 0;
  for (auto& tp : bm.timing)
    if (tp.uninherited && tp.beatLength > 0) {
      if (songMs >= 0 && tp.time > songMs) break;
      beatLen = tp.beatLength;
      off = tp.time;
    }
  double t = songMs >= 0 ? songMs : wallS * 1000.0;
  double ph = std::fmod((t - off) / beatLen, 1.0);
  if (ph < 0) ph += 1;
  return std::pow(std::max(0.0, 1.0 - ph * 3), 2);
}
