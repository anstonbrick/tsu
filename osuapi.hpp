// osuapi.hpp — OPTIONAL read-only osu! leaderboards through the official public API (osu!api v2).
// Rules this file keeps (osu!'s API terms): your own registered OAuth application (client credentials,
// scope "public"), read-only, responses cached (6 h) and requests spaced out, honest user-agent,
// credentials read from env / ~/.config/terminal-osu/osu-api.conf and never written anywhere else.
// tsu never submits scores to osu! and never talks to osu!'s game endpoints.
#pragma once
#include <sys/stat.h>

#include <condition_variable>

#include "lb.hpp"

namespace osuapi {
using net::json;

struct Creds {
  std::string id, secret;
  bool ok() const { return !id.empty() && !secret.empty(); }
};
inline std::string ConfPath() {
  const char* h = getenv("HOME");
  return std::string(h ? h : ".") + "/.config/terminal-osu/osu-api.conf";
}
inline Creds LoadCreds() {
  Creds c;
  std::ifstream f(ConfPath());
  std::string line;
  while (std::getline(f, line)) {
    size_t sp = line.find(' ');
    if (sp == std::string::npos) continue;
    const std::string k = line.substr(0, sp), v = line.substr(sp + 1);
    if (k == "client_id") c.id = v;
    else if (k == "client_secret") c.secret = v;
  }
  if (const char* a = getenv("OSU_CLIENT_ID"); a && *a) c.id = a;
  if (const char* b = getenv("OSU_CLIENT_SECRET"); b && *b) c.secret = b;
  return c;
}
inline std::string Base() {  // overridable for tests against a local fixture server
  const char* b = getenv("TSU_OSUAPI_BASE");
  return b && *b ? b : "https://osu.ppy.sh";
}
inline net::Mirror Api() {
  net::Mirror m;
  m.name = "osu!api";
  m.base = Base();
  m.direct = false;
  m.allowHttp = getenv("TSU_OSUAPI_BASE") != nullptr;
  return m;
}

class Client {
 public:
  // Never blocks. Starts (or retargets) a background fetch for `md5`; only the map you are looking at is
  // fetched — scrolling past maps doesn't queue requests — and a short dwell is required first.
  lb::Board Get(const std::string& md5) {
    const Creds c = LoadCreds();
    std::lock_guard<std::mutex> l(mu_);
    lb::Board& b = boards_[md5];
    const double now = online::MonoMs() / 1000;
    if (!c.ok()) {
      b.state = lb::Board::Failed;
      b.err = "set OSU_CLIENT_ID / OSU_CLIENT_SECRET (your own osu! OAuth app) — see README";
      return b;
    }
    // answers stay fresh for 6 h (also "not on osu!"); transient failures are retried after 20 s
    const double ttl = b.state == lb::Board::Ready || b.err == "not on osu!" ? 6 * 3600 : 20;
    const bool stale = b.at == 0 || now - b.at > ttl;
    if (stale && md5 != working_) {
      if (b.at != 0) { b.state = lb::Board::Loading; b.err.clear(); }
      if (wanted_ != md5) { wanted_ = md5; wantedSince_ = now; }  // Get() runs every frame: only a NEW target restarts the dwell
      creds_ = c;
      if (!worker_.joinable()) worker_ = std::thread([this] { Loop(); });
      cv_.notify_all();
    }
    return b;
  }
  ~Client() {
    { std::lock_guard<std::mutex> l(mu_); quit_ = true; }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
  }

 private:
  void Loop() {
    std::unique_lock<std::mutex> l(mu_);
    while (!quit_) {
      if (wanted_.empty()) { cv_.wait_for(l, std::chrono::milliseconds(500)); continue; }
      const double now = online::MonoMs() / 1000;
      if (now - wantedSince_ < 0.6) { cv_.wait_for(l, std::chrono::milliseconds(150)); continue; }  // still scrolling
      const std::string md5 = wanted_;
      const Creds c = creds_;
      wanted_.clear();
      working_ = md5;
      l.unlock();
      try { Fetch(md5, c); } catch (...) { Finish(md5, Fail("unexpected osu! reply")); }
      l.lock();
      working_.clear();
    }
  }
  static lb::Board Fail(const std::string& e) {
    lb::Board b;
    b.state = lb::Board::Failed;
    b.err = e;
    return b;
  }
  void Finish(const std::string& md5, lb::Board nb) {
    std::lock_guard<std::mutex> l(mu_);
    nb.at = online::MonoMs() / 1000;
    boards_[md5] = std::move(nb);
  }
  // all requests share one gate: at most one per 1.5 s (≈40/min, under osu!'s 60/min guidance)
  void Gate() {
    std::lock_guard<std::mutex> l(gate_);
    const double now = online::MonoMs();
    if (now - lastReq_ < 1500) usleep((useconds_t)((1500 - (now - lastReq_)) * 1000));
    lastReq_ = online::MonoMs();
  }
  bool Token(const Creds& c, std::string& err) {
    {
      std::lock_guard<std::mutex> l(tmu_);
      if (!token_.empty() && online::MonoMs() / 1000 < tokenUntil_ && tokenFor_ == c.id + "\n" + c.secret) return true;  // creds changed → mint a new one
    }
    // the secret goes through a private temp file, never argv (visible in `ps`)
    char path[] = "/tmp/tsu-oauth-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) { err = "can't create temp file"; return false; }
    fchmod(fd, 0600);
    const std::string body = json{{"client_id", c.id}, {"client_secret", c.secret}, {"grant_type", "client_credentials"}, {"scope", "public"}}.dump();
    ssize_t w = write(fd, body.data(), body.size());
    close(fd);
    std::string out;
    int rc = -1;
    if (w == (ssize_t)body.size()) {
      auto a = net::CurlBase(Api());
      a.insert(a.end(), {"--max-time", "20", "-X", "POST", "-H", "Accept: application/json", "-H", "Content-Type: application/json", "-d", std::string("@") + path,
                         Base() + "/oauth/token"});
      Gate();
      rc = net::Run(a, &out, 1u << 20);
    }
    unlink(path);
    json j = json::parse(out, nullptr, false);
    if (rc != 0 || !j.is_object() || !j.contains("access_token") || !j["access_token"].is_string()) {
      err = "osu! login failed (check client id/secret)";
      return false;
    }
    std::lock_guard<std::mutex> l(tmu_);
    token_ = j["access_token"].get<std::string>();
    tokenFor_ = c.id + "\n" + c.secret;
    tokenUntil_ = online::MonoMs() / 1000 + std::max(60.0, Num(j, "expires_in", 3600.0) - 300);
    return true;
  }
  bool ApiGet(const std::string& path, json& out, std::string& err, int* http = nullptr) {
    std::string tok;
    {
      std::lock_guard<std::mutex> l(tmu_);
      tok = token_;
    }
    auto a = net::CurlBase(Api());
    a.erase(std::remove(a.begin(), a.end(), std::string("--fail")), a.end());  // we want the status code, not an error exit
    a.insert(a.end(), {"--max-time", "20", "-H", "Accept: application/json", "-H", "Authorization: Bearer " + tok, "-w", "\n%{http_code}", Base() + path});
    std::string raw;
    Gate();
    int rc = net::Run(a, &raw, 8u << 20);
    size_t nl = raw.rfind('\n');
    const int code = nl == std::string::npos ? 0 : atoi(raw.c_str() + nl + 1);
    if (nl != std::string::npos) raw.resize(nl);
    if (http) *http = code;
    if (rc != 0 || code == 0) { err = "can't reach osu!"; return false; }
    if (code == 404) { err = "not on osu!"; return false; }
    if (code == 401) { std::lock_guard<std::mutex> l(tmu_); token_.clear(); err = "osu! rejected the token"; return false; }
    if (code == 429) { err = "osu! says slow down — try later"; return false; }
    if (code < 200 || code >= 300) { err = "osu! error " + std::to_string(code); return false; }
    out = json::parse(raw, nullptr, false);
    if (out.is_discarded()) { err = "unreadable osu! reply"; return false; }
    return true;
  }
  // tolerant accessors: osu!'s JSON has nulls where a field is absent, and json::value() throws on those
  static std::string Str(const json& j, const char* k) {
    auto it = j.find(k);
    return it != j.end() && it->is_string() ? it->get<std::string>() : "";
  }
  static double Num(const json& j, const char* k, double d) {
    auto it = j.find(k);
    return it != j.end() && it->is_number() ? it->get<double>() : d;
  }
  static unsigned ModBits(const json& mods) {
    unsigned m = 0;
    if (!mods.is_array()) return 0;
    for (auto& x : mods) {
      std::string a = x.is_string() ? x.get<std::string>() : (x.is_object() ? Str(x, "acronym") : "");
      if (a == "NF") m |= M_NF; else if (a == "EZ") m |= M_EZ; else if (a == "HD") m |= M_HD; else if (a == "HR") m |= M_HR;
      else if (a == "DT") m |= M_DT; else if (a == "NC") m |= M_NC; else if (a == "HT") m |= M_HT; else if (a == "DC") m |= M_DC;
      else if (a == "SD") m |= M_SD; else if (a == "PF") m |= M_PF; else if (a == "FL") m |= M_FL;
      else if (a == "RX") m |= M_RX; else if (a == "AP") m |= M_AP; else if (a == "SO") m |= M_SO;
    }
    return m;
  }
  static void Clean(std::string& s) {
    s.erase(std::remove_if(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; }), s.end());
  }
  void Fetch(const std::string& md5, const Creds& c) {
    lb::Board nb;
    std::string err;
    json j;
    bool ok = Token(c, err);
    int id = 0;
    if (ok && (ok = ApiGet("/api/v2/beatmaps/lookup?checksum=" + net::UrlEncode(md5), j, err)) && j.is_object() && j.contains("id") && j["id"].is_number()) id = j["id"].get<int>();
    else if (ok) { ok = false; if (err.empty()) err = "map not found on osu!"; }
    if (ok && (ok = ApiGet("/api/v2/beatmaps/" + std::to_string(id) + "/scores?mode=osu", j, err)) && j.contains("scores") && j["scores"].is_array()) {
      nb.state = lb::Board::Ready;
      for (auto& s : j["scores"]) {
        lb::Entry e;
        if (s.contains("user") && s["user"].is_object()) e.name = Str(s["user"], "username");
        Clean(e.name);
        e.rank = Str(s, "rank");
        Clean(e.rank);
        e.acc = Num(s, "accuracy", 1.0);
        e.combo = (int)Num(s, "max_combo", 0.0);
        // the site ranks by total_score (lazer's standardised score), so show that: the list stays in order
        e.score = (long)(s.contains("total_score") && s["total_score"].is_number() ? s["total_score"].get<double>()
                         : s.contains("legacy_total_score") && s["legacy_total_score"].is_number() ? s["legacy_total_score"].get<double>() : Num(s, "score", 0.0));
        if (s.contains("mods")) e.mods = ModBits(s["mods"]);
        nb.top.push_back(std::move(e));
        if (nb.top.size() >= 10) break;
      }
      nb.total = (int)nb.top.size();
    } else if (ok) { ok = false; err = "unexpected osu! reply"; }
    if (!ok) { nb.state = lb::Board::Failed; nb.err = err; }
    Finish(md5, std::move(nb));
  }
  std::mutex mu_, tmu_, gate_;
  std::condition_variable cv_;
  std::thread worker_;
  std::map<std::string, lb::Board> boards_;
  std::string wanted_, working_;
  double wantedSince_ = 0;
  Creds creds_;
  bool quit_ = false;
  std::string token_, tokenFor_;
  double tokenUntil_ = 0, lastReq_ = -1e9;
};
inline Client& Boards() { static Client c; return c; }
}  // namespace osuapi
