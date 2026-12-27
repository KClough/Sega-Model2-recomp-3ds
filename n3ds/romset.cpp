#include "romset.h"
#include "games/game.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace n3ds {
namespace {
uint32_t u16(const uint8_t *p) { return uint32_t(p[0] | p[1] << 8); }
uint32_t u32(const uint8_t *p) { return u16(p) | u16(p + 2) << 16; }

struct Crc {
    uint32_t t[4][256], c = 0xffffffff;
    Crc() {
        for (uint32_t i = 0; i < 256; ++i) { uint32_t v = i; for (int k = 0; k < 8; ++k) v = v >> 1 ^ (0xedb88320u & (0u - (v & 1))); t[0][i] = v; }
        for (int k = 1; k < 4; ++k) for (uint32_t i = 0; i < 256; ++i) t[k][i] = t[k - 1][i] >> 8 ^ t[0][t[k - 1][i] & 255];
    }
    void add(const uint8_t *p, size_t n) {
        uint32_t v = c;
        for (; n >= 4; p += 4, n -= 4) { v ^= u32(p); v = t[3][v & 255] ^ t[2][v >> 8 & 255] ^ t[1][v >> 16 & 255] ^ t[0][v >> 24]; }
        while (n--) v = t[0][(v ^ *p++) & 255] ^ v >> 8;
        c = v;
    }
};

struct Entry { std::string name; uint32_t method, crc, packed, size, at; };

// One packed file: bytes from the zip in, 32 KB pieces out.
class Unpacker {
public:
    using Sink = std::function<void(const uint8_t *, size_t)>;
    Unpacker(std::FILE *f) : f_(f), in_(kIn), out_(kWindow) {}
    void run(const Entry &e, const Sink &sink) {
        name_ = &e.name; left_ = e.packed; size_ = e.size; made_ = 0; at_ = have_ = 0; bits_ = 0; n_ = 0; padded_ = 0; sink_ = &sink;
        if (e.method == 0) {
            if (e.packed != e.size) bad();
            while (left_ || at_ < have_) { if (at_ == have_) fill(); sink(in_.data() + at_, have_ - at_); made_ += uint32_t(have_ - at_); at_ = have_; }
        } else if (e.method == 8) { while (!block()) {} if (const uint32_t n = made_ & (kWindow - 1)) sink(out_.data(), n); }
        else throw RomSetError(e.name + ": packed in a way this program does not know (use a normal zip)");
        if (made_ != size_) bad();
    }
private:
    static constexpr uint32_t kIn = 1 << 16, kWindow = 1 << 15; static constexpr int kFast = 10;
    struct Codes { uint16_t fast[1 << kFast], count[16], symbol[288]; }; // fast: symbol << 4 | length; 0: a longer code
    [[noreturn]] void bad() const { throw RomSetError(*name_ + ": the zip is damaged; copy it again"); }
    void fill() {
        have_ = uint32_t(std::fread(in_.data(), 1, std::min(left_, kIn), f_)); at_ = 0; left_ -= have_;
        if (!have_) bad();
    }
    uint32_t byte() { if (at_ == have_) { if (!left_) { if (++padded_ > 4) bad(); return 0; } fill(); } return in_[at_++]; } // (the last code may look past the end)
    void need(int k) { while (n_ < k) { bits_ |= byte() << n_; n_ += 8; } } // k <= 25
    uint32_t get(int k) { need(k); const uint32_t v = bits_ & ((1u << k) - 1); bits_ >>= k; n_ -= k; return v; }
    void make(Codes &c, const uint8_t *len, int n) {
        std::memset(&c, 0, sizeof c); for (int i = 0; i < n; ++i) ++c.count[len[i]];
        c.count[0] = 0; int room = 1; uint16_t off[16] = {}, next[16] = {}; uint32_t code = 0;
        for (int l = 1; l < 16; ++l) { room = room * 2 - c.count[l]; if (room < 0) bad(); off[l] = uint16_t(off[l - 1] + c.count[l - 1]); code = (code + c.count[l - 1]) << 1; next[l] = uint16_t(code); }
        for (int i = 0; i < n; ++i) if (const int l = len[i]) {
            c.symbol[off[l]++] = uint16_t(i); uint32_t v = next[l]++, r = 0;
            if (l <= kFast) { for (int k = 0; k < l; ++k) r |= (v >> k & 1) << (l - 1 - k); for (; r < 1u << kFast; r += 1u << l) c.fast[r] = uint16_t(i << 4 | l); }
        }
    }
    uint32_t symbol(const Codes &c) {
        need(15); if (const uint32_t v = c.fast[bits_ & ((1 << kFast) - 1)]) { bits_ >>= v & 15; n_ -= int(v & 15); return v >> 4; }
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; ++l) {
            code |= int(bits_ >> (l - 1) & 1); const int k = c.count[l];
            if (code - k < first) { bits_ >>= l; n_ -= l; return c.symbol[index + code - first]; }
            index += k; first = (first + k) << 1; code <<= 1;
        }
        bad();
    }
    void put(uint32_t v) { if (made_ >= size_) bad(); out_[made_++ & (kWindow - 1)] = uint8_t(v); if (!(made_ & (kWindow - 1))) (*sink_)(out_.data(), kWindow); }
    bool block() { // true: it was the last one
        const bool last = get(1); const uint32_t type = get(2);
        if (type == 0) {
            get(n_ & 7); const uint32_t n = get(16), m = get(16); if ((n ^ m) != 0xffff) bad();
            for (uint32_t i = 0; i < n; ++i) put(get(8));
            return last;
        }
        uint8_t len[320];
        if (type == 1) {
            for (int i = 0; i < 288; ++i) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            make(lit_, len, 288); std::memset(len, 5, 30); make(dist_, len, 30);
        } else if (type == 2) {
            static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int nl = int(get(5)) + 257, nd = int(get(5)) + 1, nc = int(get(4)) + 4; if (nl > 286 || nd > 30) bad();
            std::memset(len, 0, 19); for (int i = 0; i < nc; ++i) len[order[i]] = uint8_t(get(3));
            make(lit_, len, 19);
            for (int i = 0; i < nl + nd;) {
                const uint32_t s = symbol(lit_); if (s < 16) { len[i++] = uint8_t(s); continue; }
                if (s == 16 && !i) bad();
                const uint8_t v = s == 16 ? len[i - 1] : 0; int k = s == 16 ? 3 + int(get(2)) : s == 17 ? 3 + int(get(3)) : 11 + int(get(7));
                if (i + k > nl + nd) bad(); while (k--) len[i++] = v;
            }
            make(dist_, len + nl, nd); make(lit_, len, nl);
        } else bad();
        static const uint16_t lb[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258},
            db[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const uint8_t lx[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0},
            dx[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            uint32_t s = symbol(lit_);
            if (s < 256) { put(s); continue; }
            if (s == 256) return last;
            if ((s -= 257) > 28) bad();
            uint32_t n = lb[s] + get(lx[s]); const uint32_t d = symbol(dist_); if (d > 29) bad();
            const uint32_t back = db[d] + get(dx[d]); if (back > made_ || n > size_ - made_) bad();
            uint32_t to = made_ & (kWindow - 1), from = (made_ - back) & (kWindow - 1);
            if (to + n < kWindow && from + n < kWindow) { uint8_t *o = out_.data(); made_ += n; do o[to++] = o[from++]; while (--n); }
            else while (n--) put(out_[(made_ - back) & (kWindow - 1)]);
        }
    }
    std::FILE *f_; std::vector<uint8_t> in_, out_; const std::string *name_ = nullptr; const Sink *sink_ = nullptr;
    uint32_t left_ = 0, size_ = 0, made_ = 0, at_ = 0, have_ = 0, bits_ = 0; int n_ = 0, padded_ = 0; Codes lit_, dist_;
};

std::vector<Entry> directory(std::FILE *f) {
    const auto bad = [] { return RomSetError("this is not a zip file, or it is damaged; copy it again"); };
    std::fseek(f, 0, SEEK_END); const long size = std::ftell(f); if (size < 22) throw bad();
    const long n = std::min(size, 65557L); std::vector<uint8_t> t(static_cast<size_t>(n));
    std::fseek(f, size - n, SEEK_SET); if (std::fread(t.data(), 1, t.size(), f) != t.size()) throw bad();
    long e = n - 22; while (e >= 0 && u32(&t[size_t(e)]) != 0x06054b50) --e;
    if (e < 0) throw bad();
    const uint32_t count = u16(&t[size_t(e) + 10]), bytes = u32(&t[size_t(e) + 12]), at = u32(&t[size_t(e) + 16]);
    if (uint64_t(at) + bytes > uint64_t(size) || bytes > (1u << 20)) throw bad();
    std::vector<uint8_t> d(bytes); std::fseek(f, long(at), SEEK_SET); if (std::fread(d.data(), 1, bytes, f) != bytes) throw bad();
    std::vector<Entry> out; size_t p = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (p + 46 > d.size() || u32(&d[p]) != 0x02014b50) throw bad();
        const uint8_t *h = &d[p]; const size_t name = u16(h + 28), all = 46 + name + u16(h + 30) + u16(h + 32); if (p + all > d.size()) throw bad();
        out.push_back({std::string(reinterpret_cast<const char *>(h + 46), name), u16(h + 10), u32(h + 16), u32(h + 20), u32(h + 24), u32(h + 42)}); p += all;
    }
    return out;
}
} // namespace

rt::M2Board::Images load_rom_set(const std::string &zip, const std::function<void(int)> &progress) {
    using R = rt::LoadRegion;
    const std::unique_ptr<std::FILE, int (*)(std::FILE *)> f(std::fopen(zip.c_str(), "rb"), [](std::FILE *p) { return p ? std::fclose(p) : 0; });
    const std::string set = rt::game().set;
    if (!f) throw RomSetError("There is no " + set + ".zip.\n\nPut your own ROM set of the arcade game\n(MAME's " + set + ", Revision C) on the SD\ncard as\n\n  /3ds/srally/" + set + ".zip\n\nand start again.");
    std::setvbuf(f.get(), nullptr, _IONBF, 0);
    const std::vector<Entry> files = directory(f.get());
    std::vector<const Entry *> found; std::string missing; int lost = 0; uint64_t total = 0, done = 0; uint32_t main_end = 0;
    for (const rt::RomLoad &l : rt::game().roms) { // by content: the names differ between versions of the set
        const Entry *e = nullptr; for (const Entry &c : files) if (c.crc == l.crc && c.size == l.size) { e = &c; break; }
        if (!e && ++lost <= 6) missing += std::string("\n  ") + l.file;
        found.push_back(e); total += l.size; if (l.region == R::MainData) main_end = std::max(main_end, (l.offset & ~3u) + l.size * 2);
    }
    if (lost) throw RomSetError(set + ".zip is not the whole set for\nRevision C. " + std::to_string(lost) + " files are missing or\ndifferent:\n" + missing + (lost > 6 ? "\n  ..." : ""));
    rt::M2Board::Images img; // (sizes as rom_import.cpp; main_data without its blank end)
    img.program.assign(0x200000, 0); img.main_data.assign((main_end + 0xfffff) & ~0xfffffu, 0); img.copro_tables.assign(0x40000, 0); img.copro_data.assign(0x800000, 0);
    img.polygons.assign(0x1000000, 0); img.textures.assign(0x1000000, 0); img.sound_program.assign(0x80000, 0); img.samples.assign(0x800000, 0);
    const auto unpack = std::make_unique<Unpacker>(f.get()); auto crc = std::make_unique<Crc>(); size_t i = 0;
    for (const rt::RomLoad &l : rt::game().roms) {
        const Entry &e = *found[i++]; bool words = false; std::vector<uint8_t> *to = nullptr;
        switch (l.region) {
        case R::Program: to = &img.program; break; case R::MainData: to = &img.main_data; break; case R::CoproData: to = &img.copro_data; break;
        case R::Polygons: to = &img.polygons; break; case R::Textures: to = &img.textures; break; case R::CoproTables: to = &img.copro_tables; break;
        case R::SoundProgram: to = &img.sound_program; words = true; break; case R::Samples: to = &img.samples; words = true; break;
        default: break;
        }
        if (!to || size_t(l.offset) + (words ? l.size : l.size * 2 - 2) > to->size()) throw RomSetError(std::string(l.file) + ": no place for it");
        uint8_t h[30]; std::fseek(f.get(), long(e.at), SEEK_SET);
        if (std::fread(h, 1, 30, f.get()) != 30 || u32(h) != 0x04034b50) throw RomSetError(e.name + ": the zip is damaged; copy it again");
        std::fseek(f.get(), long(e.at + 30 + u16(h + 26) + u16(h + 28)), SEEK_SET);
        uint8_t *o = to->data() + l.offset; crc->c = 0xffffffff;
        unpack->run(e, [&](const uint8_t *p, size_t n) { // (n is even: the files are, and the pieces too)
            crc->add(p, n);
            if (words) for (size_t k = 0; k + 1 < n; k += 2, o += 2) o[0] = p[k + 1], o[1] = p[k]; // 16-bit words, swapped
            else for (size_t k = 0; k + 1 < n; k += 2, o += 4) o[0] = p[k], o[1] = p[k + 1]; // one half of each 32-bit word
            done += n; progress(int(done * 100 / total));
        });
        if (~crc->c != l.crc) throw RomSetError(e.name + ": the zip is damaged; copy it again");
    }
    return img;
}
} // namespace n3ds
