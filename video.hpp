// video.hpp — beatmap video backgrounds, modelled on lazer's DrawableStoryboardVideo:
//  * `Video,<offset>,"file"` (or legacy event type 1); only the first video, only lazer's supported extensions;
//  * the video lives behind everything, "Fill" mode (cover-crop, centred), and plays from `songTime - offset`
//    (it is seeked by the clock, never free-running, so pause / retry / lead-in all stay in sync);
//  * fades in over 500 ms at its start time and out over the last 500 ms of its duration;
//  * it is dimmed with the same background dim as the still image, which shows through before/after the video.
// TUI-specific: ffmpeg scales+crops straight to the sub-pixel raster (aspect-corrected) and a reader thread keeps
// a few frames buffered; if the decoder falls behind we just hold the last frame, and re-seek if it is far off.
#pragma once
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include "clock.hpp"
#include "gfx.hpp"

class VideoBg {
 public:
  ~VideoBg() { Stop(); }
  bool ok() const { return ok_; }

  bool Open(const std::string& path, double offsetMs) {
    Stop();
    ok_ = false;
    path_ = path;
    offset_ = offsetMs / 1000.0;
    std::string q;
    for (char c : path) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    std::string cmd = "ffprobe -v error -select_streams v:0 -show_entries stream=r_frame_rate:format=duration -of default=nw=1 '" + q + "' 2>/dev/null";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return false;
    char line[256];
    double fps = 0, dur = 0;
    while (fgets(line, sizeof line, p)) {
      std::string s = line;
      if (s.rfind("r_frame_rate=", 0) == 0) {
        double a = 0, b = 1;
        if (sscanf(s.c_str() + 13, "%lf/%lf", &a, &b) >= 1 && b > 0) fps = a / b;
      } else if (s.rfind("duration=", 0) == 0) dur = atof(s.c_str() + 9);
    }
    pclose(p);
    if (dur <= 0.5) return false;
    dur_ = dur;
    fps_ = fps > 1 ? std::min(30.0, std::max(12.0, fps)) : 24.0;
    return ok_ = true;
  }

  // Blend the video over an already-drawn backdrop. `tms` = song time (ms), `dim` = background brightness.
  void Blend(Raster& cv, double tms, float dim, double par) {
    if (!ok_) return;
    const double tv = tms / 1000.0 - offset_;
    if (tv < -1.5 || tv > dur_ + 0.2) { if (running_) Stop(); return; }
    const double now = NowS();
    if (running_ && (W_ != cv.W || H_ != cv.H)) Stop();
    if (!running_) {
      if (now - lastStart_ < 1.0 && lastStart_ > 0) return;  // don't thrash if the machine can't keep up
      Start(std::max(0.0, tv), cv.W, cv.H, par);
      lastStart_ = now;
    }
    {
      std::lock_guard<std::mutex> l(mu_);
      while (q_.size() >= 2 && q_[1].t <= tv) q_.pop_front();
      if (!q_.empty() && q_.front().t <= tv + 0.02) { cur_ = std::move(q_.front().rgb); curT_ = q_.front().t; q_.pop_front(); haveCur_ = true; }
      cv_.notify_all();
    }
    // far from where the clock is (retry / seek / decoder way behind): re-seek
    if (haveCur_ && tv >= 0 && (tv < curT_ - 0.3 || tv > curT_ + 1.5) && now - lastStart_ > 1.5) { Stop(); return; }
    if (!haveCur_ || tv < 0) return;
    float a = (float)std::min(1.0, tv / 0.5) * (float)std::min(1.0, (dur_ - tv) / 0.5);
    if (a <= 0.002f || (int)cur_.size() != cv.W * cv.H * 3) return;
    const unsigned char* s = cur_.data();
    for (size_t i = 0; i < cv.px.size(); i++, s += 3) {
      RGB v{s[0] * dim, s[1] * dim, s[2] * dim};
      cv.px[i] = Mix(cv.px[i], v, a);
    }
  }

  void Stop() {
    if (running_) {
      {
        std::lock_guard<std::mutex> l(mu_);
        stop_ = true;
      }
      cv_.notify_all();
      if (th_.joinable()) th_.join();
      running_ = false;
    }
    std::lock_guard<std::mutex> l(mu_);
    q_.clear();
    haveCur_ = false;
    cur_.clear();
  }

 private:
  struct Frame_ {
    double t;
    std::vector<unsigned char> rgb;
  };

  void Start(double from, int W, int H, double par) {
    W_ = W; H_ = H;
    stop_ = false;
    running_ = true;
    const int Hs = std::max(1, (int)std::lround(H * par));
    char vf[256];
    snprintf(vf, sizeof vf, "fps=%g,scale=%d:%d:force_original_aspect_ratio=increase,crop=%d:%d,scale=%d:%d:flags=area", fps_, W, Hs, W, Hs, W, H);
    std::string q;
    for (char c : path_) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    char ss[64];
    snprintf(ss, sizeof ss, "%.3f", from);
    cmd_ = std::string("ffmpeg -v error -nostdin -ss ") + ss + " -i '" + q + "' -an -sn -vf '" + vf + "' -f rawvideo -pix_fmt rgb24 - 2>/dev/null";
    from_ = from;
    th_ = std::thread([this] { Reader(); });
  }

  void Reader() {
    FILE* p = popen(cmd_.c_str(), "r");
    if (!p) return;
    const size_t sz = (size_t)W_ * H_ * 3;
    for (long i = 0;; i++) {
      std::vector<unsigned char> buf(sz);
      if (fread(buf.data(), 1, sz, p) != sz) break;
      std::unique_lock<std::mutex> l(mu_);
      cv_.wait(l, [&] { return stop_ || q_.size() < 8; });
      if (stop_) break;
      q_.push_back({from_ + i / fps_, std::move(buf)});
    }
    pclose(p);
  }

  bool ok_ = false, running_ = false, stop_ = false, haveCur_ = false;
  std::string path_, cmd_;
  double offset_ = 0, dur_ = 0, fps_ = 24, from_ = 0, curT_ = 0, lastStart_ = 0;
  int W_ = 0, H_ = 0;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Frame_> q_;
  std::vector<unsigned char> cur_;
  std::thread th_;
};
