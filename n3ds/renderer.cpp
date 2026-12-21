#include "renderer.h"
#include "model2_shbin.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace n3ds {
namespace {
constexpr float kWide = 320.0f / 496.0f, kHigh = 240.0f / 384.0f, kLeft = 40.0f;
constexpr u32 kTransfer = GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
                          GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8);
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
} // namespace

Renderer::Renderer() {
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4);
    shader_ = DVLB_ParseFile((u32 *)model2_shbin, model2_shbin_size);
    shaderProgramInit(&program_);
    shaderProgramSetVsh(&program_, &shader_->DVLE[0]);
    eye_ = shaderInstanceGetUniformLocation(program_.vertexShader, "eye");
    AttrInfo_Init(&attributes_);
    AttrInfo_AddLoader(&attributes_, 0, GPU_FLOAT, 4);
    AttrInfo_AddLoader(&attributes_, 1, GPU_FLOAT, 2);
    AttrInfo_AddLoader(&attributes_, 2, GPU_UNSIGNED_BYTE, 4);
    set_mode(false, true);
    if (!C3D_TexInitVRAM(&back_, 512, 512, GPU_RGB565) || !C3D_TexInitVRAM(&front_, 512, 512, GPU_RGBA5551))
        throw std::runtime_error("no video memory for the tile layers");
    for (C3D_Tex *t : {&back_, &front_}) C3D_TexSetFilter(t, GPU_LINEAR, GPU_LINEAR);
    for (int i = 0; i < 2; ++i) {
        vertices_[i] = static_cast<Vertex *>(linearAlloc(kMaxVertices * sizeof(Vertex)));
        indices_[i] = static_cast<u16 *>(linearAlloc(kMaxIndices * 2));
        if (!vertices_[i] || !indices_[i]) throw std::runtime_error("no linear memory for the vertices");
    }
}

void Renderer::set_mode(bool stereo, bool smooth) {
    if (target_[0] && stereo == stereo_ && smooth == smooth_) return;
    if (target_[0]) { C3D_FrameSync(); C3D_FrameBegin(0); C3D_FrameEnd(0); C3D_FrameSync(); } // (the last picture is out)
    for (C3D_RenderTarget *&t : target_) if (t) { C3D_RenderTargetDelete(t); t = nullptr; }
    stereo_ = stereo; smooth_ = smooth;
    if (stereo) { gfxSetWide(false); gfxSet3D(true); } else { gfxSet3D(false); gfxSetWide(true); }
    for (int i = 0; i < (stereo ? 2 : 1); ++i) {
        target_[i] = C3D_RenderTargetCreate(smooth ? 480 : 240, stereo ? 400 : 800, GPU_RB_RGBA8, GPU_RB_DEPTH24);
        if (!target_[i]) throw std::runtime_error("no video memory for the picture");
        C3D_RenderTargetSetOutput(target_[i], GFX_TOP, i ? GFX_RIGHT : GFX_LEFT,
                                  kTransfer | GX_TRANSFER_SCALING(smooth ? GX_TRANSFER_SCALE_X : GX_TRANSFER_SCALE_NO));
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
    // Level 0 as bytes a channel (and see-through texels marked), then each level halved from the one before.
    const u32 channels = coloured ? 3 : 1;
    scratch_.resize(w * h * 4);
    u8 *const alpha = scratch_.data() + w * h * 3;
    u8 *const plane[3] = {scratch_.data(), scratch_.data() + w * h, scratch_.data() + w * h * 2};
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) {
            const u32 i = vita::texel_index(t.bx, t.by, x * sx, y * sy, sheet);
            for (u32 ch = 0; ch < channels; ++ch) plane[ch][y * w + x] = value[ch][i];
            alpha[y * w + x] = t.clear && i == 15 ? 0 : 255;
        }
    if (t.clear) // a see-through texel takes a neighbour's colour: the filter mixes it into the edge
        for (u32 y = 0; y < h; ++y)
            for (u32 x = 0; x < w; ++x) {
                if (alpha[y * w + x]) continue;
                const u32 n[4] = {y * w + ((x + 1) & (w - 1)), y * w + ((x + w - 1) & (w - 1)), ((y + 1) & (h - 1)) * w + x, ((y + h - 1) & (h - 1)) * w + x};
                for (u32 j : n) if (alpha[j]) { for (u32 ch = 0; ch < channels; ++ch) plane[ch][y * w + x] = plane[ch][j]; break; }
            }
    for (u32 level = 0, lw = w, lh = h;; ++level) {
        u32 size; void *out = C3D_Tex2DGetImagePtr(&t.tex, int(level), &size);
        u8 *const o8 = static_cast<u8 *>(out); u16 *const o16 = static_cast<u16 *>(out);
        for (u32 y = 0; y < lh; ++y)
            for (u32 x = 0; x < lw; ++x) {
                const u32 at = tiled(x, lh - 1 - y, lw), i = y * lw + x; // (the last row first: v then grows downwards, as the game's)
                if (!coloured) { if (t.clear) o16[at] = u16(plane[0][i] << 8 | alpha[i]); else o8[at] = plane[0][i]; }
                else if (t.clear) o16[at] = u16((plane[0][i] >> 3) << 11 | (plane[1][i] >> 3) << 6 | (plane[2][i] >> 3) << 1 | alpha[i] >> 7);
                else o16[at] = u16((plane[0][i] >> 3) << 11 | (plane[1][i] >> 2) << 5 | plane[2][i] >> 3);
            }
        if (level == u32(t.tex.maxLevel)) break;
        lw /= 2; lh /= 2;
        auto halve = [&](u8 *v) { // (in place: every read is at or after the write)
            for (u32 y = 0; y < lh; ++y)
                for (u32 x = 0; x < lw; ++x) { const u32 a = y * 2 * lw * 2 + x * 2, b = a + lw * 2; v[y * lw + x] = u8((v[a] + v[a + 1] + v[b] + v[b + 1] + 2) / 4); }
        };
        for (u32 ch = 0; ch < channels; ++ch) halve(plane[ch]);
        if (t.clear) halve(alpha);
    }
    C3D_TexFlush(&t.tex);
    t.hash = vita::index_texture_hash(t.bx, t.by, t.w, t.h, sheet);
    ++stats.built;
}

// Drop the texture unused for longest (the GPU has finished every picture before this one). False: all are in this one.
bool Renderer::make_room() {
    auto oldest = textures_.end();
    for (auto i = textures_.begin(); i != textures_.end(); ++i)
        if (i->second.used != picture_ && (oldest == textures_.end() || picture_ - i->second.used > picture_ - oldest->second.used)) oldest = i;
    if (oldest == textures_.end()) return false;
    cache_bytes_ -= oldest->second.bytes; C3D_TexDelete(&oldest->second.tex); textures_.erase(oldest); ++stats.evicted;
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
        t.bytes = w * h * (t.clear || colour ? 2 : 1) * 4 / 3; t.used = picture_;
        const GPU_TEXCOLOR format = colour ? (t.clear ? GPU_RGBA5551 : GPU_RGB565) : t.clear ? GPU_LA8 : GPU_L8;
        while (!(t.ready = cache_bytes_ + t.bytes <= kCacheBytes && C3D_TexInitMipmap(&t.tex, w, h, format)) && make_room()) {}
        if (!t.ready) { textures_.erase(key); return nullptr; } // (again in the next picture)
        cache_bytes_ += t.bytes;
        C3D_TexSetFilter(&t.tex, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetFilterMipmap(&t.tex, GPU_LINEAR); C3D_TexSetLodBias(&t.tex, bias_);
        C3D_TexSetWrap(&t.tex, (p.texheader[0] >> 8) & 1 ? GPU_MIRRORED_REPEAT : GPU_REPEAT, (p.texheader[0] >> 9) & 1 ? GPU_MIRRORED_REPEAT : GPU_REPEAT);
        t.generation = u32(mem.tex_generation);
        decode(t, p, mem);
    } else if (t.generation != u32(mem.tex_generation)) { // texture RAM written since: the same words keep it
        t.generation = u32(mem.tex_generation);
        if (vita::index_texture_hash(t.bx, t.by, t.w, t.h, t.sheet ? mem.tex1 : mem.tex0) != t.hash) decode(t, p, mem);
    } else if (t.rows != (colour ? rows_of(colour) : row_hash_[0][luma])) decode(t, p, mem);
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

u32 Renderer::quads(const std::vector<u16> *front, bool wide) {
    const u32 first = vertex_count_;
    auto add = [&](int x0, int y0, int x1, int y1, float move) {
        auto corner = [&](int x, int y) {
            vertices_[slot_][vertex_count_++] = {(kLeft + (float(x) + move) * kWide) / 200.0f - 1.0f, 1.0f - float(y) * kHigh / 120.0f, -0.5f, 1,
                                                 float(x) / 512.0f, 1.0f - float(y) / 512.0f, 0xffffffffu}; // (v 1 = the first row)
        };
        corner(x0, y0); corner(x0, y1); corner(x1, y0); corner(x1, y0); corner(x0, y1); corner(x1, y1);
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
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    if (cutout) C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ZERO);
    else C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_AlphaTest(cutout, GPU_GREATER, 0);
    C3D_DrawArrays(GPU_TRIANGLES, int(first), int(count));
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
    stats.polys = stats.dropped = 0;
    if (polys.empty() || depths.size() != polys.size() || !mem.palram) return;
    read_rows(mem, video.colour_generation());
    bottom_ = shade(mem, 0x3def, 0, 255); // where black is: not 0 in fades
    white_ = shade(mem, 0x7fff, 63, 255);

    const rt::GeoPoly *last = nullptr; // the polygon the state below was worked out for
    int batch = -1; Texture *texture = nullptr;
    const float px = 2.0f * kWide / 400.0f, py = 2.0f * kHigh / 240.0f;
    const int rx = video.render_x(), ry = video.render_y(), windows = geo.windows();
    Vertex *const out = vertices_[slot_];
    u32 at = vertex_count_, indices = 0;
    for (size_t i = 0; i < polys.size(); ++i) {
        const rt::GeoPoly &p = polys[i];
        const u32 n = p.num_vertices;
        if (n < 3 || n > 8 || p.window > windows) continue;
        if (!last || std::memcmp(p.texheader, last->texheader, 8) || (texture && texture->colour && p.luma != last->luma) || p.window != last->window || std::memcmp(p.viewport, last->viewport, 8)) {
            last = &p; batch = -1; texture = nullptr;
            const int kind = (p.texheader[0] >> 13) & 3; const bool checker = p.texheader[0] >> 15;
            const Clip c{std::max(p.viewport[0] + rx, 0), std::max(384 - p.viewport[3] + ry, 0), std::min(p.viewport[2] + rx, 495) + 1, std::min(384 - p.viewport[1] + ry, 383) + 1, p.viewport[0] <= 0 && p.viewport[2] >= 495};
            if (kind == 1 || c.l >= c.r || c.t >= c.b) continue;
            if ((kind & 2) && !(texture = texture_for(p, mem))) { ++stats.dropped; continue; }
            const Kind k = !texture ? (checker ? CheckerFlat : Flat) : checker ? CheckerTextured : texture->clear ? Cutout : Textured;
            int clip = -1;
            for (size_t j = 0; j < clips_.size(); ++j) if (!std::memcmp(&clips_[j], &c, sizeof c)) clip = int(j);
            if (clip < 0) { clip = int(clips_.size()); clips_.push_back(c); }
            for (size_t j = batches_.size(); j-- > 0;) if (batches_[j].texture == texture && batches_[j].kind == k && batches_[j].clip == clip && batches_[j].window == p.window) { batch = int(j); break; }
            if (batch < 0) { batch = int(batches_.size()); batches_.push_back({k, clip, p.window, texture, 0, 0}); }
        }
        if (batch < 0) continue;
        if (at + n + 48 > kMaxVertices || indices + (n - 2) * 3 > kMaxIndices) { ++stats.dropped; break; }
        Batch &b = batches_[size_t(batch)];
        const u32 alpha = b.kind >= CheckerFlat ? 128 : 255;
        const u32 colour = texture && texture->colour ? (white_ & 0xffffffu) | alpha << 24 : shade(mem, colour_word(mem, p), texture ? u32(p.luma) * 63 / 255 : p.luma >> 2, alpha);
        const float us = texture ? texture->u_scale : 0, vs = texture ? texture->v_scale : 0;
        const float cx = (kLeft + float(video.crtc_x() + p.center[0]) * kWide) / 200.0f - 1.0f;
        const float cy = 1.0f - float(384 - p.center[1] + video.crtc_y()) * kHigh / 120.0f;
        const float depth = -depths[i];
        bool good = true; Range range = range_[p.window];
        Vertex *v = out + at;
        for (u32 k = 0; k < n; ++k) {
            const float w = p.v[k].p[0];
            good &= w > 0.0f && w < 1e9f;
            range.lo = std::min(range.lo, w); range.hi = std::max(range.hi, w);
            v[k] = {cx * w + p.v[k].x * px, cy * w + p.v[k].y * py, depth * w, w, p.v[k].p[1] * us, p.v[k].p[2] * vs, colour};
        }
        if (!good) continue;
        if (range.lo == range.hi) // perhaps an overlay: its place on the board's picture
            for (u32 k = 0; k < n; ++k) {
                const float x = float(video.crtc_x() + p.center[0]) + p.v[k].x / p.v[k].p[0], y = float(384 - p.center[1] + video.crtc_y()) - p.v[k].y / p.v[k].p[0];
                range.x0 = std::min(range.x0, x); range.x1 = std::max(range.x1, x); range.y0 = std::min(range.y0, y); range.y1 = std::max(range.y1, y);
            }
        range_[p.window] = range; horizon_ |= range.hi > 1000.0f;
        refs_.push_back({u16(batch), u16(at)}); sizes_.push_back(u8(n));
        at += n; b.count += (n - 2) * 3; indices += (n - 2) * 3; ++stats.polys;
    }
    vertex_count_ = at;
    u32 first = 0;
    for (Batch &b : batches_) { b.first = first; first += b.count; b.count = 0; }
    u16 *const index = indices_[slot_];
    for (size_t i = 0; i < refs_.size(); ++i) {
        Batch &b = batches_[refs_[i].first];
        u16 *o = index + b.first + b.count; const u16 v = refs_[i].second;
        for (u32 k = 2; k < sizes_[i]; ++k) { *o++ = v; *o++ = u16(v + k - 1); *o++ = u16(v + k); }
        b.count += (u32(sizes_[i]) - 2) * 3;
    }
    GSPGPU_FlushDataCache(index, first * 2);
    stats.batches = unsigned(batches_.size());
}

void Renderer::draw_polygons(float shift, float plane) {
    const u16 *const index = indices_[slot_];
    const u32 sx = smooth_ ? 2 : 1, sy = stereo_ ? 1 : 2; // the target's pixels per screen pixel: across its 240, along its 400
    // With no horizon in the picture (the select screens: objects before a tile backdrop, which is on the screen) each
    // window's farthest point goes on the screen, and the rest in front of it.
    int kind = -1, clip = -1, window = -1;
    for (int pass = 0; pass < 2; ++pass)
        for (const Batch &b : batches_) {
            if (!b.count || (b.kind >= CheckerFlat) != (pass == 1)) continue;
            if (b.kind != kind) environment(b.kind), kind = b.kind;
            if (b.clip != clip) {
                Clip c = clips_[size_t(clip = b.clip)];
                if (wide_ && c.full) c.l = -kWideMargin, c.r = 496 + kWideMargin;
                const u32 l = u32(kLeft + float(c.l) * kWide), r = u32(std::ceil(kLeft + float(c.r) * kWide)), t = u32(float(c.t) * kHigh), bt = u32(std::ceil(float(c.b) * kHigh));
                C3D_SetScissor(GPU_SCISSOR_NORMAL, (240 - bt) * sx, (400 - r) * sy, (240 - t) * sx, (400 - l) * sy);
            }
            if (b.window != window) {
                const Range &r = range_[window = b.window]; const bool deep = r.hi > r.lo * 1.02f;
                if (deep) C3D_FVUnifSet(GPU_VERTEX_SHADER, eye_, shift, horizon_ ? plane : r.hi, 0, 0);
                else C3D_FVUnifSet(GPU_VERTEX_SHADER, eye_, wide_ && blocks_[2] && needle(r) ? -40.0f / 200.0f : 0.0f, 0, 0, 0);
            }
            if (b.texture) C3D_TexBind(0, &b.texture->tex);
            C3D_DrawElements(GPU_TRIANGLES, int(b.count), C3D_UNSIGNED_SHORT, index + b.first);
        }
}

void Renderer::draw(rt::Video &video, rt::Geo &geo, const View &view) {
    set_mode(view.pixels > 0.0f, view.smooth); bias_ = view.bias;
    C3D_FrameBegin(0); // (waits for the GPU to finish the last picture, not for the display)
    ++picture_;
    slot_ ^= 1; vertex_count_ = 0;
    if (video.background16_generation() != back_generation_) { back_generation_ = video.background16_generation(); layer(back_, video.background16(), GX_TRANSFER_FMT_RGB565); }
    if (video.foreground16_generation() != front_generation_) { front_generation_ = video.foreground16_generation(); layer(front_, video.foreground16(), GX_TRANSFER_FMT_RGB5A1); }
    polygons(video, geo);
    wide_ = view.wide && horizon_;
    race_ = false; // the rev needle is there
    for (const Range &r : range_) race_ |= needle(r);
    const u32 back = quads(nullptr, wide_), back_count = vertex_count_ - back, front = quads(&video.foreground16(), wide_), front_count = vertex_count_ - front;
    for (int i = 0; i < (stereo_ ? 2 : 1); ++i) {
        C3D_RenderTargetClear(target_[i], C3D_CLEAR_ALL, 0x000000ff, 0);
        C3D_FrameDrawOn(target_[i]);
        C3D_BindProgram(&program_);
        C3D_SetAttrInfo(&attributes_);
        C3D_BufInfo *buffers = C3D_GetBufInfo();
        BufInfo_Init(buffers);
        BufInfo_Add(buffers, vertices_[slot_], sizeof(Vertex), 3, 0x210);
        C3D_CullFace(GPU_CULL_NONE);
        draw_layer(back_, back, back_count, false);
        draw_polygons(stereo_ ? (i ? 1.0f : -1.0f) * view.pixels / 200.0f : 0.0f, view.plane); // (far: the right eye's to the right)
        draw_layer(front_, front, front_count, true);
    }
    GSPGPU_FlushDataCache(vertices_[slot_], vertex_count_ * sizeof(Vertex));
    C3D_FrameEnd(0);
    stats.textures = unsigned(textures_.size()); stats.texture_kb = cache_bytes_ / 1024;
}
} // namespace n3ds
