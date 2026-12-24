# Sega Rally Championship (arcade) on the New Nintendo 3DS

The Model 2A game, recompiled from your own `srallyc` ROM set, with a citro3d renderer for the New 3DS. It hasn't been
tested on an original 3DS. Work in progress: there is no ready-made build, because one would contain code made from the ROMs. Please do
not share one.

- About 57.5 pictures a second on the console in stereo 3D, as in the arcade, with short dips. No frames are skipped.
- Stereo 3D on the slider, and widescreen in races. Edge smoothing is optional: it halves the pictures a second.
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

`DEBUG=1 n3ds/build.sh srallyc 3ds 8` makes `n3ds/out/srallyc-3ds-debug/srallyc.3dsx`, which shows the controls and timings
on the bottom screen and adds a graphics test to the menu. In the normal build that screen is empty during the game.

`COMPILE_ONLY=1` compiles everything except the recompiled game and needs no ROM set. GitHub runs it on each push
(`.github/workflows/3ds.yml`).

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
| Y | 57.5 pictures a second, or 28.8 smoothed |
| tap the bottom screen | widescreen on/off |
| L + R + START + SELECT | save and quit |

Quit that way: the settings, the scores and `play-log.txt` (timings) are written only then.

## How it works

- Main core: the recompiled game, the tile layers and the draw lists. Core 2: the geometrizer, then the sound board.
- `renderer.cpp`: each polygon has one depth, in the arcade's own order. Both eyes draw the same vertices, moved sideways by
  the shader (`model2.v.pica`). Overlays at a single distance (the rev needle, the mirror's frame) stay on the screen.
- Smoothing draws twice the height and lets the display transfer average it. With the slider down the screen's 800-pixel
  mode is used.
- Widescreen: the geometrizer keeps more scene at each side; the times, position and speed move to the edges. Menus stay 4:3.
- `overrides/runtime/video/geo.*`: the geometrizer on its own thread, in full only for the fields that are drawn.
- Textures are drawn from a copy in video memory: the GPU's time in races fell from 14.7 to 9.5 ms a picture.
- `snd_countdown.py` and `M2_SCSP_LAZY`, `M2_SND_*`: a cheaper sound board with the same output, bit for bit.
- Outside races, a car close to text on the screen moves back to the screen's depth (`settle_plane`).
- The menu writes the cabinet's own settings (byte 9 of the EEPROM the country, byte 12 the difficulty, bytes 0-1 the
  inverted CRC-16/CCITT of bytes 2-35). Easy gives 30 seconds instead of 20 at the first checkpoint.
- Shared code: `M2_N3DS` selects the few differences in `src/`. The boards no longer hold large ROM images twice.

## Measured on a New 3DS

Milliseconds, 2-second averages in a race played by hand, stereo and widescreen, no smoothing, 24 December 2026:

| | average | highest | budget |
|---|---|---|---|
| pictures a second | 57.5 | lowest 52.0 | |
| game, main core | 10.5 | 13.6 | 17.4, shared with drawing |
| draw lists, main core | 3.7 | 7.4 | |
| geometry and sound, core 2 | 11.2 | 15.2 | 17.4 |
| GPU | 10.5 | 14.4 | 17.4 |

## Not checked yet

- The C-stick pedals: emulator only so far.
- Smoothing at the full rate: held-still scenes took 11 to 16 ms of the GPU, races were not tried.
- Objects the arcade drops outside its 4:3 view may appear late at the far sides in widescreen.
- Other games of this repository: the app is written for Sega Rally only.

## Testing

`go.sh <tag> <frames> <shots...>` builds, runs a script in [Azahar](https://azahar-emu.org) and prints the log (macOS;
`PACE=1` real time, `CLOCK=160` close to the console's speed). `build.sh srallyc host` builds `tools/probe.cpp`, which writes
the software renderer's pictures, and `tools/compare.sh` puts the two side by side. The script commands are at the top of
`main.cpp` and in its `load_test`.
