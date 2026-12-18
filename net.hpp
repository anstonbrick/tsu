// net.hpp — networking without a network stack: everything goes through `curl` and `unzip` child processes
// started with execvp (argv arrays, never a shell), so nothing a server sends can reach a command line.
//
// What this talks to: public beatmap mirrors (osu.direct, catboy.best) for search + .osz download. It never
// talks to osu.ppy.sh's game endpoints, never signs in, never submits scores and never pretends to be the
// official client: the user-agent is simply "tsu/0.1".
#pragma once
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <strings.h>

#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace net {
namespace fs = std::filesystem;
using json = nlohmann::json;

inline const char* kUA = "tsu/0.1";

// ───────────────────────── child processes ─────────────────────────

struct Proc {  // lets another thread cancel a running child
  std::atomic<pid_t> pid{0};
  std::atomic<bool> cancelled{false};
  void Cancel() {
    cancelled = true;
    pid_t p = pid;
    if (p > 0) kill(p, SIGTERM);
  }
};

// Runs argv (no shell). stdout is captured into *out when given (else discarded), stdin/stderr are /dev/null.
// `tick` is called about every 80 ms while the child runs. Returns the exit status, or -1 if it couldn't run.
inline int Run(const std::vector<std::string>& args, std::string* out = nullptr, size_t maxOut = 64u << 20, Proc* pr = nullptr,
               const std::function<void()>& tick = nullptr) {
  if (args.empty()) return -1;
  std::vector<char*> av;
  for (auto& a : args) av.push_back(const_cast<char*>(a.c_str()));
  av.push_back(nullptr);
  int pfd[2] = {-1, -1};
  if (out && pipe(pfd) != 0) return -1;
  const pid_t pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    const int dn = open("/dev/null", O_RDWR);
    dup2(dn, 0);
    dup2(dn, 2);
    if (out) {
      dup2(pfd[1], 1);
      close(pfd[0]);
      close(pfd[1]);
    } else {
      dup2(dn, 1);
    }
    execvp(av[0], av.data());
    _exit(127);
  }
  if (pr) {
    pr->pid = pid;
    if (pr->cancelled) kill(pid, SIGTERM);
  }
  int status = 0;
  if (out) {
    close(pfd[1]);
    fcntl(pfd[0], F_SETFL, fcntl(pfd[0], F_GETFL) | O_NONBLOCK);
    char buf[65536];
    bool eof = false;
    while (!eof) {
      ssize_t n = read(pfd[0], buf, sizeof buf);
      if (n > 0) {
        if (out->size() + (size_t)n <= maxOut) out->append(buf, (size_t)n);
        else kill(pid, SIGTERM);
      } else if (n == 0) eof = true;
      else if (errno == EAGAIN || errno == EINTR) {
        if (tick) tick();
        usleep(15000);
      } else eof = true;
    }
    close(pfd[0]);
    waitpid(pid, &status, 0);
  } else {
    while (true) {
      pid_t r = waitpid(pid, &status, WNOHANG);
      if (r == pid) break;
      if (r < 0 && errno != EINTR) break;
      if (tick) tick();
      usleep(80000);
    }
  }
  if (pr) pr->pid = 0;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

inline std::string UrlEncode(const std::string& s) {
  static const char* hex = "0123456789ABCDEF";
  std::string o;
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
    else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
  }
  return o;
}

// ───────────────────────── cache locations ─────────────────────────

inline std::string CacheDir() {
  const char* x = getenv("XDG_CACHE_HOME");
  const char* h = getenv("HOME");
  std::string base = x && *x ? x : (std::string(h ? h : ".") + "/.cache");
  return base + "/tsu";
}

// ───────────────────────── mirrors ─────────────────────────

struct Mirror {
  std::string name, base;
  bool direct = true;  // osu.direct-style routes (else catboy-style)
  bool allowHttp = false;

  std::string SearchUrl(const std::string& q, int offset, int amount, const std::string& status, const std::string& sort) const {
    std::string u = base + "/api/v2/search?";
    if (direct) {
      u += "query=" + UrlEncode(q) + "&amount=" + std::to_string(amount) + "&offset=" + std::to_string(offset) + "&mode=0";
      if (!status.empty()) u += "&status=" + status;
      if (!sort.empty()) u += "&sort=" + sort;
    } else {
      u += "q=" + UrlEncode(q) + "&limit=" + std::to_string(amount) + "&offset=" + std::to_string(offset) + "&mode=0";
    }
    return u;
  }
  std::string DownloadUrl(int id, bool noVideo) const {
    if (direct) return base + "/api/d/" + std::to_string(id) + (noVideo ? "?noVideo=1" : "");
    return base + "/d/" + std::to_string(id) + (noVideo ? "n" : "");
  }
  std::string PreviewUrl(int id) const { return direct ? base + "/api/media/preview/set/" + std::to_string(id) : ""; }
};

// TSU_MIRROR=http://127.0.0.1:8099 points everything at one osu.direct-shaped server (used by the tests).
inline std::vector<Mirror> Mirrors() {
  if (const char* o = getenv("TSU_MIRROR"); o && *o) return {{"custom", o, true, true}};
  return {{"osu.direct", "https://osu.direct", true, false}, {"catboy.best", "https://catboy.best", false, false}};
}

inline std::vector<std::string> CurlBase(const Mirror& m) {
  const char* protos = m.allowHttp ? "=http,https" : "=https";
  return {"curl", "-sS", "-L", "--fail", "--max-redirs", "5", "--proto", protos, "--proto-redir", protos, "-A", kUA};
}

// GET a small document. Returns an empty string and sets *err on failure.
inline bool Get(const Mirror& m, const std::string& url, std::string& body, std::string& err, Proc* pr = nullptr, int timeoutSec = 20) {
  auto a = CurlBase(m);
  a.insert(a.end(), {"--max-time", std::to_string(timeoutSec), "-H", "Accept: application/json", "-w", "\n%{http_code}", url});
  std::string raw;
  int rc = Run(a, &raw, 32u << 20, pr);
  size_t nl = raw.rfind('\n');
  int http = nl == std::string::npos ? 0 : atoi(raw.c_str() + nl + 1);
  if (nl != std::string::npos) raw.resize(nl);
  if (rc == 0 && http >= 200 && http < 300) { body = std::move(raw); return true; }
  if (pr && pr->cancelled) err = "cancelled";
  else if (http == 429) err = m.name + " is rate limiting us — try again in a minute";
  else if (http) err = m.name + " answered HTTP " + std::to_string(http);
  else if (rc == 28) err = m.name + " timed out";
  else if (rc == 127 || rc == -1) err = "curl is not installed";
  else err = "can't reach " + m.name;
  return false;
}

// ───────────────────────── beatmapset listing ─────────────────────────

struct Diff {
  int id = 0, length = 0;
  std::string version, checksum;
  double stars = 0, bpm = 0, cs = 0, ar = 0, od = 0, hp = 0;
};
struct SetInfo {
  int id = 0, plays = 0, fav = 0;
  std::string title, artist, titleU, artistU, creator, source, tags, status, previewUrl, cover, rankedDate;
  bool video = false;
  double bpm = 0;
  std::vector<Diff> diffs;  // osu!standard only, ascending stars
  double MaxStars() const { return diffs.empty() ? 0 : diffs.back().stars; }
  int Length() const { return diffs.empty() ? 0 : diffs.back().length; }
};

namespace detail {
template <class T>
inline T G(const json& j, const char* k, T d) {
  auto it = j.find(k);
  if (it == j.end() || it->is_null()) return d;
  try { return it->get<T>(); } catch (...) { return d; }
}
// Server text ends up on the terminal grid: drop control characters (incl. ESC) and cap the length.
inline std::string Clean(std::string s, size_t cap = 400) {
  std::string o;
  for (unsigned char c : s) {
    if (c < 0x20 || c == 0x7f) c = ' ';
    o += (char)c;
    if (o.size() >= cap) break;
  }
  while (!o.empty() && ((unsigned char)o.back() & 0xC0) == 0x80) o.pop_back();  // don't leave half a UTF-8 sequence
  if (!o.empty() && (unsigned char)o.back() >= 0xC0) o.pop_back();
  return o;
}
}  // namespace detail

inline bool ParseSets(const std::string& body, std::vector<SetInfo>& out, std::string& err) {
  using detail::G;
  json j = json::parse(body, nullptr, false);
  if (j.is_discarded() || !j.is_array()) {
    err = j.is_object() && j.contains("message") ? "mirror: " + detail::Clean(G<std::string>(j, "message", "error"), 120) : "unexpected answer from the mirror";
    return false;
  }
  for (const json& s : j) {
    if (!s.is_object()) continue;
    SetInfo si;
    si.id = G<int>(s, "id", 0);
    if (si.id <= 0) continue;
    si.title = detail::Clean(G<std::string>(s, "title", ""));
    si.artist = detail::Clean(G<std::string>(s, "artist", ""));
    si.titleU = detail::Clean(G<std::string>(s, "title_unicode", ""));
    si.artistU = detail::Clean(G<std::string>(s, "artist_unicode", ""));
    si.creator = detail::Clean(G<std::string>(s, "creator", ""), 60);
    si.source = detail::Clean(G<std::string>(s, "source", ""), 100);
    si.tags = detail::Clean(G<std::string>(s, "tags", ""), 300);
    si.status = detail::Clean(G<std::string>(s, "status", ""), 20);
    si.previewUrl = G<std::string>(s, "preview_url", "");
    si.plays = G<int>(s, "play_count", 0);
    si.fav = G<int>(s, "favourite_count", 0);
    si.video = G<bool>(s, "video", false);
    si.bpm = G<double>(s, "bpm", 0);
    si.rankedDate = detail::Clean(G<std::string>(s, "ranked_date", ""), 10);
    if (si.previewUrl.rfind("//", 0) == 0) si.previewUrl = "https:" + si.previewUrl;
    if (s.contains("covers") && s["covers"].is_object()) si.cover = G<std::string>(s["covers"], "card", "");
    if (s.contains("beatmaps") && s["beatmaps"].is_array())
      for (const json& b : s["beatmaps"]) {
        if (!b.is_object() || G<int>(b, "mode_int", 0) != 0) continue;  // the game only plays osu!standard
        Diff d;
        d.id = G<int>(b, "id", 0);
        d.version = detail::Clean(G<std::string>(b, "version", ""), 80);
        d.checksum = detail::Clean(G<std::string>(b, "checksum", ""), 40);
        d.stars = G<double>(b, "difficulty_rating", 0);
        d.bpm = G<double>(b, "bpm", si.bpm);
        d.cs = G<double>(b, "cs", 0);
        d.ar = G<double>(b, "ar", 0);
        d.od = G<double>(b, "accuracy", 0);
        d.hp = G<double>(b, "drain", 0);
        d.length = G<int>(b, "total_length", 0);
        si.diffs.push_back(std::move(d));
      }
    if (si.diffs.empty()) continue;
    std::stable_sort(si.diffs.begin(), si.diffs.end(), [](const Diff& a, const Diff& b) { return a.stars < b.stars; });
    out.push_back(std::move(si));
  }
  return true;
}

// Looks a set up by the MD5 of one of its .osu files (so a room can ask "who has this map?").
inline bool LookupSetByMd5(const std::string& md5, SetInfo& out, std::string& err) {
  for (const Mirror& m : Mirrors()) {
    if (!m.direct) continue;
    std::string body, e;
    if (!Get(m, m.base + "/api/v2/md5/" + UrlEncode(md5) + "/set", body, e)) { err = e; continue; }
    json j = json::parse(body, nullptr, false);
    if (j.is_object()) j = json::array({j});
    std::vector<SetInfo> v;
    if (j.is_array() && ParseSets(j.dump(), v, e) && !v.empty()) { out = v[0]; return true; }
    err = e.empty() ? "unknown map" : e;
  }
  if (err.empty()) err = "no mirror knows this map";
  return false;
}

// ───────────────────────── .osz import ─────────────────────────

// Name of the folder a set is installed into: "<id> <title>", reduced to characters that are safe everywhere.
inline std::string SetFolderName(int id, const std::string& artist, const std::string& title) {
  std::string raw = artist.empty() ? title : artist + " - " + title, n;
  for (unsigned char c : raw) {
    if (c >= 0x80 || isalnum(c) || c == ' ' || c == '-' || c == '.' || c == '(' || c == ')' || c == '_' || c == '&' || c == ',') n += (char)c;
    else n += '_';
    if (n.size() >= 90) break;
  }
  while (!n.empty() && ((unsigned char)n.back() & 0xC0) == 0x80) n.pop_back();
  if (!n.empty() && (unsigned char)n.back() >= 0xC0) n.pop_back();
  while (!n.empty() && (n.back() == ' ' || n.back() == '.')) n.pop_back();
  if (id <= 0) return n.empty() ? "imported" : n;
  return std::to_string(id) + (n.empty() ? "" : " " + n);
}

// Validates and extracts an .osz (a zip) into `dest` (created). Refuses anything that isn't a plain zip of
// files: no ../ or absolute paths, no symlinks, a sane uncompressed size, at least one .osu.
inline bool ExtractOsz(const std::string& osz, const std::string& dest, std::string& err) {
  {
    std::ifstream f(osz, std::ios::binary);
    char m[2] = {0, 0};
    f.read(m, 2);
    if (!f || m[0] != 'P' || m[1] != 'K') { err = "not a zip archive"; return false; }
  }
  std::string names;
  if (Run({"unzip", "-Z1", osz}, &names, 8u << 20) != 0) { err = "can't read the archive (is `unzip` installed?)"; return false; }
  bool osu = false;
  size_t p = 0;
  while (p < names.size()) {
    size_t e = names.find('\n', p);
    if (e == std::string::npos) e = names.size();
    std::string n = names.substr(p, e - p);
    p = e + 1;
    if (n.empty()) continue;
    if (n[0] == '/' || n[0] == '\\' || n.find('\\') != std::string::npos) { err = "archive has unsafe paths"; return false; }
    size_t s = 0;
    while (s <= n.size()) {  // any ".." path segment
      size_t t = n.find('/', s);
      if (t == std::string::npos) t = n.size();
      if (n.compare(s, t - s, "..") == 0) { err = "archive has unsafe paths"; return false; }
      s = t + 1;
    }
    if (n.size() > 4 && strcasecmp(n.c_str() + n.size() - 4, ".osu") == 0) osu = true;
  }
  if (!osu) { err = "archive has no beatmap files"; return false; }
  std::string longList;
  if (Run({"unzip", "-Z", osz}, &longList, 16u << 20) != 0) { err = "can't read the archive"; return false; }
  size_t q = 0;
  while (q < longList.size()) {
    size_t e = longList.find('\n', q);
    if (e == std::string::npos) e = longList.size();
    if (e > q && longList[q] == 'l') { err = "archive contains symlinks"; return false; }
    // summary line: "N files, X bytes uncompressed, ..."
    size_t b = longList.find(" bytes uncompressed", q);
    if (b != std::string::npos && b < e) {
      size_t c = longList.rfind(' ', b - 1);
      if (c != std::string::npos && c >= q && atoll(longList.c_str() + c + 1) > 1500000000LL) { err = "archive is too large"; return false; }
    }
    q = e + 1;
  }
  std::error_code ec;
  fs::create_directories(dest, ec);
  if (Run({"unzip", "-q", "-o", osz, "-d", dest}) > 1) { err = "extraction failed"; return false; }  // 1 = warnings only
  for (auto it = fs::recursive_directory_iterator(dest, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (it->is_symlink(ec)) fs::remove(it->path(), ec);
  }
  return true;
}

// Extract into a hidden staging folder under mapsDir, then rename into place (replaces an older copy).
inline bool InstallOsz(const std::string& osz, const std::string& mapsDir, int setId, const std::string& artist, const std::string& title,
                       std::string& finalDir, std::string& err) {
  std::error_code ec;
  fs::create_directories(mapsDir, ec);
  const fs::path stage = fs::path(mapsDir) / (".tsu-import-" + std::to_string(setId));
  fs::remove_all(stage, ec);
  if (!ExtractOsz(osz, stage.string(), err)) { fs::remove_all(stage, ec); return false; }
  const fs::path dst = fs::path(mapsDir) / SetFolderName(setId, artist, title);
  fs::remove_all(dst, ec);
  fs::rename(stage, dst, ec);
  if (ec) { err = "couldn't move the map into the library"; fs::remove_all(stage, ec); return false; }
  finalDir = dst.string();
  return true;
}

// ───────────────────────── worker pool ─────────────────────────

class Pool {
 public:
  explicit Pool(int n) {
    for (int i = 0; i < n; i++) th_.emplace_back([this] { Loop(); });
  }
  ~Pool() {
    {
      std::lock_guard<std::mutex> l(mu_);
      quit_ = true;
      q_.clear();
    }
    cv_.notify_all();
    for (auto& t : th_) t.join();
  }
  void Post(std::function<void()> f) {
    {
      std::lock_guard<std::mutex> l(mu_);
      q_.push_back(std::move(f));
    }
    cv_.notify_one();
  }
  void Clear() {
    std::lock_guard<std::mutex> l(mu_);
    q_.clear();
  }

 private:
  void Loop() {
    while (true) {
      std::function<void()> f;
      {
        std::unique_lock<std::mutex> l(mu_);
        cv_.wait(l, [&] { return quit_ || !q_.empty(); });
        if (quit_) return;
        f = std::move(q_.front());
        q_.pop_front();
      }
      f();
    }
  }
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::function<void()>> q_;
  std::vector<std::thread> th_;
  bool quit_ = false;
};

// ───────────────────────── downloads ─────────────────────────

struct Download {
  enum State { Queued = 0, Fetching, Extracting, Done, Failed };
  int setId = 0;
  std::string artist, title;
  std::atomic<int> state{Queued};
  std::atomic<bool> imported{false};  // already added to the library by the UI
  std::atomic<long long> got{0}, total{0};
  std::mutex mu;
  std::string err, dir, mirror;
  Proc proc;
  std::string Err() { std::lock_guard<std::mutex> l(mu); return err; }
  std::string Dir() { std::lock_guard<std::mutex> l(mu); return dir; }
};

class Downloader {
 public:
  Downloader(std::string mapsDir) : mapsDir_(std::move(mapsDir)), pool_(2) {}
  ~Downloader() {
    std::lock_guard<std::mutex> l(mu_);
    for (auto& d : jobs_) d.second->proc.Cancel();
  }

  std::vector<std::shared_ptr<Download>> All() {
    std::lock_guard<std::mutex> l(mu_);
    std::vector<std::shared_ptr<Download>> v;
    for (auto& j : jobs_) v.push_back(j.second);
    return v;
  }
  std::shared_ptr<Download> Find(int id) {
    std::lock_guard<std::mutex> l(mu_);
    auto it = jobs_.find(id);
    return it == jobs_.end() ? nullptr : it->second;
  }
  std::shared_ptr<Download> Start(const SetInfo& si, bool noVideo) {
    std::shared_ptr<Download> d;
    {
      std::lock_guard<std::mutex> l(mu_);
      auto it = jobs_.find(si.id);
      if (it != jobs_.end() && it->second->state != Download::Failed && it->second->state != Download::Done) return it->second;  // Failed/Done jobs can be started afresh
      d = std::make_shared<Download>();
      d->setId = si.id;
      d->artist = si.artist;
      d->title = si.title;
      jobs_[si.id] = d;
    }
    pool_.Post([this, d, noVideo] { Work(d, noVideo); });
    return d;
  }
  void Forget(int id) {
    std::lock_guard<std::mutex> l(mu_);
    jobs_.erase(id);
  }

 private:
  static long long FileSize(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 ? (long long)st.st_size : 0;
  }
  static long long HeaderLength(const std::string& hdr) {  // last Content-Length in a curl -D dump (the final response)
    std::ifstream f(hdr);
    std::string line;
    long long v = 0;
    while (std::getline(f, line)) {
      if (line.size() > 15 && strncasecmp(line.c_str(), "content-length:", 15) == 0) v = atoll(line.c_str() + 15);
      else if (line.rfind("HTTP/", 0) == 0) v = 0;  // new response in the redirect chain
    }
    return v;
  }
  static int HeaderStatus(const std::string& hdr) {
    std::ifstream f(hdr);
    std::string line;
    int v = 0;
    while (std::getline(f, line))
      if (line.rfind("HTTP/", 0) == 0) {
        size_t sp = line.find(' ');
        if (sp != std::string::npos) v = atoi(line.c_str() + sp + 1);
      }
    return v;
  }

  void Fail(const std::shared_ptr<Download>& d, const std::string& e) {
    {
      std::lock_guard<std::mutex> l(d->mu);
      d->err = e;
    }
    d->state = Download::Failed;
  }

  void Work(std::shared_ptr<Download> d, bool noVideo) {
    std::error_code ec;
    const std::string dl = CacheDir() + "/dl";
    fs::create_directories(dl, ec);
    const std::string part = dl + "/" + std::to_string(d->setId) + ".osz.part", hdr = dl + "/" + std::to_string(d->setId) + ".hdr";
    d->state = Download::Fetching;
    std::string lastErr = "no mirror could provide this map";
    bool ok = false;
    for (const Mirror& m : Mirrors()) {
      if (d->proc.cancelled) { Fail(d, "cancelled"); return; }
      fs::remove(part, ec);
      fs::remove(hdr, ec);
      d->got = 0;
      d->total = 0;
      auto a = CurlBase(m);
      a.insert(a.end(), {"--max-filesize", "600000000", "--connect-timeout", "15", "--speed-limit", "2000", "--speed-time", "30", "-D", hdr, "-o", part,
                         m.DownloadUrl(d->setId, noVideo)});
      int rc = Run(a, nullptr, 0, &d->proc, [&] {
        d->got = FileSize(part);
        long long t = HeaderLength(hdr);
        if (t > 0) d->total = t;
      });
      d->got = FileSize(part);
      if (d->proc.cancelled) { fs::remove(part, ec); Fail(d, "cancelled"); return; }
      if (rc == 0 && d->got > 4) { ok = true; std::lock_guard<std::mutex> l(d->mu); d->mirror = m.name; break; }
      const int http = HeaderStatus(hdr);
      lastErr = http == 429 ? m.name + " download limit reached — try again later" : http == 404 ? m.name + " doesn't have this map" : "download from " + m.name + " failed";
    }
    fs::remove(hdr, ec);
    if (!ok) { fs::remove(part, ec); Fail(d, lastErr); return; }
    d->state = Download::Extracting;
    std::string dir, err;
    const bool good = InstallOsz(part, mapsDir_, d->setId, d->artist, d->title, dir, err);
    fs::remove(part, ec);
    if (!good) { Fail(d, err); return; }
    {
      std::lock_guard<std::mutex> l(d->mu);
      d->dir = dir;
    }
    d->state = Download::Done;
  }

  std::string mapsDir_;
  std::mutex mu_;
  std::map<int, std::shared_ptr<Download>> jobs_;
  Pool pool_;
};

}  // namespace net
