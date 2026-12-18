# tsu!

An osu!standard-style rhythm game that runs in your terminal. Aim with the mouse, tap `Z`/`X`.
The UI is modelled on osu!lazer. Built with C++20, FTXUI (for screen buffers only) and PulseAudio.

> Made with assistance from [Claude](https://claude.ai) (Claude Code).
> Not affiliated with ppy or osu!. Layout, colours and formulas follow [ppy/osu](https://github.com/ppy/osu) (MIT);
> no osu! textures, fonts, sounds or logo are used.

## Run

```
./build.sh                 # needs nix-shell (ftxui, libpulseaudio, nlohmann_json); produces ./tsu
./tsu                      # main menu -> song select
./tsu "some map.osz"       # import an .osz into maps/
./tsu --auto               # watch autoplay
./tsu --no-audio --no-video
```

Without Nix, install FTXUI, libpulse, nlohmann_json and pkg-config, then:
`g++ -std=c++20 -O2 -o tsu main.cpp $(pkg-config --cflags --libs ftxui libpulse-simple nlohmann_json) -pthread`

Needs a terminal with pixel mouse, key-release events and truecolor (kitty works), a font with
sextant glyphs, plus `ffmpeg`/`ffprobe`, `curl`, `unzip` and PulseAudio/PipeWire. Linux only.

Beatmaps are not included. Open **Browse** in the menu (`./tsu --browse`) to get some, or put unpacked maps
(or `.osz` files) in `maps/`. Browse searches public mirrors (osu.direct, then catboy.best), shows covers and difficulties, previews the song and
installs the map. Mirrors rate-limit downloads (osu.direct: 200/hour), so be gentle.

## Keys

- Song select: type to search, `F4` ranking source (local / tsu server / osu!), `Up/Down` difficulty, `Left/Right` set, `Tab` sort, `F1` mods, `F2` random, `F3` options, `Enter` play, `Esc` back
- Browse: type to search, `F1` status, `Tab` sort, `F2` no-video, `F3` auto preview, `F4` Downloads folder, `Enter` download / open
- Play: `Z`/`X` or click, `Esc` pause
- Results: `Tab` statistics, `R` retry

Mods: Easy, No Fail, Half Time, Hidden, Hard Rock, Double Time, Autoplay. Health drains like lazer and you fail at zero (unless No Fail or Autoplay). Hitsounds follow the map (banks, whistle/finish/clap, per-slider-edge, custom sample files); sounds a map doesn't ship are synthesised. Stacked notes are offset like lazer. Star ratings (marked `~`) are my own estimate, not lazer's.
Scores are stored in `~/.local/share/terminal-osu/scores.tsv`, keyed by the MD5 of the `.osu` file.

## Online (optional)

tsu has its own small server (`server/`, Go, no dependencies) for shared leaderboards and multiplayer rooms.
There are no accounts, just a name: run it for friends, a LAN or a VPN.

```
cd server && go run . -addr :8795
TSU_SERVER=host:8795 TSU_NAME=you ./tsu     # then Play -> Multi (settings are remembered in ~/.config/terminal-osu/online.conf)
```

With a server set, finished scores are submitted to its leaderboard (not autoplay). In a room the host picks a map,
everyone readies up, and all players start together with a live scoreboard (Esc forfeits).

tsu **never** talks to osu!'s game servers: no score submission, no lazer user-agent, no multiplayer. The only osu! traffic
is an optional read-only leaderboard tab through the official public API. Register your own OAuth application
(osu! account settings), then set `OSU_CLIENT_ID` / `OSU_CLIENT_SECRET` (or put `client_id ...` / `client_secret ...`
lines in `~/.config/terminal-osu/osu-api.conf`). Results are cached for 6 hours.

## Tests

```
./build.sh test && ./selftest maps/*/*.osu    # autoplay must get all 300s
```

`record.py` runs the game in a pty and saves screenshots (needs python `pyte` and `pillow`).

## Layout

`main.cpp` entry, `sim.hpp` game rules, `audio.hpp` audio clock, `gfx.hpp`/`ui.hpp` software renderer,
`select.hpp`/`menu.hpp`/`play.hpp`/`results.hpp` screens, `video.hpp` video backgrounds,
`browse.hpp`/`net.hpp` map browser, `multi.hpp`/`online.hpp`/`lb.hpp` tsu-server client, `osuapi.hpp` read-only osu! API, `server/` tsu server.

## License

MIT, see [LICENSE](LICENSE). Beatmaps you add to `maps/` keep their creators' licences.
