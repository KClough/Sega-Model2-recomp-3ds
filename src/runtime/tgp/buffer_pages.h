// Buffer RAM's 1 KB pages written since each of two copies of it was made (a bit each): n3ds/'s geometry thread copies only
// those. Set by TgpBoard under M2_N3DS; not by the SHARC's own writes (no Model 2B there).
#pragma once
#include <cstdint>
namespace rt { inline uint8_t g_buffer_pages[128]; }
