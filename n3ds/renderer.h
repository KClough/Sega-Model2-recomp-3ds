// Stereo: each eye draws the same vertices, the shader moving a point at distance w sideways by
// pixels * (1 - plane / w): none at the plane, up to `pixels` each side at the horizon. Windows (the board's layers of
// polygons) at a single distance are overlays (the rev needle, the mirror's frame) and stay on the screen, as the tiles do.
// Smoothing: drawn at twice the height and averaged down by the display transfer; without stereo in the screen's
// 800-pixel mode, which gives the width real detail.
// Widescreen: a picture with a horizon fills all 400 pixels (the geometrizer keeps kWideMargin board pixels more each
// side); the race's times, position and speedometer blocks of the front tile layer move out to the edges, with the
// needle's window. Pictures without a horizon (menus) stay 4:3.
// The picture on the New 3DS's GPU (citro3d): the back tile layers, the game's polygons, the front tile layers,
// 496 x 384 shown 4:3 (320 x 240) in the middle of the top screen.
//
// Textures: a Model 2 texel is a 4-bit index into luma RAM; its luma, the polygon's light and colour go through
// the colour translation table (a row of 64 per channel and level 0-31), then the board's output curve
// (x - 64) * 255 / 191. The rows are of two kinds. Most are brightness ramps from black: such a texture holds its
// texels' place on the ramp (L8; LA8 with see-through texels; the ramp's shape is that of the colour's brightest
// channel) and the vertex colour is the polygon's colour at its light, the ramp's top. Some (Sega Rally: 1, 7, 9,
// 11, 19...) are 16-colour palettes (the sky, signs, people): those textures hold the colours (RGB565 / RGBA5551).
// Fades move every row towards one colour: the texture environment interpolates between "bottom" (where black
// is now) and the vertex colour, then applies the output curve; the textures stay as made from the unfaded rows.
// Order: the game's, as one depth per polygon (rt::Geo::depths), so polygons are drawn by texture. Checkered ones
// (half see-through: shadows, glass) are blended last, testing depth without writing it.
#pragma once
#include "runtime/board/game_loop.h"
#include "render/texel_index.h"
#include <3ds.h>
#include <citro3d.h>
#include <unordered_map>
#include <vector>

namespace n3ds {
class Renderer {
public:
    Renderer();
    struct View { float pixels = 0, plane = 4; bool smooth = true, wide = true; float bias = 0; };
    static constexpr int kWideMargin = 62; // 40 screen pixels // pixels 0: no stereo
    void draw(rt::Video &video, rt::Geo &geo, const View &view);
    struct Stats { unsigned polys = 0, batches = 0, built = 0, textures = 0, texture_kb = 0, evicted = 0, dropped = 0; } stats;
private:
    struct Vertex { float x, y, z, w, u, v; u32 colour; };
    struct Texture { C3D_Tex tex; float u_scale, v_scale; bool clear, ready; u64 hash; u32 generation; u32 w, h, bx, by, sheet, colour, luma, rows, bytes, used; };
    enum Kind : u8 { Flat, Textured, Cutout, CheckerFlat, CheckerTextured };
    struct Batch { Kind kind; int clip; u8 window; Texture *texture; u32 count, first; };
    struct Clip { int l, t, r, b, full; }; // full: as wide as the board's picture
    static constexpr u32 kMaxVertices = 24000, kMaxIndices = 48000, kCacheBytes = 27u << 18, kSide = 512;

    Texture *texture_for(const rt::GeoPoly &p, const rt::VideoMem &mem);
    bool make_room();
    void decode(Texture &t, const rt::GeoPoly &p, const rt::VideoMem &mem);
    void read_rows(const rt::VideoMem &mem, u64 generation);
    u32 rows_of(u32 colour) const;
    void layer(C3D_Tex &tex, const std::vector<u16> &pixels, GX_TRANSFER_FORMAT format);
    void environment(Kind kind);
    u32 quads(const std::vector<u16> *front, bool wide); // a tile layer's vertices (front: in its movable blocks)
    void draw_layer(C3D_Tex &tex, u32 first, u32 count, bool cutout);
    void polygons(rt::Video &video, rt::Geo &geo);      // their vertices, indices and batches
    void draw_polygons(float shift, float plane);
    void set_mode(bool stereo, bool smooth);

    DVLB_s *shader_; shaderProgram_s program_; int eye_;
    C3D_AttrInfo attributes_;
    C3D_RenderTarget *target_[2] = {}; bool stereo_ = false, smooth_ = false; // (left eye or the whole, right eye)
    struct Range { float lo, hi, x0, x1, y0, y1; } range_[256];         // each window's nearest and farthest w, and place
    static bool needle(const Range &r);
    bool horizon_ = false, wide_ = false, race_ = false, blocks_[3] = {}; u64 blocks_generation_ = ~0ull; // blocks_: which may move
    C3D_Tex back_, front_;
    u64 back_generation_ = ~0ull, front_generation_ = ~0ull;
    Vertex *vertices_[2]; u16 *indices_[2]; int slot_ = 0; u32 vertex_count_ = 0;
    std::unordered_map<u64, Texture> textures_; u32 cache_bytes_ = 0, picture_ = 0;
    std::vector<Batch> batches_; std::vector<Clip> clips_; std::vector<std::pair<u16, u16>> refs_; // batch, first vertex
    std::vector<u8> sizes_, scratch_;
    u32 bottom_ = 0, white_ = 0; float bias_ = 0;
    u8 rows_[3][32][64] = {}; u32 row_hash_[3][32] = {}; bool palette_[3][32] = {}; // the rows, unfaded; which are palettes
    bool rows_read_ = false; u64 colours_ = ~0ull; int steady_ = 0; // the colour table's generation, pictures since it moved
};
} // namespace n3ds
