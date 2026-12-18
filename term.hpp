// term.hpp — raw terminal, capability probing (SGR-pixel mouse, kitty keyboard), and a
// timestamping input thread. Events are timestamped the moment they are read, so hit timing
// does not depend on the render loop.
#pragma once
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "clock.hpp"

enum Key : int {
  K_ENTER = 13, K_ESC = 27, K_TAB = 9, K_BACKSPACE = 127, K_SPACE = 32,
  K_UP = 1001, K_DOWN, K_RIGHT, K_LEFT, K_HOME, K_END, K_PGUP, K_PGDN, K_DEL, K_F1, K_F2, K_F3, K_F4,
};

struct InEvent {
  enum Kind { KEY, MOUSE } kind = KEY;
  double t = 0;           // NowS() when the bytes were read
  int key = 0;            // KEY: codepoint or Key
  int ev = 1;             // KEY: 1 press, 2 repeat, 3 release
  int mods = 0;           // 1 shift, 2 alt, 4 ctrl
  double x = 0, y = 0;    // MOUSE: window pixels (1016) or cells (1006)
  int btn = 0;            // MOUSE: 0 left, 1 middle, 2 right, 3 none
  bool down = false, motion = false, wheel = false;
};

namespace term {

inline std::atomic<bool> g_winch{false};
inline std::atomic<bool> g_quit{false};
inline termios g_old;
inline bool g_entered = false;
inline const char kRestore[] = "\x1b[<u\x1b[?1016l\x1b[?1006l\x1b[?1003l\x1b[?25h\x1b[0m\x1b[?1049l";

inline void RestoreNow() {
  if (!g_entered) return;
  g_entered = false;
  (void)!write(STDOUT_FILENO, kRestore, sizeof kRestore - 1);
  tcsetattr(STDIN_FILENO, TCSANOW, &g_old);
}
inline void OnFatal(int sig) {
  RestoreNow();
  _exit(128 + sig);
}
inline void OnWinch(int) { g_winch = true; }

struct Size {
  int cols = 80, rows = 24;
  double cw = 10, ch = 20;
  bool havePixels = false;
};
inline Size GetSize() {
  Size s;
  winsize ws{};
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
    s.cols = ws.ws_col;
    s.rows = ws.ws_row;
    if (ws.ws_xpixel > 0 && ws.ws_ypixel > 0) {
      s.cw = (double)ws.ws_xpixel / ws.ws_col;
      s.ch = (double)ws.ws_ypixel / ws.ws_row;
      s.havePixels = true;
    }
  }
  return s;
}

struct Caps {
  bool pixelMouse = false, kittyKeys = false;
};

// Enters the alt screen + raw mode, probes capabilities, enables mouse + keyboard reporting.
inline bool Enter(Caps& caps) {
  if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return false;
  tcgetattr(STDIN_FILENO, &g_old);
  termios raw = g_old;
  cfmakeraw(&raw);
  raw.c_cc[VMIN] = 1;
  raw.c_cc[VTIME] = 0;
  tcsetattr(STDIN_FILENO, TCSANOW, &raw);
  g_entered = true;
  struct sigaction sa{};
  sa.sa_handler = OnFatal;
  for (int s : {SIGINT, SIGTERM, SIGHUP, SIGSEGV, SIGABRT}) sigaction(s, &sa, nullptr);
  sa.sa_handler = OnWinch;
  sigaction(SIGWINCH, &sa, nullptr);
  atexit(RestoreNow);

  // probe: DECRQM ?1016, kitty keyboard flags, then DA1 as a "reply finished" sentinel
  const std::string probe = "\x1b[?1049h\x1b[?25l\x1b[?1016$p\x1b[?u\x1b[c";
  (void)!write(STDOUT_FILENO, probe.data(), probe.size());
  std::string rep;
  double t0 = NowS();
  while (NowS() - t0 < 0.6) {
    pollfd p{STDIN_FILENO, POLLIN, 0};
    if (poll(&p, 1, 50) > 0) {
      char b[256];
      ssize_t n = read(STDIN_FILENO, b, sizeof b);
      if (n > 0) rep.append(b, n);
    }
    if (!rep.empty() && rep.back() == 'c') break;  // DA1 reply arrives last
  }
  size_t q = rep.find("?1016;");
  if (q != std::string::npos && q + 6 < rep.size()) caps.pixelMouse = rep[q + 6] >= '1' && rep[q + 6] <= '4';
  // kitty reply looks like ESC [ ? <digits> u
  for (size_t i = 0; i + 3 < rep.size(); i++)
    if (rep[i] == '\x1b' && rep[i + 1] == '[' && rep[i + 2] == '?') {
      size_t j = i + 3;
      while (j < rep.size() && isdigit((unsigned char)rep[j])) j++;
      if (j < rep.size() && rep[j] == 'u' && j > i + 3) caps.kittyKeys = true;
    }
  std::string on = "\x1b[?1003h\x1b[?1006h";
  if (caps.pixelMouse) on += "\x1b[?1016h";
  if (caps.kittyKeys) on += "\x1b[>11u";  // 1 disambiguate | 2 press/repeat/release | 8 all keys as escapes
  (void)!write(STDOUT_FILENO, on.data(), on.size());
  return true;
}

// ───────────────────────── input parsing ─────────────────────────

inline int ParseInt(const std::string& s, size_t& i) {
  int v = 0;
  bool any = false;
  while (i < s.size() && isdigit((unsigned char)s[i])) { v = v * 10 + (s[i] - '0'); i++; any = true; }
  return any ? v : -1;
}

// Consumes complete sequences from `buf` into `out`. If `flushEsc`, a lone ESC is a real Esc key.
inline void Parse(std::string& buf, double now, bool flushEsc, std::vector<InEvent>& out) {
  auto key = [&](int k, int ev = 1, int mods = 0) {
    InEvent e;
    e.kind = InEvent::KEY; e.t = now; e.key = k; e.ev = ev; e.mods = mods;
    out.push_back(e);
  };
  while (!buf.empty()) {
    unsigned char c = buf[0];
    if (c == 0x1b) {
      if (buf.size() == 1) {
        if (flushEsc) { key(K_ESC); buf.clear(); }
        return;
      }
      if (buf[1] == '[') {
        size_t i = 2;
        while (i < buf.size() && ((unsigned char)buf[i] < 0x40 || (unsigned char)buf[i] > 0x7E)) i++;
        if (i >= buf.size()) return;  // incomplete
        std::string params = buf.substr(2, i - 2);
        char fin = buf[i];
        buf.erase(0, i + 1);
        if (!params.empty() && params[0] == '?') continue;  // capability replies
        if ((fin == 'M' || fin == 'm') && !params.empty() && params[0] == '<') {
          size_t k = 1;
          int b = ParseInt(params, k); k++;
          int x = ParseInt(params, k); k++;
          int y = ParseInt(params, k);
          if (b < 0 || x < 0 || y < 0) continue;
          InEvent e;
          e.kind = InEvent::MOUSE; e.t = now; e.x = x; e.y = y;
          e.motion = b & 32;
          e.wheel = b & 64;
          e.btn = b & 3;
          e.down = fin == 'M';
          e.mods = ((b & 4) ? 1 : 0) | ((b & 8) ? 2 : 0) | ((b & 16) ? 4 : 0);
          out.push_back(e);
          continue;
        }
        // generic: fields separated by ';', subfields by ':'
        std::vector<std::vector<int>> f(1);
        {
          size_t k = 0;
          while (k <= params.size()) {
            if (k == params.size()) break;
            if (params[k] == ';') { f.emplace_back(); k++; }
            else if (params[k] == ':') k++;
            else { int v = ParseInt(params, k); if (v < 0) { k++; continue; } f.back().push_back(v); }
          }
        }
        int mods = 0, ev = 1;
        if (f.size() > 1 && !f[1].empty()) {
          mods = f[1][0] - 1;
          if (f[1].size() > 1) ev = f[1][1];
        }
        int first = (!f.empty() && !f[0].empty()) ? f[0][0] : -1;
        if (fin == 'u' && first >= 0) {
          int code = first;
          if ((mods & 1) && code >= 'a' && code <= 'z') code -= 32;
          key(code, ev, mods);
        } else if (fin == 'A') key(K_UP, ev, mods);
        else if (fin == 'B') key(K_DOWN, ev, mods);
        else if (fin == 'C') key(K_RIGHT, ev, mods);
        else if (fin == 'D') key(K_LEFT, ev, mods);
        else if (fin == 'H') key(K_HOME, ev, mods);
        else if (fin == 'F') key(K_END, ev, mods);
        else if (fin == 'P') key(K_F1, ev, mods);
        else if (fin == 'Q') key(K_F2, ev, mods);
        else if (fin == 'R') key(K_F3, ev, mods);
        else if (fin == 'S') key(K_F4, ev, mods);
        else if (fin == '~') {
          switch (first) {
            case 1: case 7: key(K_HOME, ev, mods); break;
            case 4: case 8: key(K_END, ev, mods); break;
            case 3: key(K_DEL, ev, mods); break;
            case 11: key(K_F1, ev, mods); break;
            case 12: key(K_F2, ev, mods); break;
            case 13: key(K_F3, ev, mods); break;
            case 14: key(K_F4, ev, mods); break;
            case 5: key(K_PGUP, ev, mods); break;
            case 6: key(K_PGDN, ev, mods); break;
          }
        }
        continue;
      }
      if (buf[1] == 'O') {
        if (buf.size() < 3) return;
        char f = buf[2];
        buf.erase(0, 3);
        if (f == 'A') key(K_UP); else if (f == 'B') key(K_DOWN); else if (f == 'C') key(K_RIGHT); else if (f == 'D') key(K_LEFT);
        else if (f == 'P') key(K_F1); else if (f == 'Q') key(K_F2); else if (f == 'R') key(K_F3); else if (f == 'S') key(K_F4);
        continue;
      }
      int ch = (unsigned char)buf[1];  // Alt+char
      buf.erase(0, 2);
      key(ch, 1, 2);
      continue;
    }
    if (c == 0x0d || c == 0x0a) { key(K_ENTER); buf.erase(0, 1); continue; }
    if (c == 0x09) { key(K_TAB); buf.erase(0, 1); continue; }
    if (c == 0x7f || c == 0x08) { key(K_BACKSPACE); buf.erase(0, 1); continue; }
    if (c < 0x20) { key('a' + c - 1, 1, 4); buf.erase(0, 1); continue; }  // Ctrl+letter
    // UTF-8
    int len = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    if ((int)buf.size() < len) return;
    int cp = len == 1 ? c : (c & (0xFF >> (len + 1)));
    for (int i = 1; i < len; i++) cp = (cp << 6) | (buf[i] & 0x3F);
    buf.erase(0, len);
    key(cp);
  }
}

class Input {
 public:
  using FastHandler = std::function<bool(const InEvent&)>;
  ~Input() { Stop(); }
  void Start() {
    stop_ = false;
    th_ = std::thread([this] { Run(); });
  }
  void Stop() {
    stop_ = true;
    if (th_.joinable()) th_.join();
  }
  void SetFast(FastHandler h) {
    std::lock_guard<std::mutex> l(hm_);
    fast_ = std::move(h);
  }
  bool Pop(InEvent& e) {
    std::lock_guard<std::mutex> l(qm_);
    if (q_.empty()) return false;
    e = q_.front();
    q_.pop_front();
    return true;
  }
  bool Wait(InEvent& e, double timeoutS) {
    std::unique_lock<std::mutex> l(qm_);
    cv_.wait_for(l, std::chrono::duration<double>(timeoutS), [&] { return !q_.empty(); });
    if (q_.empty()) return false;
    e = q_.front();
    q_.pop_front();
    return true;
  }
  void Clear() {
    std::lock_guard<std::mutex> l(qm_);
    q_.clear();
  }
  // Inject synthetic input (tests).
  void Feed(const std::string& bytes) {
    std::vector<InEvent> evs;
    std::string b = bytes;
    Parse(b, NowS(), true, evs);
    for (auto& e : evs) Dispatch(e);
  }

 private:
  void Dispatch(const InEvent& e) {
    FastHandler h;
    {
      std::lock_guard<std::mutex> l(hm_);
      h = fast_;
    }
    if (h && h(e)) return;
    {
      std::lock_guard<std::mutex> l(qm_);
      if (q_.size() > 4096) q_.pop_front();
      q_.push_back(e);
    }
    cv_.notify_one();
  }
  void Run() {
    std::string buf;
    std::vector<InEvent> evs;
    while (!stop_) {
      pollfd p{STDIN_FILENO, POLLIN, 0};
      int r = poll(&p, 1, buf.empty() ? 100 : 30);
      evs.clear();
      if (r > 0) {
        char tmp[4096];
        ssize_t n = read(STDIN_FILENO, tmp, sizeof tmp);
        double now = NowS();
        if (n <= 0) continue;
        buf.append(tmp, n);
        Parse(buf, now, false, evs);
      } else if (r == 0 && !buf.empty()) {
        Parse(buf, NowS(), true, evs);
      }
      for (auto& e : evs) Dispatch(e);
    }
  }
  std::thread th_;
  std::atomic<bool> stop_{false};
  std::mutex qm_, hm_;
  std::condition_variable cv_;
  std::deque<InEvent> q_;
  FastHandler fast_;
};

}  // namespace term
