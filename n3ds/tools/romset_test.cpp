// romset_test <zip> [<rom_cache>]: loads a set as the console does; with the folder, compares the images with the importer's.
#include "romset.h"
#include <cstdio>
#include <fstream>
#include <iterator>
int main(int n, char **a) {
    try {
        int last = -1; const auto img = n3ds::load_rom_set(a[1], [&](int p) { last = p; });
        std::printf("loaded, %d%%\n", last); if (n < 3) return 0;
        const struct { const char *name; const std::vector<uint8_t> *v; } all[] = {{"program", &img.program}, {"main_data", &img.main_data}, {"copro_data", &img.copro_data}, {"copro_tables", &img.copro_tables},
            {"polygons", &img.polygons}, {"textures", &img.textures}, {"sound_program", &img.sound_program}, {"samples", &img.samples}};
        int bad = 0;
        for (auto &e : all) {
            std::ifstream f(std::string(a[2]) + "/" + e.name + ".bin", std::ios::binary); std::vector<uint8_t> v((std::istreambuf_iterator<char>(f)), {});
            bool same = !v.empty() && v.size() >= e.v->size() && std::equal(e.v->begin(), e.v->end(), v.begin()); for (size_t i = e.v->size(); same && i < v.size(); ++i) same = !v[i];
            std::printf("%-14s %8zu of %8zu %s\n", e.name, e.v->size(), v.size(), same ? "same" : "DIFFERENT"); bad += !same;
        }
        return bad;
    } catch (const std::exception &e) { std::printf("%s\n", e.what()); return 2; }
}
