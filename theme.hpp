// theme.hpp — colours and constants taken from ppy/osu (MIT): OverlayColourProvider (HSL ramps),
// OsuColour (star-difficulty spectrum, rank colours, hit-result colours), OsuGame.SHEAR.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct RGB {
  float r = 0, g = 0, b = 0;
};
inline RGB operator*(RGB a, float k) { return {a.r * k, a.g * k, a.b * k}; }
inline RGB operator+(RGB a, RGB b) { return {a.r + b.r, a.g + b.g, a.b + b.b}; }
inline RGB Mix(RGB a, RGB b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
inline float Clamp01(double v) { return (float)std::max(0.0, std::min(1.0, v)); }

inline RGB Hex(uint32_t h) { return {(float)((h >> 16) & 255), (float)((h >> 8) & 255), (float)(h & 255)}; }

// Colour4.FromHSL (h in 0..1)
inline RGB FromHSL(double h, double s, double l) {
  double c = (1 - std::fabs(2 * l - 1)) * s;
  double hp = (h - std::floor(h)) * 6;
  double x = c * (1 - std::fabs(std::fmod(hp, 2.0) - 1));
  double r = 0, g = 0, b = 0;
  if (hp < 1) { r = c; g = x; }
  else if (hp < 2) { r = x; g = c; }
  else if (hp < 3) { g = c; b = x; }
  else if (hp < 4) { g = x; b = c; }
  else if (hp < 5) { r = x; b = c; }
  else { r = c; b = x; }
  double m = l - c / 2;
  return {(float)((r + m) * 255), (float)((g + m) * 255), (float)((b + m) * 255)};
}

// OverlayColourProvider: song select and the footer use OverlayColourScheme.Blue (hue 200).
struct Palette {
  int hue = 200;
  RGB Get(double sat, double light) const { return FromHSL(hue / 360.0, sat, light); }
  RGB Colour0() const { return Get(1, 0.8); }
  RGB Colour1() const { return Get(1, 0.7); }
  RGB Colour2() const { return Get(0.8, 0.6); }
  RGB Colour3() const { return Get(0.6, 0.5); }
  RGB Colour4() const { return Get(0.4, 0.3); }
  RGB Highlight1() const { return Get(1, 0.7); }
  RGB Content1() const { return Get(0.4, 1); }
  RGB Content2() const { return Get(0.4, 0.9); }
  RGB Light1() const { return Get(0.4, 0.8); }
  RGB Light2() const { return Get(0.4, 0.75); }
  RGB Light3() const { return Get(0.4, 0.7); }
  RGB Light4() const { return Get(0.4, 0.5); }
  RGB Dark1() const { return Get(0.2, 0.35); }
  RGB Dark2() const { return Get(0.2, 0.3); }
  RGB Dark3() const { return Get(0.2, 0.25); }
  RGB Dark4() const { return Get(0.2, 0.2); }
  RGB Dark5() const { return Get(0.2, 0.15); }
  RGB Dark6() const { return Get(0.2, 0.1); }
  RGB Foreground1() const { return Get(0.1, 0.6); }
  RGB Background1() const { return Get(0.1, 0.4); }
  RGB Background2() const { return Get(0.1, 0.3); }
  RGB Background3() const { return Get(0.1, 0.25); }
  RGB Background4() const { return Get(0.1, 0.2); }
  RGB Background5() const { return Get(0.1, 0.15); }
  RGB Background6() const { return Get(0.1, 0.1); }
};

namespace col {
inline const RGB Pink = Hex(0xff66aa), PinkLight = Hex(0xff99cc), PinkDark = Hex(0xcc5288), PinkDarker = Hex(0xbb1177);
inline const RGB Blue = Hex(0x66ccff), BlueLight = Hex(0x99eeff), BlueDark = Hex(0x44aadd);
inline const RGB Yellow = Hex(0xffcc22), YellowLight = Hex(0xffdd55), YellowDark = Hex(0xeeaa00);
inline const RGB Green = Hex(0x88b300), GreenLight = Hex(0xb3d944);
inline const RGB Red = Hex(0xed1121), Purple = Hex(0x8866ee), PurpleDark = Hex(0x6644cc);
inline const RGB Orange1 = Hex(0xffb347);
inline const RGB White{255, 255, 255}, Black{0, 0, 0};
}  // namespace col

constexpr double kShear = 0.2;  // OsuGame.SHEAR.X

// OsuColour.STAR_DIFFICULTY_SPECTRUM
inline RGB StarColour(double stars) {
  static const std::pair<double, RGB> sp[] = {
      {0.1, Hex(0xaaaaaa)}, {0.1, Hex(0x4290fb)}, {1.25, Hex(0x4fc0ff)}, {2.0, Hex(0x4fffd5)}, {2.5, Hex(0x7cff4f)},
      {3.3, Hex(0xf6f05c)}, {4.2, Hex(0xff8068)}, {4.9, Hex(0xff4e6f)},  {5.8, Hex(0xc645b8)}, {6.7, Hex(0x6563de)},
      {7.7, Hex(0x18158e)}, {9.0, {0, 0, 0}},     {10.0, {0, 0, 0}}};
  const int n = sizeof sp / sizeof sp[0];
  if (stars <= sp[0].first) return sp[0].second;
  for (int i = 1; i < n; i++)
    if (stars <= sp[i].first) {
      double a = sp[i - 1].first, b = sp[i].first;
      return Mix(sp[i - 1].second, sp[i].second, b > a ? Clamp01((stars - a) / (b - a)) : 1.f);
    }
  return sp[n - 1].second;
}
// Colour of the number inside the star pill: dark text on light pills, orange on very dark ones.
inline RGB StarTextColour(double stars) { return stars < 6.5 ? RGB{15, 15, 20} : col::Orange1; }

// OsuColour.ForRank
inline RGB RankColour(const std::string& r) {
  if (r == "SS" || r == "SSH" || r == "X") return Hex(0xde31ae);
  if (r == "S" || r == "SH") return Hex(0x02b5c3);
  if (r == "A") return Hex(0x88da20);
  if (r == "B") return Hex(0xe3b130);
  if (r == "C") return Hex(0xff8e5d);
  if (r == "D") return Hex(0xff5a5a);
  return Hex(0x3f3f3f);
}
// Classic results screen colours (ForRankClassic) used by the accuracy circle.
inline RGB RankClassic(const std::string& r) {
  if (r == "SS") return Hex(0xb6b6b6);
  if (r == "S") return Hex(0xffac12);
  if (r == "A") return Hex(0x66d80c);
  if (r == "B") return Hex(0x0367ee);
  if (r == "C") return Hex(0xc017df);
  return Hex(0xd01010);
}
// Judgement colours (OsuColour.ForHitResult)
inline RGB JudgeColour(int kind) {
  switch (kind) {
    case 300: return col::Blue;
    case 100: return col::GreenLight;
    case 50: return col::Yellow;
    default: return col::Red;
  }
}
