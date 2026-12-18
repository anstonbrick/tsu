// online.hpp — client for tsu-server (server/): shared leaderboards and multiplayer rooms.
// Plain TCP, one JSON object per line. This is tsu's own service and has nothing to do with osu!'s servers.
#pragma once
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>

#include <chrono>

#include "net.hpp"
#include "sim.hpp"

namespace online {
using net::json;

inline double MonoMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Anything a server (or another player) sends is shown on the terminal, so drop control characters (ESC, C1 …).
inline std::string Clean(std::string s) {
  std::string r;
  for (size_t i = 0; i < s.size(); i++) {
    const unsigned char c = (unsigned char)s[i];
    if (c < 32 || c == 127) continue;
    if (c == 0xC2 && i + 1 < s.size() && (unsigned char)s[i + 1] >= 0x80 && (unsigned char)s[i + 1] < 0xA0) { i++; continue; }  // C1 controls
    r += (char)c;
  }
  return r;
}

// ───────────── config (~/.config/terminal-osu/online.conf; TSU_SERVER / TSU_NAME override) ─────────────

struct Config {
  std::string server, name = "player";
  bool submit = true;  // send finished non-autoplay scores to the configured server's leaderboard
};
inline std::string ConfPath() {
  const char* h = getenv("HOME");
  return std::string(h ? h : ".") + "/.config/terminal-osu/online.conf";
}
inline Config LoadConfig() {
  Config c;
  std::ifstream f(ConfPath());
  std::string line;
  while (std::getline(f, line)) {
    size_t sp = line.find(' ');
    if (sp == std::string::npos) continue;
    const std::string k = line.substr(0, sp), v = line.substr(sp + 1);
    if (k == "server") c.server = v;
    else if (k == "name") c.name = v;
    else if (k == "submit") c.submit = v != "0";
  }
  if (const char* s = getenv("TSU_SERVER"); s && *s) c.server = s;
  if (const char* n = getenv("TSU_NAME"); n && *n) c.name = n;
  return c;
}
inline void SaveConfig(const Config& c) {
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(ConfPath()).parent_path(), ec);
  std::ofstream f(ConfPath(), std::ios::trunc);
  f << "server " << c.server << "\nname " << c.name << "\nsubmit " << (c.submit ? 1 : 0) << "\n";
}
inline void SplitHostPort(const std::string& s, std::string& host, std::string& port) {
  host = s;
  port = "8795";
  if (!s.empty() && s[0] == '[') {  // [::1]:8795
    size_t e = s.find(']');
    if (e != std::string::npos) {
      host = s.substr(1, e - 1);
      if (e + 2 < s.size() && s[e + 1] == ':') port = s.substr(e + 2);
    }
    return;
  }
  size_t c = s.rfind(':');
  if (c != std::string::npos && s.find(':') == c) {  // exactly one colon = host:port
    host = s.substr(0, c);
    port = s.substr(c + 1);
  }
}

// ───────────── connection ─────────────

class Client {
 public:
  enum State { Idle, Connecting, Online, Failed, Closed };
  ~Client() { Close(); }

  void Connect(const std::string& server, const std::string& name) {
    Close();
    state_ = Connecting;
    {
      std::lock_guard<std::mutex> l(mu_);
      err_.clear();
      inbox_.clear();
      name_ = name;
    }
    stop_ = false;
    offsetOk_ = false;
    th_ = std::thread([this, server, name] { Run(server, name); });
  }
  void Close() {
    stop_ = true;
    if (th_.joinable()) th_.join();
    if (state_ != Failed) state_ = Idle;
  }
  State state() const { return state_; }
  std::string err() const { std::lock_guard<std::mutex> l(mu_); return err_; }
  std::string name() const { std::lock_guard<std::mutex> l(mu_); return name_; }
  bool Pop(json& j) {
    std::lock_guard<std::mutex> l(mu_);
    if (inbox_.empty()) return false;
    j = std::move(inbox_.front());
    inbox_.pop_front();
    return true;
  }
  void Send(const json& j) {
    const int fd = fd_;
    if (fd < 0 || state_ != Online) return;
    std::string s = j.dump() + "\n";
    std::lock_guard<std::mutex> l(wmu_);
    size_t off = 0;
    while (off < s.size()) {
      ssize_t n = send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
      if (n <= 0) return;
      off += (size_t)n;
    }
  }
  // Estimated server clock in ms (valid once the first pong arrived).
  double ServerNowMs() const { return MonoMs() + offset_; }
  bool ClockKnown() const { return offsetOk_; }
  double RttMs() const { return rtt_; }

 private:
  void Fail(const std::string& e) {
    {
      std::lock_guard<std::mutex> l(mu_);
      if (err_.empty()) err_ = e;
    }
    state_ = Failed;
  }
  int Dial(const std::string& server) {
    std::string host, port;
    SplitHostPort(server, host, port);
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) { Fail("can't resolve " + host); return -1; }
    int fd = -1;
    for (addrinfo* a = res; a && fd < 0; a = a->ai_next) {
      int s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
      if (s < 0) continue;
      fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
      int rc = connect(s, a->ai_addr, a->ai_addrlen);
      if (rc != 0 && errno == EINPROGRESS) {
        for (int i = 0; i < 60 && !stop_; i++) {  // up to 6 s, but stay cancellable
          pollfd p{s, POLLOUT, 0};
          if (poll(&p, 1, 100) > 0) break;
        }
        int e = 0;
        socklen_t len = sizeof e;
        pollfd p{s, POLLOUT, 0};
        if (!stop_ && poll(&p, 1, 0) > 0 && getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &len) == 0 && e == 0) rc = 0;
      }
      if (rc == 0 && !stop_) fd = s;
      else close(s);
    }
    freeaddrinfo(res);
    if (fd < 0 && !stop_) Fail("can't connect to " + server);
    return fd;
  }
  void Push(json j) {
    std::lock_guard<std::mutex> l(mu_);
    if (inbox_.size() < 2000) inbox_.push_back(std::move(j));
  }
  void Handle(json j) {
    const std::string t = j.value("t", "");
    if (t == "welcome") {
      {
        std::lock_guard<std::mutex> l(mu_);
        name_ = Clean(j.value("name", name_));
      }
      state_ = Online;
      return;
    }
    if (t == "pong") {
      const double now = MonoMs(), rtt = now - j.value("c", now);
      const double off = j.value("now", 0.0) + rtt / 2 - now;
      if (rtt >= 0 && (!offsetOk_ || rtt <= rtt_ * 1.5 + 2)) { offset_ = off; rtt_ = rtt; offsetOk_ = true; }  // trust the quick round trips
      return;
    }
    Push(std::move(j));
  }
  void Run(const std::string& server, const std::string& name) {
    int fd = Dial(server);
    if (fd < 0) { if (state_ != Failed) state_ = Closed; return; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    timeval tv{3, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    fd_ = fd;
    {
      std::string s = json{{"t", "hello"}, {"name", name}, {"v", 1}}.dump() + "\n";
      send(fd, s.data(), s.size(), MSG_NOSIGNAL);
    }
    std::string buf;
    double lastPing = -1e9;
    int pings = 0;
    const double t0 = MonoMs();
    while (!stop_) {
      pollfd p{fd, POLLIN, 0};
      int r = poll(&p, 1, 100);
      if (r > 0) {
        char tmp[16384];
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) { Fail("connection lost"); break; }
        buf.append(tmp, (size_t)n);
        if (buf.size() > (1u << 20)) { Fail("server sent too much"); break; }
        size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
          json j = json::parse(buf.substr(0, nl), nullptr, false);
          buf.erase(0, nl + 1);
          if (j.is_object()) Handle(std::move(j));
        }
      }
      const double now = MonoMs();
      if (state_ == Connecting && now - t0 > 6000) { Fail("server didn't answer"); break; }
      if (state_ == Online && now - lastPing > (pings < 4 ? 300 : 3000)) {
        lastPing = now;
        pings++;
        Send(json{{"t", "ping"}, {"c", now}});
      }
    }
    fd_ = -1;
    close(fd);
    if (state_ != Failed) state_ = Closed;
  }

  std::thread th_;
  std::atomic<bool> stop_{false};
  std::atomic<State> state_{Idle};
  std::atomic<int> fd_{-1};
  mutable std::mutex mu_, wmu_;
  std::deque<json> inbox_;
  std::string err_, name_;
  std::atomic<double> offset_{0}, rtt_{1e9};
  std::atomic<bool> offsetOk_{false};
};

// One request / one reply on its own short connection (leaderboard fetch + submit run on worker threads).
inline bool Request(const std::string& server, const std::string& name, const json& req, const char* wantType, json& reply, std::string& err, int timeoutMs = 5000) {
  Client c;
  c.Connect(server, name);
  const double t0 = MonoMs();
  while (c.state() == Client::Connecting && MonoMs() - t0 < timeoutMs) usleep(10000);
  if (c.state() != Client::Online) { err = c.err().empty() ? "server unreachable" : c.err(); return false; }
  c.Send(req);
  while (MonoMs() - t0 < timeoutMs) {
    json j;
    while (c.Pop(j)) {
      const std::string t = j.value("t", "");
      if (t == wantType) { reply = std::move(j); return true; }
      if (t == "error") { err = j.value("msg", "server error"); return false; }
    }
    if (c.state() != Client::Online) break;
    usleep(10000);
  }
  err = "no answer from the server";
  return false;
}

// ───────────── what gameplay needs from a multiplayer session ─────────────

struct LiveRow {
  std::string name;
  long score = 0;
  double acc = 1, hp = 1;
  int combo = 0;
  bool fin = false, me = false;
};
struct MultiCtx {
  double startAt = 0;                                   // NowS() at which the countdown ends
  std::function<void(const Stats&, bool fin)> report;   // progress (~4 Hz) and the final result
  std::function<std::vector<LiveRow>()> board;          // other players' standing
};

}  // namespace online
