// The game's three programs run from the player's ROM set (build.sh with ROMCODE=1): interpreters in place of the C++ that
// scripts/recompile.py makes from the ROM. i960_run.cpp is the main program, tgp_run.cpp the geometry coprocessor's (which the
// main program uploads), snd_run.cpp the sound board's 68000. No code, data or address list of the game is in them.
#pragma once
#include <cstddef>
#include <cstdint>
namespace rt { class M2Board; }
namespace romcode {
// What cannot be reached from the boot record and the vectors (jumps through tables) is decoded when it is first run.
size_t prepare_i960(rt::M2Board &board); // before the first gen::run; the number of instructions found
} // namespace romcode
