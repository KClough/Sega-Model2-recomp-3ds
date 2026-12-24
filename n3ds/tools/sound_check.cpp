// The sound board alone, on the Mac: its samples must stay the same when its code changes.
//   record <data dir> <frames> <trace>   the game runs (SCRIPT: its inputs); the bytes it sends the sound board, by frame
//   play <data dir> <trace> [s16 file]   the sound board plays them: a hash every 1,000 frames, time, what the slots use
#include "runtime/board/game_loop.h"
#include "runtime/sound/scsp_board.h"
#include "games/game.h"
#include "tools/common/input_script.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
static std::vector<uint8_t> load(const std::string &p) {
    FILE *f = std::fopen(p.c_str(), "rb"); if (!f) throw std::runtime_error("cannot open " + p);
    std::fseek(f, 0, SEEK_END); std::vector<uint8_t> v(size_t(std::ftell(f))); std::fseek(f, 0, SEEK_SET);
    if (std::fread(v.data(), 1, v.size(), f) != v.size()) throw std::runtime_error("short read"); std::fclose(f); return v;
}
int main(int argc, char **argv) {
    if (argc < 4) return 1;
    const std::string mode = argv[1], d = std::string(argv[2]) + rt::game().set + "/";
    if (mode == "record") {
        const uint64_t frames = std::strtoull(argv[3], nullptr, 10); FILE *o = std::fopen(argv[4], "wb");
        rt::M2Board::Images img;
        img.program = load(d + "program.bin"); img.main_data = load(d + "main_data.bin"); img.copro_tables = load(d + "copro_tables.bin");
        img.copro_data = load(d + "copro_data.bin"); img.polygons = load(d + "polygons.bin"); img.textures = load(d + "textures.bin");
        img.sound_program = load(d + "sound_program.bin"); img.samples = load(d + "samples.bin");
        rt::GameLoop game(std::move(img), true); tools::Script script; script.load(std::getenv("SCRIPT") ? std::getenv("SCRIPT") : d + "inputs.txt");
        game.board().video().set_external_3d(true); game.set_frame_skip(1); game.board().video().set_scroll_layer(false);
        uint64_t total = 0;
        for (uint64_t f = 0; f < frames; ++f) {
            rt::GameLoop::SoundPacket p = game.run_frame_sound_packet(script.at(game.board().frame()));
            const std::vector<uint8_t> &b = p.bytes(); const uint32_t n = uint32_t(b.size()); total += n;
            std::fwrite(&n, 4, 1, o); std::fwrite(b.data(), 1, n, o); p.execute(); game.sound()->take_fm(); game.sound()->take_pcm();
        }
        std::fclose(o); std::printf("%llu frames, %llu bytes\n", (unsigned long long)frames, (unsigned long long)total); return 0;
    }
    const std::vector<uint8_t> program = load(d + "sound_program.bin"), samples = load(d + "samples.bin"), trace = load(argv[3]);
    snd::ScspBoard board(program, samples, rt::game().scsp_voices, rt::game().music_channels);
    FILE *o = argc > 4 ? std::fopen(argv[4], "wb") : nullptr; uint64_t h = 1469598103934665603ull, frames = 0, replies = 0; double spent = 0, loud = 0;
    for (size_t at = 0; at + 4 <= trace.size();) {
        uint32_t n; std::memcpy(&n, &trace[at], 4); at += 4;
        const auto t = std::chrono::steady_clock::now();
        board.send(&trace[at], n); at += n; board.advance(1.0 / rt::GameLoop::kFrameHz);
        spent += std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
        for (uint8_t b : board.take_replies()) h = (h ^ b) * 1099511628211ull, ++replies;
        board.take_fm(); const std::vector<float> pcm = board.take_pcm(); std::vector<int16_t> s(pcm.size());
        for (size_t i = 0; i < pcm.size(); ++i) { uint32_t v; std::memcpy(&v, &pcm[i], 4); h = (h ^ v) * 1099511628211ull; loud += std::fabs(pcm[i]); s[i] = int16_t(std::lround(std::min(1.f, std::max(-1.f, pcm[i] * rt::game().output_gain)) * 32767)); }
        if (o) std::fwrite(s.data(), 2, s.size(), o);
        if (++frames % 1000 == 0) std::printf("%6llu %016llx loud %.1f replies %llu\n", (unsigned long long)frames, (unsigned long long)h, loud, (unsigned long long)replies), loud = 0;
    }
    if (o) std::fclose(o);
    std::printf("%.4f ms a frame\n", spent * 1000 / double(frames));
}
