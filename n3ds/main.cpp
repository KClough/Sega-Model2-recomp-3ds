// Sega Rally (arcade, Model 2A) on the New 3DS: the game on the main core, its sound board and geometrizer
// on core 2, the picture by renderer.cpp. Data: the player's own ROM set, sdmc:/3ds/srally/<set>.zip (romset.cpp).
// Test runs: sdmc:/3ds/srally/test.txt, "frames <n>", "shot <board frame>", "pace" (real time; else flat out);
// its inputs come from <set>/inputs.txt, the log goes to log.txt, the pictures to shot<frame>.ppm.
#include "renderer.h"
#include "n3ds_thread.h"
#include "romset.h"
#include "games/game.h"
#include "tools/common/input_script.h"
#include "frontend/controls.h" // (the Vita's: steer_step)
#include <malloc.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>
#include <cstring>
#include <new>
#include <set>
#include <utility>

u32 __stacksize__ = 1 << 20;
#define DIR "sdmc:/3ds/srally/"
#ifdef M2_N3DS_DEBUG // DEBUG=1 build.sh: the controls, the figures and the graphics test on the bottom screen
static constexpr bool kDebug = true;
#else
static constexpr bool kDebug = false;
#endif
// Two ordinary heaps' split is libctru's default. While the game is set up, the big ROM images and the two
// composed tile layers (the GPU copies them) go to the linear heap; the sound board's copy of the samples goes to the
// ordinary one (the loaded ones, in the linear heap, are freed then: both do not fit in the ordinary heap), which leaves ~10 MB linear for textures and vertices. Only the main thread runs then (linearAlloc has no lock).
static enum { None, Images, Layers } g_linear = None; // what goes there now
void *operator new(size_t n) {
    if ((g_linear == Images && n >= (4u << 20)) || (g_linear == Layers && (n == 512 * 384 * 2 || n == 512 * 388 * 2))) if (void *p = linearAlloc(n)) return p;
    if (void *p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept { if (reinterpret_cast<uintptr_t>(p) >= OS_MAP_AREA_END) linearFree(p); else std::free(p); }
void operator delete(void *p, size_t) noexcept { operator delete(p); }

static FILE *g_log; static std::string g_early; // what was said before the log was open
static void say(const char *f, ...) {
    va_list a; va_start(a, f); char b[512]; std::vsnprintf(b, sizeof b, f, a); va_end(a);
    std::fputs(b, stdout); if (g_log) { std::fputs(b, g_log); std::fflush(g_log); } else g_early += b;
}
static void note(const char *f, ...) { // for the log; on the screen in a debug build only
    va_list a; va_start(a, f); char b[512]; std::vsnprintf(b, sizeof b, f, a); va_end(a);
    if (kDebug) std::fputs(b, stdout);
    if (g_log) { std::fputs(b, g_log); std::fflush(g_log); } else g_early += b;
}
// play-log.txt, graphics-test.txt (the one before is kept as ...-old.txt); log.txt for a scripted run.
static void open_log(const char *name, bool keep) {
    const std::string path = std::string(DIR) + name + ".txt", old = std::string(DIR) + name + "-old.txt";
    if (keep) std::remove(old.c_str()), std::rename(path.c_str(), old.c_str());
    if ((g_log = std::fopen(path.c_str(), "w"))) std::fputs(g_early.c_str(), g_log), std::fflush(g_log);
}
static double ms(u64 t) { return double(t) / CPU_TICKS_PER_MSEC; }

template <class T> static void load_nv(const char *name, T &to) {
    if (FILE *f = std::fopen((std::string(DIR) + name).c_str(), "rb")) {
        std::vector<uint8_t> v(to.size()); const size_t n = std::fread(v.data(), 1, v.size(), f); std::fclose(f);
        if (n == v.size()) std::copy(v.begin(), v.end(), to.begin());
    }
}
template <class T> static void save_nv(const char *name, const T &from) {
    if (FILE *f = std::fopen((std::string(DIR) + name).c_str(), "wb")) { std::fwrite(from.data(), 1, from.size(), f); std::fclose(f); }
}
static std::string rom_zip() { return std::string(DIR) + rt::game().set + ".zip"; }
static rt::M2Board::Images load_images() {
    const u64 from = svcGetSystemTick(); int shown = -1;
    g_linear = Images;
    rt::M2Board::Images img = n3ds::load_rom_set(rom_zip(), [&](int p) { if (p / 5 != shown) shown = p / 5, std::printf("\r  %d%% ", p), gfxFlushBuffers(); });
    g_linear = None;
    note("\nthe ROM set took %.1f s\n", ms(svcGetSystemTick() - from) / 1000);
    return img;
}

// The sound board: one frame at a time on core 2, queued to the DSP from there.
class Sound {
public:
    void open() {
        live_ = R_SUCCEEDED(ndspInit());
        if (live_) {
            data_ = static_cast<s16 *>(linearAlloc(kBuffers * kMax * 4));
            if (!data_) throw std::runtime_error("no linear memory for sound");
            ndspSetOutputMode(NDSP_OUTPUT_STEREO); ndspChnReset(0); ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
            ndspChnSetRate(0, 44100.0f); ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
            std::memset(buffers_, 0, sizeof buffers_);
            ndspSetCallback([](void *p) { static_cast<Sound *>(p)->look(); }, this);
        } else say("no sound: ndspInit failed (dspfirm.cdc missing?)\n");
        worker_.open([](void *p) { static_cast<Sound *>(p)->job(); }, this, n3ds::kSoundPriority);
    }
    ~Sound() { if (live_) ndspSetCallback(nullptr, nullptr); } // (left by an error)
    void run(rt::GameLoop::SoundPacket &&p) { // (in order; at most two waiting or running)
        while (queued_ >= 2) finish_one();
        packets_[put_] = std::move(p); put_ ^= 1; ++queued_; __atomic_add_fetch(&waiting_, 1, __ATOMIC_SEQ_CST); worker_.start();
    }
    void finish() { while (queued_) finish_one(); }
    u64 take_busy() { const u64 now = worker_.ticks; return now - std::exchange(seen_, now); }
    void close() { if (live_) ndspSetCallback(nullptr, nullptr); finish(); worker_.close(); if (live_) { ndspChnWaveBufClear(0); ndspExit(); live_ = false; } }
    u64 wait_ticks = 0; double loud = 0; unsigned gaps = 0, dropped = 0, extra = 0; float peak = 0;
private:
    static constexpr int kBuffers = 12, kMax = 1024, kAhead = 4, kLow = 2; // a buffer = one board frame, 17.4 ms
    void finish_one() { wait_ticks += worker_.finish(); --queued_; }
    int queued() const { int n = 0; for (const ndspWaveBuf &w : buffers_) n += w.status == NDSP_WBUF_QUEUED || w.status == NDSP_WBUF_PLAYING; return n; }
    // The DSP's thread, every 5 ms. The game is behind and the sound about to run out: the board, a computer of its own, goes on
    // alone for a frame (its music and engines carry on; what the game says next comes a little later).
    void look() { if (board_ && queued() < kLow && !__atomic_load_n(&waiting_, __ATOMIC_SEQ_CST) && !__atomic_exchange_n(&asked_, true, __ATOMIC_SEQ_CST)) worker_.again(); }
    void job() {
        if (__atomic_load_n(&waiting_, __ATOMIC_SEQ_CST)) {
            rt::GameLoop::SoundPacket &packet = packets_[take_]; take_ ^= 1; __atomic_sub_fetch(&waiting_, 1, __ATOMIC_SEQ_CST);
            packet.execute();
            if ((board_ = packet.sound())) play(board_);
        } else { // asked for by look(), or that one's turn came with the game's
            worker_.uncounted = true;
            if (queued() < kLow) { ++extra; board_->advance(1.0 / rt::GameLoop::kFrameHz); play(board_); }
        }
        __atomic_store_n(&asked_, false, __ATOMIC_SEQ_CST);
    }
    void play(snd::Board *b) {
        b->take_fm(); const std::vector<float> pcm = b->take_pcm();
        const size_t n = std::min<size_t>(pcm.size() / 2, kMax); if (!n) return;
        for (size_t i = 0; i < n * 2; ++i) peak = std::max(peak, std::fabs(pcm[i])), loud += std::fabs(pcm[i]);
        if (!live_) return;
        const int queued = this->queued();
        if (queued > 8) { ++dropped; return; } // ahead of the DSP's clock
        if (!queued) { ++gaps; for (int i = 0; i < kAhead; ++i) add(nullptr, n); }
        add(pcm.data(), n);
        // Follow the game's pace (and the DSP's clock): up to 1.5 % slower with little queued, faster with much.
        ndspChnSetRate(0, 44100.0f * (1.0f + std::clamp(float(queued - kAhead) * 0.005f, -0.015f, 0.015f)));
    }
    void add(const float *pcm, size_t n) {
        ndspWaveBuf &w = buffers_[at_];
        if (w.status == NDSP_WBUF_QUEUED || w.status == NDSP_WBUF_PLAYING) return;
        s16 *o = data_ + at_ * kMax * 2; const float gain = rt::game().output_gain * 32767.0f;
        for (size_t i = 0; i < n * 2; ++i) o[i] = pcm ? s16(std::clamp(pcm[i] * gain, -32767.0f, 32767.0f)) : 0;
        std::memset(&w, 0, sizeof w); w.data_vaddr = o; w.nsamples = n;
        DSP_FlushDataCache(o, n * 4); ndspChnWaveBufAdd(0, &w); at_ = (at_ + 1) % kBuffers;
    }
    n3ds::Worker worker_; rt::GameLoop::SoundPacket packets_[2]; unsigned put_ = 0, take_ = 0, queued_ = 0; bool live_ = false;
    u64 seen_ = 0; snd::Board *volatile board_ = nullptr; int waiting_ = 0; bool asked_ = false; // packets not begun; look() has asked
    ndspWaveBuf buffers_[kBuffers]; s16 *data_ = nullptr; int at_ = 0;
};

// Circle Pad or left/right: steer. R or A accelerate, L brake, the C-stick up/down both by degrees, B handbrake, X view, up/down or ZR/ZL shift,
// START start, SELECT coin. L + R + START + SELECT: quit.
struct Pad { u32 held = 0; int x = 0, pedal = 0; }; // the buttons, the Circle Pad's x, the C-stick's y (each about -150..150)
static Pad read_pad() { circlePosition c, s; hidCircleRead(&c); irrstCstickRead(&s); return {hidKeysHeld(), c.dx, s.dy}; }
// Gentle: small pushes steer less (half a push 3/8 of the wheel) and the wheel turns to where the stick is instead of jumping there, 150 ms
// from the middle to nearly full lock. Direct: the wheel is where the stick is.
static bool g_gentle = false;
static rt::Inputs controls(const Pad &pad) {
    static int gear = 1; static u32 before = 0;
    const u32 held = pad.held, down = held & ~before; before = held;
    float s = float(pad.x) / 150.0f; constexpr float dead = 0.1f;
    s = std::fabs(s) < dead ? 0.0f : std::clamp((s - std::copysign(dead, s)) / (1.0f - dead), -1.0f, 1.0f);
    if (held & (KEY_DLEFT | KEY_DRIGHT)) s = float(!!(held & KEY_DRIGHT)) - float(!!(held & KEY_DLEFT));
    static float wheel = 0; static const float rate = vita::steer_rate_for_ms(150); // (called once a field)
    s = wheel = g_gentle ? vita::steer_step(wheel, s * (1.0f + std::fabs(s)) / 2.0f, rate) : s;
    rt::Inputs in;
    in.steer = uint8_t(std::lround(128.0f + 96.0f * s));
    const auto pedal = [](int push) { return uint8_t(0x20 + std::clamp((push - 20) * 0xc0 / 100, 0, 0xc0)); }; // (full before the stick's end)
    in.accel = held & (KEY_R | KEY_A) ? 0xe0 : pedal(pad.pedal);
    in.brake = held & KEY_L ? 0xe0 : pedal(-pad.pedal);
    in.handbrake = held & KEY_B ? 0xff : 0;
    gear = std::clamp(gear + !!(down & (KEY_DUP | KEY_ZR)) - !!(down & (KEY_DDOWN | KEY_ZL)), 1, 4);
    constexpr uint8_t codes[] = {0, 2, 1, 6, 5};
    in.in1 = uint8_t((in.in1 & ~0x70) | codes[gear] << 4);
    if (held & KEY_SELECT) in.in0 &= uint8_t(~0x01);
    if (held & KEY_START) in.in0 &= uint8_t(~0x10);
    if (held & KEY_X) in.in0 &= uint8_t(~0x20);
    return in;
}

// The stereo's strength (pixels each side at the horizon, slider full up) and the distance that sits on the screen;
// a picture for every field, or smoothed ones for every second (Y); widescreen (a tap). Kept in settings.txt.
struct Look {
    float pixels = 8, plane = 4, bias = -0.5f; bool smooth = false, wide = true, gentle = true; // smooth: half the pictures, smoothed
    u32 options = n3ds::Renderer::Depth16 | n3ds::Renderer::FrontFirst; // (the same picture, less for the GPU to do)
    bool load() { FILE *f = std::fopen(DIR "settings.txt", "r"); if (!f) return false; int c, d, e, g; const int n = std::fscanf(f, "%d %d %d %d", &c, &d, &e, &g); if (n >= 2) wide = d; if (n >= 3) smooth = e; if (n >= 4) gentle = g; std::fclose(f); return true; } // (the first: the smoothing of older builds)
    void save() const { if (FILE *f = std::fopen(DIR "settings.txt", "w")) { std::fprintf(f, "1 %d %d %d\n", wide, smooth, gentle); std::fclose(f); } }
    void adjust(u32 down) { if (down & KEY_Y) smooth = !smooth; if (down & KEY_TOUCH) wide = !wide; }
};

// The cabinet's own settings, as its test menu (GAME ASSIGNMENTS) keeps them in the 93C46: byte 9 the country, byte 12
// the difficulty, bytes 0-1 the CRC-16 of bytes 2-35. Easy gives more time at the checkpoints.
struct Cabinet {
    static constexpr const char *kCountry[] = {"Japan", "USA", "Export"}, *kDifficulty[] = {"Normal", "Easy", "Hard", "Hardest"};
    std::array<uint8_t, 128> rom;
    static uint16_t crc(const uint8_t *p, int n) { uint32_t c = 0xffff; while (n--) { c ^= uint32_t(*p++) << 8; for (int i = 0; i < 8; ++i) c = (c & 0x8000 ? c << 1 ^ 0x1021 : c << 1) & 0xffff; } return uint16_t(~c); }
    bool good() const { return crc(&rom[2], 34) == (rom[0] | rom[1] << 8) && rom[9] < 3 && rom[12] < 4; }
    void seal() { const uint16_t c = crc(&rom[2], 34); rom[0] = uint8_t(c); rom[1] = uint8_t(c >> 8); }
    Cabinet() { // what the game writes on its first start
        static const uint8_t first[36] = {0xda, 0xea, 0x24, 0, 1, 0, 0, 0, 1, 0, 1, 0, 0, 0, 1, 4, 0, 0, 0x80, 0x3f, 0xf2, 0xff, 0xff, 0xff, 1, 0, 2, 0, 0, 0, 0x0b, 0, 1, 0, 1, 0};
        rom.fill(0xff); std::copy(first, first + 36, rom.begin());
        const auto made = rom; load_nv("eeprom.bin", rom); if (!good()) rom = made;
    }
};
// The menu before the game: country, difficulty and steering. first: never shown before, so USA and Easy are picked.
// keys: pressed instead of the buttons, for tests (u d l r a s).
static bool menu(bool first, bool &gentle, int country = -1, int difficulty = -1, const char *keys = nullptr) {
    Cabinet c; const bool ask = country < 0;
    int pick[3] = {first ? 1 : c.rom[9], first ? 1 : c.rom[12], !gentle}, row = 3; const int count[3] = {3, 4, 2}, rows = kDebug ? 5 : 4; bool bench = false;
    if (!ask) pick[0] = country, pick[1] = difficulty;
    for (bool draw = true; aptMainLoop();) {
        if (draw) {
            consoleClear();
            std::printf("\n  SEGA RALLY CHAMPIONSHIP (arcade)\n\n\n");
            std::printf(" %c Region       < %s >\n\n", row == 0 ? '>' : ' ', Cabinet::kCountry[pick[0]]);
            std::printf(" %c Difficulty   < %s >\n\n", row == 1 ? '>' : ' ', Cabinet::kDifficulty[pick[1]]);
            std::printf(" %c Steering     < %s >\n\n", row == 2 ? '>' : ' ', pick[2] ? "Direct" : "Gentle");
            std::printf(" %c Start the game\n\n", row == 3 ? '>' : ' ');
            std::printf(kDebug ? " %c Graphics test (3 minutes)\n\n\n" : "\n", row == 4 ? '>' : ' ');
            std::printf("   Up/Down     choose a line\n   Left/Right  change it\n   A           next, start\n   START       start now\n\n\n");
            std::printf("   Japan has Japanese text;\n   USA and Export have English.\n   Easy gives more time at checkpoints.\n   Gentle turns the wheel smoothly.\n");
            gfxFlushBuffers(); draw = false;
        }
        gspWaitForVBlank(); if (!ask) break;
        hidScanInput(); u32 down = hidKeysDown();
        if (keys && *keys) { const char k = *keys++; down = k == 'u' ? KEY_DUP : k == 'd' ? KEY_DDOWN : k == 'l' ? KEY_DLEFT : k == 'r' ? KEY_DRIGHT : k == 'a' ? KEY_A : KEY_START; }
        if (down & KEY_START || (down & KEY_A && row >= 3)) { bench = row == 4; break; }
        if (down & KEY_UP) row = (row + rows - 1) % rows, draw = true;
        if (down & (KEY_DOWN | KEY_A)) row = (row + 1) % rows, draw = true;
        if (row < 3 && down & (KEY_LEFT | KEY_RIGHT)) pick[row] = (pick[row] + (down & KEY_RIGHT ? 1 : count[row] - 1)) % count[row], draw = true;
    }
    gentle = !pick[2]; c.rom[9] = uint8_t(pick[0]); c.rom[12] = uint8_t(pick[1]); c.seal(); save_nv("eeprom.bin", c.rom);
    return bench;
}
struct Press { u64 frame, hold; u32 key; int x, pedal; };
struct Test { bool on = false, pace = false, save = false; std::vector<Press> presses; // presses: played instead of inputs.txt
    float slider = 0; int rate = 0; bool bench = false, names = false; Look look; /* names: the log files of a run without test.txt */ int country = -1, difficulty = -1; std::string keys; u64 flip = 0; u64 frames = 0; std::set<u64> shots; tools::Script script;
    Pad pad(u64 at) const { Pad p; for (const Press &e : presses) if (at >= e.frame && at < e.frame + e.hold) { p.held |= e.key; p.x += e.x, p.pedal += e.pedal; } return p; }
};
static Test load_test() {
    Test t; t.look.gentle = false; FILE *f = std::fopen(DIR "test.txt", "r"); if (!f) return t;
    t.on = true; char w[32]; unsigned long n;
    while (std::fscanf(f, "%31s", w) == 1) {
        if (!std::strcmp(w, "pace")) t.pace = true;
        else if (!std::strcmp(w, "save")) t.save = true; // load and save the settings and scores, as in play
        else if (!std::strcmp(w, "stereo")) { int c, d; if (std::fscanf(f, "%f %f %f %d %d", &t.slider, &t.look.pixels, &t.look.plane, &c, &d) != 5) break; t.look.smooth = c; t.look.wide = d; } // slider 0-1, pixels, plane, smooth, wide
        else if (!std::strcmp(w, "rate")) { if (std::fscanf(f, "%d", &t.rate) != 1) break; } // 1: a picture every field, 2: every second one (else 2 with smoothing)
        else if (!std::strcmp(w, "bench")) t.bench = true; // the graphics test
        else if (!std::strcmp(w, "names")) t.names = true;
        else if (!std::strcmp(w, "gentle")) t.look.gentle = true;
        else if (!std::strcmp(w, "options")) { if (std::fscanf(f, "%lu", &n) != 1) break; t.look.options = u32(n); } // Renderer::Option
        else if (!std::strcmp(w, "menu")) { if (std::fscanf(f, "%d %d", &t.country, &t.difficulty) != 2) break; } // country 0-2, difficulty 0-3 (with save)
        else if (!std::strcmp(w, "keys")) { char k[32]; if (std::fscanf(f, "%31s", k) != 1) break; t.keys = k; } // the menu's
        else if (!std::strcmp(w, "bias")) { if (std::fscanf(f, "%f", &t.look.bias) != 1) break; } // the textures' mip level
        else if (!std::strcmp(w, "press")) { // press <board frame> <frames held> <KEY | x<Circle Pad x> | p<C-stick y>>
            unsigned long at, hold; char k[16]; if (std::fscanf(f, "%lu %lu %15s", &at, &hold, k) != 3) break;
            static const struct { const char *name; u32 key; } keys[] = {{"A", KEY_A}, {"B", KEY_B}, {"X", KEY_X}, {"L", KEY_L}, {"R", KEY_R}, {"ZL", KEY_ZL}, {"ZR", KEY_ZR},
                {"UP", KEY_DUP}, {"DOWN", KEY_DDOWN}, {"LEFT", KEY_DLEFT}, {"RIGHT", KEY_DRIGHT}, {"START", KEY_START}, {"SELECT", KEY_SELECT}};
            Press p{at, hold, 0, k[0] == 'x' ? std::atoi(k + 1) : 0, k[0] == 'p' ? std::atoi(k + 1) : 0}; for (auto &e : keys) if (!std::strcmp(k, e.name)) p.key = e.key;
            t.presses.push_back(p);
        } else if (std::fscanf(f, "%lu", &n) == 1) { if (!std::strcmp(w, "frames")) t.frames = n; else if (!std::strcmp(w, "flip")) t.flip = n; // the slider and smoothing switched every n frames
             else if (!std::strcmp(w, "shot")) t.shots.insert(n); }
    }
    std::fclose(f); t.script.load(std::string(DIR) + rt::game().set + "/inputs.txt"); return t;
}
static void shot_bottom(u64 frame);
static void shot(u64 frame) {
    gspWaitForVBlank(); gspWaitForVBlank(); gspWaitForVBlank(); // the GPU's picture is in the framebuffer
    u16 w, h; FILE *f; std::vector<u8> o(800 * 240 * 3); const int wide = gfxIsWide() ? 800 : 400;
    for (int eye = 0; eye < (gfxIs3D() ? 2 : 1); ++eye) {
        const u8 *fb = gfxGetFramebuffer(GFX_TOP, eye ? GFX_RIGHT : GFX_LEFT, &w, &h); GSPGPU_InvalidateDataCache(fb, 240 * wide * 3);
        if (!(f = std::fopen((std::string(DIR "shot") + std::to_string(frame) + (eye ? "r.ppm" : ".ppm")).c_str(), "wb"))) { say("no picture %llu: %s\n", (unsigned long long)frame, std::strerror(errno)); return; }
        for (int y = 0; y < 240; ++y) for (int x = 0; x < wide; ++x) { const u8 *p = fb + (x * 240 + 239 - y) * 3; u8 *q = &o[size_t(y * wide + x) * 3]; q[0] = p[2]; q[1] = p[1]; q[2] = p[0]; }
        std::fprintf(f, "P6\n%d 240\n255\n", wide); std::fwrite(o.data(), 1, size_t(wide) * 240 * 3, f); std::fclose(f);
    }
    shot_bottom(frame);
}
static void shot_bottom(u64 frame) {
    u16 w, h; FILE *f; std::vector<u8> o(320 * 240 * 3);
    const u16 *bt = reinterpret_cast<const u16 *>(gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &w, &h)); // (the console: RGB565)
    if (!(f = std::fopen((std::string(DIR "bottom") + std::to_string(frame) + ".ppm").c_str(), "wb"))) return;
    for (int y = 0; y < 240; ++y) for (int x = 0; x < 320; ++x) { const u16 c = bt[x * 240 + 239 - y]; u8 *q = &o[size_t(y * 320 + x) * 3]; q[0] = u8(c >> 11 << 3); q[1] = u8((c >> 5 & 63) << 2); q[2] = u8((c & 31) << 3); }
    std::fprintf(f, "P6\n320 240\n255\n"); std::fwrite(o.data(), 1, 320 * 240 * 3, f); std::fclose(f);
}

static void shot(u64 frame);
// The graphics test. Still: scenes of the scripted race drawn over and over in each way, with the GPU's time and how many
// bytes of the picture differ from the first way's. Moving: the race goes on, and each picture is drawn in the next way.
struct Way { const char *name; bool smooth; u32 options; };
using R = n3ds::Renderer;
static constexpr u32 kUsual = R::Depth16 | R::FrontFirst;
static constexpr Way kStill[] = {{"usual", false, kUsual}, {"slow textures", false, kUsual | R::SlowTextures}, {"even mips", false, kUsual | R::EvenMips}, {"tiny textures", false, kUsual | R::TinyTextures},
    {"smooth", true, kUsual}, {"smooth even mips", true, kUsual | R::EvenMips}, {"smooth tiny", true, kUsual | R::TinyTextures}};
static constexpr Way kMoving[] = {{"usual", false, kUsual}, {"slow textures", false, kUsual | R::SlowTextures}, {"even mips", false, kUsual | R::EvenMips}, {"slow even mips", false, kUsual | R::SlowTextures | R::EvenMips}, {"tiny textures", false, kUsual | R::TinyTextures}};
static constexpr u64 kStillFrames[] = {1100, 1450, 2210, 2610, 4210, 4810}; // (the title, a menu, the race)
static struct { double sum = 0, top = 0; unsigned n = 0; } g_moving[std::size(kMoving)];
static void bench_scene(n3ds::Renderer &renderer, rt::Video &video, rt::Geo &geo, const Look &look, u64 frame) {
    constexpr size_t kEye = 240 * 400 * 3; static std::vector<u8> first(kEye * 2);
    gfxSetDoubleBuffering(GFX_TOP, false); geo.show();
    for (const Way &w : kStill) {
        double sum = 0, top = 0; constexpr int kTimes = 10;
        for (int i = 0; i < (&w == kStill || w.smooth ? 30 : 2); ++i) renderer.draw(video, geo, {8, look.plane, w.smooth, true, false, look.bias, w.options}); // (its textures get their places)
        for (int i = 0; i < kTimes + 2; ++i) {
            renderer.draw(video, geo, {8, look.plane, w.smooth, true, false, look.bias, w.options});
            const double t = double(C3D_GetDrawingTime()); if (i >= 2) sum += t, top = std::max(top, t); // (the picture before)
        }
        for (int i = 0; i < 4; ++i) gspWaitForVBlank();
        unsigned differ = 0, most = 0;
        for (int eye = 0; eye < 2; ++eye) {
            u16 a, b; const u8 *fb = gfxGetFramebuffer(GFX_TOP, eye ? GFX_RIGHT : GFX_LEFT, &a, &b); u8 *o = first.data() + (eye ? kEye : 0);
            GSPGPU_InvalidateDataCache(fb, kEye);
            if (&w == kStill) std::memcpy(o, fb, kEye);
            else for (size_t i = 0; i < kEye; ++i) if (const unsigned d = unsigned(std::abs(int(fb[i]) - int(o[i])))) ++differ, most = std::max(most, d);
        }
        say("STILL %llu %-22s %6.2f max %6.2f  differ %u most %u\n", (unsigned long long)frame, w.name, sum / kTimes, top, differ, most);
        if (&w == kStill || (&w == kStill + 1 && differ)) shot(frame * 10 + u64(&w - kStill));
    }
    gfxSetDoubleBuffering(GFX_TOP, true);
}

static void bench_run(Test &t) { // two coins, START through the menus, the accelerator held
    t.frames = 4900; t.slider = 1;
    t.presses = {{1300, 10, KEY_SELECT, 0, 0}, {1340, 10, KEY_SELECT, 0, 0}, {1450, 10, KEY_START, 0, 0}, {1700, 10, KEY_START, 0, 0}, {1900, 10, KEY_START, 0, 0},
                 {2100, 10, KEY_START, 0, 0}, {2300, 10, KEY_START, 0, 0}, {1450, 4550, KEY_R, 0, 0}};
}
static void play() {
    Test test = load_test();
    if (test.bench) bench_run(test);
    if (test.on && !test.names) open_log("log", false);
    if (FILE *f = std::fopen(rom_zip().c_str(), "rb")) std::fclose(f); else load_images(); // (it says what is missing, before the menu)
    Look look = test.look; const bool known = test.on || look.load();
    if (!test.on && menu(!known, look.gentle)) { test.on = test.bench = true; bench_run(test); }
    else if (!test.keys.empty()) { { const bool first = !look.load(); menu(first, look.gentle, -1, -1, test.keys.c_str()); } shot_bottom(0); }
    else if (test.country >= 0) { menu(false, look.gentle, std::min(test.country, 2), std::min(std::max(test.difficulty, 0), 3)); shot_bottom(0); }
    if (!test.on) look.save(); // (the steering chosen, also if the game is left with HOME)
    g_gentle = look.gentle;
    if (!g_log) open_log(test.bench ? "graphics-test" : "play-log", true);
    consoleClear(); say("\n  Loading the game from your ROM set...\n\n");
    rt::M2Board::Images img = load_images();
    g_linear = Layers; rt::GameLoop game(std::move(img), true); g_linear = None;
    rt::M2Board &board = game.board(); rt::Video &video = board.video();
    video.set_external_3d(true); video.set_scroll_layer(false);
    if (!test.on || test.save) { load_nv("eeprom.bin", board.io().eeprom); load_nv("backup_ram.bin", board.backup_ram()); }
    auto memory = [](const char *when) { struct mallinfo m = mallinfo(); note("%s: heap %u KB used (%u KB taken), linear %u KB free, video %u KB free\n", when, unsigned(m.uordblks) / 1024, unsigned(m.arena) / 1024, unsigned(linearSpaceFree() / 1024), unsigned(vramSpaceFree() / 1024)); };
    memory("game ready");
    if (!test.shots.empty()) gfxSetDoubleBuffering(GFX_TOP, false); // (shot reads the picture just drawn)
    n3ds::Renderer renderer; Sound sound; sound.open();
    rt::Geo &geo = *rt::Geo::current();
    const bool linear = reinterpret_cast<uintptr_t>(video.background16().data()) >= OS_MAP_AREA_END && reinterpret_cast<uintptr_t>(video.foreground16().data()) >= OS_MAP_AREA_END;
    if (!linear) throw std::runtime_error("the tile layers are not in linear memory");
    memory("all ready");
    consoleClear();
    if (kDebug) std::printf("SEGA RALLY CHAMPIONSHIP (arcade)\n\nCircle Pad  steer\nR or A  accelerate     L  brake\nUp/Down or ZR/ZL  shift   B  handbrake\nX  view\nSELECT  coin (2 a game)   START  start\nC-stick up/down  gas, brake by degrees\n3D slider  depth   tap here  widescreen\nY  57 pictures/s, or 29 smoothed\nL+R+START+SELECT  save and quit\n");
    int margin = 0;
    std::string history; // play: the figures every ten seconds, written on leaving (no SD card writes in a race)

    const u64 period = u64(double(SYSCLOCK_ARM11) / rt::GameLoop::kFrameHz + 0.5);
    u64 next = svcGetSystemTick(), mark = next, t_game = 0, t_draw = 0, t_gpu = 0, worst = 0, worst_field = 0, worst_gpu = 0; unsigned fields = 0, pictures = 0, late = 0, skipped = 0, over = 0; u64 count = 0; bool behind = false, just_skipped = false;
    int rate = 1; bool composed = false; // composed: the last vblank left a picture to draw
    size_t bench_at = 0; int moving = -1; float pixels = 0; u64 drawing = 0, build_ticks = 0, geo_wait = 0, gpu_wait = 0; unsigned built = 0; std::string slow;
    board.before_vblank = [&] { // the picture whose layers were composed and polygons parsed at the last vblank
        if (!std::exchange(composed, rate == 1 || !(board.frame() & 1))) return; // (as this vblank will do)
        if (std::exchange(behind, false)) { ++skipped; return; }
        if (test.bench && bench_at < std::size(kStillFrames) && board.frame() >= kStillFrames[bench_at]) { ++bench_at; bench_scene(renderer, video, geo, look, board.frame()); moving = -1; }
        u32 options = look.options; const int before = moving;
        if (test.bench && board.frame() >= 2000) options = kMoving[moving = int(board.frame() % std::size(kMoving))].options;
        const u64 from = svcGetSystemTick();
        geo.show(); renderer.draw(video, geo, {pixels, look.plane, look.smooth, look.wide, true, look.bias, options}); ++pictures;
        const u64 gpu = u64(double(C3D_GetDrawingTime()) * CPU_TICKS_PER_MSEC); t_gpu += gpu; worst_gpu = std::max(worst_gpu, gpu);
        if (before >= 0) { auto &m = g_moving[before]; const double t = double(C3D_GetDrawingTime()); m.sum += t; m.top = std::max(m.top, t); ++m.n; } // (the picture before)
        if (test.shots.count(count)) shot(count);
        drawing = svcGetSystemTick() - from; t_draw += drawing;
    };
    while (aptMainLoop()) {
        hidScanInput(); const u32 held = hidKeysHeld(), quit = KEY_L | KEY_R | KEY_START | KEY_SELECT;
        if ((held & quit) == quit || (test.on && count >= test.frames)) break;
        if (!test.on) look.adjust(hidKeysDown());
        if (test.flip) test.slider = float(count / test.flip & 1), look.smooth = count / test.flip & 2;
        rate = test.on && test.rate ? test.rate : look.smooth ? 2 : 1; game.set_frame_skip(rate - 1);
        const float slider = test.on ? test.slider : osGet3DSliderState(); pixels = slider < 0.04f ? 0.0f : look.pixels * slider;
        // The shifted eyes see past the picture's sides: the geometrizer keeps that much more there (board pixels).
        // (Near points move the other way, further: allow for a distance of 0.9.)
        const int sides = pixels > 0.0f ? std::min(int(std::ceil(pixels * std::max(1.0f, look.plane / 0.9f - 1.0f) * 496.0f / 320.0f)) + 1, 96) : 0;
        if (const int m = sides + (look.wide ? n3ds::Renderer::kWideMargin : 0); m != margin) geo.set_wide_margin(margin = m);
        const u64 begin = svcGetSystemTick(); drawing = 0;
        // More than half a field late: this field goes without its picture, so that the game (and its sound) keep their speed.
        behind = (!test.on || test.pace) && rate == 1 && !just_skipped && s64(begin - next) > s64(period / 2); just_skipped = behind;
        auto packet = game.run_frame_sound_packet(!test.on ? controls(read_pad()) : test.presses.empty() ? test.script.at(board.frame()) : controls(test.pad(count)));
        u64 t = svcGetSystemTick() - begin; worst_field = std::max(worst_field, t); over += t > period;
        if (t > period && slow.size() < 60000) { // which fields did not fit, and why
            char w[120]; std::snprintf(w, sizeof w, "SLOW %llu field %.1f draw %.1f built %u (%.1f) wait %.1f frame wait %.1f\n", (unsigned long long)count, ms(t), ms(drawing), renderer.stats.built - built, ms(renderer.stats.build_ticks - build_ticks), ms(geo.wait_ticks - geo_wait), ms(renderer.stats.wait_ticks - gpu_wait)); slow += w;
        }
        built = renderer.stats.built, build_ticks = renderer.stats.build_ticks, geo_wait = geo.wait_ticks, gpu_wait = renderer.stats.wait_ticks;
        t -= drawing; t_game += t; worst = std::max(worst, t);
        sound.run(std::move(packet)); ++count; ++fields;
        const bool paced = !test.on || test.pace;
        if (paced) {
            next += period; const s64 ahead = s64(next - svcGetSystemTick());
            if (ahead > 0) svcSleepThread(s64(double(ahead) * 1e9 / SYSCLOCK_ARM11));
            else if (ahead < -s64(period) * 3) next = svcGetSystemTick(), ++late; // too far behind: go on from here
        }
        if (count % (test.on ? 200 : 115) == 0) {
            sound.finish();
            const u64 now = svcGetSystemTick(); const double n = fields, span = ms(now - mark), p = std::max(pictures, 1u);
            const auto &s = renderer.stats;
            char line[640];
            std::snprintf(line, sizeof line, "speed %5.1f%%   pictures/s %4.1f  \ngame %5.2f max %5.2f draw %5.2f  \ngeometry %5.2f wait %5.2f  \nsound %5.2f wait %5.2f gpu %5.2f max %5.2f  \nfield max %5.2f over %u  \npolygons %4u batches %3u  \ntextures %3u %4u KB fast %4u evicted %u drop %u  \nlate %u skipped %u sound gaps %u extra %u ahead %u  \npeak %.3f  \nstereo %.1f of %.1f px, screen at %.1f (under text %.1f race %d)  \nsmoothing %s widescreen %s \n",
                n / span * 1000.0 / rt::GameLoop::kFrameHz * 100.0, pictures / span * 1000.0, ms(t_game) / n, ms(worst), ms(t_draw) / p,
                ms(geo.take_busy()) / n, ms(geo.wait_ticks) / n, ms(sound.take_busy()) / n, ms(sound.wait_ticks) / n, ms(t_gpu) / p, ms(worst_gpu), ms(worst_field), over, s.polys, s.batches, s.textures, s.texture_kb, s.fast_kb, s.evicted, s.dropped, late, skipped, sound.gaps, sound.extra, sound.dropped, double(sound.peak), double(pixels), double(look.pixels), double(renderer.stats.plane), double(renderer.stats.under_text), int(renderer.stats.race), look.smooth ? "on" : "off", look.wide ? "on" : "off");
            if (kDebug) std::printf("\x1b[13;1H%s", line);
            std::string flat; for (char *c = line; *c; ++c) if (*c == '\n') flat += "| "; else if (*c != ' ' || flat.empty() || flat.back() != ' ') flat += *c;
            if (test.bench) for (size_t i = 0; i < std::size(kMoving); ++i) {
                auto &m = g_moving[i]; if (m.n) say("MOVING %llu %-26s %6.2f max %6.2f of %u\n", (unsigned long long)count, kMoving[i].name, m.sum / m.n, m.top, m.n); m = {};
            }
            if (test.on) {
                uint32_t h = 2166136261u; for (uint32_t a = 0x500000; a < 0x520000; a += 4) h = (h ^ board.read_dword(a)) * 16777619u;
                if (g_log) { std::fprintf(g_log, "%5llu %08x loud %.2f built %u full %u/%u order %.2f %s\n", (unsigned long long)count, unsigned(h), sound.loud, s.built, unsigned(geo.full), unsigned(geo.parses), ms(geo.order_ticks) / n, flat.c_str()); std::fflush(g_log); }
            } else if (history.size() < 400000) history += std::to_string(count) + " " + flat + "\n";
            built = 0; geo_wait = 0; renderer.stats.built = 0; sound.loud = 0; geo.parses = geo.full = geo.count_reads = geo.count_wait = geo.order_ticks = 0;
            geo.wait_ticks = sound.wait_ticks = 0; sound.peak = 0;
            t_game = t_draw = t_gpu = worst = worst_field = worst_gpu = 0; over = 0; fields = pictures = 0; mark = svcGetSystemTick();
        }
    }
    sound.close();
    if (g_log) std::fputs(history.c_str(), g_log), std::fputs(slow.c_str(), g_log);
    if (!test.on || test.save) { save_nv("eeprom.bin", board.io().eeprom); save_nv("backup_ram.bin", board.backup_ram()); look.save(); }
    C3D_FrameBegin(0); C3D_FrameEnd(0);
    note(test.on ? "DONE\n" : "saved\n");
    if (test.bench) { std::printf("\nThe results are in graphics-test.txt.\nSTART: leave\n"); for (int i = 0; aptMainLoop() && i < 60 * 60; ++i) { hidScanInput(); if (hidKeysDown() & KEY_START) break; gspWaitForVBlank(); } }
}

int main() {
    gfxInitDefault(); consoleInit(GFX_BOTTOM, nullptr); irrstInit(); osSetSpeedupEnable(true);
    bool n3 = false; APT_CheckNew3DS(&n3); note("Sega Rally Championship (arcade)\nnew3ds %d\n", n3);
    bool failed = false;
    ::mkdir("sdmc:/3ds", 0777); ::mkdir("sdmc:/3ds/srally", 0777);
    try { play(); }
    catch (const n3ds::RomSetError &e) { if (!g_log) open_log("play-log", true); consoleClear(); say("\n%s\n\n\nSTART: leave\n", e.what()); gfxFlushBuffers(); failed = true; }
    catch (const std::bad_alloc &) { if (!g_log) open_log("play-log", true); say("\nNot enough memory. This needs a New 3DS.\n\nSTART: leave\n"); failed = true; }
    catch (const std::exception &e) { if (!g_log) open_log("play-log", true); say("STOPPED: %s\n", e.what()); failed = true; }
    if (failed) while (aptMainLoop()) { hidScanInput(); if (hidKeysDown() & KEY_START) break; gspWaitForVBlank(); }
    if (g_log) std::fclose(g_log);
    C3D_Fini(); irrstExit(); gfxExit();
    return 0;
}
