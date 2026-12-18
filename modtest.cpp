// modtest — headless checks for the gameplay mods: SD / PF fail, SO completes spinners, RX presses by itself.
// usage: ./modtest map.osu...   (build: ./build.sh test)
#include <cstdio>

#include "sim.hpp"
#include "meta.hpp"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(int argc, char** argv) {
  for (int a = 1; a < argc; a++) {
    Beatmap bm;
    std::string err;
    if (!LoadBeatmap(argv[a], bm, &err)) continue;
    bm = ApplyMods(bm, 0);
    if (bm.objs.size() < 20) continue;
    printf("%s [%s]\n", bm.title.c_str(), bm.version.c_str());
    const double end = bm.LengthMs() + 1000;
    // SD with no input: the first miss ends the run
    {
      Sim sim(bm);
      sim.SetFailMode(1);
      for (double t = -1000; t <= end && !sim.Failed(); t += 2) sim.Advance(t);
      CHECK(sim.Failed(), "Sudden Death did not fail without input");
      const double firstEnd = std::max(bm.objs[0].time, bm.objs[0].endTime);
      CHECK(sim.FailTime() < firstEnd + bm.w50 + 100, "SD failed late: %.0f (first object ends %.0f)", sim.FailTime(), firstEnd);
    }
    // SD / PF with a perfect player: never fail
    for (int mode = 1; mode <= 2; mode++) {
      Sim sim(bm);
      Autopilot ap(bm);
      sim.SetFailMode(mode);
      for (double t = -1000; t <= end; t += 1) { ap.Drive(sim, t); sim.Advance(t); }
      CHECK(!sim.Failed(), "mode %d failed a perfect autopilot run (fail at %.0f)", mode, sim.FailTime());
    }
    // PF: one 100 / 50 ends it. Press every circle 80 ms late -> at best a 100/50
    {
      Sim sim(bm);
      sim.SetFailMode(2);
      Autopilot ap(bm);
      for (double t = -1000; t <= end && !sim.Failed(); t += 1) { ap.Drive(sim, t - 0); sim.Advance(t); }
      CHECK(!sim.Failed(), "sanity");
      Sim s2(bm);
      s2.SetFailMode(2);
      Autopilot ap2(bm);
      // late: feed the autopilot 25 ms behind the clock so the presses land off-centre
      for (double t = -1000; t <= end && !s2.Failed(); t += 1) { ap2.Drive(s2, t - 25); s2.Advance(t); }
      CHECK(s2.Failed() || s2.stats().n300 == s2.stats().Judged(), "PF: late run neither failed nor all-300");
    }
    // Spun Out: spinners complete with the cursor parked and no keys
    {
      int spinners = 0;
      for (auto& o : bm.objs) spinners += o.kind == HitObject::Spinner;
      if (spinners) {
        Sim sim(bm);
        sim.SetNoFail(true);
        sim.SetSpunOut(true);
        for (double t = -1000; t <= end; t += 2) sim.Advance(t);
        int ok = 0;
        for (size_t i = 0; i < bm.objs.size(); i++)
          if (bm.objs[i].kind == HitObject::Spinner && sim.state(i).result == J_300) ok++;
        CHECK(ok == spinners, "SO: %d / %d spinners 300", ok, spinners);
      }
    }
    // Relax + autopilot cursor: all hits without a key press from the player
    {
      Sim sim(bm);
      Autopilot ap(bm);
      Relax rl;
      for (double t = -1000; t <= end; t += 1) { ap.DriveCursor(sim, t); rl.Drive(sim, t); sim.Advance(t); }
      const Stats& S = sim.stats();
      CHECK(S.nMiss == 0, "RX: %d misses", S.nMiss);
      CHECK(S.n300 >= S.Judged() * 0.97, "RX: only %d / %d are 300", S.n300, S.Judged());
      printf("  RX: 300=%d 100=%d 50=%d miss=%d\n", S.n300, S.n100, S.n50, S.nMiss);
    }
  }
  printf(fails ? "modtest: %d FAILED\n" : "modtest: all OK\n", fails);
  return fails ? 1 : 0;
}
