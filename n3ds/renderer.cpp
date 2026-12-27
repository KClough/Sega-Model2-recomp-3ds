#include "renderer.h"
#include "model2_shbin.h"
#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstring>

namespace n3ds {
namespace {
constexpr float kWide = 320.0f / 496.0f, kHigh = 240.0f / 384.0f, kLeft = 40.0f;
constexpr u32 kTransfer = GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0);
inline u32 rgba(u32 r, u32 g, u32 b, u32 a) { return r | g << 8 | b << 16 | a << 24; } // as the attribute's bytes
// Place of texel (x, y) in a tiled texture, in texels; w = the width. y counts from the first row stored.
inline u32 tiled(u32 x, u32 y, u32 w) {
    static const u8 z[8] = {0, 1, 4, 5, 16, 17, 20, 21};
    return (y & ~7u) * w + (x & ~7u) * 8 + z[x & 7] + 2 * z[y & 7];
}
inline u32 xlat(const rt::VideoMem &m, u32 channel, u32 c, u32 luma) { return m.colorxlat[(channel * 0x2000 + (c << 8) + luma) * 2]; }
inline u32 colour_word(const rt::VideoMem &m, const rt::GeoPoly &p) {
    const u32 i = ((p.texheader[3] >> 6) & 0x3ff) + 0x1000;
    return m.palram[i * 2] | m.palram[i * 2 + 1] << 8;
}
inline u32 shade(const rt::VideoMem &m, u32 colour, u32 luma, u32 alpha) {
    return rgba(xlat(m, 0, colour & 31, luma), xlat(m, 1, (colour >> 5) & 31, luma), xlat(m, 2, (colour >> 10) & 31, luma), alpha);
}
// ---- a texture in the GPU's order ---------------------------------------------------------------------------
// 8 x 8 tiles, in each of them every 4 texels in a row a 2 x 2 block and every 16 a 4 x 4 one, the last row of the picture
// first. So a level's texel is the mean of 4 neighbours in memory, and a tile of a level comes from 4 tiles of the one before.
struct Place { const u32 *sheet; u32 bx, by, w, h, sx, sy; };
struct FormatL8 { static u8 mean(const u8 *p) { const u32 w = *reinterpret_cast<const u32 *>(p), s = (w & 0xff00ff) + ((w >> 8) & 0xff00ff); return u8(((s & 0xffff) + (s >> 16) + 2) >> 2); } static bool clear(u8) { return false; } static u8 hide(u8 v) { return v; } };
struct FormatLA8 {
    static u16 mean(const u16 *p) {
        const u32 *const w = reinterpret_cast<const u32 *>(p), l = ((w[0] >> 8) & 0xff00ff) + ((w[1] >> 8) & 0xff00ff), a = (w[0] & 0xff00ff) + (w[1] & 0xff00ff);
        return u16(((l & 0xffff) + (l >> 16) + 2) >> 2 << 8 | ((a & 0xffff) + (a >> 16) + 2) >> 2);
    }
    static bool clear(u16 v) { return !(v & 255); }
    static u16 hide(u16 v) { return v & 0xff00; }
};
struct Format565 {
    static u16 mean(const u16 *p) {
        constexpr u32 m = 0x07e0f81f; // green moved up: every field has room for the sum of four
        const u32 v = (((p[0] | p[0] << 16) & m) + ((p[1] | p[1] << 16) & m) + ((p[2] | p[2] << 16) & m) + ((p[3] | p[3] << 16) & m) + (2u << 21 | 2u << 11 | 2u)) >> 2 & m;
        return u16(v | v >> 16);
    }
    static bool clear(u16) { return false; }
    static u16 hide(u16 v) { return v; }
};
struct Format5551 {
    static u16 mean(const u16 *p) {
        constexpr u32 m = 0x07c0f83e;
        const u32 v = (((p[0] | p[0] << 16) & m) + ((p[1] | p[1] << 16) & m) + ((p[2] | p[2] << 16) & m) + ((p[3] | p[3] << 16) & m) + (2u << 22 | 2u << 11 | 2u << 1)) >> 2 & m;
        return u16(v | v >> 16 | u32((p[0] & 1) + (p[1] & 1) + (p[2] & 1) + (p[3] & 1) >= 2));
    }
    static bool clear(u16 v) { return !(v & 1); }
    static u16 hide(u16 v) { return v & 0xfffe; }
};
// A see-through texel takes a neighbour's colour (the filter mixes it into the edge): one of its 2 x 2, 4 x 4 or 8 x 8 block.
template <class T, class F> void bleed(T *tile) {
    u32 seen = 0; for (u32 i = 0; i < 64; ++i) seen += F::clear(tile[i]);
    if (!seen || seen == 64) return;
    T from[64]; std::memcpy(from, tile, sizeof from);
    for (u32 i = 0; i < 64; ++i) {
        if (!F::clear(from[i])) continue;
        for (u32 size = 4; size <= 64; size *= 4) {
            const u32 at = i & ~(size - 1); u32 k = 0;
            while (k < size && F::clear(from[at + ((i + k) & (size - 1))])) ++k;
            if (k < size) { tile[i] = F::hide(from[at + ((i + k) & (size - 1))]); break; }
        }
    }
}
template <class T, class F> void build(C3D_Tex &tex, const Place &p, const u16 *texel, bool clear) {
    u32 size; T *out = static_cast<T *>(C3D_Tex2DGetImagePtr(&tex, 0, &size));
    T of[16]; for (u32 i = 0; i < 16; ++i) of[i] = T(texel[i]);
    for (u32 ty = 0; ty < p.h; ty += 8)
        for (u32 tx = 0; tx < p.w; tx += 8, out += 64) {
            if (p.sx == 1 && p.sy == 1)
                for (u32 pair = 0; pair < 4; ++pair) { // a word: 4 x 2 texels of the board's, two of our 2 x 2 blocks
                    const u32 row = (p.h - 8 - ty) / 2 + (3 - pair);
                    for (u32 half = 0; half < 2; ++half) {
                        const u32 word = vita::texel_word(p.bx, p.by, tx + half * 4, row, p.sheet);
                        T *o = out + (pair & 2) * 16 + half * 16 + (pair & 1) * 8;
                        o[0] = of[(word >> 4) & 15]; o[1] = of[word & 15]; o[2] = of[(word >> 12) & 15]; o[3] = of[(word >> 8) & 15];
                        o[4] = of[(word >> 20) & 15]; o[5] = of[(word >> 16) & 15]; o[6] = of[word >> 28]; o[7] = of[(word >> 24) & 15];
                    }
                }
            else
                for (u32 y = 0; y < 8; ++y)
                    for (u32 x = 0; x < 8; ++x) out[tiled(x, y, 8)] = of[vita::texel_index(p.bx, p.by, (tx + x) * p.sx, (p.h - 1 - ty - y) * p.sy, p.sheet)];
            if (clear) bleed<T, F>(out);
        }
    for (u32 level = 1, w = p.w / 2, h = p.h / 2; level <= u32(tex.maxLevel); ++level, w /= 2, h /= 2) {
        const T *const from = static_cast<const T *>(C3D_Tex2DGetImagePtr(&tex, int(level) - 1, &size));
        T *o = static_cast<T *>(C3D_Tex2DGetImagePtr(&tex, int(level), &size));
        for (u32 ty = 0; ty < h / 8; ++ty)
            for (u32 tx = 0; tx < w / 8; ++tx)
                for (u32 q = 0; q < 4; ++q) {
                    const T *f = from + ((ty * 2 + (q >> 1)) * (w / 4) + tx * 2 + (q & 1)) * 64;
                    for (u32 k = 0; k < 16; ++k, f += 4) *o++ = F::mean(f);
                }
    }
}
} // namespace

Renderer::Renderer() {
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4);
    shader_ = DVLB_ParseFile((u32 *)model2_shbin, model2_shbin_size);
    shaderProgramInit(&program_);
    shaderProgramSetVsh(&program_, &shader_->DVLE[0]);
    eye_ = shaderInstanceGetUniformLocation(program_.vertexShader, "eye"); side_ = shaderInstanceGetUniformLocation(program_.vertexShader, "side");
    AttrInfo_Init(&attributes_);
    AttrInfo_AddLoader(&attributes_, 0, GPU_FLOAT, 4);
    AttrInfo_AddLoader(&attributes_, 1, GPU_FLOAT, 2);
    AttrInfo_AddLoader(&attributes_, 2, GPU_UNSIGNED_BYTE, 4);
    set_mode(false, false, true, 0);
    if (!C3D_TexInitVRAM(&back_, 512, 512, GPU_RGB565) || !C3D_TexInitVRAM(&front_, 512, 512, GPU_RGBA5551))
        throw std::runtime_error("no video memory for the tile layers");
    for (C3D_Tex *t : {&back_, &front_}) C3D_TexSetFilter(t, GPU_LINEAR, GPU_LINEAR);
    for (int i = 0; i < 2; ++i) {
        vertices_[i] = static_cast<Vertex *>(linearAlloc(kMaxVertices * sizeof(Vertex)));
        indices_[i] = static_cast<u16 *>(linearAlloc(kMaxIndices * 2));
        if (!vertices_[i] || !indices_[i]) throw std::runtime_error("no linear memory for the vertices");
    }
}

void Renderer::set_mode(bool stereo, bool smooth, bool broad, u32 formats) {
    broad &= !stereo;
    if (target_[0] && stereo == stereo_ && smooth == smooth_ && broad == broad_ && formats == formats_) return;
    if (target_[0]) { C3D_FrameSync(); C3D_FrameBegin(0); C3D_FrameEnd(0); C3D_FrameSync(); } // (the last picture is out)
    for (auto &[key, t] : textures_) drop_fast(t); // (video memory is for the new targets first)
    for (void *p : done_fast_) vramFree(p);
    done_fast_.clear();
    for (C3D_RenderTarget *&t : target_) if (t) { C3D_RenderTargetDelete(t); t = nullptr; }
    stereo_ = stereo; smooth_ = smooth; broad_ = broad;
    const bool thin = formats & Colour16;
    if ((formats ^ formats_) & Colour16) gfxSetScreenFormat(GFX_TOP, thin ? GSP_RGB565_OES : GSP_BGR8_OES);
    formats_ = formats;
    if (stereo) { gfxSetWide(false); gfxSet3D(true); } else { gfxSet3D(false); gfxSetWide(broad); }
    // (Its constructor sets one byte of four, and the library tests them all: with chance bytes there may be no depth buffer.)
    const auto depth = std::bit_cast<C3D_DEPTHTYPE>(int(formats & Depth16 ? GPU_RB_DEPTH16 : GPU_RB_DEPTH24));
    for (int i = 0; i < (stereo ? 2 : 1); ++i) {
        target_[i] = C3D_RenderTargetCreate(smooth ? 480 : 240, broad ? 800 : 400, thin ? GPU_RB_RGB565 : GPU_RB_RGBA8, depth);
        if (!target_[i] || !target_[i]->frameBuf.depthBuf) throw std::runtime_error("no video memory for the picture");
        const u32 format = thin ? GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB565) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565) : GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8);
        C3D_RenderTargetSetOutput(target_[i], GFX_TOP, i ? GFX_RIGHT : GFX_LEFT, kTransfer | format | GX_TRANSFER_SCALING(smooth ? GX_TRANSFER_SCALE_X : GX_TRANSFER_SCALE_NO));
    }
}

// ---- colour rows ---------------------------------------------------------------------------------------------
void Renderer::read_rows(const rt::VideoMem &mem, u64 generation) {
    // Only when unfaded (black is black, full white is white) and at rest; before the first such moment: what is there.
    if (generation != colours_) colours_ = generation, steady_ = 0; else if (steady_ < 4) ++steady_;
    const bool unfaded = steady_ == 3 && !xlat(mem, 0, 15, 0) && xlat(mem, 0, 31, 63) == 255 && xlat(mem, 2, 31, 63) == 255;
    if (!unfaded && rows_read_) return;
    rows_read_ = true;
    for (u32 ch = 0; ch < 3; ++ch)
        for (u32 c = 0; c < 32; ++c) {
            u8 *row = rows_[ch][c]; u32 hash = 2166136261u; bool palette = false;
            for (u32 l = 0; l < 64; ++l) { row[l] = u8(xlat(mem, ch, c, l)); hash = (hash ^ row[l]) * 16777619u; palette |= l && row[l] + 2 < row[l - 1]; }
            palette_[ch][c] = palette || row[0] > 8; row_hash_[ch][c] = hash;
        }
}
u32 Renderer::rows_of(u32 colour) const {
    return row_hash_[0][colour & 31] ^ row_hash_[1][(colour >> 5) & 31] * 3 ^ row_hash_[2][(colour >> 10) & 31] * 5;
}

// ---- textures -----------------------------------------------------------------------------------------------
void Renderer::decode(Texture &t, const rt::GeoPoly &p, const rt::VideoMem &mem) {
    const u64 from = svcGetSystemTick();
    drop_fast(t);
    const u32 *sheet = t.sheet ? mem.tex1 : mem.tex0;
    const u32 w = t.tex.width, h = t.tex.height, sx = t.w / w, sy = t.h / h;
    const u32 base = u32(p.texheader[1] & 0xff) << 7;
    const bool coloured = t.colour != 0;
    u8 value[3][16]; // each texel index's place on the ramp, or its colour
    for (u32 i = 0; i < 16; ++i) {
        const u32 luma = mem.lumaram[(base + (i << 3)) * 4];
        for (u32 ch = 0; ch < 3; ++ch) {
            if (coloured) { value[ch][i] = rows_[ch][(t.colour >> (5 * ch)) & 31][std::min<u32>(luma * t.luma / 256, 63)]; continue; }
            const u8 *row = rows_[0][t.luma]; // (luma: the ramp's level here)
            value[ch][i] = u8(std::min(255, int(row[std::min<u32>(luma, 63)]) * 255 / std::max<int>(row[63], 1)));
        }
    }
    t.rows = coloured ? rows_of(t.colour) : row_hash_[0][t.luma];
    u16 texel[16];
    for (u32 i = 0; i < 16; ++i) {
        const u32 r = value[0][i], g = value[1][i], bl = value[2][i], a = t.clear && i == 15 ? 0 : 1;
        texel[i] = u16(!coloured ? (t.clear ? r << 8 | a * 255 : r) : t.clear ? (r >> 3) << 11 | (g >> 3) << 6 | (bl >> 3) << 1 | a : (r >> 3) << 11 | (g >> 2) << 5 | bl >> 3);
    }
    const Place place{sheet, t.bx, t.by, w, h, sx, sy};
    if (!coloured && !t.clear) build<u8, FormatL8>(t.tex, place, texel, false);
    else if (!coloured) build<u16, FormatLA8>(t.tex, place, texel, true);
    else if (t.clear) build<u16, Format5551>(t.tex, place, texel, true);
    else build<u16, Format565>(t.tex, place, texel, false);
    C3D_TexFlush(&t.tex);
    t.hash = vita::index_texture_hash(t.bx, t.by, t.w, t.h, sheet);
    ++stats.built; stats.build_ticks += svcGetSystemTick() - from;
}

void Renderer::begin() {
    if (std::exchange(begun_, true)) return;
    const u64 from = svcGetSystemTick();
    C3D_FrameBegin(0); // (waits for the GPU to finish the last picture, not for the display)
    stats.wait_ticks += svcGetSystemTick() - from;
    for (void *p : done_fast_) vramFree(p);
    done_fast_.clear();
}

void Renderer::release(Texture &t) {
    if (t.slow) linearFree(t.slow);
    if (t.fast) vramFree(t.fast), fast_bytes_ -= t.bytes;
    t.slow = t.fast = t.tex.data = nullptr;
}

void Renderer::drop_fast(Texture &t) {
    if (!t.fast) return;
    done_fast_.push_back(t.fast); fast_bytes_ -= t.bytes; t.fast = nullptr; t.tex.data = t.slow;
}

// Between two pictures: the GPU is idle. A few at a time; when video memory is full, one unused for long makes room.
void Renderer::to_fast() {
    u32 left = 400 << 10, moved = 0;
    for (const Batch &b : batches_) {
        Texture *t = b.texture;
        if (!t || !b.count || t->fast || t->bytes > left) continue;
        if (vramSpaceFree() < t->bytes + (64 << 10) || !(t->fast = vramAlloc(t->bytes))) {
            Texture *oldest = nullptr;
            for (auto &[key, o] : textures_) if (o.fast && picture_ - o.used > 120 && (!oldest || o.used < oldest->used)) oldest = &o;
            if (oldest) drop_fast(*oldest);
            break;
        }
        fast_bytes_ += t->bytes; left -= t->bytes;
        C3D_SyncTextureCopy(static_cast<u32 *>(t->slow), 0, static_cast<u32 *>(t->fast), 0, t->bytes, 8);
        t->tex.data = t->fast;
        if (++moved == 6) break; // (each takes places in the command queue)
    }
}

// Drop the texture unused for longest (the GPU has finished every picture before this one). False: all are in this one.
bool Renderer::make_room() {
    auto oldest = textures_.end();
    for (auto i = textures_.begin(); i != textures_.end(); ++i)
        if (i->second.used != picture_ && (oldest == textures_.end() || picture_ - i->second.used > picture_ - oldest->second.used)) oldest = i;
    if (oldest == textures_.end()) return false;
    begin();
    cache_bytes_ -= oldest->second.bytes; release(oldest->second); textures_.erase(oldest); ++stats.evicted;
    return true;
}

Renderer::Texture *Renderer::texture_for(const rt::GeoPoly &p, const rt::VideoMem &mem) {
    u32 colour = colour_word(mem, p) & 0x7fff, luma; // of a coloured texture; else colour 0, luma the ramp's level
    if (palette_[0][colour & 31] || palette_[1][(colour >> 5) & 31] || palette_[2][(colour >> 10) & 31]) {
        colour |= 0x8000; luma = p.luma | 7; // (light in 32 steps)
    } else {
        static const u8 level[4] = {4, 12, 20, 31};
        luma = level[std::max({colour & 31, (colour >> 5) & 31, (colour >> 10) & 31}) >> 3]; colour = 0;
    }
    const u64 key = u64(p.texheader[0] & 0x23ff) | u64(p.texheader[1] & 0xf) << 14 | u64(p.texheader[2] & 0x1fff) << 18 | u64(colour) << 32 | u64(luma) << 48;
    auto [it, fresh] = textures_.try_emplace(key);
    Texture &t = it->second;
    if (fresh) {
        t = {};
        t.w = 32u << (p.texheader[0] & 7); t.h = 32u << ((p.texheader[0] >> 3) & 7);
        t.bx = 32u * (p.texheader[2] & 0x3f); t.by = 32u * ((p.texheader[2] >> 6) & 0x1f); t.sheet = (p.texheader[2] >> 12) & 1;
        t.colour = colour; t.luma = luma;
        t.clear = (p.texheader[0] >> 13) & 1;
        t.u_scale = 1.0f / (8.0f * float(t.w)); t.v_scale = 1.0f / (8.0f * float(t.h)); // (texel units are x8)
        const u32 w = std::min(t.w, kSide), h = std::min(t.h, kSide);
        t.bytes = 0; for (u32 a = w, b = h; a >= 8 && b >= 8; a /= 2, b /= 2) t.bytes += a * b * (t.clear || colour ? 2 : 1); t.used = picture_;
        const GPU_TEXCOLOR format = colour ? (t.clear ? GPU_RGBA5551 : GPU_RGB565) : t.clear ? GPU_LA8 : GPU_L8;
        while (!(t.ready = cache_bytes_ + t.bytes <= kCacheBytes && C3D_TexInitMipmap(&t.tex, w, h, format)) && make_room()) {}
        t.slow = t.tex.data;
        if (!t.ready) { textures_.erase(key); return nullptr; } // (again in the next picture)
        cache_bytes_ += t.bytes;
        C3D_TexSetFilter(&t.tex, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetFilterMipmap(&t.tex, GPU_LINEAR); C3D_TexSetLodBias(&t.tex, bias_);
        C3D_TexSetWrap(&t.tex, (p.texheader[0] >> 8) & 1 ? GPU_MIRRORED_REPEAT : GPU_REPEAT, (p.texheader[0] >> 9) & 1 ? GPU_MIRRORED_REPEAT : GPU_REPEAT);
        t.generation = u32(mem.tex_generation);
        decode(t, p, mem);
    } else if (t.generation != u32(mem.tex_generation)) { // texture RAM written since: the same words keep it
        t.generation = u32(mem.tex_generation);
        if (vita::index_texture_hash(t.bx, t.by, t.w, t.h, t.sheet ? mem.tex1 : mem.tex0) != t.hash) begin(), decode(t, p, mem);
    } else if (t.rows != (colour ? rows_of(colour) : row_hash_[0][luma])) begin(), decode(t, p, mem);
    t.used = picture_;
    return &t;
}

// ---- tile layers --------------------------------------------------------------------------------------------
void Renderer::layer(C3D_Tex &tex, const std::vector<u16> &pixels, GX_TRANSFER_FORMAT format) {
    GSPGPU_FlushDataCache(pixels.data(), 512 * 384 * 2);
    C3D_SyncDisplayTransfer((u32 *)pixels.data(), GX_BUFFER_DIM(512, 384), (u32 *)tex.data, GX_BUFFER_DIM(512, 384),
                            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(1) | GX_TRANSFER_RAW_COPY(0) | GX_TRANSFER_IN_FORMAT(format) |
                                GX_TRANSFER_OUT_FORMAT(format) | GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
}

// The race's blocks of the front layer (board pixels), and the side they move to.
struct Block { int x0, y0, x1, y1, side; };
static constexpr Block kBlocks[3] = {{0, 25, 126, 130, -1}, {352, 25, 496, 130, 1}, {0, 240, 200, 384, -1}}; // times; position; speed

// A window that is the rev needle: an overlay inside the speed block (it goes with its dial).
bool Renderer::needle(const Range &r) {
    const Block &b = kBlocks[2];
    return r.hi > 0 && r.hi <= r.lo * 1.02f && r.x0 >= float(b.x0) && r.x1 <= float(b.x1) && r.y0 >= float(b.y0);
}

void Renderer::find_used(rt::Video &video) {
    const std::vector<u16> &front = video.foreground16(); u8 *const lines = video.foreground16_lines();
    for (u32 y = 0; y < 384; ++y) {
        if (!lines[y]) continue;
        lines[y] = 0;
        const u32 *p = reinterpret_cast<const u32 *>(front.data() + size_t(y) * 512); u32 used = 0;
        for (u32 x = 0; x < 31; ++x, p += 8) {
            if ((p[0] | p[1] | p[2] | p[3] | p[4] | p[5] | p[6] | p[7]) & 0x10001) used |= 1u << x;
            if (x && p[0] & 1) used |= 1u << (x - 1); // (the filter reaches a pixel over the edge)
            if (x < 30 && p[7] & 0x10000) used |= 2u << x;
        }
        line_used_[y] = used;
    }
    for (u32 b = 0; b < 24; ++b) {
        used_[b] = 0;
        for (u32 y = b ? b * 16 - 1 : 0; y < std::min(b * 16 + 17, 384u); ++y) used_[b] |= line_used_[y];
    }
}

u32 Renderer::quads(const std::vector<u16> *front, bool wide) {
    const u32 first = vertex_count_;
    auto put = [&](int x0, int y0, int x1, int y1, float move) {
        auto corner = [&](int x, int y) {
            vertices_[slot_][vertex_count_++] = {(kLeft + (float(x) + move) * kWide) / 200.0f - 1.0f, 1.0f - float(y) * kHigh / 120.0f, front || farthest_ <= 0 || options_ & BackFirst ? -0.5f : -0.5f * farthest_, 1, // (the back layer: behind every polygon)
                                                 float(x) / 512.0f, 1.0f - float(y) / 512.0f, 0xffffffffu}; // (v 1 = the first row)
        };
        corner(x0, y0); corner(x0, y1); corner(x1, y0); corner(x1, y0); corner(x0, y1); corner(x1, y1);
    };
    auto add = [&](int x0, int y0, int x1, int y1, float move) { // of the front layer what is used
        if (!front || options_ & WholeFront) return put(x0, y0, x1, y1, move);
        for (int b = y0 / 16; b * 16 < y1;) {
            int end = b + 1; while (end * 16 < y1 && used_[end] == used_[b]) ++end;
            for (int x = 0; x < 31;) {
                if (!(used_[b] >> x & 1)) { ++x; continue; }
                int to = x; while (to < 31 && used_[b] >> to & 1) ++to;
                const int l = std::max(x * 16, x0), t = std::max(b * 16, y0), rr = std::min(to * 16, x1), bt = std::min(end * 16, y1);
                if (l < rr && t < bt) put(l, t, rr, bt, move);
                x = to;
            }
            b = end;
        }
    };
    if (!front && wide) // the back layer's side colours carry on to the screen's edges (above the sky's polygons)
        for (int side = 0; side < 2; ++side) {
            const u32 at = vertex_count_;
            if (side) add(496, 0, 496 + kWideMargin, 384, 0); else add(-kWideMargin, 0, 0, 384, 0);
            for (u32 i = at; i < vertex_count_; ++i) vertices_[slot_][i].u = (side ? 495.5f : 0.5f) / 512.0f;
        }
    if (!front || !wide || !race_) { add(0, 0, 496, 384, 0); return first; }
    if (blocks_generation_ != front_generation_) { // a block moves if nothing crosses its edge
        blocks_generation_ = front_generation_;
        for (int i = 0; i < 3; ++i) {
            const Block &b = kBlocks[i]; u16 seen = 0;
            auto at = [&](int x, int y) { if (x >= 0 && x < 496 && y >= 0 && y < 384) seen |= (*front)[size_t(y) * 512 + size_t(x)]; };
            const int inner = b.side < 0 ? b.x1 - 1 : b.x0;
            for (int y = b.y0; y < b.y1; ++y) at(inner, y), at(inner - b.side, y);
            for (int x = b.x0; x < b.x1; ++x) { at(x, b.y0); at(x, b.y0 - 1); if (b.y1 < 384) at(x, b.y1 - 1), at(x, b.y1); }
            blocks_[i] = !(seen & 1);
        }
    }
    const float m = float(kWideMargin), l = blocks_[0] ? -m : 0, r = blocks_[1] ? m : 0, low = blocks_[2] ? -m : 0;
    add(0, 0, 496, 25, 0);
    add(0, 25, 126, 130, l); add(126, 25, 352, 130, 0); add(352, 25, 496, 130, r);
    add(0, 130, 496, 240, 0);
    add(0, 240, 200, 384, low); add(200, 240, 496, 384, 0);
    return first;
}

void Renderer::draw_layer(C3D_Tex &tex, u32 first, u32 count, bool cutout) {
    C3D_FVUnifSet(GPU_VERTEX_SHADER, eye_, 0, 0, 0, 0);
    for (int i = 0; i < 3; ++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnvSrc(C3D_GetTexEnv(0), C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(C3D_GetTexEnv(0), C3D_Both, GPU_REPLACE);
    C3D_TexBind(0, &tex);
    const bool behind = !cutout && farthest_ > 0 && !(options_ & BackFirst); // the back layer where no polygon is
    C3D_EarlyDepthTest(behind && options_ & EarlyDepth, GPU_EARLYDEPTH_GREATER, 0);
    C3D_DepthTest(behind, behind ? GPU_GREATER : GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    if (cutout) C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ZERO);
    else C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_AlphaTest(cutout, GPU_GREATER, 0);
    if (count) C3D_DrawArrays(GPU_TRIANGLES, int(first), int(count));
}

// ---- polygons -----------------------------------------------------------------------------------------------
void Renderer::environment(Kind kind) {
    const bool textured = kind == Textured || kind == Cutout || kind == CheckerTextured;
    C3D_TexEnv *e = C3D_GetTexEnv(0);
    C3D_TexEnvInit(e);
    if (textured) {
        C3D_TexEnvSrc(e, C3D_RGB, GPU_PRIMARY_COLOR, GPU_CONSTANT, GPU_TEXTURE0);
        C3D_TexEnvFunc(e, C3D_RGB, GPU_INTERPOLATE);
        C3D_TexEnvColor(e, bottom_);
        C3D_TexEnvSrc(e, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_TEXTURE0, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(e, C3D_Alpha, GPU_MODULATE);
    } else {
        C3D_TexEnvSrc(e, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
    }
    e = C3D_GetTexEnv(1); // the output curve: x - 64, then x * (1 + 85 / 255)
    C3D_TexEnvInit(e);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_SUBTRACT);
    C3D_TexEnvColor(e, 0xff404040u);
    C3D_TexEnvSrc(e, C3D_Alpha, GPU_PREVIOUS, GPU_PREVIOUS, GPU_PREVIOUS);
    C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);
    e = C3D_GetTexEnv(2);
    C3D_TexEnvInit(e);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, GPU_PREVIOUS);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_MULTIPLY_ADD);
    C3D_TexEnvColor(e, 0xff555555u);
    C3D_TexEnvSrc(e, C3D_Alpha, GPU_PREVIOUS, GPU_PREVIOUS, GPU_PREVIOUS);
    C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);
    const bool checker = kind >= CheckerFlat;
    C3D_AlphaTest(kind == Cutout || kind == CheckerTextured, GPU_GREATER, checker ? 0x3f : 0x7f);
    if (checker) C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ZERO);
    else C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_DepthTest(true, GPU_GREATER, checker ? GPU_WRITE_COLOR : GPU_WRITE_ALL);
}

void Renderer::polygons(rt::Video &video, rt::Geo &geo) {
    const std::vector<rt::GeoPoly> &polys = geo.polys;
    const std::vector<float> &depths = geo.depths();
    const rt::VideoMem &mem = video.gpu_mem();
    for (Range &r : range_) r = {1e9f, 0, 1e9f, -1e9f, 1e9f, -1e9f};
    horizon_ = false;
    batches_.clear(); clips_.clear(); refs_.clear(); sizes_.clear();
    stats.polys = stats.dropped = 0; farthest_ = 0; behind_text_ = near_;
    if (polys.empty() || depths.size() != polys.size() || !mem.palram) return;
    read_rows(mem, video.colour_generation());
    bottom_ = shade(mem, 0x3def, 0, 255); // where black is: not 0 in fades
    white_ = shade(mem, 0x7fff, 63, 255);

    const rt::GeoPoly *last = nullptr; // the polygon the state below was worked out for
    int batch = -1; Texture *texture = nullptr;
    if (options_ & FineOrder) by_rank_.assign(polys.size() + 1, 0);
    const float px = 2.0f * kWide / 400.0f, py = 2.0f * kHigh / 240.0f;
    const int rx = video.render_x(), ry = video.render_y(), windows = geo.windows();
    Vertex *const out = vertices_[slot_];
    u32 at = vertex_count_, indices = 0;
    const u16 *const palette = reinterpret_cast<const u16 *>(mem.palram) + 0x1000;
    struct { u32 key, colour; } shades[256]; for (auto &s : shades) s.key = ~0u; // (few colours, lots of polygons)
    int centre_x = INT_MIN, centre_y = 0; float cx = 0, cy = 0, us = 0, vs = 0; u32 alpha = 255; bool coloured = false;
    // Distances are compared as integers: the same order for positive floats, and this CPU is slow to branch on the others.
    struct Known { const rt::GeoPoly *p; Texture *texture; int batch; } known[256] = {}; // where polygons with a state seen before went
    const auto same_state = [](const rt::GeoPoly &a, const rt::GeoPoly &b, bool light) {
        return !((a.texheader[0] ^ b.texheader[0]) | (a.texheader[1] ^ b.texheader[1]) | (a.texheader[2] ^ b.texheader[2]) | (a.texheader[3] ^ b.texheader[3]) | (a.window ^ b.window) |
                 (a.viewport[0] ^ b.viewport[0]) | (a.viewport[1] ^ b.viewport[1]) | (a.viewport[2] ^ b.viewport[2]) | (a.viewport[3] ^ b.viewport[3]) | (light ? a.luma ^ b.luma : 0));
    };
    constexpr s32 kFar = std::bit_cast<s32>(1e9f); s32 text = std::bit_cast<s32>(behind_text_), highest = 0, lowest = std::bit_cast<s32>(2.0f);
    struct { s32 lo = std::bit_cast<s32>(1e9f), hi = 0; } reach[256];
    for (size_t i = 0, count = polys.size(); i < count; ++i) {
        const rt::GeoPoly &p = polys[i];
        __builtin_prefetch(reinterpret_cast<const char *>(&p) + sizeof p), __builtin_prefetch(reinterpret_cast<const char *>(&p) + sizeof p + 32), __builtin_prefetch(reinterpret_cast<const char *>(&p) + sizeof p + 64);
        const u32 n = p.num_vertices;
        if (n < 3 || n > 8 || p.window > windows) continue;
        if (!last || !same_state(p, *last, coloured)) {
            const u32 mix = p.texheader[0] ^ p.texheader[1] * 5u ^ p.texheader[2] * 9u ^ p.texheader[3] * 3u ^ p.window * 17u;
            Known &seen = known[(mix ^ mix >> 6 ^ mix >> 12) & 255];
            if (seen.p && same_state(p, *seen.p, seen.texture && seen.texture->colour)) {
                last = &p; batch = seen.batch; texture = seen.texture;
            } else {
            last = &p; batch = -1; texture = nullptr; coloured = false;
            const int kind = (p.texheader[0] >> 13) & 3; const bool checker = p.texheader[0] >> 15;
            const Clip c{std::max(p.viewport[0] + rx, 0), std::max(384 - p.viewport[3] + ry, 0), std::min(p.viewport[2] + rx, 495) + 1, std::min(384 - p.viewport[1] + ry, 383) + 1, p.viewport[0] <= 0 && p.viewport[2] >= 495};
            if (kind == 1 || c.l >= c.r || c.t >= c.b) continue;
            if ((kind & 2) && !(texture = texture_for(p, mem))) { ++stats.dropped; continue; }
            const Kind k = !texture ? (checker ? CheckerFlat : Flat) : checker ? CheckerTextured : texture->clear ? Cutout : Textured;
            int clip = -1;
            for (size_t j = 0; j < clips_.size(); ++j) if (!std::memcmp(&clips_[j], &c, sizeof c)) clip = int(j);
            if (clip < 0) { clip = int(clips_.size()); clips_.push_back(c); }
            for (size_t j = batches_.size(); j-- > 0;) if (batches_[j].texture == texture && batches_[j].kind == k && batches_[j].clip == clip && batches_[j].window == p.window) { batch = int(j); break; }
            if (batch < 0) { batch = int(batches_.size()); batches_.push_back({k, clip, p.window, texture, 0, 0, 0}); }
            seen = {&p, texture, batch};
            }
            alpha = batches_[size_t(batch)].kind >= CheckerFlat ? 128 : 255; coloured = texture && texture->colour;
            us = texture ? texture->u_scale : 0, vs = texture ? texture->v_scale : 0;
        }
        if (batch < 0) continue;
        if (at + n + 2400 > kMaxVertices || indices + (n - 2) * 3 > kMaxIndices) { ++stats.dropped; break; }
        Batch &b = batches_[size_t(batch)];
        u32 colour;
        if (coloured) colour = (white_ & 0xffffffu) | alpha << 24;
        else {
            const u32 word = palette[(p.texheader[3] >> 6) & 0x3ff], luma = texture ? u32(p.luma) * 63 / 255 : p.luma >> 2, key = word << 6 | luma;
            auto &s = shades[(key ^ key >> 8 ^ key >> 14) & 255];
            if (s.key != key) s.key = key, s.colour = shade(mem, word, luma, 0);
            colour = s.colour | alpha << 24;
        }
        if (p.center[0] != centre_x || p.center[1] != centre_y) {
            centre_x = p.center[0], centre_y = p.center[1];
            cx = (kLeft + float(video.crtc_x() + p.center[0]) * kWide) / 200.0f - 1.0f;
            cy = 1.0f - float(384 - p.center[1] + video.crtc_y()) * kHigh / 120.0f;
        }
        const float depth = -depths[i];
        s32 lo = kFar, hi = 0; // the polygon's
        Vertex *v = out + at;
        for (u32 k = 0; k < n; ++k) {
            const rt::GeoVertex &from = p.v[k]; Vertex &to = v[k];
            const float w = from.p[0]; const s32 far = std::bit_cast<s32>(w);
            lo = std::min(lo, far); hi = std::max(hi, far);
            to.x = cx * w + from.x * px; to.y = cy * w + from.y * py; to.z = depth * w; to.w = w;
            to.u = from.p[1] * us; to.v = from.p[2] * vs; to.colour = colour;
        }
        if (lo <= 0 || hi >= kFar) continue;
        auto &whole = reach[p.window]; whole.lo = std::min(whole.lo, lo), whole.hi = std::max(whole.hi, hi);
        Range &range = range_[p.window];
        if (whole.lo == whole.hi) // perhaps an overlay: its place on the board's picture
            for (u32 k = 0; k < n; ++k) {
                const float x = float(video.crtc_x() + p.center[0]) + p.v[k].x / p.v[k].p[0], y = float(384 - p.center[1] + video.crtc_y()) - p.v[k].y / p.v[k].p[0];
                range.x0 = std::min(range.x0, x); range.x1 = std::max(range.x1, x); range.y0 = std::min(range.y0, y); range.y1 = std::max(range.y1, y);
            }
        if (lo < text && std::bit_cast<float>(whole.hi) > std::bit_cast<float>(whole.lo) * 1.02f) // (text_ is where it was in the last picture)
            for (u32 k = 0; k < n; ++k) {
                const float w = p.v[k].p[0]; if (w >= behind_text_) continue;
                const int x = int(float(video.crtc_x() + p.center[0]) + p.v[k].x / w), y = int(float(384 - p.center[1] + video.crtc_y()) - p.v[k].y / w);
                if (x >= 0 && x < 496 && y >= 0 && y < 384 && text_[y / 16] >> (x / 16) & 1) behind_text_ = w, text = std::bit_cast<s32>(w);
            }
        const s32 d = std::bit_cast<s32>(depths[i]); // (0 to 1)
        if (d > std::bit_cast<s32>(b.front)) b.front = depths[i];
        lowest = std::min(lowest, d); highest = std::max(highest, hi);
        if (options_ & FineOrder) { // depth = 1 - (rank + 1) / (polygons + 1), and the first is in front
            const u32 rank = u32(std::clamp((1.0f - depths[i]) * float(polys.size() + 1) - 0.5f, 0.0f, float(polys.size())));
            by_rank_[rank] = u32(refs_.size()) + 1;
        }
        refs_.push_back({u16(batch), u16(at)}); sizes_.push_back(u8(n));
        at += n; b.count += (n - 2) * 3; indices += (n - 2) * 3; ++stats.polys;
    }
    vertex_count_ = at;
    for (int i = 0; i < 256; ++i) if (reach[i].hi) range_[i].lo = std::bit_cast<float>(reach[i].lo), range_[i].hi = std::bit_cast<float>(reach[i].hi);
    horizon_ = std::bit_cast<float>(highest) > 1000.0f; if (stats.polys) farthest_ = std::bit_cast<float>(lowest);
    u32 first = 0;
    for (Batch &b : batches_) { b.first = first; first += b.count; b.count = 0; }
    u16 *const index = indices_[slot_];
    const auto put = [&](size_t i) {
        Batch &b = batches_[refs_[i].first];
        u16 *o = index + b.first + b.count; const u16 v = refs_[i].second;
        for (u32 k = 2; k < sizes_[i]; ++k) { *o++ = v; *o++ = u16(v + k - 1); *o++ = u16(v + k); }
        b.count += (u32(sizes_[i]) - 2) * 3;
    };
    bool ranked = options_ & FineOrder;
    if (ranked) { size_t n = 0; for (const u32 i : by_rank_) n += i != 0; ranked = n == refs_.size(); } // (each has its own)
    if (ranked) { for (const u32 i : by_rank_) if (i) put(i - 1); }
    else for (size_t i = 0; i < refs_.size(); ++i) put(i);
    GSPGPU_FlushDataCache(index, first * 2);
    draw_order_.resize(batches_.size());
    for (size_t i = 0; i < batches_.size(); ++i) draw_order_[i] = u16(i);
    if (options_ & FrontFirst) // what is in front hides the rest before it is textured or blended
        std::sort(draw_order_.begin(), draw_order_.end(), [&](u16 a, u16 b) { return batches_[a].front > batches_[b].front; });
    stats.batches = unsigned(batches_.size());
}

static const u32 *commands_end() { u32 *b, size, at; GPUCMD_GetBuffer(&b, &size, &at); return b + at; }

bool Renderer::draw_polygons(int pass, float shift, float plane, bool one) {
    bool drawn = false;
    const u16 *const index = indices_[slot_];
    const u32 sx = smooth_ ? 2 : 1, sy = broad_ ? 2 : 1; // the target's pixels per screen pixel: across its 240, along its 400
    // With no horizon in the picture (the select screens: objects before a tile backdrop, which is on the screen) each
    // window's farthest point goes on the screen, and the rest in front of it.
    int kind = -1, clip = -1, window = -1;
    for (const u16 i : draw_order_) {
        const Batch &b = batches_[i];
        if (!b.count || (b.kind >= CheckerFlat) != (pass == 1)) continue;
        if (b.kind != kind) {
            environment(b.kind), kind = b.kind;
            C3D_EarlyDepthTest((options_ & EarlyDepth) && (kind == Flat || kind == Textured || (kind == Cutout && options_ & EarlyCutout)), GPU_EARLYDEPTH_GREATER, 0);
        }
        if (b.clip != clip) {
            Clip c = clips_[size_t(clip = b.clip)];
            if (wide_ && c.full) c.l = -kWideMargin, c.r = 496 + kWideMargin;
            const u32 l = u32(kLeft + float(c.l) * kWide), r = u32(std::ceil(kLeft + float(c.r) * kWide)), t = u32(float(c.t) * kHigh), bt = u32(std::ceil(float(c.b) * kHigh));
            C3D_SetScissor(GPU_SCISSOR_NORMAL, (240 - bt) * sx, (400 - r) * sy, (240 - t) * sx, (400 - l) * sy);
        }
        if (b.window != window) {
            const Range &r = range_[window = b.window]; const bool deep = r.hi > r.lo * 1.02f;
            if (deep) C3D_FVUnifSet(GPU_VERTEX_SHADER, eye_, shift, horizon_ ? plane : r.hi, 0, 0);
            else C3D_FVUnifSet(GPU_VERTEX_SHADER, eye_, 0, 0, wide_ && blocks_[2] && needle(r) ? -40.0f / 200.0f : 0.0f, 0);
        }
        if (b.texture) {
            C3D_Tex &t = b.texture->tex; // (the library reads these when it draws, not when it binds)
            if (b.texture->fast) t.data = options_ & SlowTextures ? b.texture->slow : b.texture->fast;
            C3D_TexSetLodBias(&t, options_ & TinyTextures ? 6.0f : options_ & EvenMips ? 0.0f : bias_);
            C3D_TexSetFilterMipmap(&t, options_ & OneMip ? GPU_NEAREST : GPU_LINEAR);
            C3D_TexBind(0, &t);
        }
        C3D_DrawElements(GPU_TRIANGLES, int(b.count), C3D_UNSIGNED_SHORT, index + b.first);
        if (!std::exchange(drawn, true) && pass == 0) { after_first_ = commands_end(); if (one) break; }
    }
    return drawn;
}

// Text is on the screen, and what comes nearer than view.plane stands out of it. But text over a car close by (the end of a
// stage) would then lie inside it, so outside a race the nearest thing at text goes back to the screen, gently.
void Renderer::settle_plane(float plane) {
    const float want = !race_ && horizon_ && behind_text_ > 0 ? std::clamp(behind_text_ * 0.95f, 0.9f, plane) : plane;
    if (race_) plane_ = plane;
    near_ = race_ ? 0 : plane / 0.95f; u32 wide[24];
    if (plane_ <= 0 || !horizon_) plane_ = plane;
    plane_ += (want - plane_) * (want < plane_ ? 0.15f : 0.02f);
    stats.plane = plane_; stats.under_text = behind_text_ < near_ ? behind_text_ : 0; stats.race = race_;
    for (u32 b = 0; b < 24; ++b) text_[b] = used_[b];
    for (const Range &r : range_) { // text of polygons: a flat window
        if (!(r.hi > 0 && r.hi <= r.lo * 1.02f) || (r.x1 - r.x0) * (r.y1 - r.y0) > 90000.0f || r.x1 < 0 || r.y1 < 0) continue;
        const int l = std::clamp(int(r.x0) / 16, 0, 30), e = std::clamp(int(r.x1) / 16, 0, 30), t = std::clamp(int(r.y0) / 16, 0, 23), u = std::clamp(int(r.y1) / 16, 0, 23);
        for (int y = t; y <= u; ++y) for (int x = l; x <= e; ++x) text_[y] |= 1u << x;
    }
    for (u32 b = 0; b < 24; ++b) wide[b] = text_[b] | text_[b] << 1 | text_[b] << 2 | text_[b] >> 1 | text_[b] >> 2; // and close to it
    for (int b = 0; b < 24; ++b) { text_[b] = 0; for (int y = std::max(b - 2, 0); y <= std::min(b + 2, 23); ++y) text_[b] |= wide[y]; }
}

void Renderer::draw(rt::Video &video, rt::Geo &geo, const View &view) {
    options_ = view.options; set_mode(view.pixels > 0.0f, view.smooth, view.broad, view.options & (Depth16 | Colour16)); bias_ = view.bias;
    begun_ = false; if (options_ & LateBuild) begin();
    ++picture_;
    slot_ ^= 1; vertex_count_ = 0; // (the GPU may still be drawing the last picture, from the other slot)
    polygons(video, geo);
    begin();
    to_fast();
    if (video.background16_generation() != back_generation_) { back_generation_ = video.background16_generation(); layer(back_, video.background16(), GX_TRANSFER_FMT_RGB565); }
    if (video.foreground16_generation() != front_generation_) { find_used(video); front_generation_ = video.foreground16_generation(); layer(front_, video.foreground16(), GX_TRANSFER_FMT_RGB5A1); }
    wide_ = view.wide && horizon_;
    race_ = false; // the rev needle is there
    for (const Range &r : range_) race_ |= needle(r);
    settle_plane(view.plane);
    const u32 back = quads(nullptr, wide_), back_count = vertex_count_ - back, front = quads(&video.foreground16(), wide_), front_count = vertex_count_ - front;
    const u32 *same = nullptr; u32 words = 0; // the left eye's commands that serve the right one too
    for (int i = 0; i < (stereo_ ? 2 : 1); ++i) {
        C3D_RenderTargetClear(target_[i], C3D_CLEAR_ALL, 0x000000ff, 0);
        C3D_FrameDrawOn(target_[i]);
        C3D_BindProgram(&program_);
        C3D_SetAttrInfo(&attributes_);
        C3D_BufInfo *buffers = C3D_GetBufInfo();
        BufInfo_Init(buffers);
        BufInfo_Add(buffers, vertices_[slot_], sizeof(Vertex), 3, 0x210);
        C3D_CullFace(GPU_CULL_NONE);
        const float shift = stereo_ ? view.pixels / 200.0f : 0.0f;
        C3D_FVUnifSet(GPU_VERTEX_SHADER, side_, i ? 1.0f : -1.0f, 0, 0, 0); // (far: the right eye's to the right)
        const bool polygons = !(options_ & NoPolygons), under = options_ & BackFirst;
        if (under && !(options_ & NoBack)) draw_layer(back_, back, back_count, false);
        // The right eye: what the left one's first batch sets (and its own target and side), then the same commands, copied: from
        // there on nothing differs. The front layer, drawn last, sets all that they changed, so the library's idea of the GPU's state holds.
        if (same) { draw_polygons(0, shift, plane_, true); GPUCMD_AddRawCommands(same, words); }
        else {
            const bool any = polygons && draw_polygons(0, shift, plane_);
            if (!under && !(options_ & NoBack)) draw_layer(back_, back, back_count, false); // where no polygon is
            if (polygons) draw_polygons(1, shift, plane_);
            if (any && !under && !(options_ & NoFront) && front_count) same = after_first_, words = u32(commands_end() - after_first_);
        }
        if (!(options_ & NoFront)) draw_layer(front_, front, front_count, true);
    }
    GSPGPU_FlushDataCache(vertices_[slot_], vertex_count_ * sizeof(Vertex));
    C3D_FrameEnd(0);
    stats.textures = unsigned(textures_.size()); stats.texture_kb = cache_bytes_ / 1024; stats.fast_kb = fast_bytes_ / 1024;
}
} // namespace n3ds
