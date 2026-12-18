// End-to-end input check, headless: Autopilot -> raw terminal bytes (SGR-pixel mouse + kitty key
// events) -> term::Parse -> ApplyGameInput (window px -> osu coords) -> Sim. Must still be all 300s.
#include <cstdio>
#include "meta.hpp"
#include "playinput.hpp"
int main(int argc, char** argv) {
  int bad = 0;
  for (int a = 1; a < argc; a++) {
    Beatmap bm0;
    if (!LoadBeatmap(argv[a], bm0)) continue;
    Beatmap bm = ApplyMods(bm0, 0);
    Layout L; L.cols = 202; L.rows = 60; L.cw = 14; L.ch = 29; L.pixelMouse = true; L.Compute();
    Sim sim(bm); Autopilot ap(bm);
    int lastMask = 0; std::string buf; std::vector<InEvent> evs; long nev = 0;
    for (double t = -2000; t <= bm.LengthMs() + 1500; t += 1.0) {
      std::string bytes;
      Vec2 ph = L.ToPhys(ap.PosAt(t));
      int px = std::max(1, std::min((int)(L.cols * L.cw), (int)std::lround(ph.x + 0.5))), py = std::max(1, std::min((int)(L.rows * L.ch), (int)std::lround(ph.y + 0.5)));  // a real pointer can't leave the window
      char b[64];
      int want = ap.MaskAt(t);
      // bit0 -> Z via kitty key events; bit1 -> left mouse button
      if ((want ^ lastMask) & 1) { snprintf(b, sizeof b, "\x1b[122;1:%du", (want & 1) ? 1 : 3); bytes += b; }
      if ((want ^ lastMask) & 2) { snprintf(b, sizeof b, "\x1b[<0;%d;%d%c", px, py, (want & 2) ? 'M' : 'm'); bytes += b; }
      snprintf(b, sizeof b, "\x1b[<35;%d;%dM", px, py); bytes += b;
      lastMask = want;
      buf += bytes; evs.clear();
      term::Parse(buf, t / 1000.0, false, evs);
      std::lock_guard<std::mutex> g(sim.mu);
      for (auto& e : evs) { ApplyGameInput(sim, L, e, e.t * 1000.0, true, nullptr); nev++; }
      sim.Advance(t);
    }
    for (size_t i = 0; i < bm.objs.size(); i++) { auto& st = sim.state(i); if (st.result != 300) { auto& o = bm.objs[i]; printf("   obj %zu kind=%d t=%.0f end=%.0f result=%d headHit=%d nested=%d/%zu slides=%d len=%.1f\n", i, (int)o.kind, o.time, o.endTime, st.result, (int)st.headHit, st.nestedHit, o.events.size()+1, o.slides, o.length); } }
    auto& S = sim.stats(); int total = (int)bm.objs.size();
    bool ok = S.n300 == total && S.nMiss == 0 && sim.AllDone();
    printf("[%s] via real escape sequences: %ld events, 300=%d/%d 100=%d 50=%d miss=%d  %s\n", bm.version.c_str(), nev, S.n300, total, S.n100, S.n50, S.nMiss, ok ? "OK" : "FAIL");
    bad += !ok;
  }
  return bad;
}
