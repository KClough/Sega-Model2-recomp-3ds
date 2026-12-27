// The player's ROM set (MAME's srallyc.zip), read from the SD card at each start: every file is unpacked in 32 KB pieces
// straight into the board's images and checked against the CRC-32 of the set, so nothing but the images is held in memory.
#pragma once
#include "runtime/board/m2_board.h"
#include <functional>
#include <stdexcept>
#include <string>

namespace n3ds {
struct RomSetError : std::runtime_error { using std::runtime_error::runtime_error; }; // (its text is meant for the player)
// progress: percent done. Throws RomSetError.
rt::M2Board::Images load_rom_set(const std::string &zip, const std::function<void(int)> &progress);
} // namespace n3ds
