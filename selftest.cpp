// Headless autoplay check: drives every difficulty with the Autopilot through a virtual clock.
#include <cstdio>
#include <dirent.h>
#include "meta.hpp"
#include "sim.hpp"
int main(int argc, char** argv) {
  int bad = 0;
  for (int a = 1; a < argc; a++) {
    Beatmap bm0; std::string err;
    if (!LoadBeatmap(argv[a], bm0, &err)) { printf("SKIP %s: %s\n", argv[a], err.c_str()); continue; }
    Beatmap bm = ApplyMods(bm0, getenv("MODS") ? atoi(getenv("MODS")) : 0);  // MODS=8 (HR) etc.; stacking applies here
    Sim sim(bm); Autopilot ap(bm);
    double minHp = 1;
    int sounds = 0; sim.SetSound([&](const SoundEvt&){ sounds++; });
    int nc=bm.CountKind(HitObject::Circle), ns=bm.CountKind(HitObject::Slider), np=bm.CountKind(HitObject::Spinner);
    double T0 = -2000, T1 = bm.LengthMs() + 1500;
    for (double t = T0; t <= T1; t += 1.0) { ap.Drive(sim, t); sim.Advance(t); if (t > bm.objs[0].time) minHp = std::min(minHp, sim.stats().hp); }
    auto& S = sim.stats();
    int total = (int)bm.objs.size();
    bool ok = S.n300 == total && S.nMiss == 0 && sim.AllDone() && !sim.Failed();
    printf("%s [%s] objs=%d (c%d s%d sp%d) 300=%d 100=%d 50=%d miss=%d maxcombo=%d score=%ld acc=%.2f%% sounds=%d minhp=%.2f drain=%.5f/s  %s\n",
      bm.title.c_str(), bm.version.c_str(), total, nc, ns, np, S.n300, S.n100, S.n50, S.nMiss, S.maxCombo, S.score, S.Accuracy()*100, sounds, minHp, sim.DrainRate()*1000, ok ? "OK" : "FAIL");
    bad += !ok;
  }
  return bad;
}
