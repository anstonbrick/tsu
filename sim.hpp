// sim.hpp — osu!standard gameplay simulation: hit windows, note lock, sliders, spinners,
// scoring. Pure logic, no I/O: driven by timestamped cursor/key events, so it is the same code
// path for the real mouse, the autopilot and the headless self-test.
#pragma once
#include <deque>
#include <functional>
#include <mutex>

#include "beatmap.hpp"

enum Judge : int { J_MISS = 0, J_50 = 50, J_100 = 100, J_300 = 300 };
// A hitsound trigger: which object, which of its edges (slider head = 0, repeats, tail = slides) or a slider tick.
struct SoundEvt {
  enum Kind { Edge = 0, Tick = 1 };
  int obj = 0, kind = Edge, edge = 0;
  double t = 0;
};

// One recorded input (for replays): a cursor position, or a key going down / up. Times are game ms * 1000.
struct ReplayEvt {
  int32_t tUs = 0;
  uint8_t kind = 0;  // 0 cursor, 1 key down, 2 key up
  uint8_t bit = 0;
  float x = 0, y = 0;
};

struct Popup {
  double time;
  Vec2 pos;
  int kind;
};

struct ObjState {
  bool done = false;
  int result = -1;
  double resultTime = 0;
  // circle / slider head
  bool headResolved = false, headHit = false;
  double headTime = 0;
  // slider
  size_t nextEv = 0;
  int nestedHit = 0;
  std::vector<char> evHit;
  bool tracking = false;
  // spinner
  double rot = 0, lastAng = 0;
  bool rotValid = false;
};

struct Stats {
  long score = 0;
  int combo = 0, maxCombo = 0;
  int n300 = 0, n100 = 0, n50 = 0, nMiss = 0;
  double hp = 1.0;
  int Judged() const { return n300 + n100 + n50 + nMiss; }
  double Accuracy() const {
    int j = Judged();
    return j ? (300.0 * n300 + 100.0 * n100 + 50.0 * n50) / (300.0 * j) : 1.0;
  }
  const char* Rank(bool anyMiss) const {
    double a = Accuracy();
    int j = std::max(1, Judged());
    double r300 = (double)n300 / j, r50 = (double)n50 / j;
    if (nMiss == 0 && n100 == 0 && n50 == 0) return "SS";
    if (r300 > 0.9 && r50 <= 0.01 && !anyMiss) return "S";
    if ((r300 > 0.8 && !anyMiss) || r300 > 0.9) return "A";
    if ((r300 > 0.7 && !anyMiss) || r300 > 0.8) return "B";
    if (r300 > 0.6) return "C";
    (void)a;
    return "D";
  }
};

class Sim {
 public:
  using SoundFn = std::function<void(const SoundEvt&)>;
  std::mutex mu;  // callers lock this around every call below

  explicit Sim(const Beatmap& bm) : bm_(bm), objs_(bm.objs), st_(bm.objs.size()) {
    for (size_t i = 0; i < objs_.size(); i++) st_[i].evHit.assign(objs_[i].events.size(), 0);
    double sum = bm.hp + bm.cs + bm.od;
    diffMult_ = sum <= 5 ? 2 : sum <= 12 ? 3 : sum <= 17 ? 4 : sum <= 24 ? 5 : 6;
    SetupHealth();
  }
  const Beatmap& map() const { return bm_; }
  const std::vector<HitObject>& objs() const { return objs_; }
  const ObjState& state(size_t i) const { return st_[i]; }
  size_t FirstAlive() const { return first_; }
  const Stats& stats() const { return stats_; }
  const std::deque<Popup>& popups() const { return popups_; }
  int keyCount(int bit) const { return keyCount_[bit & 3]; }
  const std::vector<float>& hitErrors() const { return hitErr_; }  // ms; negative = early
  double now() const { return now_; }
  Vec2 cursor() const { return cursor_; }
  int mask() const { return mask_; }
  bool anyMiss() const { return stats_.nMiss > 0; }
  void SetSound(SoundFn f) { sound_ = std::move(f); }
  void SetNoFail(bool nf) { noFail_ = nf; }
  // 1 = Sudden Death (any combo break fails), 2 = Perfect (anything but a 300 fails)
  void SetFailMode(int m) { failMode_ = m; }
  void SetSpunOut(bool on) { spunOut_ = on; }
  // Logs every cursor / key input that reaches the sim (the single sink for the player, autoplay, Relax, Autopilot).
  void SetRecorder(std::vector<ReplayEvt>* r) { rec_ = r; }
  bool Failed() const { return failed_; }
  double FailTime() const { return failTime_; }
  double DrainRate() const { return drain_; }
  bool AllDone() const { return first_ >= objs_.size(); }
  double SpinnerRequired(const HitObject& o) const {
    double rps = 2.0 + 0.25 * bm_.od;  // simplified: lenient vs. stable
    return std::max(0.5, 0.6 * rps * o.duration / 1000.0);
  }

  // ── input ──
  // Inputs are quantised to what a replay file stores (microseconds, float positions), so that a replay sees exactly
  // the same numbers as the live play did.
  static double QT(double t) { return std::round(t * 1000.0) / 1000.0; }
  void SetCursor(double t, Vec2 p) {
    t = QT(t);
    p = {(double)(float)p.x, (double)(float)p.y};
    t = std::max(t, lastInputT_);
    lastInputT_ = t;
    curHist_.push_back({t, p});
    while (curHist_.size() > 2 && curHist_.front().first < t - 3000) curHist_.pop_front();
    cursor_ = p;
    if (rec_) {  // every distinct position, so playback is exact
      RecMove(t);
    }
    // spinner rotation
    if (mask_ != 0) {
      for (size_t i = first_; i < objs_.size() && objs_[i].time <= t; i++) {
        const HitObject& o = objs_[i];
        ObjState& s = st_[i];
        if (o.kind != HitObject::Spinner || s.done || t > o.endTime) continue;
        double ang = std::atan2(p.y - 192, p.x - 256);
        if (s.rotValid) {
          double d = ang - s.lastAng;
          while (d > M_PI) d -= 2 * M_PI;
          while (d < -M_PI) d += 2 * M_PI;
          s.rot += std::fabs(d) / (2 * M_PI);
        }
        s.lastAng = ang;
        s.rotValid = true;
      }
    } else {
      for (size_t i = first_; i < objs_.size() && objs_[i].time <= t; i++) st_[i].rotValid = false;
    }
  }

  void SetKey(double t, int bit, bool down) {
    t = std::max(QT(t), lastInputT_);
    lastInputT_ = t;
    if (t > now_) Advance(t);
    const int b = 1 << bit;
    const bool was = mask_ & b;
    if (down == was) return;
    mask_ = down ? (mask_ | b) : (mask_ & ~b);
    if (rec_) {
      rec_->push_back({Us(t), (uint8_t)(down ? 1 : 2), (uint8_t)bit, 0, 0});
    }
    keyHist_.push_back({t, mask_});
    while (keyHist_.size() > 2 && keyHist_.front().first < t - 3000) keyHist_.pop_front();
    if (down) { keyCount_[bit & 3]++; Press(t); }
  }

  // Time is stepped on a 1 ms grid, so judgements (and the combo/score order they happen in) do not depend on how
  // often the caller advances — that is what lets a replay reproduce the original play exactly.
  void Advance(double t) {
    if (t <= now_) return;
    if (now_ < -1e8) now_ = std::floor(t) - 1.0;  // first call: start the grid here
    while (now_ < t) {
      const double next = std::min(t, std::floor(now_) + 1.0);
      now_ = next;
      Step(now_);
    }
    while (!popups_.empty() && popups_.front().time < t - 1500) popups_.pop_front();
  }

  // Slider follow state for rendering.
  bool SliderActive(size_t i, double t) const {
    const HitObject& o = objs_[i];
    return o.kind == HitObject::Slider && !st_[i].done && t >= o.time && t <= o.endTime;
  }

 private:
  static constexpr double kGrace = 20;  // ms: tolerate slightly-late event delivery

  static int32_t Us(double t) { return (int32_t)std::max(-2e9, std::min(2e9, std::round(t * 1000.0))); }
  void RecMove(double t) {
    rec_->push_back({Us(t), 0, 0, (float)cursor_.x, (float)cursor_.y});
  }
  Vec2 CursorAt(double t) const {
    if (curHist_.empty()) return cursor_;
    size_t lo = 0, hi = curHist_.size();
    while (lo < hi) {
      size_t mid = (lo + hi) / 2;
      if (curHist_[mid].first <= t) lo = mid + 1; else hi = mid;
    }
    if (lo == 0) return curHist_.front().second;
    if (lo == curHist_.size()) return curHist_.back().second;
    auto& a = curHist_[lo - 1];
    auto& b = curHist_[lo];
    double span = b.first - a.first;
    return span > 0 ? Lerp(a.second, b.second, (t - a.first) / span) : a.second;
  }
  int HeldAt(double t) const {
    for (size_t i = keyHist_.size(); i-- > 0;)
      if (keyHist_[i].first <= t) return keyHist_[i].second;
    return 0;
  }

  void Sound(size_t obj, int kind, int edge, double t) {
    if (sound_) sound_(SoundEvt{(int)obj, kind, edge, t});
  }

  // ── health: port of lazer's OsuHealthProcessor / DrainingHealthProcessor ──
  static double DR(double d, double mn, double mid, double mx) {
    return d > 5 ? mid + (mx - mid) * (d - 5) / 5 : mid + (mid - mn) * (d - 5) / 5;
  }
  double MissHp() const { return DR(bm_.hp, -0.03, -0.125, -0.2); }        // circle / spinner miss
  double TickMissHp() const { return DR(bm_.hp, -0.02, -0.075, -0.14); }   // slider part miss
  // Sudden Death / Perfect: a combo break (or, for Perfect, any imperfect hit) ends the run.
  void StrictFail(double t) {
    if (failMode_ && !failed_) { failed_ = true; failTime_ = t; }
  }
  void AddHp(double d, double t) {
    stats_.hp = std::max(0.0, std::min(1.0, stats_.hp + d));
    if (stats_.hp <= 0 && !noFail_ && !failed_) { failed_ = true; failTime_ = t; }
  }
  // combo-end bonus: lazer tracks the worst result in the combo (Perfect > Good > None)
  void ComboNote(size_t i, int level) {
    if (objs_[i].newCombo || i == 0) comboRes_ = 2;
    comboRes_ = std::min(comboRes_, level);
  }
  double ComboBonus(size_t i, bool hit) const {
    if (!hit || !lastInCombo_[i]) return 0;
    return comboRes_ == 2 ? 0.07 : comboRes_ == 1 ? 0.05 : 0.03;
  }

  void SetupHealth() {
    const size_t n = objs_.size();
    lastInCombo_.assign(n, 0);
    for (size_t i = 0; i < n; i++) lastInCombo_[i] = i + 1 == n || objs_[i + 1].newCombo || objs_[i + 1].kind == HitObject::Spinner;
    if (n == 0) return;
    drainStart_ = objs_.front().time;
    endTime_ = 0;
    for (auto& o : objs_) endTime_ = std::max(endTime_, std::max(o.time, o.endTime));
    // no-drain periods around breaks (from the last object that ended before the break to the first after it)
    for (auto& b : bm_.breaks) {
      double a = -1e18, e = 1e18;
      for (auto& o : objs_) {
        const double oe = std::max(o.time, o.endTime);
        if (oe <= b.first) a = oe;
        if (o.time >= b.second) { e = o.time; break; }
      }
      noDrain_.push_back({a, e});
    }
    // simulate a perfect play to find the drain rate that keeps the lowest health at the HP-dependent target
    struct Inc { double t, amt; };
    std::vector<Inc> inc;
    for (auto& o : objs_) {
      if (o.kind == HitObject::Slider) {
        inc.push_back({o.time, 0.02});
        for (auto& ev : o.events) inc.push_back({ev.time, ev.type == 0 ? 0.015 : 0.02});
      } else {
        inc.push_back({std::max(o.time, o.endTime), 0.03});
      }
    }
    std::stable_sort(inc.begin(), inc.end(), [](const Inc& a, const Inc& b) { return a.t < b.t; });
    if (inc.size() <= 1) { drain_ = 0; return; }
    double target = DR(bm_.hp, 0.99, 0.9, 0.4);
    target = std::max(0.0, std::min(1.0, target));
    int adjustment = 1;
    double result = 1;
    for (int iter = 0; iter < 31; iter++) {
      double cur = 1, lowest = 1;
      size_t cb = 0;
      for (size_t i = 0; i < inc.size(); i++) {
        const double ct = inc[i].t;
        double lt = i > 0 ? inc[i - 1].t : drainStart_;
        while (cb < bm_.breaks.size() && bm_.breaks[cb].second <= ct) { lt = ct; cb++; }
        cur -= (ct - lt) * result;
        lowest = std::min(lowest, cur);
        cur = std::min(1.0, cur + inc[i].amt);
        if (lowest < 0) break;
      }
      if (std::fabs(lowest - target) <= 0.01) break;
      adjustment *= 2;
      result += 1.0 / adjustment * (lowest > target ? 1 : lowest < target ? -1 : 0);
    }
    drain_ = result;
  }

  // Continuous drain between the last and the current time, skipping break periods.
  void Step(double t) {
    Drain(t);
    for (size_t i = first_; i < objs_.size() && objs_[i].time <= t; i++)
      if (!st_[i].done) Update(i, t);
    while (first_ < objs_.size() && st_[first_].done) first_++;
  }

  void Drain(double t) {
    if (drain_ <= 0 || objs_.empty()) return;
    double a = std::max(lastDrainT_, drainStart_), b = std::min(t, endTime_);
    lastDrainT_ = std::max(lastDrainT_, t);
    if (b <= a) return;
    double dt = b - a;
    for (auto& p : noDrain_) dt -= std::max(0.0, std::min(b, p.second) - std::max(a, p.first));
    if (dt > 0) AddHp(-drain_ * dt, t);
  }

  void Apply(size_t i, int r, double t, bool comboStep) {
    ObjState& s = st_[i];
    s.done = true;
    s.result = r;
    s.resultTime = t;
    Stats& S = stats_;
    if (r == J_300) S.n300++; else if (r == J_100) S.n100++; else if (r == J_50) S.n50++; else S.nMiss++;
    if (r > 0) S.score += (long)(r * (1 + S.combo * diffMult_ / 25.0));
    if (comboStep) {
      if (r > 0) { S.combo++; S.maxCombo = std::max(S.maxCombo, S.combo); }
      else S.combo = 0;
    }
    if (r == 0 || (failMode_ == 2 && r < 300)) StrictFail(t);
    if (objs_[i].kind != HitObject::Slider) {  // sliders are judged through their parts (head / ticks / repeats / tail)
      ComboNote(i, r == 300 ? 2 : r == 100 ? 1 : 0);
      AddHp((r == 300 ? 0.03 : r == 100 ? 0.011 : r == 50 ? 0.002 : MissHp()) + ComboBonus(i, r > 0), t);
    }
    popups_.push_back({t, objs_[i].kind == HitObject::Slider ? objs_[i].EndPos() : objs_[i].pos, r});
  }

  void HeadResult(size_t i, int r, double t) {
    ObjState& s = st_[i];
    s.headResolved = true;
    s.headTime = t;
    if (r > 0) {
      s.headHit = true;
      s.nestedHit++;
      stats_.score += 30;
      stats_.combo++;
      stats_.maxCombo = std::max(stats_.maxCombo, stats_.combo);
      ComboNote(i, 1);
      AddHp(0.02, t);
      Sound(i, SoundEvt::Edge, 0, t);
      popups_.push_back({t, objs_[i].pos, r});
      if (failMode_ == 2 && r < 300) StrictFail(t);
    } else {
      stats_.combo = 0;
      ComboNote(i, 1);
      AddHp(TickMissHp(), t);
      popups_.push_back({t, objs_[i].pos, 0});
      StrictFail(t);
    }
  }

  void Press(double t) {
    const double R = bm_.radius;
    for (size_t i = first_; i < objs_.size(); i++) {
      const HitObject& o = objs_[i];
      if (o.time - Beatmap::kMissWindow > t) break;
      ObjState& s = st_[i];
      if (s.done || o.kind == HitObject::Spinner) continue;
      if (o.kind == HitObject::Slider && s.headResolved) continue;
      // `o` is the first object that still wants a click (note lock).
      const double dt = t - o.time;
      if (Dist(CursorAt(t), o.pos) > R) return;
      int r;
      const double adt = std::fabs(dt);
      if (adt <= bm_.w300) r = J_300;
      else if (adt <= bm_.w100) r = J_100;
      else if (adt <= bm_.w50) r = J_50;
      else if (dt < 0) r = J_MISS;  // clicked it way too early
      else return;
      if (r > 0) hitErr_.push_back((float)dt);
      if (o.kind == HitObject::Circle) {
        Apply(i, r, t, true);
        if (r > 0) Sound(i, SoundEvt::Edge, 0, t);
      } else {
        HeadResult(i, r, t);
      }
      return;
    }
  }

  bool TrackedAt(double tm, const HitObject& o) const {
    if (HeldAt(tm) == 0) return false;
    return Dist(CursorAt(tm), o.BallPos(tm)) <= bm_.radius * 2.4;
  }

  void Update(size_t i, double t) {
    const HitObject& o = objs_[i];
    ObjState& s = st_[i];
    if (o.kind == HitObject::Circle) {
      if (t > o.time + bm_.w50 + kGrace) Apply(i, J_MISS, o.time + bm_.w50, true);
    } else if (o.kind == HitObject::Slider) {
      // Head-miss vs. nested events are resolved in time order, whatever the frame pacing (keeps replays exact).
      s.tracking = t >= o.time && t <= o.endTime && TrackedAt(t, o);
      while (s.nextEv < o.events.size() && o.events[s.nextEv].time <= t - kGrace) {
        const SliderEvent& ev = o.events[s.nextEv];
        if (!s.headResolved && ev.time >= o.time + bm_.w50) HeadResult(i, J_MISS, o.time + bm_.w50);
        if (TrackedAt(ev.time, o)) {
          s.evHit[s.nextEv] = 1;
          s.nestedHit++;
          stats_.score += ev.type == 0 ? 10 : 30;
          stats_.combo++;
          stats_.maxCombo = std::max(stats_.maxCombo, stats_.combo);
          if (ev.type == 0) {
            AddHp(0.015, ev.time);
            Sound(i, SoundEvt::Tick, 0, ev.time);
          } else {
            int edge = o.slides;  // tail
            if (ev.type == 1) { edge = 1; for (size_t q = 0; q < s.nextEv; q++) edge += o.events[q].type == 1; }
            ComboNote(i, 2);
            AddHp(0.02 + (ev.type == 2 ? ComboBonus(i, true) : 0), ev.time);
            Sound(i, SoundEvt::Edge, edge, ev.time);
          }
        } else {
          stats_.combo = 0;
          ComboNote(i, 1);
          AddHp(TickMissHp(), ev.time);
          StrictFail(ev.time);
        }
        s.nextEv++;
      }
      if (!s.headResolved && t > o.time + bm_.w50 + kGrace) HeadResult(i, J_MISS, o.time + bm_.w50);
      if (t >= o.endTime && s.nextEv >= o.events.size()) {
        double ratio = (double)s.nestedHit / (double)(o.events.size() + 1);
        int r = ratio >= 0.9999 ? J_300 : ratio >= 0.5 ? J_100 : ratio > 0 ? J_50 : J_MISS;
        Apply(i, r, o.endTime, false);
      }
    } else {  // spinner
      if (spunOut_ && t >= o.time) s.rot = std::max(s.rot, SpinnerRequired(o) * std::min(1.0, (t - o.time) / std::max(1.0, o.duration)) * 1.02);
      if (t >= o.endTime) {
        double ratio = s.rot / SpinnerRequired(o);
        int r = ratio >= 1 ? J_300 : ratio >= 0.9 ? J_100 : ratio >= 0.75 ? J_50 : J_MISS;
        Apply(i, r, o.endTime, true);
        if (r > 0) Sound(i, SoundEvt::Edge, 0, o.endTime);
      }
    }
  }

  const Beatmap& bm_;
  std::vector<HitObject> objs_;
  std::vector<ObjState> st_;
  Stats stats_;
  std::deque<Popup> popups_;
  std::vector<float> hitErr_;
  int keyCount_[4] = {0, 0, 0, 0};
  std::deque<std::pair<double, Vec2>> curHist_;
  std::deque<std::pair<double, int>> keyHist_;
  SoundFn sound_;
  Vec2 cursor_{256, 192};
  int mask_ = 0, diffMult_ = 3;
  double now_ = -1e9, lastInputT_ = -1e9;
  size_t first_ = 0;
  // health
  double drain_ = 0, drainStart_ = 0, endTime_ = 0, lastDrainT_ = -1e18, failTime_ = 0;
  std::vector<std::pair<double, double>> noDrain_;
  std::vector<char> lastInCombo_;
  int comboRes_ = 2;
  bool noFail_ = false, failed_ = false, spunOut_ = false;
  int failMode_ = 0;
  std::vector<ReplayEvt>* rec_ = nullptr;
};

// ───────────────────────── autopilot ─────────────────────────
// Generates 1 ms-resolution cursor + key events from the map and feeds them into the Sim,
// exactly like a (perfect) human would through the real input path.
class Autopilot {
 public:
  explicit Autopilot(const Beatmap& bm) : bm_(bm) { last_ = -1e9; }

  void Drive(Sim& sim, double upTo) {
    if (last_ < -1e8) last_ = upTo - 1;
    for (double t = last_ + 1; t <= upTo; t += 1.0) {
      sim.SetCursor(t, PosAt(t));
      int want = MaskAt(t);
      for (int b = 0; b < 2; b++) {
        bool w = want & (1 << b), h = sim.mask() & (1 << b);
        if (w != h) sim.SetKey(t, b, w);
      }
      last_ = t;
    }
  }

  // Cursor only (the Autopilot mod): the player supplies the keys.
  void DriveCursor(Sim& sim, double upTo) {
    if (last_ < -1e8) last_ = upTo - 1;
    for (double t = last_ + 1; t <= upTo; t += 1.0) {
      sim.SetCursor(t, PosAt(t));
      last_ = t;
    }
  }

  Vec2 PosAt(double t) {
    const auto& O = bm_.objs;
    while (idx_ < O.size() && End(idx_) < t) idx_++;
    if (idx_ >= O.size()) return EndPos(O.size() - 1);
    const HitObject& o = O[idx_];
    if (t >= o.time) {
      if (o.kind == HitObject::Slider) return o.BallPos(t);
      if (o.kind == HitObject::Spinner) return SpinPos(o, t);
      return o.pos;
    }
    Vec2 from = idx_ == 0 ? Vec2{256, 192} : EndPos(idx_ - 1);
    double tprev = idx_ == 0 ? o.time - 800 : End(idx_ - 1);
    Vec2 to = o.kind == HitObject::Spinner ? SpinPos(o, o.time) : o.pos;
    double ts = std::max(tprev, o.time - 350);
    if (t <= ts) return from;
    double u = (t - ts) / std::max(1.0, o.time - ts);
    u = u * u * (3 - 2 * u);
    return Lerp(from, to, u);
  }

  int MaskAt(double t) {
    const auto& O = bm_.objs;
    int m = 0;
    // objects are sorted by start time: look at a few before/at t
    size_t hi = std::upper_bound(O.begin(), O.end(), t, [](double v, const HitObject& o) { return v < o.time; }) - O.begin();
    for (size_t k = hi; k-- > 0 && hi - k <= 6;) {
      const HitObject& o = O[k];
      double until = o.kind == HitObject::Circle ? o.time + 40 : o.endTime;
      if (t >= o.time && t <= until) m |= 1 << (k % 2);
    }
    return m;
  }

 private:
  double End(size_t i) const { return std::max(bm_.objs[i].time, bm_.objs[i].endTime); }
  static Vec2 SpinPos(const HitObject& o, double t) {
    double a = (t - o.time) * 0.026;  // ~4.1 rotations/s
    return {256 + 90 * std::cos(a), 192 + 90 * std::sin(a)};
  }
  Vec2 EndPos(size_t i) const {
    const HitObject& o = bm_.objs[i];
    if (o.kind == HitObject::Slider) return o.EndPos();
    if (o.kind == HitObject::Spinner) return SpinPos(o, o.endTime);
    return o.pos;
  }
  const Beatmap& bm_;
  double last_;
  size_t idx_ = 0;
};

// ───────────────────────── relax ─────────────────────────
// The Relax mod: the player aims, the keys press themselves. A key is held from an object's start time while the
// cursor is on it (sliders and spinners: until they end), so every hit lands at 0 ms.
class Relax {
 public:
  // `cursor` (optional): an Autopilot that moves the cursor in lockstep, millisecond by millisecond — driving it a whole
  // frame ahead would stamp every key press with the end of the frame (the sim clamps event times to be monotonic).
  void Drive(Sim& sim, double upTo, Autopilot* cursor = nullptr) {
    if (last_ < -1e8) last_ = upTo - 1;
    const auto& O = sim.objs();
    const double R = sim.map().radius;
    for (double t = last_ + 1; t <= upTo; t += 1.0) {
      if (cursor) sim.SetCursor(t, cursor->PosAt(t));
      bool want = false;
      for (size_t i = sim.FirstAlive(); i < O.size() && O[i].time <= t; i++) {
        const HitObject& o = O[i];
        const ObjState& s = sim.state(i);
        if (s.done) continue;
        if (o.kind == HitObject::Spinner) { if (t <= o.endTime) want = true; }
        else if (o.kind == HitObject::Slider) {
          if (t <= o.endTime && (s.headResolved || Dist(sim.cursor(), o.pos) <= R)) want = true;
        } else if (t <= o.time + 60 && Dist(sim.cursor(), o.pos) <= R) want = true;
      }
      const bool held = sim.mask() & 3;
      if (want && !held) { sim.SetKey(t, bit_, true); bit_ ^= 1; }
      else if (!want && held) { sim.SetKey(t, 0, false); sim.SetKey(t, 1, false); }
      last_ = t;
    }
  }

 private:
  double last_ = -1e9;
  int bit_ = 0;
};

// ───────────────────────── replay playback ─────────────────────────
// Feeds a recorded input log back into a fresh Sim, in timestamp order.
class ReplayDriver {
 public:
  explicit ReplayDriver(const std::vector<ReplayEvt>& ev) : ev_(ev) {}
  void Drive(Sim& sim, double upTo) {
    while (i_ < ev_.size() && ev_[i_].tUs / 1000.0 <= upTo) {
      const ReplayEvt& e = ev_[i_++];
      const double t = e.tUs / 1000.0;
      if (e.kind == 0) sim.SetCursor(t, {e.x, e.y});
      else sim.SetKey(t, e.bit & 3, e.kind == 1);
    }
  }

 private:
  const std::vector<ReplayEvt>& ev_;
  size_t i_ = 0;
};
