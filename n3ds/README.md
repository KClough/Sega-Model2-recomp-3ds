# Sega Rally Championship (arcade) on the New Nintendo 3DS

The Model 2A game, recompiled from your own `srallyc` ROM set, with a citro3d renderer for the New 3DS. It hasn't been
tested on an original 3DS. Work in progress: there is no ready-made build, because one would contain code made from the ROMs. Please do
not share one.

- Full speed on the console, at 28.8 pictures a second (the arcade drew 57.5).
- Stereo 3D on the slider, edge smoothing, and widescreen in races.
- Region (Japan, USA, Export) and difficulty chosen in a menu before the game loads.
- Settings and high scores are saved.

## Build

You need Python 3, CMake, Ninja, a C++20 compiler, and [devkitPro](https://devkitpro.org) with devkitARM, libctru,
citro3d and picasso (a recent libctru: the C-stick is read through `irrst`). Built so far on macOS only.

1. In the repository's main folder, fetch the dependencies: `./setup.sh`, or `python3 scripts/setup.py`.
2. Put your own ROM set at `roms/srallyc.zip` (see the main README for the accepted sets).
3. Recompile the game: `python3 scripts/recompile.py --set srallyc --fast_inaccuracy --recomp-only`. With clang, set
   `CXXFLAGS=-Wno-non-pod-varargs`.
4. Build the app: `n3ds/build.sh srallyc 3ds 8` (8 = parallel jobs). It makes `n3ds/out/srallyc-3ds/srallyc.3dsx`.

## Install

Copy to the SD card:

| From | To |
|---|---|
| `n3ds/out/srallyc-3ds/srallyc.3dsx` | `/3ds/srally/srallyc.3dsx` |
| `build_segarally/recomp/srallyc/rom_cache/*.bin` | `/3ds/srally/srallyc/` |

The sound needs the console's DSP firmware dump at `/3ds/dspfirm.cdc`, as other homebrew does. Start the game from the
Homebrew Launcher.

## Controls

| Control | Action |
|---|---|
| Circle Pad, Left/Right | steer |
| R or A | accelerate |
| L | brake |
| C-stick up/down | accelerate, brake by degrees |
| Up/Down, ZR/ZL | shift |
| B | handbrake |
| X | view |
| SELECT | coin (two a game) |
| START | start |
| 3D slider | depth; all the way down for 2D |
| Y | smoothing on/off |
| tap the bottom screen | widescreen on/off |
| L + R + START + SELECT | save and quit |

Quit that way: the settings, the scores and `log.txt` (timings) are written only then.

## How it works

- Main core: the recompiled game, the tile layers and the draw lists. Core 2: the geometrizer, then the sound board.
- `renderer.cpp`: each polygon has one depth, in the arcade's own order. Both eyes draw the same vertices, moved sideways by
  the shader (`model2.v.pica`). Overlays at a single distance (the rev needle, the mirror's frame) stay on the screen.
- Smoothing draws twice the height and lets the display transfer average it. With the slider down the screen's 800-pixel
  mode is used.
- Widescreen: the geometrizer keeps more scene at each side; the times, position and speed move to the edges. Menus stay 4:3.
- `overrides/runtime/video/geo.*`: the geometrizer on its own thread, in full for every second field only.
- The menu writes the cabinet's own settings (byte 9 of the EEPROM the country, byte 12 the difficulty, bytes 0-1 the
  inverted CRC-16/CCITT of bytes 2-35). Easy gives 30 seconds instead of 20 at the first checkpoint.
- Shared code: `M2_N3DS` selects the few differences in `src/`. The boards no longer hold large ROM images twice.

## Measured on a New 3DS

Milliseconds, 2-second averages in scenes with 3D, played by hand on 19 December 2026:

| | average | highest | budget |
|---|---|---|---|
| game, main core, a field | 8.1 | 12.3 | 17.4, shared with drawing |
| draw lists, main core, a picture | 3.5 | 5.5 | |
| geometry and sound, core 2, a field | 12.7 | 14.8 | 17.4 |
| GPU, a picture: stereo, smoothing, widescreen | 18.9 | 28.3 | 34.8 |
| GPU, a picture: stereo, widescreen | 13.3 | 18.8 | 34.8 |

The first three rows are from the first 2D build. Speed was 100 %, with dips to about 90 % where scenes load. 57.5 pictures
a second do not fit: core 2 would need about 19 ms a field.

## Not checked yet

- The region and difficulty menu, the C-stick pedals and the full-size textures: emulator only so far.
- GPU times without stereo but with smoothing and the 800-pixel mode.
- Objects the arcade drops outside its 4:3 view may appear late at the far sides in widescreen.
- Other games of this repository: the app is written for Sega Rally only.

## Testing

`go.sh <tag> <frames> <shots...>` builds, runs a script in [Azahar](https://azahar-emu.org) and prints the log (macOS;
`PACE=1` real time, `CLOCK=160` close to the console's speed). `build.sh srallyc host` builds `tools/probe.cpp`, which writes
the software renderer's pictures, and `tools/compare.sh` puts the two side by side. The script commands are at the top of
`main.cpp` and in its `load_test`.
