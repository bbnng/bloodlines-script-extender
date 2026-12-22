#ifndef BLSE_HUD_D3D9_H
#define BLSE_HUD_D3D9_H
// Direct3D 9 anti-aliased HUD overlay renderer:
//   - 1 px Gouraud alpha-feathered shapes (lines, convex polygons, quad strips, circles, rings/arcs,
//     upright/rotated/rounded boxes with optional two-color gradients).
//   - A paged glyph atlas: each glyph (character, font, half-pixel phase) is rasterized once with GDI
//     at 2x and CLEARTYPE_NATURAL_QUALITY, downsampled to an alpha mask and packed into 1024x1024
//     A8R8G8B8 pages (at most 4; the least recently used page is cleared when all are full). Text is
//     a run of textured quads tinted by vertex color, so live numbers and long tables cost no GDI
//     work and no texture creation once their characters were seen.
//   - One textured triangle stream for everything: every atlas page has a white block, so shapes and
//     text on the same page go out in a single DrawPrimitiveUP; only a texture change (another page,
//     a sprite, the cursor) or a clip change flushes.
//   - Sprites: image files from the game's file system (PNG, BMP, JPG, GIF, TIFF through Windows
//     Imaging Component; TGA by BLSE), with mipmaps, kept in an LRU cache (64 images, 96 MB).
//   - Crisp 4x4 supersampled vector mouse pointer for cursor mode, drawn on top of everything.
// Everything is released on device loss, reset and engine restart. Pure-geometry builders, the glyph
// atlas (with a replaceable texture backend), text layout and image decoders are exposed so offline
// unit tests can verify them without a Direct3D device.
#include "draw_callbacks.h"
#include "hud_overlay.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
namespace blse {

// Transformed screen-space vertex with per-vertex D3DCOLOR (0xAARRGGBB).
struct HudD3D9ColorVertex {
    float x, y, z, rhw;
    std::uint32_t color;
};
// The same with texture coordinates (the overlay's single stream).
struct HudD3D9TexVertex {
    float x, y, z, rhw;
    std::uint32_t color;
    float u, v;
};

// Converts BLSE 0xRRGGBBAA + overlay opacity (0..255) to D3DCOLOR (0xAARRGGBB).
std::uint32_t hud_d3d9_color(std::uint32_t rgba, int opacity);
// Per-channel linear blend of two D3DCOLORs (t 0..1).
std::uint32_t hud_lerp_color(std::uint32_t a, std::uint32_t b, float t);

// ---- Pure-geometry anti-aliased shape builders (screen pixels, y down; -0.5px D3D9 offset applied)
void hud_aa_solid_rect(std::vector<HudD3D9ColorVertex>& out, float x0, float y0, float x1, float y1, std::uint32_t argb);
// An upright rectangle with a color per corner (top-left, top-right, bottom-right, bottom-left).
void hud_gradient_rect(std::vector<HudD3D9ColorVertex>& out, float x0, float y0, float x1, float y1, const std::uint32_t corners[4]);
void hud_aa_rect_border(std::vector<HudD3D9ColorVertex>& out, float x0, float y0, float x1, float y1, std::uint32_t argb);
void hud_aa_line(std::vector<HudD3D9ColorVertex>& out, float x0, float y0, float x1, float y1, float width, std::uint32_t argb);
void hud_aa_polyline(std::vector<HudD3D9ColorVertex>& out, const float* xy, int count, float width, std::uint32_t argb, bool closed);
void hud_aa_polygon_fill(std::vector<HudD3D9ColorVertex>& out, const float* xy, int count, std::uint32_t argb);
void hud_aa_strip_fill(std::vector<HudD3D9ColorVertex>& out, const float* xy, int count, std::uint32_t argb);
void hud_aa_circle_fill(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float radius, std::uint32_t argb);
void hud_aa_circle_border(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float radius, std::uint32_t argb);
void hud_aa_ring_fill(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float r_out, float r_in,
                      float start_deg, float end_deg, std::uint32_t argb);
void hud_aa_ring_border(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float r_out, float r_in,
                        float start_deg, float end_deg, std::uint32_t argb);
// The outline of a w x h rounded rectangle centred on the origin (radius clamped to half the smaller
// side; 0 = the 4 corners), clockwise on screen starting at the top-left corner, as x, y pairs.
void hud_rounded_rect_outline(float w, float h, float radius, std::vector<float>& out);
// A filled box (centre, size and corner radius in pixels, turned `degrees` clockwise) with a color per
// corner of the unturned box (top-left, top-right, bottom-right, bottom-left; a two-color gradient
// gives exact colors), anti-aliased by a 1 px feather.
void hud_aa_box_fill(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float w, float h, float radius, float degrees,
                     const std::uint32_t corners[4]);
// Its 1 px anti-aliased outline.
void hud_aa_box_border(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float w, float h, float radius, float degrees,
                       std::uint32_t argb);

// ---- Glyph atlas
// Where a glyph is in the atlas, and how it sits on the line: its top-left pixel is (ox, oy) from the
// pen (floor of the pen position, the line's top). w or h 0: nothing to draw (a space).
struct HudGlyph {
    int page = -1;
    int x = 0, y = 0, w = 0, h = 0;
    int ox = 0, oy = 0;
    int adv2 = 0; // advance in half pixels
};
// The atlas' textures. The atlas calls these on the main thread; a failed create or upload means the
// glyph is not drawn.
class HudGlyphAtlasBackend {
public:
    virtual ~HudGlyphAtlasBackend() = default;
    // A cleared page with a 4x4 white block at (0, 0).
    virtual bool create_page(int page, int size) = 0;
    // An alpha mask (w x h bytes, rows packed) into the page at (x, y).
    virtual bool upload(int page, int x, int y, int w, int h, const std::uint8_t* alpha) = 0;
    // Called before a full page is cleared for reuse: draw whatever still uses it.
    virtual void before_evict(int page) = 0;
    // Clears the page (keeping the white block).
    virtual void clear_page(int page) = 0;
};
// Shelf packing of rectangles into a square page with a 1-pixel gap; the white block is reserved.
class HudAtlasPacker {
public:
    explicit HudAtlasPacker(int size = 1024) : size_(size) { reset(); }
    void reset();
    bool place(int w, int h, int& x, int& y);
    int size() const { return size_; }
private:
    int size_;
    int x_ = 0, y_ = 0, row_h_ = 0;
};
class HudGlyphAtlas {
public:
    static constexpr int max_fonts = 256;
    HudGlyphAtlas(int page_size = 1024, int max_pages = 4);
    void set_backend(HudGlyphAtlasBackend* backend);
    // A font id (>= 1) for face ("" = Tahoma), size in pixels, weight and italic; 0 if invalid or
    // GDI cannot make it. GDI only the first time.
    // framed: glyphs with an empty pixel around them, for text drawn turned or smaller (smooth edges).
    int font(const std::string& face, int size, int weight, bool italic, bool framed = false);
    // The font's line height in pixels (the text height of hud_size).
    int line_height(int font) const;
    // A code point's advance in half pixels (GDI on first use, then cached).
    int advance2(int font, std::uint32_t cp);
    // The glyph for a code point at a half-pixel phase (0 or 1), rasterized and uploaded on first use.
    // Null if there is no backend or it failed.
    const HudGlyph* glyph(int font, std::uint32_t cp, int phase);
    // Makes the first page if there is none (shapes need its white block). False without a backend.
    bool ensure_page();
    // Marks a new frame (pages used now are the most recent).
    void next_frame() { ++frame_; }
    // Forgets every glyph and page (device loss); fonts and advances stay.
    void drop_pages();
    // Forgets everything (an engine restart, or tests).
    void reset();
    std::uint32_t generation() const { return generation_; }
    std::size_t glyph_count() const { return glyphs_.size() + ascii_glyph_count_; }
    int page_count() const { return static_cast<int>(pages_.size()); }
    std::size_t evictions() const { return evictions_; }
    std::size_t uploads() const { return uploads_; }
    std::size_t font_count() const { return fonts_.size(); }
    int page_size() const { return page_size_; }
private:
    // Direct-indexed O(1) cache for printable ASCII (32..127), eliminating per-character hash lookups.
    struct AsciiTable {
        int adv2[96];
        HudGlyph glyph[2][96];
        bool glyph_ok[2][96];
        AsciiTable() {
            for (int i = 0; i < 96; ++i) {
                adv2[i] = -1;
                glyph_ok[0][i] = false;
                glyph_ok[1][i] = false;
            }
        }
    };
    struct Font {
        std::string face; // lower case ("tahoma" for the default)
        std::string raw_face;
        int size, weight;
        bool italic, framed = false;
        int line_h;
        int height2;
        void* hfont = nullptr;
        std::uint32_t hfont_gen = 0;
        std::unique_ptr<AsciiTable> ascii;
    };
    struct Page {
        HudAtlasPacker packer;
        std::uint32_t last_used = 0;
        std::vector<std::uint64_t> keys;
    };
    int new_page();
    int evict_page();
    bool rasterize(Font& f, std::uint32_t cp, int phase, HudGlyph& g, std::vector<std::uint8_t>& alpha);
    int page_size_, max_pages_;
    HudGlyphAtlasBackend* backend_ = nullptr;
    std::vector<Font> fonts_;
    std::vector<Page> pages_;
    std::unordered_map<std::uint64_t, HudGlyph> glyphs_;
    std::unordered_map<std::uint64_t, int> advances_;
    std::size_t ascii_glyph_count_ = 0;
    std::vector<std::uint8_t> scratch_, glyph_alpha_;
    std::uint32_t frame_ = 1;
    std::uint32_t generation_ = 1;
    std::size_t evictions_ = 0, uploads_ = 0;
    int last_font_ = 0;
};
// The renderer's atlas (also used to measure text).
HudGlyphAtlas& hud_glyph_atlas();
// A glyph's 2x-supersampled alpha mask without the atlas (tests).
bool hud_rasterize_glyph_for_tests(std::uint32_t cp, const std::string& face, int size, int weight, bool italic, int phase,
                                   HudGlyph& glyph, std::vector<std::uint8_t>& alpha);

// ---- Text layout (HudTextLine defined in hud_overlay.h; shared by drawing and measuring)
// Breaks text into lines at line breaks and, with max_width2 > 0 (half pixels), after the last space
// that fits (else before the character that does not fit; at least one character per line).
// `lines` is reused (no allocation once it is large enough). Returns the widest line in half pixels.
int hud_layout_text(HudGlyphAtlas& atlas, int font, const wchar_t* text, int length, int max_width2, std::vector<HudTextLine>& lines);
// A block's size in pixels: the widest line, and the line height plus (lines - 1) line advances.
int hud_line_advance(int line_h, float line_spacing);
bool hud_measure_text_px(const std::wstring& text, const std::string& face, int size, int weight, bool italic, int max_width_px,
                         float line_spacing, int& w, int& h, int* line_count);

// ---- Image files (sprites)
// Decodes PNG, BMP, JPG, GIF, TIFF (Windows Imaging Component) or TGA (uncompressed or RLE; 8, 24 or
// 32 bits) into straight-alpha BGRA pixels (0xAARRGGBB), top row first. At most 4096 x 4096.
bool hud_decode_image(const unsigned char* data, std::size_t size, int& w, int& h, std::vector<std::uint32_t>& pixels);
// The next smaller mip level (alpha-weighted 2x2 box filter; odd sizes keep their last row/column).
void hud_mip_down(const std::vector<std::uint32_t>& src, int w, int h, std::vector<std::uint32_t>& dst, int& dw, int& dh);
// An image file's size in pixels, read through the game's file system (cached). False if missing or
// not an image.
bool hud_image_file_size(const char* path, int& w, int& h);
// Reads an image file now and decodes it on another thread; it becomes a texture in one of the next
// drawn frames. True if it is under way, prepared or already loaded.
bool hud_prepare_image_file(const char* path);
// How many prepared images wait to become textures (wait: finishes the decoding first; for tests).
std::size_t hud_prepared_images(bool wait);

// ---- Active D3D9 overlay pass
struct HudD3D9Pass {
    void* device = nullptr;
    int wide = 0, tall = 0;
    D3D9SavedState saved = {};
    bool active = false;
    bool mode_textured = false; // the device's current fixed-function setup
    std::vector<HudD3D9ColorVertex> verts;  // shapes not yet committed to the stream
    std::vector<HudD3D9TexVertex> stream;   // queued textured triangles for `texture`
    void* texture = nullptr;                 // the stream's texture
    int sampler = 0;                         // 0 point (atlas, cursor), 1 linear with mipmaps (sprites)
    void* device_texture = nullptr;          // texture currently bound on the D3D9 device
    int device_sampler = -1;                 // sampler currently set on the D3D9 device
    bool vb_bound = false;                   // dynamic vertex buffer currently bound on stream 0
    float white_u = 0, white_v = 0;          // the white texel when `texture` is an atlas page
    bool texture_is_page = false;
    bool clip_on = false;                    // the element's clip rectangle (pixels)
    int clip[4] = {0, 0, 0, 0};
    bool scissor_on = false;                 // the device's scissor state
    int scissor[4] = {0, 0, 0, 0};
    std::size_t draw_calls = 0;              // this pass' DrawPrimitiveUP calls (tests, blse_debug)
};

// Opens a D3D9 drawing pass: flushes the game's buffered VGUI quads, saves device state, and sets
// up 2D alpha-blended state. False if device is null or state could not be saved.
bool hud_d3d9_begin(void* device, int screen_w, int screen_h, HudD3D9Pass& pass);
// Flushes queued vertices and restores the saved D3D9 device state.
void hud_d3d9_end(HudD3D9Pass& pass);
// The clip rectangle for the following elements, in pixels (on false: none).
void hud_d3d9_set_clip(HudD3D9Pass& pass, bool on, int x0, int y0, int x1, int y1);

// Draws one HUD element into an open pass (box, line, polygon/strip, circle, ring, text, input,
// sprite). Returns false if the element could not be drawn in D3D9 so the caller can fall back to
// VGUI for that element.
bool hud_d3d9_draw_element(HudD3D9Pass& pass, HudElement& e, int opacity);

// Draws BLSE's crisp 4x4 supersampled vector cursor at screen pixels (x, y) into an already-open
// D3D9 pass (zero extra state block when no after-overlay plugin callbacks exist).
bool hud_d3d9_draw_cursor_in_pass(HudD3D9Pass& pass, float x, float y, int opacity);
// Draws BLSE's crisp 4x4 supersampled vector cursor at screen pixels (x, y) in its own short
// D3D9 pass (flush -> save -> draw -> restore). False if D3D9 is unavailable or drawing failed.
bool hud_d3d9_draw_cursor(void* device, int screen_w, int screen_h, float x, float y, int opacity);

// Releases all D3D9 textures (atlas pages, sprites, cursor) on device loss, reset, or engine restart.
void hud_d3d9_release_resources();

// Cached D3D9 textures (atlas pages, sprites, cursor) and GDI fonts, for blse_debug.
void hud_d3d9_resource_counts(std::size_t& textures, std::size_t& fonts);

// Offline test helper: a whole string rasterized at 2x (as one line) without a Direct3D device.
bool hud_d3d9_rasterize_text_for_tests(const std::wstring& text, const std::string& face, int size, int weight, bool italic,
                                       int& out_w, int& out_h, int& text_w, int& text_h, std::vector<std::uint8_t>& alpha);

}
#endif
