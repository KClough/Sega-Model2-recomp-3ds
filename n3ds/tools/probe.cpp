// Mac probe with the 3DS build's runtime flags: what a race asks of the renderer.
//   srally <data dir> <frames> [shots dir: CPU reference pictures as ppm, every <step> frames] [step]
#include "runtime/board/game_loop.h"
#include "games/game.h"
#include "tools/common/input_script.h"
#include <cstdio>
#include <map>
#include <set>
#include <cmath>
static std::vector<uint8_t> load(const std::string &p) {
    FILE *f = std::fopen(p.c_str(), "rb"); if (!f) throw std::runtime_error("cannot open " + p);
    std::fseek(f, 0, SEEK_END); std::vector<uint8_t> v(size_t(std::ftell(f))); std::fseek(f, 0, SEEK_SET);
    if (std::fread(v.data(), 1, v.size(), f) != v.size()) throw std::runtime_error("short read"); std::fclose(f); return v;
}
int main(int argc, char **argv) {
    const std::string d = std::string(argv[1]) + rt::game().set + "/"; const uint64_t frames = std::strtoull(argv[2], nullptr, 10);
    const char *shots = argc > 3 ? argv[3] : nullptr; const uint64_t step = argc > 4 ? std::strtoull(argv[4], nullptr, 10) : 500;
    rt::M2Board::Images img;
    img.program = load(d + "program.bin"); img.main_data = load(d + "main_data.bin"); img.copro_tables = load(d + "copro_tables.bin");
    img.copro_data = load(d + "copro_data.bin"); img.polygons = load(d + "polygons.bin"); img.textures = load(d + "textures.bin");
    img.sound_program = load(d + "sound_program.bin"); img.samples = load(d + "samples.bin");
    rt::GameLoop game(std::move(img), true); tools::Script script; script.load(std::getenv("SCRIPT") ? std::getenv("SCRIPT") : d + "inputs.txt");
    auto nv = [&](const char *dir, bool save) { // NVIN, NVOUT: folders with the saved settings, as the 3DS keeps them
        auto one = [&](const char *name, auto &to) { FILE *f = std::fopen((std::string(dir) + "/" + name).c_str(), save ? "wb" : "rb"); if (!f) return; if (save) std::fwrite(to.data(), 1, to.size(), f); else if (std::fread(to.data(), 1, to.size(), f) != to.size()) std::printf("short %s\n", name); std::fclose(f); };
        one("eeprom.bin", game.board().io().eeprom); one("backup_ram.bin", game.board().backup_ram());
    };
    if (const char *e = std::getenv("NVIN")) nv(e, false);
    if (!shots) { game.board().video().set_external_3d(true); game.set_frame_skip(1); if (std::getenv("WIDE")) game.board().set_wide_margin(62); game.board().video().set_scroll_layer(false); }
    std::map<uint64_t, uint32_t> all; std::set<uint32_t> bases; uint64_t bytes = 0, gen = 0, back = 0, front = 0; double loud = 0; unsigned colour_moves = 0, draws = 0;
    for (uint64_t f = 1; f <= frames; ++f) {
        game.run_frame(script.at(game.board().frame())); if (game.sound()) { game.sound()->take_fm(); for (float x : game.sound()->take_pcm()) loud += std::fabs(x); }
        if (!shots && f % 200 == 0) { std::printf("S %llu loud %.2f\n", (unsigned long long)f, loud); loud = 0; }
        rt::Video &v = game.board().video();
        if (shots) {
            if (f % step != 1) continue; // (a picture the 3DS shows after frame f + 1)
            FILE *o = std::fopen((std::string(shots) + "/ref" + std::to_string(f) + ".ppm").c_str(), "wb"); std::fprintf(o, "P6\n496 384\n255\n");
            for (uint32_t c : v.screen()) { const uint8_t p[3] = {uint8_t(c >> 16), uint8_t(c >> 8), uint8_t(c)}; std::fwrite(p, 1, 3, o); } std::fclose(o); continue;
        }
        if ((f - 1) & 1) continue; // (board frame f-1: the even ones are drawn)
        ++draws; std::set<uint64_t> mats; std::set<uint32_t> clips; unsigned n = 0, checker = 0, textured = 0, verts = 0, bins = 0, trans = 0; std::set<int> wins;
        for (const rt::GeoPoly &p : v.gpu_polys()) {
            ++n; verts += (p.num_vertices - 2) * 3; checker += p.texheader[0] >> 15; wins.insert(p.window);
            clips.insert(uint32_t(p.viewport[0]) ^ uint32_t(p.viewport[1]) << 8 ^ uint32_t(p.viewport[2]) << 16 ^ uint32_t(p.viewport[3]) << 20);
            if (!((p.texheader[0] >> 14) & 1)) continue;
            ++textured; trans += (p.texheader[0] >> 13) & 1;
            const uint64_t k = uint64_t(p.texheader[0] & 0x23ff) | uint64_t(p.texheader[1] & 0xff) << 16 | uint64_t(p.texheader[2] & 0x1fff) << 32;
            mats.insert(k); bases.insert(p.texheader[1] & 0xff);
            if (!all.count(k)) { const uint32_t w = 32u << (p.texheader[0] & 7), h = 32u << ((p.texheader[0] >> 3) & 7); all[k] = w * h; bytes += uint64_t(w) * h; if (f > 2000 && w * h >= 256 * 256) ++bins; }
        }
        if (v.colour_generation() != gen) ++colour_moves, gen = v.colour_generation();
        if (f % 200 == 1) {
            uint32_t h = 2166136261u; for (uint32_t a = 0x500000; a < 0x520000; a += 4) h = (h ^ game.board().read_dword(a)) * 16777619u;
            std::printf("%5llu polys %4u tex %4u trans %3u checker %3u verts %5u mats %3zu clips %zu wins %zu | total mats %zu texels %llu KB bases %zu | colour moves %u/%u back %llu front %llu full %llu/%llu lines %llu/%llu\n",
                (unsigned long long)f, n, textured, trans, checker, verts, mats.size(), clips.size(), wins.size(), all.size(), (unsigned long long)bytes / 1024, bases.size(), colour_moves, draws,
                (unsigned long long)(v.background16_generation() - back), (unsigned long long)(v.foreground16_generation() - front), (unsigned long long)v.full_composes(0), (unsigned long long)v.full_composes(1), (unsigned long long)v.composed_lines(0), (unsigned long long)v.composed_lines(1));
            back = v.background16_generation(); front = v.foreground16_generation(); colour_moves = draws = 0;
        }
        if (f > 1400 && (f - 1) % 200 == 0) { // each window's polygons: view distance, place (for the stereo)
            struct W { unsigned n = 0; float lo = 1e9f, hi = 0; std::set<int> vp; float x0 = 1e9f, x1 = -1e9f; std::vector<float> ws; }; std::map<int, W> ws;
            for (const rt::GeoPoly &p : v.gpu_polys()) { W &w = ws[p.window]; ++w.n; w.vp.insert(p.viewport[0] * 10000 + p.viewport[2]);
                for (int k = 0; k < p.num_vertices; ++k) { const float z = p.v[k].p[0]; w.lo = std::min(w.lo, z); w.hi = std::max(w.hi, z); w.ws.push_back(z); const float x = v.crtc_x() + p.center[0] + p.v[k].x / z; w.x0 = std::min(w.x0, x); w.x1 = std::max(w.x1, x); } }
            for (auto &e : ws) { W &w = e.second; std::sort(w.ws.begin(), w.ws.end()); std::printf("W %llu window %d n %u w %.3f..%.1f  1%% %.3f 10%% %.3f 50%% %.2f  x %.0f..%.0f vp", (unsigned long long)f, e.first, w.n, w.lo, w.hi, w.ws[w.ws.size() / 100], w.ws[w.ws.size() / 10], w.ws[w.ws.size() / 2], w.x0, w.x1); for (int q : w.vp) std::printf(" %d-%d", q / 10000, q % 10000); std::printf("\n"); }
        }
        if (f == 1801 || f == 2101 || f == 2601 || f == 3001) { // rows and columns used near the movable blocks' edges; the back layer's sides
            const auto &t = v.foreground16(); const auto &b = v.background16();
            for (int y = 14; y < 34; ++y) { int l = 0, r = 0; for (int x = 0; x < 126; ++x) l += t[size_t(y * 512 + x)] != 0; for (int x = 352; x < 496; ++x) r += t[size_t(y * 512 + x)] != 0; std::printf("R %llu y %d left %d right %d\n", (unsigned long long)f, y, l, r); }
            for (int x = 118; x < 134; ++x) { int n = 0; for (int y = 26; y < 130; ++y) n += t[size_t(y * 512 + x)] != 0; std::printf("C %llu x %d %d\n", (unsigned long long)f, x, n); }
            for (int y = 0; y < 384; y += 48) std::printf("B %llu y %d left %04x right %04x\n", (unsigned long long)f, y, b[size_t(y * 512)], b[size_t(y * 512 + 495)]);
        }
        if (f > 1200 && f % 100 == 1) { // microtexture: polygons that show it, how many with palette colours; textures over 256
            unsigned all = 0, near = 0, big = 0; std::map<int, int> lods; std::set<uint64_t> tiles;
            for (const rt::GeoPoly &p : v.gpu_polys()) { if (!((p.texheader[0] >> 14) & 1)) continue; const int w = 32 << (p.texheader[0] & 7), h = 32 << ((p.texheader[0] >> 3) & 7); big += w > 256 || h > 256;
                if (!((p.texheader[0] >> 12) & 1)) continue; ++all; float lo = 1e9f; for (int k = 0; k < p.num_vertices; ++k) lo = std::min(lo, p.v[k].p[0]);
                if (128 * std::log2(lo) < p.texlod) { ++near; ++lods[(p.texheader[0] >> 10) & 3]; tiles.insert(uint64_t(p.texheader[2] >> 12 & 15) << 8 | (p.texheader[1] & 0xff)); } }
            std::printf("U %llu micro %u near %u tiles %zu over-256 %u minlod", (unsigned long long)f, all, near, tiles.size(), big); for (auto &l : lods) std::printf(" %d:%d", l.first, l.second); std::printf("\n");
        }
        if (f == 2201) { // how the textured materials' 16 texels come out (board RGB before the output curve)
            const rt::VideoMem &m = v.gpu_mem(); std::set<uint64_t> seen;
            for (const rt::GeoPoly &p : v.gpu_polys()) {
                if (!((p.texheader[0] >> 14) & 1)) continue;
                const uint32_t ci = ((p.texheader[3] >> 6) & 0x3ff) + 0x1000, c = m.palram[ci * 2] | m.palram[ci * 2 + 1] << 8, base = (p.texheader[1] & 0xff) << 7;
                if (!seen.insert(uint64_t(base) << 32 | c).second) continue;
                std::printf("M base %02x colour %2u %2u %2u luma %3u h0 %04x:", base >> 7, c & 31, (c >> 5) & 31, (c >> 10) & 31, p.luma, p.texheader[0]);
                for (int t : {0, 5, 10, 14, 15}) { const uint32_t l = m.lumaram[(base + t * 8) * 4]; std::printf("  %d:%d", t, l); for (int ch = 0; ch < 3; ++ch) std::printf("%c%d", ch ? '/' : '=', m.colorxlat[(ch * 0x2000 + (((c >> (5 * ch)) & 31) << 8) + l) * 2]); }
                std::printf("\n");
            }
            for (int ch = 0; ch < 3; ++ch) for (int c : {31, 16, 4, 0}) { std::printf("X ch%d c%d:", ch, c); for (int l = 0; l < 128; l += 7) std::printf(" %d", m.colorxlat[(ch * 0x2000 + (c << 8) + l) * 2]); std::printf("\n"); }
            for (int b = 0; b < 4; ++b) { std::printf("L base %d:", b); for (int t = 0; t < 128; t += 8) std::printf(" %d", m.lumaram[((b << 7) + t) * 4]); std::printf("\n"); }
        }
        if (f == 3001) { // the colour translation curve
            const rt::VideoMem &m = v.gpu_mem(); std::printf("xlat red:"); for (int c : {31, 24, 16, 8}) { std::printf("\n c%d:", c); for (int l = 0; l < 64; l += 3) std::printf(" %d", m.colorxlat[(c << 8 | l) * 2]); }
            std::map<int, int> hist; for (auto &e : all) hist[int(e.second)]++; for (auto &e : hist) std::printf("\n size %d texels: %d", e.first, e.second); std::printf("\n");
        }
    }
    uint32_t h = 2166136261u; for (uint32_t a = 0x500000; a < 0x520000; a += 4) h = (h ^ game.board().read_dword(a)) * 16777619u; std::printf("end %llu hash %08x\n", (unsigned long long)frames, h);
if (const char *e = std::getenv("NVOUT")) nv(e, true);
    if (const char *e = std::getenv("RAMOUT")) { FILE *o = std::fopen(e, "wb"); for (auto r : {std::pair<uint32_t, uint32_t>{0x200000, 0x240000}, {0x500000, 0x600000}, {0x1d00000, 0x1d04000}}) for (uint32_t a = r.first; a < r.second; a += 4) { const uint32_t v = game.board().read_dword(a); std::fwrite(&v, 4, 1, o); } std::fclose(o); }
    }
