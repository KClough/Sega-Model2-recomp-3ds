Sega Rally Championship (the arcade game) for the New Nintendo 3DS, with stereoscopic 3D on the top screen (3D slider): a work in progress. **No game data is included**, and none of the game's program code: the program runs from your own ROM set.

You need:

- a New 3DS, New 3DS XL or New 2DS XL with custom firmware. The original 3DS / 3DS XL / 2DS has not been tested; it has less memory than this program needs, so I don't expect it to start there.
- your own ROM set of the arcade game: MAME's `srallyc` (Revision C), as `/3ds/srally/srallyc.zip` on the SD card
- `/3ds/dspfirm.cdc` for sound (dumped with DSP1)

Pick one:

- `srally.cia` puts the game on the HOME menu: install it with FBI
- `srally.3dsx` starts from the Homebrew Launcher: copy it to `/3ds/srally/`

Every start checks and unpacks the ROM set, which takes a few seconds. SELECT is the coin (two a game), START starts. To quit, hold L + R + START + SELECT: the settings and high scores are saved then.

What has been tested:

- On my New 3DS: I played the build just before this one from the HOME menu, up to the third race. It ran at 99.9 % of the arcade's speed on average, with short dips. I haven't finished the game.
- New since that build, and checked only in the emulator: the Gentle steering, which is what you get at first. Direct, in the menu before the game, is the steering I played with.
- In the Azahar emulator: the same code as this release runs a scripted race in stereo 3D with either steering.

Controls and more in the [README](https://github.com/KClough/Sega-Model2-recomp-3ds/blob/n3ds/n3ds/README.md). Please report problems as [GitHub issues](https://github.com/KClough/Sega-Model2-recomp-3ds/issues).

An unofficial fan project, not connected to Sega. Based on [Sega-Model2-recomp-PSVita](https://github.com/RetroValou/Sega-Model2-recomp-PSVita).
