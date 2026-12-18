// multi.hpp — multiplayer lobby against a tsu-server (see server/): connect, list / create / join rooms,
// pick a map, ready up, then everybody plays the same map at the same moment with a live scoreboard.
#pragma once
#include "browse.hpp"
#include "results.hpp"

// Set by main(): plays one map (RunGame lives in main.cpp). `mc` != null = multiplayer rules.
using PlayFn = std::function<RunResult(App&, const Beatmap&, unsigned, online::MultiCtx*)>;
inline PlayFn g_playHook;

enum class MultiOut { Back, Quit };

namespace mp {
using online::json;
enum Ids : int { ID_BACK = 1, ID_CONNECT, ID_FIELD_SERVER, ID_FIELD_NAME, ID_CREATE, ID_MAP, ID_READY, ID_START, ID_DOWNLOAD, ID_LEAVE, ID_ROOM = 100 };

inline void Append(std::string& q, int k, size_t cap) {  // one typed codepoint -> UTF-8
  if (q.size() >= cap) return;
  if (k < 128) q += (char)k;
  else if (k < 0x800) { q += (char)(0xC0 | (k >> 6)); q += (char)(0x80 | (k & 63)); }
  else if (k < 0x10000) { q += (char)(0xE0 | (k >> 12)); q += (char)(0x80 | ((k >> 6) & 63)); q += (char)(0x80 | (k & 63)); }
  else { q += (char)(0xF0 | (k >> 18)); q += (char)(0x80 | ((k >> 12) & 63)); q += (char)(0x80 | ((k >> 6) & 63)); q += (char)(0x80 | (k & 63)); }
}
inline bool Typable(int k) { return (k >= 32 && k < 127) || (k >= 0xA0 && k < 0x110000 && !(k >= 1001 && k <= 1030)); }
inline void Backspace(std::string& q) {
  if (q.empty()) return;
  do q.pop_back(); while (!q.empty() && ((unsigned char)q.back() & 0xC0) == 0x80);
}
inline std::string Str(const json& j, const char* k, const std::string& d = "") {
  auto it = j.find(k);
  return it != j.end() && it->is_string() ? online::Clean(it->get<std::string>()) : d;
}
inline double Num(const json& j, const char* k, double d = 0) {
  auto it = j.find(k);
  return it != j.end() && it->is_number() ? it->get<double>() : d;
}
}  // namespace mp

inline MultiOut MultiScreen(App& app) {
  using namespace mp;
  using online::Client;
  const Palette& pal = app.pal;
  enum class Ph { Connect, Lobby, Room } ph = Ph::Connect;

  online::Config cfg = online::LoadConfig();
  Client cl;
  std::string fServer = cfg.server, fName = cfg.name;
  int focus = fServer.empty() ? 0 : 1;
  std::string status, toast;
  double toastT = 0, t = 0, lastRooms = -9;
  std::vector<json> rooms;
  int roomSel = 0;
  json room;  // current room view
  std::vector<online::LiveRow> board;
  json goMsg;
  bool haveGo = false;
  std::vector<Hot> lastHot;
  double lastU = 1;
  int hover = -1;
  auto say = [&](const std::string& s) { toast = s; toastT = 3.5; };

  auto connect = [&] {
    while (!fServer.empty() && fServer.back() == ' ') fServer.pop_back();
    if (fServer.empty()) { status = "enter the server address (host:port)"; return; }
    if (fName.empty()) fName = "player";
    cfg.server = fServer;
    cfg.name = fName;
    online::SaveConfig(cfg);
    status = "connecting…";
    cl.Connect(fServer, fName);
  };

  auto haveMap = [&](const std::string& md5) -> int {
    for (int i = 0; i < (int)app.maps.size(); i++) if (app.maps[i].bm.md5 == md5) return i;
    return -1;
  };

  // everything the server tells us; also called from inside the game loop (board updates)
  auto process = [&](const json& j) {
    const std::string ty = Str(j, "t");
    if (ty == "rooms" && j.contains("rooms") && j["rooms"].is_array()) {
      rooms.assign(j["rooms"].begin(), j["rooms"].end());
      roomSel = std::max(0, std::min(roomSel, (int)rooms.size() - 1));
    } else if ((ty == "joined" || ty == "room") && j.contains("room") && j["room"].is_object()) {
      room = j["room"];
      ph = Ph::Room;
    } else if (ty == "left") {
      room = json();
      ph = Ph::Lobby;
      lastRooms = -9;
    } else if (ty == "error") say(Str(j, "msg", "server error"));
    else if (ty == "go") { goMsg = j; haveGo = true; }
    else if (ty == "board" && j.contains("players") && j["players"].is_array()) {
      board.clear();
      const std::string me = cl.name();
      for (auto& p : j["players"]) {
        online::LiveRow r;
        r.name = Str(p, "name");
        if (p.contains("s") && p["s"].is_object()) {
          r.score = (long)Num(p["s"], "score");
          r.acc = Num(p["s"], "acc", 1);
          r.combo = (int)Num(p["s"], "combo");
          r.hp = Num(p["s"], "hp", 1);
        }
        r.fin = p.value("fin", false);
        r.me = r.name == me;
        board.push_back(r);
      }
    }
  };

  auto playRound = [&]() {
    haveGo = false;
    const std::string md5 = goMsg.contains("map") && goMsg["map"].is_object() ? Str(goMsg["map"], "md5") : "";
    const int mi = haveMap(md5);
    if (mi < 0 || !g_playHook) {  // can't play: tell the room we're done so it doesn't wait for us
      cl.Send(json{{"t", "fin"}, {"s", json{{"score", 0}, {"acc", 0}, {"combo", 0}}}});
      say("You don't have that map — download it first.");
      return;
    }
    online::MultiCtx mc;
    const double at = Num(goMsg, "at");
    mc.startAt = cl.ClockKnown() ? NowS() + (at - cl.ServerNowMs()) / 1000.0 : NowS() + 3.5;
    mc.report = [&](const Stats& s, bool fin) {
      cl.Send(json{{"t", fin ? "fin" : "prog"},
                   {"s", json{{"score", s.score}, {"acc", s.Judged() ? s.Accuracy() : 0.0}, {"combo", s.maxCombo ? std::max(s.combo, 0) : 0}, {"hp", s.hp}, {"n300", s.n300},
                              {"n100", s.n100}, {"n50", s.n50}, {"miss", s.nMiss}, {"rank", s.Rank(s.nMiss > 0)}}}});
    };
    mc.board = [&]() {
      json j;
      while (cl.Pop(j)) process(j);
      return board;
    };
    board.clear();
    RunResult r = g_playHook(app, app.maps[mi].bm, 0, &mc);
    app.input.SetFast(nullptr);
    app.input.Clear();
    app.pres.Invalidate();
    app.lastFrame = 0;
    { std::lock_guard<std::mutex> l(lb::Last().mu); lb::Last().text.clear(); }  // room scores aren't leaderboard submissions
    if (r.out == Outcome::Finished) ResultsScreen(app, app.maps[mi].bm, r, 0);
    app.input.Clear();
    app.pres.Invalidate();
    app.lastFrame = 0;
    lastRooms = -9;
  };

  auto setMapFromSelect = [&]() {
    SelResult c = SelectScreen(app);
    app.input.Clear();
    app.pres.Invalidate();
    app.lastFrame = 0;
    if (c.quit) return true;
    if (c.mapIdx >= 0 && c.mapIdx < (int)app.maps.size()) {
      const MapEntry& m = app.maps[c.mapIdx];
      if (m.bm.md5.empty()) return false;
      cl.Send(json{{"t", "setmap"}, {"map", json{{"md5", m.bm.md5}, {"setId", m.bm.setId}, {"title", m.bm.title}, {"artist", m.bm.artist}, {"ver", m.bm.version},
                                                  {"stars", m.stars}, {"len", (int)(m.bm.LengthMs() / 1000)}}}});
    }
    return false;
  };

  // download whatever set the room is playing
  std::shared_ptr<std::atomic<int>> lookup;  // 0 idle, 1 looking up
  auto downloadRoomMap = [&]() {
    if (!room.contains("map") || !room["map"].is_object()) return;
    const json& m = room["map"];
    const int sid = (int)Num(m, "setId");
    net::SetInfo si;
    si.id = sid;
    si.artist = Str(m, "artist");
    si.title = Str(m, "title");
    if (sid > 0) { Downloads(app).Start(si, false); say("Downloading…"); return; }
    if (lookup && *lookup == 1) return;
    lookup = std::make_shared<std::atomic<int>>(1);
    auto flag = lookup;
    const std::string md5 = Str(m, "md5");
    net::Downloader* dl = &Downloads(app);
    std::thread([flag, md5, dl] {
      net::SetInfo found;
      std::string err;
      if (net::LookupSetByMd5(md5, found, err)) dl->Start(found, false);
      *flag = 0;
    }).detach();
    say("Looking that map up…");
  };

  app.input.SetFast(nullptr);
  app.input.Clear();
  app.pres.Invalidate();
  app.lastFrame = 0;
  if (!fServer.empty()) connect();

  MultiOut result = MultiOut::Back;
  while (true) {
    const double fs0 = NowS();
    const double dt = app.Tick();
    t += dt;
    toastT -= dt;
    app.CheckResize();

    // ── server messages / connection state ──
    {
      json j;
      while (cl.Pop(j)) process(j);
      const auto st = cl.state();
      if (st == Client::Online && ph == Ph::Connect) { ph = Ph::Lobby; lastRooms = -9; status.clear(); }
      if ((st == Client::Failed || st == Client::Closed) && ph != Ph::Connect) {
        ph = Ph::Connect;
        room = json();
        status = cl.err().empty() ? "disconnected" : cl.err();
      } else if (st == Client::Failed && ph == Ph::Connect) status = cl.err();
      if (ph == Ph::Lobby && t - lastRooms > 2.0) { lastRooms = t; cl.Send(json{{"t", "rooms"}}); }
      if (haveGo) { playRound(); continue; }
      // a map download the room asked for finished
      for (auto& d : Downloads(app).All()) {
        if (d->imported || d->state != net::Download::Done) continue;
        d->imported = true;
        app.AddSetFromDir(d->Dir(), &g_selMem.mapIdx);
        say("Map installed — you can ready up.");
      }
    }

    // ── input ──
    auto act = [&](int id) -> bool {  // true = leave the screen
      if (id == ID_BACK) {
        if (ph == Ph::Room) cl.Send(json{{"t", "leave"}});
        else return true;
      } else if (id == ID_LEAVE) cl.Send(json{{"t", "leave"}});
      else if (id == ID_CONNECT) connect();
      else if (id == ID_FIELD_SERVER) focus = 0;
      else if (id == ID_FIELD_NAME) focus = 1;
      else if (id == ID_CREATE) cl.Send(json{{"t", "create"}, {"name", cfg.name + "'s room"}});
      else if (id >= ID_ROOM && id < ID_ROOM + 200) {
        roomSel = id - ID_ROOM;
        if (roomSel < (int)rooms.size()) cl.Send(json{{"t", "join"}, {"id", rooms[roomSel].value("id", 0)}});
      } else if (id == ID_MAP) { if (setMapFromSelect()) { result = MultiOut::Quit; return true; } }
      else if (id == ID_READY) {
        bool me = false;
        for (auto& p : room["players"]) if (Str(p, "name") == cl.name()) me = p.value("ready", false);
        cl.Send(json{{"t", "ready"}, {"ready", !me}});
      } else if (id == ID_START) cl.Send(json{{"t", "start"}});
      else if (id == ID_DOWNLOAD) downloadRoomMap();
      return false;
    };
    InEvent e;
    bool leave = false;
    while (!leave && app.input.Pop(e)) {
      if (e.kind == InEvent::MOUSE) {
        app.MousePx(e, app.mx, app.my);
        if (!e.motion && !e.wheel && e.down && e.btn == 0) {
          const int id = HitTestHot(lastHot, lastU, app.mx, app.my);
          if (id > 0) leave = act(id);
        }
        continue;
      }
      if (e.ev == 3) continue;
      const int k = e.key;
      if ((e.mods & 4) && (k == 'c' || k == 'C')) { result = MultiOut::Quit; leave = true; break; }
      if (k == K_ESC) { leave = act(ID_BACK); continue; }
      if (ph == Ph::Connect) {
        std::string& fld = focus == 0 ? fServer : fName;
        if (k == K_TAB || k == K_UP || k == K_DOWN) focus = 1 - focus;
        else if (k == K_ENTER) connect();
        else if (k == K_BACKSPACE) Backspace(fld);
        else if (!(e.mods & 6) && Typable(k)) Append(fld, k, focus == 0 ? 80 : 24);
      } else if (ph == Ph::Lobby) {
        if (k == K_UP && !rooms.empty()) roomSel = (roomSel + (int)rooms.size() - 1) % (int)rooms.size();
        else if (k == K_DOWN && !rooms.empty()) roomSel = (roomSel + 1) % (int)rooms.size();
        else if (k == K_ENTER && !rooms.empty()) leave = act(ID_ROOM + roomSel);
        else if (k == 'c' || k == 'C') act(ID_CREATE);
      } else {
        if (k == 'm' || k == 'M') leave = act(ID_MAP);
        else if (k == 'r' || k == 'R' || k == K_ENTER) act(ID_READY);
        else if (k == 's' || k == 'S') act(ID_START);
        else if (k == 'd' || k == 'D') act(ID_DOWNLOAD);
      }
    }
    if (leave) break;

    // ── draw ──
    Frame f(app.cv, *app.scr, app.avg, app.L);
    const double cw = f.CellW(), chh = f.CellH();
    const Beatmap* bgmap = nullptr;
    if (!app.maps.empty()) bgmap = &app.maps[std::min<int>(g_selMem.mapIdx, (int)app.maps.size() - 1)].bm;
    f.Backdrop(bgmap ? app.Backdrop(*bgmap) : app.Backdrop(Beatmap{}), 0.35f, {18, 22, 34}, {10, 12, 18});
    f.BoxPaint(0, 0, f.wu, f.hu, [&](double, double y) { return Paint{col::Black, (float)(0.2 + 0.35 * y / f.hu)}; });
    auto panel = [&](double x0, double y0, double x1, double y1) {
      f.Shadow(x0, y0, x1, y1, 12, 0, 12, col::Black, 0.55f);
      f.Shape(x0, y0, x1, y1, 12, 0, [&](double, double) { return Paint{pal.Background5(), 0.96f}; });
    };
    auto button = [&](double x0, double y0, double x1, double y1, RGB c, const std::string& label, int id, bool en = true) {
      DrawBigButton(f, x0, y0, x1, y1, c, label, hover == id && en, en);
      if (en) f.AddHot(x0, y0, x1, y1, id);
    };
    auto field = [&](double x0, double y0, double x1, double y1, const std::string& label, const std::string& val, bool on, int id, const char* hint) {
      f.Text(x0, y0 - chh * 0.8, label, pal.Light3(), T_BOLD);
      f.Shape(x0, y0, x1, y1, 8, 0, [&](double, double) { return Paint{pal.Background6(), 0.95f}; });
      f.Shape(x0, y0, x1, y1, 8, 0, [&](double, double) { return Paint{on ? pal.Highlight1() : pal.Dark3(), on ? 0.9f : 0.6f}; }, 1.6);
      const bool caret = on && std::fmod(t, 1.0) < 0.55;
      if (val.empty() && !on) f.Text(x0 + 20, (y0 + y1) / 2, hint, pal.Dark1(), T_DIM);
      else f.Text(x0 + 20, (y0 + y1) / 2, val + (caret ? "▏" : " "), col::White, T_BOLD, x1 - x0 - 40);
      f.AddHot(x0, y0, x1, y1, id);
    };
    const double top = f.UY(4);

    if (ph == Ph::Connect) {
      const double pw = std::min(720.0, f.wu - 80), px0 = (f.wu - pw) / 2, py0 = top + 20, py1 = py0 + chh * 22;
      panel(px0, py0, px0 + pw, py1);
      f.Text(px0 + 36, py0 + chh * 1.6, "Multiplayer", col::White, T_BOLD);
      f.Text(px0 + 36, py0 + chh * 3, "Connect to a tsu-server (see server/README.md). It is its own service —", pal.Light3(), 0, pw - 60);
      f.Text(px0 + 36, py0 + chh * 4, "no osu! account, no official servers. Run one for friends / LAN / VPN.", pal.Light3(), 0, pw - 60);
      field(px0 + 36, py0 + chh * 7, px0 + pw - 36, py0 + chh * 9.2, "Server", fServer, focus == 0, ID_FIELD_SERVER, "host:port   e.g. 192.168.1.20:8795");
      field(px0 + 36, py0 + chh * 12, px0 + pw - 36, py0 + chh * 14.2, "Your name", fName, focus == 1, ID_FIELD_NAME, "player");
      const bool busy = cl.state() == Client::Connecting;
      button(px0 + 36, py0 + chh * 16, px0 + 36 + 300, py0 + chh * 19, Hex(0x66b30a), busy ? "Connecting…" : "Connect", ID_CONNECT, !busy);
      if (!status.empty()) f.Text(px0 + 36 + 330, py0 + chh * 17.5, status, busy ? pal.Light3() : Hex(0xff8888), T_BOLD, pw - 400);
      f.Text(px0 + 36, py1 - chh * 1.2, "Tab switches field · Enter connects · Esc back", pal.Light4(), T_DIM);
    } else if (ph == Ph::Lobby) {
      f.Text(24, top + chh * 1.2, "Multiplayer lobby", col::White, T_BOLD);
      char b[160];
      snprintf(b, sizeof b, "%s @ %s   ping %.0f ms", cl.name().c_str(), cfg.server.c_str(), cl.RttMs() < 1e8 ? cl.RttMs() : 0.0);
      f.Text(24, top + chh * 2.4, b, pal.Light3(), 0, f.wu - 400);
      button(f.wu - 340, top + chh * 0.4, f.wu - 24, top + chh * 3.2, Hex(0x6644cc), "Create room  (C)", ID_CREATE);
      const double ly0 = top + chh * 4.5, pitch = chh * 3 + 8;
      if (rooms.empty()) f.Text(f.wu / 2, ly0 + chh * 3, "No rooms yet — press C to create one.", pal.Light3(), T_CENTER);
      for (int i = 0; i < (int)rooms.size() && i < 12; i++) {
        const json& r = rooms[i];
        const double y0 = ly0 + i * pitch, y1 = y0 + chh * 3;
        if (y1 > f.hu - 60) break;
        const bool s = i == roomSel || hover == ID_ROOM + i;
        f.Shape(24, y0, f.wu - 24, y1, 10, 0, [&](double, double) { return Paint{Mix(pal.Background4(), pal.Colour3(), s ? 0.5f : 0), 0.96f}; });
        f.Text(52, y0 + chh * 1.0, Str(r, "name"), col::White, T_BOLD, f.wu * 0.4);
        f.Text(52, y0 + chh * 2.1, "host " + Str(r, "host") + "  ·  " + std::to_string((int)Num(r, "n")) + "/" + std::to_string((int)Num(r, "max")) + " players", pal.Light2(), 0, f.wu * 0.4);
        std::string mt = "no map yet";
        if (r.contains("map") && r["map"].is_object()) {
          char sb[160];
          snprintf(sb, sizeof sb, "%s - %s [%s]", Str(r["map"], "artist").c_str(), Str(r["map"], "title").c_str(), Str(r["map"], "ver").c_str());
          mt = sb;
        }
        f.Text(f.wu - 52, y0 + chh * 1.0, mt, pal.Light1(), T_RIGHT, f.wu * 0.45);
        const bool playing = Str(r, "state") == "playing";
        f.Text(f.wu - 52, y0 + chh * 2.1, playing ? "in progress" : "waiting", playing ? Hex(0xffd966) : Hex(0xb2ff66), T_RIGHT | T_BOLD);
        f.AddHot(24, y0, f.wu - 24, y1, ID_ROOM + i);
      }
    } else {
      const json& pl = room["players"];
      const bool amHost = Str(room, "host") == cl.name();
      bool meReady = false;
      for (auto& p : pl) if (Str(p, "name") == cl.name()) meReady = p.value("ready", false);
      const double lw = std::min(f.wu * 0.42, 560.0);
      f.Text(24, top + chh * 1.2, Str(room, "name"), col::White, T_BOLD, f.wu - 60);
      f.Text(24, top + chh * 2.4, "host " + Str(room, "host") + "  ·  " + Str(room, "state"), pal.Light3(), 0);
      // players
      const double py0 = top + chh * 4, py1 = f.hu - 70;
      panel(14, py0, 14 + lw, py1);
      f.Text(46, py0 + chh * 1.2, "Players", pal.Light2(), T_BOLD);
      int i = 0;
      for (auto& p : pl) {
        const double y = py0 + chh * (3 + i * 1.6);
        if (y > py1 - chh) break;
        const bool rd = p.value("ready", false), hst = p.value("host", false);
        f.Text(46, y, hst ? "♛" : (rd ? "✓" : "○"), hst ? Hex(0xffd966) : (rd ? Hex(0xb2ff66) : pal.Dark1()), T_BOLD);
        f.Text(46 + 3 * cw, y, Str(p, "name"), Str(p, "name") == cl.name() ? col::Yellow : col::White, T_BOLD, lw - 150);
        if (!hst) f.Text(14 + lw - 30, y, rd ? "ready" : "not ready", rd ? Hex(0xb2ff66) : pal.Light4(), T_RIGHT);
        i++;
      }
      // map + actions
      const double rx0 = 14 + lw + 20, rx1 = f.wu - 14;
      panel(rx0, py0, rx1, py1);
      bool have = false;
      if (room.contains("map") && room["map"].is_object()) {
        const json& m = room["map"];
        have = haveMap(Str(m, "md5")) >= 0;
        f.Text(rx0 + 36, py0 + chh * 1.4, Str(m, "title"), col::White, T_BOLD, rx1 - rx0 - 200);
        f.Text(rx0 + 36, py0 + chh * 2.6, Str(m, "artist"), pal.Light1(), 0, rx1 - rx0 - 200);
        f.Text(rx0 + 36, py0 + chh * 3.8, "[" + Str(m, "ver") + "]", pal.Light2(), 0, rx1 - rx0 - 200);
        if (Num(m, "stars") > 0) sel::StarPill(f, rx1 - 36, py0 + chh * 1.6, Num(m, "stars"));
        f.Text(rx0 + 36, py0 + chh * 5.4, have ? "✓ you have this map" : "✗ you don't have this map yet", have ? Hex(0xb2ff66) : Hex(0xff8888), T_BOLD);
      } else f.Text(rx0 + 36, py0 + chh * 1.6, amHost ? "Choose a map to play." : "Waiting for the host to choose a map…", pal.Light3(), 0);
      double by = py0 + chh * 7;
      const double bw = std::min(380.0, rx1 - rx0 - 72), bh = chh * 2.6;
      if (amHost) {
        button(rx0 + 36, by, rx0 + 36 + bw, by + bh, Hex(0x6644cc), "Choose map  (M)", ID_MAP);
        by += bh + 14;
        button(rx0 + 36, by, rx0 + 36 + bw, by + bh, Hex(0x66b30a), "Start  (S)", ID_START, room.contains("map") && Str(room, "state") == "lobby");
        by += bh + 14;
      } else {
        button(rx0 + 36, by, rx0 + 36 + bw, by + bh, meReady ? Hex(0xe6a800) : Hex(0x66b30a), meReady ? "Not ready  (R)" : "Ready  (R)", ID_READY, have && Str(room, "state") == "lobby");
        by += bh + 14;
      }
      if (room.contains("map") && !have) {
        button(rx0 + 36, by, rx0 + 36 + bw, by + bh, Hex(0x3399cc), "Download map  (D)", ID_DOWNLOAD);
        by += bh + 14;
      }
      button(rx0 + 36, by, rx0 + 36 + bw, by + bh, Hex(0xcc2244), "Leave room  (Esc)", ID_LEAVE);
      by += bh + chh * 2;
      if (room.contains("last") && room["last"].is_array() && !room["last"].empty()) {
        f.Text(rx0 + 36, by, "Last round", pal.Light2(), T_BOLD);
        int k = 1;
        for (auto& p : room["last"]) {
          const double y = by + chh * 1.5 * k;
          if (y > py1 - chh * 0.5) break;
          char b[160];
          const json& s = p.contains("s") ? p["s"] : json::object();
          snprintf(b, sizeof b, "%d  %-18.18s %10ld   %5.2f%%   %dx", k, Str(p, "name").c_str(), (long)Num(s, "score"), Num(s, "acc") * 100, (int)Num(s, "combo"));
          f.Text(rx0 + 36, y, b, k == 1 ? Hex(0xffd966) : col::White, 0, rx1 - rx0 - 60);
          k++;
        }
      }
    }

    DrawFooter(app, f, {}, ID_BACK, hover);
    DrawToolbar(app, f, "multiplayer");
    if (toastT > 0) {
      const double w = (Frame::TextCells(toast) + 8) * cw, x = f.wu / 2 - w / 2, y = f.hu - 100;
      f.Shadow(x, y - 20, x + w, y + 20, 10, 0, 8, col::Black, 0.5f);
      f.ShapeSolid(x, y - 20, x + w, y + 20, 10, 0, pal.Background4(), 0.98f);
      f.ShapeSolid(x, y - 20, x + w, y + 20, 10, 0, pal.Highlight1(), 0.9f, 1.4);
      f.Text(f.wu / 2, y, toast, col::White, T_BOLD | T_CENTER);
    }
    f.End();
    lastHot = f.hot;
    lastU = f.u;
    hover = app.mx >= 0 ? HitTestHot(f.hot, f.u, app.mx, app.my) : -1;
    app.Present();
    app.Sleep(fs0);
  }
  if (ph == Ph::Room) cl.Send(json{{"t", "leave"}});
  cl.Close();
  return result;
}
