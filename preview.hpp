// preview.hpp — menu music, modelled on lazer's song-select preview:
//  * one persistent mixer stream (no device re-open per song) that crossfades tracks and loops the clip,
//  * only a short window starting at the preview point is decoded (abortable ffmpeg child, no shell),
//  * a 150 ms selection debounce, a small decode cache and neighbour prefetch so scrolling stays instant,
//  * the same song (another difficulty of one set) keeps playing instead of restarting.
// Also provides the beat phase for the logo pulse.
#pragma once
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstring>
#include <condition_variable>
#include <list>

#include "audio.hpp"
#include "beatmap.hpp"

using PcmPtr = std::shared_ptr<const std::vector<int16_t>>;

// Decodes [startMs, startMs+durMs) of `path` (durMs <= 0: the whole file) to 48 kHz stereo s16.
// Runs ffmpeg directly (no shell). Returns false if aborted (`gen` no longer equals `myGen`) or on failure.
inline bool DecodeWindow(const std::string& path, double startMs, double durMs, std::vector<int16_t>& out, const std::atomic<int>& gen, int myGen) {
  int fd[2];
  if (pipe(fd) != 0) return false;
  std::vector<std::string> a = {"ffmpeg", "-v", "error", "-nostdin"};
  char b[32];
  if (startMs > 0) { snprintf(b, sizeof b, "%.3f", startMs / 1000.0); a.insert(a.end(), {"-ss", b}); }
  a.push_back("-i");
  a.push_back(!path.empty() && path[0] == '-' ? "./" + path : path);
  if (durMs > 0) { snprintf(b, sizeof b, "%.3f", durMs / 1000.0); a.insert(a.end(), {"-t", b}); }
  a.insert(a.end(), {"-vn", "-f", "s16le", "-ac", "2", "-ar", "48000", "-"});
  std::vector<char*> av;
  for (auto& s : a) av.push_back(s.data());
  av.push_back(nullptr);
  const pid_t pid = fork();
  if (pid < 0) { close(fd[0]); close(fd[1]); return false; }
  if (pid == 0) {
    dup2(fd[1], 1);
    close(fd[0]); close(fd[1]);
    int nul = open("/dev/null", O_RDWR);
    if (nul >= 0) { dup2(nul, 0); dup2(nul, 2); }
    execvp("ffmpeg", av.data());
    _exit(127);
  }
  close(fd[1]);
  std::vector<unsigned char> raw;
  std::vector<unsigned char> buf(1 << 16);
  bool aborted = false;
  while (true) {
    pollfd p{fd[0], POLLIN, 0};
    int r = poll(&p, 1, 40);
    if (gen.load() != myGen) { aborted = true; break; }
    if (r <= 0) continue;
    ssize_t n = read(fd[0], buf.data(), buf.size());
    if (n <= 0) break;
    raw.insert(raw.end(), buf.begin(), buf.begin() + n);
  }
  close(fd[0]);
  if (aborted) kill(pid, SIGKILL);
  int st = 0;
  waitpid(pid, &st, 0);
  if (aborted) return false;
  const size_t frames = raw.size() / 4;  // whole stereo frames (reads can split a sample)
  out.resize(frames * 2);
  if (frames) memcpy(out.data(), raw.data(), frames * 4);
  return frames > 0;
}

// Persistent preview output: crossfades between clips, loops by crossfading the clip into itself.
class PreviewMixer {
 public:
  ~PreviewMixer() { Close(); }

  // Fade out whatever plays and fade in `pcm` (looping). `absStartMs` = song position of the clip's first sample.
  void Play(PcmPtr pcm, double absStartMs) {
    if (!pcm || pcm->size() < 2 * 4800) return;
    {
      std::lock_guard<std::mutex> l(mu_);
      if (quit_) return;  // closing
      for (auto& t : tracks_) t.target = 0;
      tracks_.push_back({std::move(pcm), 0, 0.f, 1.f, absStartMs, false});
      if (!th_.joinable() || exited_) {
        if (th_.joinable()) th_.join();
        exited_ = false;
        quit_ = false;
        th_ = std::thread(&PreviewMixer::Loop, this);
      }
    }
    cv_.notify_all();
  }
  // Fade everything out, then release the device. Blocks (~0.2 s) so gameplay can safely open its own stream.
  void Close() {
    {
      std::lock_guard<std::mutex> l(mu_);
      for (auto& t : tracks_) t.target = 0;
      quit_ = true;
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    std::lock_guard<std::mutex> l(mu_);
    tracks_.clear();
    quit_ = false;
    songMs_ = -1;
  }
  void SetVolume(float v) { vol_ = v; }
  // Absolute song position (ms) of what is audible right now, or -1.
  double SongMs() const { return songMs_; }
  // Wall-clock time of the first non-silent write after the latest Play (for latency logging); 0 if none yet.
  double FirstSoundAt() const { return firstSound_; }

 private:
  struct Track {
    PcmPtr pcm;
    size_t pos;  // frame
    float gain, target;
    double absStart;
    bool looped;  // already spawned its successor
  };

  void Loop() {
    constexpr int CH = 256;
    constexpr float upStep = 1.f / (0.30f * 48000), downStep = 1.f / (0.25f * 48000);
    pa_simple* dev = nullptr;
    auto openDev = [&] {
      pa_sample_spec ss{PA_SAMPLE_S16LE, 48000, 2};
      pa_buffer_attr ba;
      ba.maxlength = (uint32_t)-1;
      ba.tlength = (uint32_t)(48000 * 4 * 0.050);
      ba.prebuf = (uint32_t)-1;
      ba.minreq = (uint32_t)-1;
      ba.fragsize = (uint32_t)-1;
      int err = 0;
      dev = pa_simple_new(nullptr, "tsu", PA_STREAM_PLAYBACK, nullptr, "menu music", &ss, nullptr, &ba, &err);  // null = run silent
    };
    std::vector<int16_t> out(CH * 2);
    std::vector<float> mix(CH * 2);
    double idle = 0, nextWall = NowS();
    bool wasSilent = true;
    openDev();
    while (true) {
      std::fill(mix.begin(), mix.end(), 0.f);
      double songMs = -1;
      bool any = false, audible = false;
      {
        std::unique_lock<std::mutex> lk(mu_);
        if (quit_ && tracks_.empty()) break;
        std::vector<Track> spawn;
        for (auto& t : tracks_) {
          const auto& d = *t.pcm;
          const size_t frames = d.size() / 2;
          const size_t loopFade = std::min<size_t>(48000 * 6 / 10, frames / 4);
          for (int i = 0; i < CH; i++) {
            if (t.gain < t.target) t.gain = std::min(t.target, t.gain + upStep);
            else if (t.gain > t.target) t.gain = std::max(t.target, t.gain - downStep);
            if (t.pos < frames) {
              mix[2 * i] += d[t.pos * 2] * t.gain;
              mix[2 * i + 1] += d[t.pos * 2 + 1] * t.gain;
              t.pos++;
            }
          }
          if (!t.looped && t.target > 0 && t.pos + loopFade >= frames) {  // crossfade into a fresh copy of the clip
            t.looped = true;
            t.target = 0;
            spawn.push_back({t.pcm, 0, 0.f, 1.f, t.absStart, false});
          }
          if (t.gain > 0.001f) audible = true;
        }
        for (auto& s : spawn) tracks_.push_back(std::move(s));
        for (auto it = tracks_.begin(); it != tracks_.end();)
          if ((it->gain <= 0.f && it->target <= 0.f) || it->pos >= it->pcm->size() / 2) it = tracks_.erase(it);
          else ++it;
        any = !tracks_.empty();
        for (auto& t : tracks_)
          if (t.target > 0) songMs = t.absStart + t.pos / 48.0;
        if (!any && !quit_) {
          idle += CH / 48000.0;
          if (idle > 3.0) {  // nothing to play for a while: release the device until the next Play()
            if (dev) { pa_simple_free(dev); dev = nullptr; }
            exited_ = true;
            songMs_ = -1;
            return;
          }
        } else idle = 0;
      }
      const float master = 0.6f * vol_;
      for (int i = 0; i < CH * 2; i++) out[i] = (int16_t)std::max(-32768.f, std::min(32767.f, mix[i] * master));
      if (audible && wasSilent) firstSound_ = NowS();
      wasSilent = !audible;
      double latMs = 0;
      if (dev) {
        int err;
        if (pa_simple_write(dev, out.data(), out.size() * 2, &err) < 0) { pa_simple_free(dev); dev = nullptr; }
        else {
          pa_usec_t lat = pa_simple_get_latency(dev, &err);
          latMs = lat / 1000.0;
        }
      } else {  // no device: pace by the wall clock so the beat pulse still moves
        nextWall += CH / 48000.0;
        const double d = nextWall - NowS();
        if (d > 0) std::this_thread::sleep_for(std::chrono::duration<double>(d));
        else nextWall = NowS();
      }
      songMs_ = songMs >= 0 ? songMs - latMs : -1;
    }
    if (dev) pa_simple_free(dev);
    songMs_ = -1;
  }

  std::mutex mu_;
  std::condition_variable cv_;
  std::list<Track> tracks_;
  std::thread th_;
  bool quit_ = false, exited_ = false;
  std::atomic<double> songMs_{-1}, firstSound_{0};
  std::atomic<float> vol_{1.f};
};

class Preview {
 public:
  ~Preview() {
    {
      std::lock_guard<std::mutex> l(mu_);
      quit_ = true;
      gen_++;
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
  }
  void Enable(bool e) { enabled_ = e; }
  bool Enabled() const { return enabled_; }

  // Ask for this beatmap's song. Same audio file as what's playing (another difficulty) = no change.
  void Request(const Beatmap& bm) {
    if (!enabled_ || bm.audioFile.empty()) return;
    Want(bm.dir + "/" + bm.audioFile, StartFor(bm), false);
  }
  // Play an audio file directly (a downloaded mirror preview): from its start, looping.
  void RequestFile(const std::string& path) {
    if (!enabled_) return;
    Want(path, 0, true);
  }
  // Decode this song ahead of time (neighbours in the carousel) so moving onto it is instant.
  void Prefetch(const Beatmap& bm) {
    if (!enabled_ || bm.audioFile.empty()) return;
    const std::string path = bm.dir + "/" + bm.audioFile;
    std::lock_guard<std::mutex> l(mu_);
    for (auto& p : prefetch_)
      if (p.path == path) return;
    if (prefetch_.size() >= 6) prefetch_.erase(prefetch_.begin());
    prefetch_.push_back({path, StartFor(bm), false});
    StartThread();
    cv_.notify_all();
  }
  // Fade out and release the device (call before starting gameplay audio).
  void Stop() {
    if (!enabled_) return;
    {
      std::lock_guard<std::mutex> l(mu_);
      want_ = Job{"", 0, false};
      reset_ = true;
      gen_++;
    }
    cv_.notify_all();
    mixer_.Close();
  }
  void SetVolume(float v) { mixer_.SetVolume(v); }
  // Absolute position in the song (ms), or -1 when nothing is playing.
  double SongMs() const { return mixer_.SongMs(); }

 private:
  struct Job {
    std::string path;
    double start;
    bool whole;
  };
  static double StartFor(const Beatmap& bm) {
    const double len = bm.LengthMs();
    double s = bm.previewTime > 0 ? bm.previewTime : len * 0.4;
    if (s > len - 8000) s = 0;  // preview point too close to the end for a useful clip
    return std::max(0.0, s);
  }
  void StartThread() {
    if (!th_.joinable()) th_ = std::thread(&Preview::Worker, this);
  }
  void Want(const std::string& path, double start, bool whole) {
    std::lock_guard<std::mutex> l(mu_);
    if (want_.path == path) return;
    want_ = {path, start, whole};
    wantAt_ = NowS();
    gen_++;  // abort a stale decode
    StartThread();
    cv_.notify_all();
  }
  static std::string CacheKey(const Job& j) {
    char b[32];
    snprintf(b, sizeof b, "@%.0f%c", j.start, j.whole ? 'w' : 'c');
    return j.path + b;
  }
  PcmPtr CacheGet(const std::string& k) {
    for (auto it = cache_.begin(); it != cache_.end(); ++it)
      if (it->first == k) {
        cache_.splice(cache_.begin(), cache_, it);
        return cache_.front().second;
      }
    return nullptr;
  }
  void CachePut(const std::string& k, PcmPtr p) {
    cache_.emplace_front(k, std::move(p));
    while (cache_.size() > 5) cache_.pop_back();
  }
  PcmPtr Decode(const Job& j, int myGen) {
    auto v = std::make_shared<std::vector<int16_t>>();
    // 40 s clip from the preview point (lazer loops the preview; this loops with a crossfade). Whole file for mirror clips.
    if (!DecodeWindow(j.path, j.start, j.whole ? 0 : 40000, *v, gen_, myGen)) return nullptr;
    return v;
  }

  void Worker() {
    static const char* prof = getenv("TSU_PROF");
    std::string have;
    while (true) {
      Job w, pf;
      int myGen;
      bool doWant = false, doPref = false;
      {
        std::unique_lock<std::mutex> lk(mu_);
        if (quit_) break;
        myGen = gen_.load();
        if (reset_) { have.clear(); reset_ = false; }
        if (want_.path != have) {
          if (want_.path.empty()) { have.clear(); }
          else {
            const double remain = 0.150 - (NowS() - wantAt_);  // lazer's SELECTION_DEBOUNCE
            if (remain > 0) { cv_.wait_for(lk, std::chrono::duration<double>(remain)); continue; }
            w = want_;
            doWant = true;
          }
        } else if (!prefetch_.empty()) {
          pf = prefetch_.front();
          prefetch_.erase(prefetch_.begin());
          doPref = true;
        }
        if (!doWant && !doPref) {
          cv_.wait_for(lk, std::chrono::milliseconds(500));
          continue;
        }
      }
      const Job& j = doWant ? w : pf;
      const std::string ck = CacheKey(j);
      PcmPtr pcm = CacheGet(ck);
      const double t0 = NowS();
      if (!pcm) {
        pcm = Decode(j, myGen);
        if (pcm) CachePut(ck, pcm);
      }
      if (!doWant) continue;
      std::lock_guard<std::mutex> l(mu_);
      if (want_.path != w.path || quit_) continue;  // selection moved on while decoding
      have = w.path;
      if (pcm) {
        mixer_.Play(pcm, w.start);
        if (prof) {
          if (FILE* pfh = fopen(prof, "a")) {
            fprintf(pfh, "preview: request->play %.0f ms (decode %.0f ms)\n", (NowS() - wantAt_) * 1000, (NowS() - t0) * 1000);
            fclose(pfh);
          }
        }
      }
    }
  }

  bool enabled_ = false;
  std::mutex mu_;
  std::condition_variable cv_;
  Job want_{"", 0, false};
  std::vector<Job> prefetch_;
  double wantAt_ = 0;
  std::atomic<int> gen_{0};
  bool quit_ = false, reset_ = false;
  std::thread th_;
  std::list<std::pair<std::string, PcmPtr>> cache_;  // worker thread only
  PreviewMixer mixer_;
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
