# tsu!

An osu!standard-style rhythm game that runs in your terminal. Aim with the mouse, tap `Z`/`X`.
The UI is modelled on osu!lazer. Built with C++20, FTXUI (for screen buffers only) and PulseAudio.

> Made with assistance from [Claude](https://claude.ai) (Claude Code).
> Not affiliated with ppy or osu!. Layout, colours and formulas follow [ppy/osu](https://github.com/ppy/osu) (MIT);
> no osu! textures, fonts, sounds or logo are used.

## Run

```
./build.sh                 # needs nix-shell (ftxui, libpulseaudio); produces ./tsu
./tsu                      # main menu -> song select
./tsu "some map.osz"       # import an .osz into maps/
./tsu --auto               # watch autoplay
./tsu --no-audio --no-video
```

Needs a terminal with pixel mouse, key-release events and truecolor (kitty works), a font with
sextant glyphs, plus `ffmpeg`/`ffprobe`, `unzip` and PulseAudio/PipeWire. Linux only.

Beatmaps are not included. Put unpacked maps (or `.osz` files, via Browse) in `maps/`.

## Keys

- Song select: type to search, `Up/Down` difficulty, `Left/Right` set, `Tab` sort, `F1` mods, `F2` random, `F3` options, `Enter` play, `Esc` back
- Play: `Z`/`X` or click, `Esc` pause
- Results: `Tab` statistics, `R` retry

Mods: Easy, No Fail, Hidden, Hard Rock, Autoplay. Star ratings (marked `~`) are my own estimate, not lazer's.
Scores are stored in `~/.local/share/terminal-osu/scores.tsv`.

## Tests

```
./build.sh test && ./selftest maps/*/*.osu    # autoplay must get all 300s
```

`record.py` runs the game in a pty and saves screenshots (needs python `pyte` and `pillow`).

## Layout

`main.cpp` entry, `sim.hpp` game rules, `audio.hpp` audio clock, `gfx.hpp`/`ui.hpp` software renderer,
`select.hpp`/`menu.hpp`/`play.hpp`/`results.hpp` screens, `video.hpp` video backgrounds.

## License

MIT, see [LICENSE](LICENSE). Beatmaps you add to `maps/` keep their creators' licences.
