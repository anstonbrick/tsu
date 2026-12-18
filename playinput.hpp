// playinput.hpp — translates terminal input events into Sim input (shared by the game and tests).
#pragma once
#include "layout.hpp"
#include "sim.hpp"
#include "term.hpp"

// Bits: 0 = Z, 1 = X, 2 = left mouse, 3 = right mouse. `gt` is the game time (ms) of the event.
// Returns true if the event was a gameplay input (and was applied). Caller holds sim.mu.
inline bool ApplyGameInput(Sim& sim, const Layout& L, const InEvent& e, double gt, bool kitty, double* releaseAt, bool lockCursor = false) {
  if (e.kind == InEvent::MOUSE) {
    Vec2 ph = L.pixelMouse ? Vec2{e.x - 0.5, e.y - 0.5} : Vec2{(e.x - 0.5) * L.cw, (e.y - 0.5) * L.ch};
    if (!lockCursor) sim.SetCursor(gt, L.FromPhys(ph));  // Autopilot: the game moves the cursor
    if (!e.motion && !e.wheel && (e.btn == 0 || e.btn == 2)) sim.SetKey(gt, e.btn == 0 ? 2 : 3, e.down);
    return true;
  }
  int k = e.key;
  if (k >= 'A' && k <= 'Z') k += 32;
  if (k != 'z' && k != 'x') return false;
  if (e.ev == 2) return true;  // auto-repeat
  const int bit = k == 'z' ? 0 : 1;
  if (e.ev == 3) sim.SetKey(gt, bit, false);
  else {
    sim.SetKey(gt, bit, true);
    if (!kitty && releaseAt) releaseAt[bit] = gt + 70;  // terminal can't report releases: emulate a tap
  }
  return true;
}
