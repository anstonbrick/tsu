// Pause/resume must not make game time jump. Run with device on/off.
#include <cstdio>
#include <unistd.h>
#include "audio.hpp"
int main(int argc, char** argv) {
  const double rate = argc > 1 ? atof(argv[1]) : 1.0;
  for (int dev = 0; dev < 2; dev++) {
    Audio a;
    a.SetRate(rate);
    std::vector<int16_t> music(48000 * 2 * 10, 0);  // 10 s of silence
    a.Start(music, 0, {}, dev);
    usleep(300000);
    a.Pause(true);
    double frozen = a.TimeMs(NowS());
    usleep(1500000);
    double during = a.TimeMs(NowS());
    double tr = NowS();
    a.Pause(false);
    double worstOver = -1e9;
    while (NowS() - tr < 0.12) {
      double now = NowS();
      double gt = a.TimeMs(now);
      double expect = frozen + (now - tr) * 1000.0 * rate;
      worstOver = std::max(worstOver, gt - expect);
      usleep(500);
    }
    bool ok = std::fabs(during - frozen) < 1e-6 && worstOver < 15;
    printf("rate=%.2f device=%d: frozen=%.1f during-pause=%.1f  worst (game time - expected) after resume = %.1f ms  %s\n", rate, dev, frozen, during, worstOver, ok ? "OK" : "FAIL");
    a.Stop();
    
  }
}
