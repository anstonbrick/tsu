// lb.hpp — tsu-server leaderboards: submit finished scores and fetch the top list per map (async, cached).
// Talks only to the server configured in online.conf / TSU_SERVER. Nothing goes to osu!'s servers.
#pragma once
#include <map>

#include "meta.hpp"
#include "online.hpp"

namespace lb {
struct Entry {
  std::string name, rank;
  long score = 0;
  double acc = 1;
  int combo = 0;
  unsigned mods = 0;
};
struct Board {
  enum S { Loading, Ready, Failed } state = Loading;
  std::vector<Entry> top;
  int total = 0;
  std::string err;
  double at = 0;
};

class Cache {
 public:
  // Returns the board for a map, starting a fetch if it is missing or older than 60 s.
  Board Get(const std::string& md5) {
    online::Config cfg = online::LoadConfig();
    std::lock_guard<std::mutex> l(mu_);
    Board& b = boards_[md5];
    const double now = online::MonoMs() / 1000;
    if (cfg.server.empty()) { b.state = Board::Failed; b.err = "no server configured (Multi → connect once, or set TSU_SERVER)"; return b; }
    if (!inflight_.count(md5) && (b.at == 0 || now - b.at > 60)) {
      inflight_.insert(md5);
      if (b.at == 0) b.state = Board::Loading;
      b.at = now;
      std::thread([this, md5, cfg] {
        try { Fetch(md5, cfg); } catch (...) { Done(md5, "unreadable server reply"); }
      }).detach();
    }
    return b;
  }
  void Invalidate(const std::string& md5) {
    std::lock_guard<std::mutex> l(mu_);
    boards_[md5].at = 1e-9;  // stale → refetch on next Get
  }

 private:
  void Done(const std::string& md5, const std::string& err) {
    std::lock_guard<std::mutex> l(mu_);
    Board nb;
    nb.state = Board::Failed;
    nb.err = err;
    nb.at = online::MonoMs() / 1000;
    boards_[md5] = std::move(nb);
    inflight_.erase(md5);
  }
  void Fetch(const std::string& md5, online::Config cfg) {
    online::json rep;
    std::string err;
    Board nb;
    if (online::Request(cfg.server, cfg.name, {{"t", "top"}, {"md5", md5}, {"n", 10}}, "top", rep, err)) {
      nb.state = Board::Ready;
      nb.total = rep.value("total", 0);
      if (rep.contains("scores") && rep["scores"].is_array())
        for (auto& s : rep["scores"]) {
          Entry e;
          e.name = online::Clean(s.value("name", ""));
          e.rank = online::Clean(s.value("rank", ""));
          e.score = (long)s.value("score", 0.0);
          e.acc = s.value("acc", 1.0);
          e.combo = (int)s.value("combo", 0.0);
          e.mods = (unsigned)s.value("mods", 0.0);
          nb.top.push_back(std::move(e));
        }
    } else {
      nb.state = Board::Failed;
      nb.err = err;
    }
    std::lock_guard<std::mutex> l(mu_);
    nb.at = online::MonoMs() / 1000;
    boards_[md5] = std::move(nb);
    inflight_.erase(md5);
  }
  std::mutex mu_;
  std::map<std::string, Board> boards_;
  std::set<std::string> inflight_;
};
inline Cache& Boards() { static Cache c; return c; }

// Result of the last submit, shown on the results screen.
struct SubmitState {
  std::mutex mu;
  std::string text;  // "" nothing, else a message
};
inline SubmitState& Last() { static SubmitState s; return s; }

// Fire-and-forget: sends the score to the configured server; never blocks gameplay.
inline void Submit(const std::string& md5, const ScoreRec& sr) {
  online::Config cfg = online::LoadConfig();
  if (cfg.server.empty() || !cfg.submit || md5.empty() || (sr.mods & M_AUTO)) return;
  { std::lock_guard<std::mutex> l(Last().mu); Last().text = "submitting to tsu server…"; }
  std::thread([=] {
   try {
    online::json rep;
    std::string err;
    online::json req = {{"t", "submit"}, {"md5", md5},
                        {"s", {{"score", sr.score}, {"acc", sr.acc}, {"combo", sr.combo}, {"rank", sr.rank}, {"mods", sr.mods},
                               {"n300", sr.n300}, {"n100", sr.n100}, {"n50", sr.n50}, {"miss", sr.nMiss}}}};
    std::string msg;
    if (online::Request(cfg.server, cfg.name, req, "submitted", rep, err)) {
      msg = "tsu server: #" + std::to_string(rep.value("place", 0)) + " of " + std::to_string(rep.value("total", 0));
      if (rep.value("best", false)) msg += "  (personal best)";
      Boards().Invalidate(md5);
    } else msg = "tsu server: " + err;
    std::lock_guard<std::mutex> l(Last().mu);
    Last().text = msg;
   } catch (...) {
    std::lock_guard<std::mutex> l(Last().mu);
    Last().text = "tsu server: unreadable reply";
   }
  }).detach();
}
}  // namespace lb
