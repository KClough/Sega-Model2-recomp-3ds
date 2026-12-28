# Sega Rally Championship (arcade) on the New Nintendo 3DS

Sega's Model 2A game for the New 3DS, with a citro3d renderer. It runs from your own `srallyc` ROM set. The program holds no
ROMs, and no code or data made from them. A work in progress; it hasn't been tested on an original 3DS, which has less memory than it needs.

- Stereo 3D on the slider, and widescreen in races. When a field runs late, its picture is left out so that the game and its sound keep their speed. Edge smoothing is optional: it halves the pictures a second.
- Region (Japan, USA, Export), difficulty and steering chosen in a menu before the game loads. Gentle steering turns the wheel
  smoothly and less for small pushes; Direct puts it where the Circle Pad is.
- Settings and high scores are saved.

## Install

Take `srally.cia` (for the HOME menu, installed with FBI) or `srally.3dsx` (for the Homebrew Launcher, in `/3ds/srally/`) from the
[releases](https://github.com/KClough/Sega-Model2-recomp-3ds/releases), and put on the SD card:

| File | Place |
|---|---|
| your own ROM set, MAME's `srallyc` (Sega Rally Championship, Revision C), as one zip | `/3ds/srally/srallyc.zip` |
| the console's DSP firmware, for sound (the DSP1 app makes it) | `/3ds/dspfirm.cdc` |

Every file of the set is checked (CRC-32) each time the game loads; if some are missing or different, the program lists them.
The `.bin` files older builds needed in `/3ds/srally/srallyc/` are no longer used.

## Build

You need Python 3, git, and [devkitPro](https://devkitpro.org) with devkitARM, libctru, citro3d and picasso (a recent libctru: the
C-stick is read through `irrst`). No ROMs are needed. GitHub builds each push the same way, in the image `devkitpro/devkitarm:20260610`
(`.github/workflows/3ds.yml`); a tag `3ds-v*` publishes the files.

1. Fetch the dependencies: `./setup.sh`, or `python3 scripts/setup.py --no-build`.
2. `n3ds/build.sh srallyc 3ds 8` (8 = parallel jobs) makes `n3ds/out/srallyc-3ds-romcode/srallyc.3dsx`.
3. `n3ds/cia/build.sh 8` makes `srally.3dsx` and `srally.cia` in `n3ds/out/release/`. It also needs
   [makerom](https://github.com/3DSGuy/Project_CTR) and perl.

`DEBUG=1 n3ds/build.sh srallyc 3ds 8` makes a build that shows the controls and timings on the bottom screen and adds a graphics
test to the menu. In the normal build that screen is empty during the game.

`ROMCODE=0` builds the recompiled game instead, to compare with. It needs your ROM set at `roms/srallyc.zip` and
`python3 scripts/recompile.py --set srallyc --fast_inaccuracy --recomp-only` first. That build holds code made from the ROMs:
do not share it.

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

- `romset.cpp`: the ROM zip is unpacked in 32 KB pieces straight into the board's memory images, in 7.6 s in the emulator.
- `romcode/`: the game's three programs (the i960's, the geometry coprocessor's, the sound board's 68000) are interpreted from the ROM
  set, decoded once into small operations. Over 12,000 frames of a scripted race, and 12,000 of the attract mode, the whole memory ends
  the same as with the recompiled game.
- Main core: the game, the tile layers and the draw lists. Core 2: the geometrizer, then the sound board.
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

Milliseconds, 2-second averages in a race played by hand, stereo and widescreen, no smoothing, 24 December 2026.
These are for the recompiled game of older builds, not for the interpreters:

| | average | highest | budget |
|---|---|---|---|
| pictures a second | 57.5 | lowest 52.0 | |
| game, main core | 10.5 | 13.6 | 17.4, shared with drawing |
| draw lists, main core | 3.7 | 7.4 | |
| geometry and sound, core 2 | 11.2 | 15.2 | 17.4 |
| GPU | 10.5 | 14.4 | 17.4 |

The first build with the interpreters, played on 27 December 2026: it works, but a little slower than before, and the sound broke
up in a few sections. In its log 885 fields took longer than 17.4 ms; the slowest ten seconds, a race's start, ran at 83 % speed.

Since then the main core has less to do: only the 8 x 8 cells whose tiles changed are composed, the right eye reuses the left one's
commands, and only the written pages of the geometry list are copied. The sound board runs on alone while the game is late.
Timed on the console the same evening, a scripted race of 6,000 fields in stereo, two runs of each (24 December: the recompiled game):

| | 24 December | first interpreters | now |
|---|---|---|---|
| fields over 17.4 ms | 411, 418 | 337, 343 | 70, 71 |
| speed at the race's start | 90 % | 90 % | 100 % |
| pictures a second there | 51.8 | 51.7 | 56.6 |
| sound gaps | 8, 9 | 8, 8 | 3, 3 |

The race's loading still dips to 96 % speed for a moment. These were test runs of the .3dsx.

The .cia of that build was then played by hand the same evening, up to the third race: 99.9 % of the arcade's speed on average, and
2 of its 134 log lines under 98 %.

In the emulator (processor clock 160 %, a scripted race), the interpreters add 1.1 to 1.5 ms a field to the main core and 0.7 to
0.9 ms to the sound. Races hold 57.5 pictures a second there, as before, and both builds dip to about 52 while a race loads.

## Not checked yet

- Gentle steering: emulator only so far. The console was played with what the menu now calls Direct.
- The game from start to finish.
- The C-stick pedals: emulator only so far.
- Smoothing at the full rate: held-still scenes took 11 to 16 ms of the GPU, races were not tried.
- Objects the arcade drops outside its 4:3 view may appear late at the far sides in widescreen.
- Other games of this repository: the app is written for Sega Rally only.

## Testing

`go.sh <tag> <frames> <shots...>` builds, runs a script in [Azahar](https://azahar-emu.org) and prints the log (macOS;
`PACE=1` real time, `CLOCK=160` close to the console's speed). `build.sh srallyc host` (`ROMCODE=1`: with the interpreters) builds `tools/probe.cpp`, which writes
the software renderer's pictures, and `tools/compare.sh` puts the two side by side. The script commands are at the top of
`main.cpp` and in its `load_test`.
