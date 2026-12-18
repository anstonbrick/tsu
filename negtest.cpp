#include <cstdio>
#include "meta.hpp"
#include "sim.hpp"
// Sanity: a deliberately bad player must NOT get all 300s.
int main(int argc,char**argv){
  Beatmap bm0; LoadBeatmap(argv[1],bm0); Beatmap bm = ApplyMods(bm0, 0);
  for (int mode=0; mode<3; mode++) {
    Sim sim(bm); Autopilot ap(bm);
    // mode 0: presses 45ms late (should yield 100s); 1: cursor 60px off (misses); 2: never presses
    struct Fake { Sim& s; } f{sim};
    double T1=bm.LengthMs()+1500;
    int lastMask=0; std::vector<std::pair<double,int>> pend;
    for(double t=-2000;t<=T1;t+=1){
      Vec2 p=ap.PosAt(t); int want=ap.MaskAt(t);
      if(mode==1) p.x+=60*bm.radius/36;
      sim.SetCursor(t,p);
      if(mode==2) want=0;
      static std::deque<std::pair<double,int>> q; 
      if(mode==0){ q.push_back({t+45,want}); while(!q.empty()&&q.front().first<=t){want=q.front().second;q.pop_front();} }
      for(int b=0;b<2;b++){bool w=want&(1<<b),h=sim.mask()&(1<<b); if(w!=h) sim.SetKey(t,b,w);}
      sim.Advance(t);
    }
    auto&S=sim.stats();
    printf("mode %d: failed=%d (at %.0f ms) 300=%d 100=%d 50=%d miss=%d acc=%.1f%% maxcombo=%d\n",mode,(int)sim.Failed(),sim.FailTime(),S.n300,S.n100,S.n50,S.nMiss,S.Accuracy()*100,S.maxCombo);
  }
}
