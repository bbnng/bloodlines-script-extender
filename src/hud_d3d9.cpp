#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "hud_d3d9.h"
#include "hud_overlay.h"
#include "fx_screen.h"
#include "game_files.h"
#include "screen_capture.h"
#include "log.h"
#include <windows.h>
#include <d3d9.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <atomic>
#include <memory>
#include <vector>

#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace blse {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr DWORD kFvfColor = D3DFVF_XYZRHW | D3DFVF_DIFFUSE;
constexpr DWORD kFvfTex = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;
constexpr int kTextScale = 2;
constexpr int kMaxTextBitmapW = 2048;
constexpr int kMaxTextBitmapH = 256;
constexpr std::size_t kMaxCachedFonts = 64;
constexpr std::size_t kMaxAdvances = 65536;
constexpr std::size_t kMaxSprites = 64;
constexpr std::size_t kMaxSpriteBytes = 128u * 1024u * 1024u;
constexpr std::size_t kMaxImageFileBytes = 32u * 1024u * 1024u;
constexpr int kMaxImageSide = 4096;

using TexVertex = HudD3D9TexVertex;

inline HudD3D9ColorVertex make_v(float x, float y, std::uint32_t color) {
    return {x - 0.5f, y - 0.5f, 0.0f, 1.0f, color};
}

inline void push_tri(std::vector<HudD3D9ColorVertex>& out, const HudD3D9ColorVertex& a, const HudD3D9ColorVertex& b,
                     const HudD3D9ColorVertex& c) {
    out.push_back(a);
    out.push_back(b);
    out.push_back(c);
}

inline void push_quad(std::vector<HudD3D9ColorVertex>& out, const HudD3D9ColorVertex& a, const HudD3D9ColorVertex& b,
                      const HudD3D9ColorVertex& c, const HudD3D9ColorVertex& d) {
    out.push_back(a);
    out.push_back(b);
    out.push_back(c);
    out.push_back(a);
    out.push_back(c);
    out.push_back(d);
}

inline std::uint32_t clear_color(std::uint32_t argb) { return argb & 0x00FFFFFFu; }

int circle_segments(float radius_px, float span_deg) {
    const float abs_span = std::fabs(span_deg);
    const float frac = abs_span >= 360.0f ? 1.0f : abs_span / 360.0f;
    const int full = std::max(24, std::min(128, static_cast<int>(std::ceil(radius_px * 0.75f)) + 16));
    return std::max(4, static_cast<int>(std::ceil(full * frac)));
}

// Computes a clamped miter offset vector for perpendicular shift 1.0 given two unit outward edge normals.
void miter_vector(float n0x, float n0y, float n1x, float n1y, float& mx, float& my) {
    const float sx = n0x + n1x, sy = n0y + n1y;
    const float denom = 1.0f + n0x * n1x + n0y * n1y;
    if (denom > 0.16f) {
        mx = sx / denom;
        my = sy / denom;
        const float len2 = mx * mx + my * my;
        constexpr float kMaxMiter = 2.5f;
        if (len2 > kMaxMiter * kMaxMiter) {
            const float inv = kMaxMiter / std::sqrt(len2);
            mx *= inv;
            my *= inv;
        }
    } else {
        // Near 180-degree reversal: average normal direction, unit length.
        const float len = std::sqrt(sx * sx + sy * sy);
        if (len > 1e-4f) {
            mx = sx / len;
            my = sy / len;
        } else {
            mx = n1x;
            my = n1y;
        }
    }
}

// The code point at text[i] (a surrogate pair counts once) and how many UTF-16 units it takes.
inline std::uint32_t code_point(const wchar_t* text, int length, int i, int& units) {
    const wchar_t c = text[i];
    if (c >= 0xD800 && c <= 0xDBFF && i + 1 < length && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
        units = 2;
        return 0x10000u + ((static_cast<std::uint32_t>(c) - 0xD800u) << 10) + (static_cast<std::uint32_t>(text[i + 1]) - 0xDC00u);
    }
    units = 1;
    return static_cast<std::uint32_t>(c);
}

// ================================================================ 2x supersampled GDI text

// Precomputed contrast-lift LUT for 2x2 ClearType RGB subpixel downsampling (sum in 0..3060).
const std::uint8_t* gamma_lut() {
    static std::uint8_t lut[4 * 3 * 255 + 1];
    static bool built = false;
    if (!built) {
        lut[0] = 0;
        constexpr float inv_max = 1.0f / (4.0f * 3.0f * 255.0f);
        constexpr float inv_gamma = 1.0f / 1.35f;
        for (int s = 1; s <= 4 * 3 * 255; ++s) {
            const float lin = static_cast<float>(s) * inv_max;
            const int a = static_cast<int>(std::pow(lin, inv_gamma) * 255.0f + 0.5f);
            lut[s] = static_cast<std::uint8_t>(a > 255 ? 255 : a);
        }
        built = true;
    }
    return lut;
}

std::string lower_ascii(const std::string& s) {
    std::string r = s;
    for (char& c : r)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return r;
}

bool face_equals_norm(const std::string& raw, const std::string& norm) {
    if (raw.empty()) return norm == "tahoma";
    if (raw.size() != norm.size()) return false;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != norm[i]) return false;
    }
    return true;
}

bool path_equals_key(const std::string& raw, const std::string& key) {
    if (raw.size() != key.size()) return false;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        else if (c == '\\') c = '/';
        if (c != key[i]) return false;
    }
    return true;
}

std::wstring widen_face(const std::string& face) {
    if (face.empty()) return L"Tahoma";
    const int n = MultiByteToWideChar(CP_UTF8, 0, face.data(), static_cast<int>(face.size()), nullptr, 0);
    if (n <= 0) return L"Tahoma";
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, face.data(), static_cast<int>(face.size()), &w[0], n);
    return w;
}

struct FontKey {
    std::string face;
    int px2;
    int weight;
    bool italic;
    bool operator<(const FontKey& o) const {
        if (px2 != o.px2) return px2 < o.px2;
        if (weight != o.weight) return weight < o.weight;
        if (italic != o.italic) return italic < o.italic;
        return face < o.face;
    }
};

struct GdiTextSurface {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ orig_bmp = nullptr;
    HGDIOBJ orig_font = nullptr;
    std::uint32_t* bits = nullptr;
    int w = 0, h = 0;

    bool ensure(int nw, int nh) {
        if (nw <= w && nh <= h && dc && bmp && bits) return true;
        if (!dc) {
            dc = CreateCompatibleDC(nullptr);
            if (!dc) return false;
            orig_font = GetCurrentObject(dc, OBJ_FONT);
        }
        const int want_w = std::max(nw, w), want_h = std::max(nh, h);
        if (bmp) {
            SelectObject(dc, orig_bmp);
            DeleteObject(bmp);
            bmp = nullptr;
        }
        bits = nullptr;
        w = h = 0;
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = want_w;
        bi.bmiHeader.biHeight = -want_h; // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* p = nullptr;
        bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
        if (!bmp || !p) {
            if (bmp) DeleteObject(bmp);
            bmp = nullptr;
            return false;
        }
        const HGDIOBJ prev = SelectObject(dc, bmp);
        if (!orig_bmp) orig_bmp = prev;
        bits = static_cast<std::uint32_t*>(p);
        w = want_w;
        h = want_h;
        return true;
    }

    void restore_font() {
        if (dc && orig_font) SelectObject(dc, orig_font);
    }
};

GdiTextSurface& gdi_surface() {
    static GdiTextSurface s;
    return s;
}

std::map<FontKey, HFONT>& gdi_font_cache() {
    static std::map<FontKey, HFONT> cache;
    return cache;
}

std::uint32_t g_gdi_font_gen = 1;

HFONT gdi_font_2x(const std::string& face, int size, int weight, bool italic) {
    auto& cache = gdi_font_cache();
    const std::string norm = face.empty() ? std::string("tahoma") : lower_ascii(face);
    const int px2 = std::max(4, size * kTextScale);
    const FontKey key{norm, px2, weight, italic};
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    if (cache.size() >= kMaxCachedFonts) {
        gdi_surface().restore_font();
        for (auto& kv : cache)
            if (kv.second) DeleteObject(kv.second);
        cache.clear();
        ++g_gdi_font_gen;
    }
    const std::wstring wface = widen_face(face);
    // Positive height matches cell height (tmHeight == px2), matching VGUI's AddGlyphSetToFont
    // sizing so existing mods' hud_size boxes and input frames align identically.
    HFONT f = CreateFontW(px2, 0, 0, 0, weight, italic ? TRUE : FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                          CLIP_DEFAULT_PRECIS, CLEARTYPE_NATURAL_QUALITY, DEFAULT_PITCH | FF_DONTCARE, wface.c_str());
    if (!f) return static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    cache[key] = f;
    return f;
}

// 2x2 box downsample of white-on-black ClearType text (RGB sums through the contrast LUT) into alpha.
// Optionally computes the tight non-zero bounding box in the same pass.
void downsample_2x(const std::uint32_t* bits, int stride, int w2, int h2, int w1, int h1, std::uint8_t* dst,
                   int* bx0_out = nullptr, int* by0_out = nullptr, int* bx1_out = nullptr, int* by1_out = nullptr) {
    const std::uint8_t* lut = gamma_lut();
    auto rgb_sum = [](std::uint32_t p) -> int {
        return static_cast<int>((p >> 16) & 0xFF) + static_cast<int>((p >> 8) & 0xFF) + static_cast<int>(p & 0xFF);
    };
    int bx0 = w1, by0 = h1, bx1 = -1, by1 = -1;
    for (int j = 0; j < h1; ++j) {
        const int y0 = j * 2;
        const int y1 = std::min(y0 + 1, h2 - 1);
        const std::uint32_t* row0 = bits + static_cast<std::size_t>(y0) * stride;
        const std::uint32_t* row1 = bits + static_cast<std::size_t>(y1) * stride;
        std::uint8_t* out = dst + static_cast<std::size_t>(j) * w1;
        for (int i = 0; i < w1; ++i) {
            const int x0 = i * 2;
            const int x1 = std::min(x0 + 1, w2 - 1);
            const std::uint32_t p00 = row0[x0], p01 = row0[x1], p10 = row1[x0], p11 = row1[x1];
            if (!((p00 | p01 | p10 | p11) & 0x00FFFFFFu)) {
                out[i] = 0;
                continue;
            }
            const int sum = rgb_sum(p00) + rgb_sum(p01) + rgb_sum(p10) + rgb_sum(p11);
            const std::uint8_t a = sum > 0 ? lut[sum] : 0;
            out[i] = a;
            if (a) {
                if (i < bx0) bx0 = i;
                if (i > bx1) bx1 = i;
                if (j < by0) by0 = j;
                if (j > by1) by1 = j;
            }
        }
    }
    if (bx0_out) *bx0_out = bx0;
    if (by0_out) *by0_out = by0;
    if (bx1_out) *bx1_out = bx1;
    if (by1_out) *by1_out = by1;
}

struct RasterText {
    int w = 0, h = 0;
    int text_w = 0, text_h = 0;
    std::vector<std::uint8_t> alpha;
};

// A whole line rasterized at 2x (tests; the renderer draws glyph by glyph from the atlas).
bool rasterize_text_2x(const std::wstring& text, const std::string& face, int size, int weight, bool italic, RasterText& out) {
    out = {};
    if (text.empty() || size <= 0) return false;
    GdiTextSurface& ts = gdi_surface();
    if (!ts.ensure(32, 32)) return false;
    HFONT f = gdi_font_2x(face, size, weight, italic);
    SelectObject(ts.dc, f);
    SIZE sz = {};
    if (!GetTextExtentPoint32W(ts.dc, text.c_str(), static_cast<int>(text.size()), &sz) || sz.cx <= 0 || sz.cy <= 0) return false;
    const int pad2 = 2;
    const int italic_extra = italic ? std::max(4, size / 2) : 2;
    const int w2 = std::min(kMaxTextBitmapW * kTextScale, std::max(2, static_cast<int>(sz.cx) + pad2 * 2 + italic_extra));
    const int h2 = std::min(kMaxTextBitmapH * kTextScale, std::max(2, static_cast<int>(sz.cy) + pad2 * 2));
    if (!ts.ensure(w2, h2)) return false;
    for (int j = 0; j < h2; ++j)
        std::memset(ts.bits + static_cast<std::size_t>(j) * ts.w, 0, static_cast<std::size_t>(w2) * sizeof(std::uint32_t));
    SelectObject(ts.dc, f);
    SetBkMode(ts.dc, TRANSPARENT);
    SetTextColor(ts.dc, RGB(255, 255, 255));
    RECT r = {pad2, pad2, w2, h2};
    DrawTextW(ts.dc, text.c_str(), static_cast<int>(text.size()), &r, DT_SINGLELINE | DT_TOP | DT_NOPREFIX | DT_NOCLIP | DT_LEFT);
    GdiFlush();
    out.w = (w2 + 1) / kTextScale;
    out.h = (h2 + 1) / kTextScale;
    out.text_w = (static_cast<int>(sz.cx) + 1) / kTextScale;
    out.text_h = (static_cast<int>(sz.cy) + 1) / kTextScale;
    out.alpha.assign(static_cast<std::size_t>(out.w) * out.h, 0);
    downsample_2x(ts.bits, ts.w, w2, h2, out.w, out.h, out.alpha.data());
    return true;
}

std::uint64_t glyph_key(int font, std::uint32_t cp, int phase) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(font)) << 32) | (static_cast<std::uint64_t>(phase & 1) << 31) |
           (cp & 0x7FFFFFFFu);
}

// One code point as UTF-16.
int to_utf16(std::uint32_t cp, wchar_t (&s)[2]) {
    if (cp >= 0x10000u && cp <= 0x10FFFFu) {
        const std::uint32_t v = cp - 0x10000u;
        s[0] = static_cast<wchar_t>(0xD800u + (v >> 10));
        s[1] = static_cast<wchar_t>(0xDC00u + (v & 0x3FFu));
        return 2;
    }
    s[0] = static_cast<wchar_t>(cp);
    s[1] = 0;
    return 1;
}

} // namespace

// ================================================================ Glyph atlas

void HudAtlasPacker::reset() {
    x_ = y_ = row_h_ = 0;
    int x = 0, y = 0;
    place(4, 4, x, y); // the white block for shapes
}

bool HudAtlasPacker::place(int w, int h, int& x, int& y) {
    if (w <= 0 || h <= 0 || w > size_ || h > size_) return false;
    if (x_ + w > size_) {
        y_ += row_h_ + 1;
        x_ = 0;
        row_h_ = 0;
    }
    if (y_ + h > size_) return false;
    x = x_;
    y = y_;
    x_ += w + 1;
    if (h > row_h_) row_h_ = h;
    return true;
}

HudGlyphAtlas::HudGlyphAtlas(int page_size, int max_pages)
    : page_size_(page_size < 64 ? 64 : page_size), max_pages_(max_pages < 1 ? 1 : max_pages) {}

void HudGlyphAtlas::set_backend(HudGlyphAtlasBackend* backend) {
    if (backend_ != backend) drop_pages();
    backend_ = backend;
}

int HudGlyphAtlas::font(const std::string& face, int size, int weight, bool italic, bool framed) {
    if (size < 1 || size > 256 || weight < 1 || weight > 1000 || face.size() > 63) return 0;
    auto same = [&](const Font& f) { return f.size == size && f.weight == weight && f.italic == italic && f.framed == framed && face_equals_norm(face, f.face); };
    if (last_font_ > 0 && last_font_ <= static_cast<int>(fonts_.size()) && same(fonts_[static_cast<std::size_t>(last_font_ - 1)]))
        return last_font_;
    for (std::size_t i = 0; i < fonts_.size(); ++i)
        if (same(fonts_[i])) return last_font_ = static_cast<int>(i + 1);
    const std::string norm = face.empty() ? std::string("tahoma") : lower_ascii(face);
    if (fonts_.size() >= static_cast<std::size_t>(max_fonts)) reset(); // ids are reused: glyphs and advances go too
    GdiTextSurface& ts = gdi_surface();
    if (!ts.ensure(16, 16)) return 0;
    HFONT hf = gdi_font_2x(face, size, weight, italic);
    SelectObject(ts.dc, hf);
    TEXTMETRICW tm = {};
    if (!GetTextMetricsW(ts.dc, &tm) || tm.tmHeight <= 0) return 0;
    Font f;
    f.face = norm;
    f.raw_face = face;
    f.size = size;
    f.weight = weight;
    f.italic = italic;
    f.framed = framed;
    f.height2 = static_cast<int>(tm.tmHeight);
    f.line_h = (f.height2 + 1) / kTextScale;
    f.hfont = hf;
    f.hfont_gen = g_gdi_font_gen;
    fonts_.push_back(std::move(f));
    return last_font_ = static_cast<int>(fonts_.size());
}

int HudGlyphAtlas::line_height(int font) const {
    return font > 0 && font <= static_cast<int>(fonts_.size()) ? fonts_[static_cast<std::size_t>(font - 1)].line_h : 0;
}

int HudGlyphAtlas::advance2(int font, std::uint32_t cp) {
    if (font <= 0 || font > static_cast<int>(fonts_.size()) || cp < 32) return 0;
    Font& f = fonts_[static_cast<std::size_t>(font - 1)];
    if (cp < 128) {
        if (f.ascii) {
            const int cached = f.ascii->adv2[cp - 32];
            if (cached >= 0) return cached;
        }
        GdiTextSurface& ts = gdi_surface();
        int adv = 0;
        if (ts.ensure(16, 16)) {
            if (!f.hfont || f.hfont_gen != g_gdi_font_gen) {
                f.hfont = gdi_font_2x(f.raw_face, f.size, f.weight, f.italic);
                f.hfont_gen = g_gdi_font_gen;
            }
            SelectObject(ts.dc, static_cast<HFONT>(f.hfont));
            wchar_t s[2] = {static_cast<wchar_t>(cp), 0};
            SIZE sz = {};
            if (GetTextExtentPoint32W(ts.dc, s, 1, &sz) && sz.cx > 0) adv = static_cast<int>(sz.cx);
        }
        if (!f.ascii) f.ascii.reset(new AsciiTable());
        f.ascii->adv2[cp - 32] = adv;
        return adv;
    }
    const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(font)) << 32) | cp;
    const auto it = advances_.find(key);
    if (it != advances_.end()) return it->second;
    GdiTextSurface& ts = gdi_surface();
    int adv = 0;
    if (ts.ensure(16, 16)) {
        if (!f.hfont || f.hfont_gen != g_gdi_font_gen) {
            f.hfont = gdi_font_2x(f.raw_face, f.size, f.weight, f.italic);
            f.hfont_gen = g_gdi_font_gen;
        }
        SelectObject(ts.dc, static_cast<HFONT>(f.hfont));
        wchar_t s[2];
        const int n = to_utf16(cp, s);
        SIZE sz = {};
        if (GetTextExtentPoint32W(ts.dc, s, n, &sz) && sz.cx > 0) adv = static_cast<int>(sz.cx);
    }
    if (advances_.size() >= kMaxAdvances) advances_.clear();
    advances_[key] = adv;
    return adv;
}

bool HudGlyphAtlas::rasterize(Font& f, std::uint32_t cp, int phase, HudGlyph& g, std::vector<std::uint8_t>& alpha) {
    g = HudGlyph();
    alpha.clear();
    GdiTextSurface& ts = gdi_surface();
    if (!ts.ensure(16, 16)) return false;
    if (!f.hfont || f.hfont_gen != g_gdi_font_gen) {
        f.hfont = gdi_font_2x(f.raw_face, f.size, f.weight, f.italic);
        f.hfont_gen = g_gdi_font_gen;
    }
    HFONT hf = static_cast<HFONT>(f.hfont);
    SelectObject(ts.dc, hf);
    wchar_t s[2];
    const int n = to_utf16(cp, s);
    SIZE sz = {};
    if (!GetTextExtentPoint32W(ts.dc, s, n, &sz)) return false;
    g.adv2 = sz.cx > 0 ? static_cast<int>(sz.cx) : 0;
    // An even margin on both sides (overhangs, italics) and 2 half pixels above, as the line renderer.
    const int margin2 = ((f.size + 1) & ~1) + 4;
    int w2 = g.adv2 + 2 * margin2 + 2;
    int h2 = f.height2 + 4;
    w2 += w2 & 1;
    h2 += h2 & 1;
    if (w2 > kMaxTextBitmapW * kTextScale || h2 > kMaxTextBitmapH * kTextScale) return false;
    if (!ts.ensure(w2, h2)) return false;
    for (int j = 0; j < h2; ++j)
        std::memset(ts.bits + static_cast<std::size_t>(j) * ts.w, 0, static_cast<std::size_t>(w2) * sizeof(std::uint32_t));
    SelectObject(ts.dc, hf);
    SetBkMode(ts.dc, TRANSPARENT);
    SetTextColor(ts.dc, RGB(255, 255, 255));
    SetTextAlign(ts.dc, TA_LEFT | TA_TOP | TA_NOUPDATECP);
    ExtTextOutW(ts.dc, margin2 + (phase & 1), 2, 0, nullptr, s, static_cast<UINT>(n), nullptr);
    GdiFlush();
    const int w1 = w2 / kTextScale, h1 = h2 / kTextScale;
    scratch_.assign(static_cast<std::size_t>(w1) * h1, 0);
    int bx0 = w1, by0 = h1, bx1 = -1, by1 = -1;
    downsample_2x(ts.bits, ts.w, w2, h2, w1, h1, scratch_.data(), &bx0, &by0, &bx1, &by1);
    if (bx1 < 0) return true; // nothing drawn (a space)
    g.w = bx1 - bx0 + 1;
    g.h = by1 - by0 + 1;
    g.ox = bx0 - margin2 / kTextScale;
    g.oy = by0 - 1;
    alpha.resize(static_cast<std::size_t>(g.w) * g.h);
    for (int j = 0; j < g.h; ++j)
        std::memcpy(alpha.data() + static_cast<std::size_t>(j) * g.w, scratch_.data() + static_cast<std::size_t>(by0 + j) * w1 + bx0,
                    static_cast<std::size_t>(g.w));
    if (f.framed) {
        const int w = g.w + 2, h = g.h + 2;
        std::vector<std::uint8_t> framed(static_cast<std::size_t>(w) * h, 0);
        for (int j = 0; j < g.h; ++j)
            std::memcpy(framed.data() + static_cast<std::size_t>(j + 1) * w + 1, alpha.data() + static_cast<std::size_t>(j) * g.w, static_cast<std::size_t>(g.w));
        alpha.swap(framed);
        g.w = w; g.h = h;
        --g.ox; --g.oy;
    }
    return true;
}

int HudGlyphAtlas::new_page() {
    if (!backend_ || static_cast<int>(pages_.size()) >= max_pages_) return -1;
    const int index = static_cast<int>(pages_.size());
    if (!backend_->create_page(index, page_size_)) return -1;
    Page p;
    p.packer = HudAtlasPacker(page_size_);
    p.last_used = frame_;
    pages_.push_back(std::move(p));
    return index;
}

int HudGlyphAtlas::evict_page() {
    if (pages_.empty() || !backend_) return -1;
    int victim = 0;
    for (int i = 1; i < static_cast<int>(pages_.size()); ++i)
        if (pages_[static_cast<std::size_t>(i)].last_used < pages_[static_cast<std::size_t>(victim)].last_used) victim = i;
    backend_->before_evict(victim);
    Page& p = pages_[static_cast<std::size_t>(victim)];
    for (const std::uint64_t k : p.keys) {
        const std::uint32_t f_id = static_cast<std::uint32_t>(k >> 32);
        const int ph = static_cast<int>((k >> 31) & 1u);
        const std::uint32_t cp = static_cast<std::uint32_t>(k & 0x7FFFFFFFu);
        if (cp >= 32 && cp < 128 && f_id >= 1 && f_id <= fonts_.size()) {
            Font& f = fonts_[static_cast<std::size_t>(f_id - 1)];
            if (f.ascii && f.ascii->glyph_ok[ph][cp - 32]) {
                f.ascii->glyph_ok[ph][cp - 32] = false;
                if (ascii_glyph_count_ > 0) --ascii_glyph_count_;
            }
        } else {
            glyphs_.erase(k);
        }
    }
    p.keys.clear();
    p.packer.reset();
    p.last_used = frame_;
    backend_->clear_page(victim);
    ++evictions_;
    return victim;
}

const HudGlyph* HudGlyphAtlas::glyph(int font, std::uint32_t cp, int phase) {
    if (!backend_ || font <= 0 || font > static_cast<int>(fonts_.size())) return nullptr;
    Font& f = fonts_[static_cast<std::size_t>(font - 1)];
    const int ph = phase & 1;
    const bool is_ascii = cp >= 32 && cp < 128;
    if (is_ascii && f.ascii && f.ascii->glyph_ok[ph][cp - 32]) {
        const HudGlyph& cached = f.ascii->glyph[ph][cp - 32];
        if (cached.page >= 0) {
            Page& pg = pages_[static_cast<std::size_t>(cached.page)];
            if (pg.last_used != frame_) pg.last_used = frame_;
        }
        return &cached;
    }
    const std::uint64_t key = glyph_key(font, cp, ph);
    if (!is_ascii) {
        auto it = glyphs_.find(key);
        if (it != glyphs_.end()) {
            if (it->second.page >= 0) {
                Page& pg = pages_[static_cast<std::size_t>(it->second.page)];
                if (pg.last_used != frame_) pg.last_used = frame_;
            }
            return &it->second;
        }
    }
    HudGlyph g;
    if (!rasterize(f, cp, ph, g, glyph_alpha_)) return nullptr;
    if (g.w > 0 && g.h > 0) {
        if (g.w > page_size_ - 2 || g.h > page_size_ - 2) return nullptr;
        int page = pages_.empty() ? -1 : static_cast<int>(pages_.size()) - 1;
        int x = 0, y = 0;
        bool placed = page >= 0 && pages_[static_cast<std::size_t>(page)].packer.place(g.w, g.h, x, y);
        if (!placed) {
            // Earlier pages may still have room in their last row; then a new page; then the oldest one.
            for (int i = 0; i + 1 < static_cast<int>(pages_.size()) && !placed; ++i)
                if (pages_[static_cast<std::size_t>(i)].packer.place(g.w, g.h, x, y)) { page = i; placed = true; }
        }
        if (!placed) {
            page = new_page();
            if (page < 0) page = evict_page();
            if (page < 0 || !pages_[static_cast<std::size_t>(page)].packer.place(g.w, g.h, x, y)) return nullptr;
        }
        if (!backend_->upload(page, x, y, g.w, g.h, glyph_alpha_.data())) return nullptr;
        ++uploads_;
        g.page = page;
        g.x = x;
        g.y = y;
        Page& p = pages_[static_cast<std::size_t>(page)];
        p.last_used = frame_;
        p.keys.push_back(key);
    }
    if (is_ascii) {
        if (!f.ascii) f.ascii.reset(new AsciiTable());
        if (f.ascii->adv2[cp - 32] < 0) f.ascii->adv2[cp - 32] = g.adv2;
        if (!f.ascii->glyph_ok[ph][cp - 32]) ++ascii_glyph_count_;
        f.ascii->glyph[ph][cp - 32] = g;
        f.ascii->glyph_ok[ph][cp - 32] = true;
        return &f.ascii->glyph[ph][cp - 32];
    }
    return &(glyphs_[key] = g);
}

bool HudGlyphAtlas::ensure_page() { return !pages_.empty() || new_page() >= 0; }

void HudGlyphAtlas::drop_pages() {
    glyphs_.clear();
    pages_.clear();
    for (auto& f : fonts_) {
        if (f.ascii) {
            std::memset(f.ascii->glyph_ok, 0, sizeof(f.ascii->glyph_ok));
        }
    }
    ascii_glyph_count_ = 0;
}

void HudGlyphAtlas::reset() {
    if (backend_) backend_->before_evict(-1);
    drop_pages();
    fonts_.clear();
    advances_.clear();
    last_font_ = 0;
    ++generation_;
}

HudGlyphAtlas& hud_glyph_atlas() {
    static HudGlyphAtlas atlas;
    return atlas;
}

bool hud_rasterize_glyph_for_tests(std::uint32_t cp, const std::string& face, int size, int weight, bool italic, int phase,
                                   HudGlyph& glyph, std::vector<std::uint8_t>& alpha) {
    static HudGlyphAtlas local(256, 1);
    const int font = local.font(face, size, weight, italic);
    if (!font) return false;
    struct Capture : HudGlyphAtlasBackend {
        std::vector<std::uint8_t>* out = nullptr;
        bool create_page(int, int) override { return true; }
        bool upload(int, int, int, int w, int h, const std::uint8_t* a) override {
            out->assign(a, a + static_cast<std::size_t>(w) * h);
            return true;
        }
        void before_evict(int) override {}
        void clear_page(int) override {}
    } capture;
    capture.out = &alpha;
    alpha.clear();
    local.set_backend(&capture); // a new backend forgets earlier glyphs: this one is rasterized again
    const HudGlyph* g = local.glyph(font, cp, phase);
    const bool ok = g != nullptr;
    if (ok) glyph = *g;
    local.set_backend(nullptr);
    return ok;
}

// ================================================================ Text layout

// Chinese and Japanese are written without spaces: a line may end between any two characters, only not
// before closing punctuation or after an opening bracket.
static bool may_break_between(std::uint32_t a, std::uint32_t b) {
    auto wide = [](std::uint32_t c) {
        return (c >= 0x3000 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF) || (c >= 0x20000 && c <= 0x3FFFF);
    };
    auto one_of = [](std::uint32_t c, const wchar_t* set) {
        for (; *set; ++set) if (c == static_cast<std::uint32_t>(*set)) return true;
        return false;
    };
    if (!wide(a) && !wide(b)) return false;
    if (b == L' ' || b == L'\t' || b == L'\n') return false; // the space is where it breaks
    // , . : ; ! ? ) ] } and their wide forms, closing quotes, the dash and dots that are written twice
    if (one_of(b, L",.:;!?)]}%\u3001\u3002\u3009\u300B\u300D\u300F\u3011\u3015\u30FC\u2019\u201D\u2026\u2014\u00B7\uFF01\uFF05\uFF09\uFF0C\uFF0E\uFF1A\uFF1B\uFF1F\uFF3D\uFF5D")) return false;
    return !one_of(a, L"([{\u3008\u300A\u300C\u300E\u3010\u3014\u2018\u201C\uFF08\uFF3B\uFF5B");
}

int hud_layout_text(HudGlyphAtlas& atlas, int font, const wchar_t* text, int length, int max_width2, std::vector<HudTextLine>& lines) {
    lines.clear();
    if (!text || length <= 0 || font <= 0) return 0;
    int widest = 0;
    auto emit = [&](int start, int end, int width2) {
        HudTextLine l;
        l.start = start;
        l.end = end;
        l.width2 = width2;
        lines.push_back(l);
        if (width2 > widest) widest = width2;
    };
    int start = 0, i = 0, pen = 0;
    int vis_end = 0, vis_width = 0;      // after the last non-space character of the line
    int break_at = -1;                   // where the next line starts if the line breaks at its last space run (or between two Chinese characters)
    int cand_end = 0, cand_width = 0;    // the line's visible end and width if it breaks there
    for (int guard = 0; guard < 4 * length + 8; ++guard) {
        if (i >= length || text[i] == L'\n') {
            emit(start, vis_end > start ? vis_end : start, vis_end > start ? vis_width : 0);
            if (i >= length) break;
            start = ++i;
            pen = vis_width = 0;
            vis_end = start;
            break_at = -1;
            continue;
        }
        int units = 1;
        const std::uint32_t cp = code_point(text, length, i, units);
        const int adv = atlas.advance2(font, cp);
        const bool space = cp == L' ' || cp == L'\t';
        if (max_width2 > 0 && i > start && pen + adv > max_width2) {
            if (space) { // the line ends here; the spaces are dropped
                emit(start, vis_end > start ? vis_end : start, vis_end > start ? vis_width : 0);
                while (i < length && (text[i] == L' ' || text[i] == L'\t')) ++i;
                if (i >= length) break; // trailing spaces at end of string do not create an empty line
                if (text[i] == L'\n') ++i; // newline right after wrapped trailing spaces ends this line, not a blank one
                start = i;
            } else if (break_at > start) { // after the last space that fit
                emit(start, cand_end, cand_width);
                start = break_at;
            } else { // a word longer than the line: before this character
                emit(start, vis_end > start ? vis_end : start, vis_end > start ? vis_width : 0);
                start = i;
            }
            // Measure what is already on the new line (the word in progress).
            pen = 0;
            vis_end = start;
            vis_width = 0;
            for (int k = start; k < i;) {
                int u = 1;
                const std::uint32_t c = code_point(text, length, k, u);
                pen += atlas.advance2(font, c);
                k += u;
                vis_end = k;
                vis_width = pen;
            }
            break_at = -1;
            continue;
        }
        pen += adv;
        i += units;
        if (space) {
            cand_end = vis_end; // unchanged across a run of spaces
            cand_width = vis_width;
            break_at = i;
        } else {
            vis_end = i;
            vis_width = pen;
            int u = 1;
            if (i < length && may_break_between(cp, code_point(text, length, i, u))) {
                cand_end = i;
                cand_width = pen;
                break_at = i;
            }
        }
    }
    return widest;
}

int hud_line_advance(int line_h, float line_spacing) {
    if (!(line_spacing > 0.0f)) line_spacing = 1.0f;
    const long v = std::lround(static_cast<double>(line_h) * line_spacing);
    return v < 1 ? 1 : static_cast<int>(v);
}

bool hud_measure_text_px(const std::wstring& text, const std::string& face, int size, int weight, bool italic, int max_width_px,
                         float line_spacing, int& w, int& h, int* line_count) {
    w = h = 0;
    if (line_count) *line_count = 0;
    HudGlyphAtlas& atlas = hud_glyph_atlas();
    const int font = atlas.font(face, size, weight, italic);
    if (!font) return false;
    if (text.empty()) return true;
    static std::vector<HudTextLine> lines;
    const int widest = hud_layout_text(atlas, font, text.c_str(), static_cast<int>(text.size()), max_width_px > 0 ? max_width_px * 2 : 0, lines);
    const int n = static_cast<int>(lines.size());
    const int line_h = atlas.line_height(font);
    w = (widest + 1) / kTextScale;
    h = n > 0 ? line_h + (n - 1) * hud_line_advance(line_h, line_spacing) : 0;
    if (line_count) *line_count = n;
    return true;
}

namespace {
// ================================================================ D3D9 textures

int next_pow2(int v) {
    int p = 1;
    while (p < v) p <<= 1;
    return p;
}

IDirect3DTexture9* create_argb_texture(IDirect3DDevice9* d, int w, int h, int& tex_w, int& tex_h, bool& dynamic) {
    auto try_make = [&](int tw, int th) -> IDirect3DTexture9* {
        IDirect3DTexture9* tex = nullptr;
        dynamic = false;
        if (SUCCEEDED(d->CreateTexture(tw, th, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr)) && tex) {
            tex_w = tw;
            tex_h = th;
            return tex;
        }
        tex = nullptr;
        if (SUCCEEDED(d->CreateTexture(tw, th, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &tex, nullptr)) && tex) {
            tex_w = tw;
            tex_h = th;
            dynamic = true;
            return tex;
        }
        return nullptr;
    };
    if (IDirect3DTexture9* t = try_make(w, h)) return t;
    return try_make(next_pow2(w), next_pow2(h));
}

void safe_release(IUnknown* p) {
    if (!p) return;
    __try { p->Release(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

HudD3D9Pass* g_active_pass = nullptr;
void* g_cached_device = nullptr;
IDirect3DStateBlock9* g_hud_state_block = nullptr;
IDirect3DVertexBuffer9* g_dyn_vb = nullptr;
std::size_t g_dyn_vb_verts = 0;
std::size_t g_dyn_vb_pos = 0;
bool g_dyn_vb_failed = false;
bool g_device_pow2 = false;
std::size_t g_max_batch_tris = 4000;
std::uint32_t g_frame = 0;
std::uint32_t g_sprite_gen = 1;
bool g_release_hooked = false;
void commit_shapes(HudD3D9Pass& pass);
void flush_stream(HudD3D9Pass& pass);
// Draws everything queued so far (before a texture the stream may use is changed or released).
void flush_active_pass() {
    if (g_active_pass && g_active_pass->active) {
        commit_shapes(*g_active_pass);
        flush_stream(*g_active_pass);
    }
}

// Clears a page and puts the white block for shapes at (0, 0).
bool clear_page_texture(IDirect3DTexture9* t, bool dynamic, int size) {
    D3DLOCKED_RECT lr;
    if (FAILED(t->LockRect(0, &lr, nullptr, dynamic ? D3DLOCK_DISCARD : 0))) return false;
    for (int j = 0; j < size; ++j) {
        auto* row = reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(lr.pBits) + static_cast<std::size_t>(j) * lr.Pitch);
        std::memset(row, 0, static_cast<std::size_t>(size) * sizeof(std::uint32_t));
        if (j < 4) for (int i = 0; i < 4; ++i) row[i] = 0xFFFFFFFFu;
    }
    t->UnlockRect(0);
    return true;
}

class D3DAtlasBackend : public HudGlyphAtlasBackend {
public:
    IDirect3DDevice9* device = nullptr;
    struct PageTex { IDirect3DTexture9* tex; bool dynamic; int size; };
    std::vector<PageTex> pages;
    bool create_page(int page, int size) override {
        if (!device || page < 0 || page > static_cast<int>(pages.size())) return false;
        if (page < static_cast<int>(pages.size())) { // the atlas forgot its pages (too many fonts): reuse the texture
            PageTex& p = pages[static_cast<std::size_t>(page)];
            if (p.size == size) {
                if (g_active_pass && g_active_pass->texture == p.tex) flush_active_pass();
                return clear_page_texture(p.tex, p.dynamic, p.size);
            }
            return false;
        }
        int tw = 0, th = 0;
        bool dynamic = false;
        IDirect3DTexture9* t = create_argb_texture(device, size, size, tw, th, dynamic);
        if (!t) return false;
        if (tw != size || th != size || !clear_page_texture(t, dynamic, size)) {
            safe_release(t);
            return false;
        }
        pages.push_back({t, dynamic, size});
        return true;
    }
    bool upload(int page, int x, int y, int w, int h, const std::uint8_t* alpha) override {
        if (page < 0 || page >= static_cast<int>(pages.size())) return false;
        RECT r = {x, y, x + w, y + h};
        D3DLOCKED_RECT lr;
        if (FAILED(pages[static_cast<std::size_t>(page)].tex->LockRect(0, &lr, &r, 0))) return false;
        for (int j = 0; j < h; ++j) {
            auto* row = reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(lr.pBits) + static_cast<std::size_t>(j) * lr.Pitch);
            const std::uint8_t* src = alpha + static_cast<std::size_t>(j) * w;
            for (int i = 0; i < w; ++i) row[i] = src[i] ? ((static_cast<std::uint32_t>(src[i]) << 24) | 0x00FFFFFFu) : 0u;
        }
        pages[static_cast<std::size_t>(page)].tex->UnlockRect(0);
        return true;
    }
    void before_evict(int) override { flush_active_pass(); }
    void clear_page(int page) override {
        if (page < 0 || page >= static_cast<int>(pages.size())) return;
        const PageTex& p = pages[static_cast<std::size_t>(page)];
        clear_page_texture(p.tex, p.dynamic, p.size);
    }
    IDirect3DTexture9* texture(int page) const {
        return page >= 0 && page < static_cast<int>(pages.size()) ? pages[static_cast<std::size_t>(page)].tex : nullptr;
    }
    void release() {
        for (auto& p : pages) safe_release(p.tex);
        pages.clear();
    }
};
D3DAtlasBackend g_atlas_backend;

// ---- sprites
struct SpriteTex {
    std::string key;
    IDirect3DTexture9* tex = nullptr;
    int w = 0, h = 0;
    float us = 1.0f, vs = 1.0f; // the image's part of a padded power-of-two texture
    std::size_t bytes = 0;
    std::uint32_t last_used = 0;
    bool failed = false;
};
std::vector<SpriteTex> g_sprites;
std::size_t g_sprite_bytes = 0;

std::string path_key(const std::string& path) {
    std::string k = path;
    for (char& c : k) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c == '\\') c = '/';
    }
    return k;
}

void release_sprite(SpriteTex& s) {
    if (s.tex && g_active_pass && g_active_pass->texture == s.tex) flush_active_pass();
    safe_release(s.tex);
    s.tex = nullptr;
    g_sprite_bytes -= std::min(g_sprite_bytes, s.bytes);
    s.bytes = 0;
}

// Makes room for one more sprite of `bytes` (the least recently used go first).
void make_sprite_room(std::size_t bytes) {
    bool evicted = false;
    while (!g_sprites.empty() && (g_sprites.size() >= kMaxSprites || g_sprite_bytes + bytes > kMaxSpriteBytes)) {
        std::size_t victim = 0;
        for (std::size_t i = 1; i < g_sprites.size(); ++i)
            if (g_sprites[i].last_used < g_sprites[victim].last_used) victim = i;
        release_sprite(g_sprites[victim]);
        g_sprites.erase(g_sprites.begin() + static_cast<std::ptrdiff_t>(victim));
        evicted = true;
    }
    if (evicted) ++g_sprite_gen;
}

// ---- images prepared on another thread (hud_prepare_image): decoding a picture takes from one to
// dozens of milliseconds, which otherwise falls into the first frame that shows it.
constexpr std::size_t kMaxPreparedBytes = kMaxSpriteBytes; // decoded and not yet made into textures
constexpr std::size_t kMaxPrepared = 64;
std::atomic<std::size_t> g_prepared_bytes{0};
struct PreparedImage {
    std::string key, data;
    int w = 0, h = 0;
    std::vector<std::vector<std::uint32_t>> levels; // the image and its mip levels; empty: could not be prepared
    std::size_t bytes = 0;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    PreparedImage() = default;
    PreparedImage(const PreparedImage&) = delete;
    PreparedImage& operator=(const PreparedImage&) = delete;
    ~PreparedImage() {
        g_prepared_bytes -= bytes;
        if (done) CloseHandle(done);
    }
};
std::vector<std::shared_ptr<PreparedImage>> g_prepared; // main thread

void prepare_levels(PreparedImage& p) {
    std::vector<std::uint32_t> pixels;
    int w = 0, h = 0;
    if (!hud_decode_image(reinterpret_cast<const unsigned char*>(p.data.data()), p.data.size(), w, h, pixels)) return;
    std::size_t bytes = 0;
    for (int lw = w, lh = h;; lw = std::max(1, lw / 2), lh = std::max(1, lh / 2)) {
        bytes += static_cast<std::size_t>(lw) * lh * 4;
        if (lw == 1 && lh == 1) break;
    }
    if (g_prepared_bytes.fetch_add(bytes) + bytes > kMaxPreparedBytes) { g_prepared_bytes -= bytes; return; }
    p.bytes = bytes;
    std::vector<std::vector<std::uint32_t>> levels;
    levels.push_back(std::move(pixels));
    for (int lw = w, lh = h; lw > 1 || lh > 1;) {
        std::vector<std::uint32_t> next;
        int nw = 0, nh = 0;
        hud_mip_down(levels.back(), lw, lh, next, nw, nh);
        levels.push_back(std::move(next));
        lw = nw;
        lh = nh;
    }
    p.w = w;
    p.h = h;
    p.levels = std::move(levels);
}
void CALLBACK prepare_on_worker(PTP_CALLBACK_INSTANCE, void* context) {
    const std::unique_ptr<std::shared_ptr<PreparedImage>> image(static_cast<std::shared_ptr<PreparedImage>*>(context));
    PreparedImage& p = **image;
    try { prepare_levels(p); } catch (...) { p.levels.clear(); }
    std::string().swap(p.data);
    SetEvent(p.done);
}

// The prepared image for `key`, taken out of the list (waits for one still being decoded), or null.
std::shared_ptr<PreparedImage> take_prepared(const std::string& key) {
    for (auto it = g_prepared.begin(); it != g_prepared.end(); ++it) {
        if ((*it)->key != key) continue;
        const std::shared_ptr<PreparedImage> p = *it;
        g_prepared.erase(it);
        WaitForSingleObject(p->done, INFINITE);
        return p->levels.empty() ? nullptr : p;
    }
    return nullptr;
}

SpriteTex load_sprite(IDirect3DDevice9* d, const std::string& path, const std::string& key);

// One prepared image becomes a texture (once per drawn frame, so that no frame gets them all).
void adopt_prepared(IDirect3DDevice9* d) {
    for (std::size_t i = 0; i < g_prepared.size(); ++i) {
        if (WaitForSingleObject(g_prepared[i]->done, 0) != WAIT_OBJECT_0) continue;
        const std::string key = g_prepared[i]->key;
        if (g_prepared[i]->levels.empty()) { // left to the first draw
            g_prepared.erase(g_prepared.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
        SpriteTex s = load_sprite(d, key, key);
        if (s.tex) s.tex->PreLoad();
        g_sprites.push_back(std::move(s));
        return;
    }
}

const SpriteTex* sprite_texture(IDirect3DDevice9* d, HudElement& e) {
    if (e.cached_sprite_gen == g_sprite_gen && e.cached_sprite_idx < g_sprites.size()) {
        SpriteTex& s = g_sprites[e.cached_sprite_idx];
        s.last_used = g_frame;
        return s.failed ? nullptr : &s;
    }
    const std::string& path = e.path;
    for (std::size_t i = 0; i < g_sprites.size(); ++i) {
        if (!path_equals_key(path, g_sprites[i].key)) continue;
        g_sprites[i].last_used = g_frame;
        e.cached_sprite_idx = i;
        e.cached_sprite_gen = g_sprite_gen;
        return g_sprites[i].failed ? nullptr : &g_sprites[i];
    }
    g_sprites.push_back(load_sprite(d, path, path_key(path)));
    e.cached_sprite_idx = g_sprites.size() - 1;
    e.cached_sprite_gen = g_sprite_gen;
    return g_sprites.back().failed ? nullptr : &g_sprites.back();
}

SpriteTex load_sprite(IDirect3DDevice9* d, const std::string& path, const std::string& key) {
    int w = 0, h = 0;
    std::vector<std::uint32_t> pixels;
    bool read = true, decoded = true;
    const std::shared_ptr<PreparedImage> prepared = take_prepared(key);
    if (prepared) {
        w = prepared->w;
        h = prepared->h;
        pixels.swap(prepared->levels[0]);
    } else {
        std::string data;
        read = read_game_file(path.c_str(), data, kMaxImageFileBytes);
        decoded = read && hud_decode_image(reinterpret_cast<const unsigned char*>(data.data()), data.size(), w, h, pixels);
    }
    SpriteTex s;
    s.key = key;
    s.last_used = g_frame;
    if (decoded) {
        const int tw = g_device_pow2 ? next_pow2(w) : w, th = g_device_pow2 ? next_pow2(h) : h;
        const bool ready_levels = prepared && tw == w && th == h; // not padded: the prepared mip levels fit
        if (tw != w || th != h) { // padded to power-of-two; duplicate edge texels by 1 px so linear filtering does not bleed transparent black
            std::vector<std::uint32_t> padded(static_cast<std::size_t>(tw) * th, 0u);
            for (int j = 0; j < h; ++j) {
                std::uint32_t* dst_row = padded.data() + static_cast<std::size_t>(j) * tw;
                std::memcpy(dst_row, pixels.data() + static_cast<std::size_t>(j) * w, static_cast<std::size_t>(w) * sizeof(std::uint32_t));
                if (w < tw) dst_row[w] = dst_row[w - 1];
            }
            if (h < th) {
                std::memcpy(padded.data() + static_cast<std::size_t>(h) * tw,
                            padded.data() + static_cast<std::size_t>(h - 1) * tw,
                            static_cast<std::size_t>(std::min(tw, w + 1)) * sizeof(std::uint32_t));
            }
            pixels.swap(padded);
            s.us = static_cast<float>(w) / static_cast<float>(tw);
            s.vs = static_cast<float>(h) / static_cast<float>(th);
        }
        int levels = 1;
        for (int m = std::max(tw, th); m > 1; m >>= 1) ++levels;
        std::size_t bytes = 0;
        for (int l = 0, lw = tw, lh = th; l < levels; ++l, lw = std::max(1, lw / 2), lh = std::max(1, lh / 2))
            bytes += static_cast<std::size_t>(lw) * lh * 4;
        make_sprite_room(bytes);
        IDirect3DTexture9* tex = nullptr;
        bool dynamic = false;
        if (FAILED(d->CreateTexture(tw, th, static_cast<UINT>(levels), 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr)) || !tex) {
            tex = nullptr;
            bytes = static_cast<std::size_t>(tw) * th * 4;
            if (FAILED(d->CreateTexture(tw, th, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr)) || !tex) {
                tex = nullptr;
                if (SUCCEEDED(d->CreateTexture(tw, th, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &tex, nullptr)) && tex)
                    dynamic = true;
                else tex = nullptr;
            }
        }
        if (tex) {
            levels = static_cast<int>(tex->GetLevelCount());
            std::vector<std::uint32_t> next;
            int lw = tw, lh = th;
            bool ok = true;
            for (int l = 0; l < levels && ok; ++l) {
                D3DLOCKED_RECT lr;
                if (FAILED(tex->LockRect(static_cast<UINT>(l), &lr, nullptr, dynamic ? D3DLOCK_DISCARD : 0))) {
                    ok = false;
                    break;
                }
                for (int j = 0; j < lh; ++j)
                    std::memcpy(static_cast<unsigned char*>(lr.pBits) + static_cast<std::size_t>(j) * lr.Pitch,
                                pixels.data() + static_cast<std::size_t>(j) * lw, static_cast<std::size_t>(lw) * sizeof(std::uint32_t));
                tex->UnlockRect(static_cast<UINT>(l));
                if (l + 1 < levels) {
                    int nw = std::max(1, lw / 2), nh = std::max(1, lh / 2);
                    if (ready_levels && static_cast<std::size_t>(l) + 1 < prepared->levels.size()) next.swap(prepared->levels[static_cast<std::size_t>(l) + 1]);
                    else hud_mip_down(pixels, lw, lh, next, nw, nh);
                    pixels.swap(next);
                    lw = nw;
                    lh = nh;
                }
            }
            if (ok) {
                s.tex = tex;
                s.w = w;
                s.h = h;
                s.bytes = bytes;
                g_sprite_bytes += bytes;
            } else {
                safe_release(tex);
            }
        }
    }
    if (!s.tex) {
        s.failed = true; // remembered, so a missing file is not read again every frame
        log::writef("HUD sprite: '%s' %s", path.c_str(),
                    !read ? "could not be read (missing, larger than 32 MB, or the file system is unavailable)"
                          : !decoded ? "is not a supported image (PNG, BMP, JPG, GIF, TIFF, TGA; at most 4096 x 4096)"
                                     : "could not be made into a texture");
        make_sprite_room(0);
    }
    return s;
}

// ---- the cursor
struct CursorTex {
    IDirect3DTexture9* tex = nullptr;
    int tex_w = 0, tex_h = 0;
    int w = 0, h = 0;
    float ox = 0.0f, oy = 0.0f;
    int scale_key = 0;
};
CursorTex g_cursor_tex;

void release_d3d9_textures() {
    if (g_active_pass && g_active_pass->active) {
        flush_active_pass();
        g_active_pass->texture = nullptr;
        g_active_pass->device_texture = nullptr;
        g_active_pass->vb_bound = false;
        g_active_pass->texture_is_page = false;
    }
    hud_glyph_atlas().drop_pages();
    g_atlas_backend.release();
    for (auto& s : g_sprites) safe_release(s.tex);
    g_sprites.clear();
    g_sprite_bytes = 0;
    ++g_sprite_gen;
    safe_release(g_cursor_tex.tex);
    g_cursor_tex.tex = nullptr;
    g_cursor_tex.tex_w = g_cursor_tex.tex_h = g_cursor_tex.w = g_cursor_tex.h = 0;
    g_cursor_tex.scale_key = 0;
    safe_release(g_hud_state_block);
    g_hud_state_block = nullptr;
    safe_release(g_dyn_vb);
    g_dyn_vb = nullptr;
    g_dyn_vb_verts = 0;
    g_dyn_vb_pos = 0;
    g_dyn_vb_failed = false;
    g_cached_device = nullptr;
}

void ensure_device_match(IDirect3DDevice9* d) {
    if (!g_release_hooked) {
        g_release_hooked = true;
        set_internal_device_release(hud_d3d9_release_resources);
    }
    if (g_cached_device != d) {
        if (g_cached_device) release_d3d9_textures();
        D3DCAPS9 caps = {};
        const bool got_caps = SUCCEEDED(d->GetDeviceCaps(&caps));
        g_device_pow2 = got_caps && (caps.TextureCaps & D3DPTEXTURECAPS_POW2) != 0;
        g_max_batch_tris = got_caps && caps.MaxPrimitiveCount > 0
                               ? std::max<std::size_t>(4000, std::min<std::size_t>(16000, static_cast<std::size_t>(caps.MaxPrimitiveCount)))
                               : 4000;
    }
    g_cached_device = d;
    g_atlas_backend.device = d;
    hud_glyph_atlas().set_backend(&g_atlas_backend);
}

bool ensure_cursor_texture(IDirect3DDevice9* d, int screen_h) {
    ensure_device_match(d);
    const float raw_s = std::max(1.0f, static_cast<float>(screen_h) / 1080.0f);
    const int skey = std::max(8, static_cast<int>(std::lround(raw_s * 8.0f)));
    if (g_cursor_tex.tex && g_cursor_tex.scale_key == skey) return true;
    if (g_cursor_tex.tex) {
        g_cursor_tex.tex->Release();
        g_cursor_tex.tex = nullptr;
    }

    const float s = static_cast<float>(skey) / 8.0f;
    struct Pt { float x, y; };
    const Pt poly[] = {{0.0f, 0.0f}, {0.0f, 16.0f}, {3.8f, 12.4f}, {6.8f, 18.8f}, {9.2f, 17.7f}, {6.3f, 11.4f}, {11.6f, 11.4f}};
    constexpr int kN = static_cast<int>(sizeof(poly) / sizeof(poly[0]));
    const float ox = 1.5f, oy = 1.5f;
    const float outline = 1.15f * s;
    const int w = static_cast<int>(std::ceil(12.0f * s + ox * 2.0f + outline));
    const int h = static_cast<int>(std::ceil(19.2f * s + oy * 2.0f + outline));

    auto inside = [&](float px, float py) {
        bool in = false;
        for (int i = 0, j = kN - 1; i < kN; j = i++) {
            const float ax = poly[i].x * s + ox, ay = poly[i].y * s + oy;
            const float bx = poly[j].x * s + ox, by = poly[j].y * s + oy;
            if (((ay > py) != (by > py)) && (px < (bx - ax) * (py - ay) / (by - ay) + ax)) in = !in;
        }
        return in;
    };
    auto edge_dist = [&](float px, float py) {
        float best = 1e9f;
        for (int i = 0; i < kN; ++i) {
            const int j = (i + 1) % kN;
            const float ax = poly[i].x * s + ox, ay = poly[i].y * s + oy;
            const float bx = poly[j].x * s + ox, by = poly[j].y * s + oy;
            const float abx = bx - ax, aby = by - ay;
            const float l2 = abx * abx + aby * aby;
            float t = l2 > 1e-6f ? ((px - ax) * abx + (py - ay) * aby) / l2 : 0.0f;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            const float dx = px - (ax + abx * t), dy = py - (ay + aby * t);
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist < best) best = dist;
        }
        return best;
    };

    int tw = 0, th = 0;
    bool dyn = false;
    IDirect3DTexture9* tex = create_argb_texture(d, w, h, tw, th, dyn);
    if (!tex) return false;
    D3DLOCKED_RECT lr;
    if (FAILED(tex->LockRect(0, &lr, nullptr, dyn ? D3DLOCK_DISCARD : 0))) {
        tex->Release();
        return false;
    }

    // 4x4 supersampled rasterization: dark outline (#0A0A0C) composited under crisp white fill.
    const int clear_rows = std::min(th, h + 1);
    for (int y = 0; y < clear_rows; ++y) {
        auto* row = reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(lr.pBits) + static_cast<std::size_t>(y) * lr.Pitch);
        if (y >= h) {
            std::memset(row, 0, static_cast<std::size_t>(std::min(tw, w + 1)) * sizeof(std::uint32_t));
            continue;
        }
        for (int x = 0; x < w; ++x) {
            int fill_hits = 0, out_hits = 0;
            for (int sy = 0; sy < 4; ++sy) {
                for (int sx = 0; sx < 4; ++sx) {
                    const float px = x + (sx + 0.5f) * 0.25f;
                    const float py = y + (sy + 0.5f) * 0.25f;
                    if (inside(px, py)) {
                        ++fill_hits;
                        ++out_hits;
                    } else if (edge_dist(px, py) <= outline) {
                        ++out_hits;
                    }
                }
            }
            if (out_hits == 0) {
                row[x] = 0u;
            } else {
                // Blend straight alpha: fill over dark outline over transparent.
                const float oa = out_hits * (1.0f / 16.0f);
                const float fa = fill_hits * (1.0f / 16.0f);
                const float back_a = oa * (1.0f - fa);
                const float total_a = fa + back_a;
                const auto ch = [&](float outline_c) -> std::uint32_t {
                    const float v = (255.0f * fa + outline_c * back_a) / total_a;
                    const int iv = static_cast<int>(v + 0.5f);
                    return static_cast<std::uint32_t>(iv > 255 ? 255 : iv);
                };
                const std::uint32_t a = static_cast<std::uint32_t>(std::min(255, static_cast<int>(total_a * 255.0f + 0.5f)));
                row[x] = (a << 24) | (ch(10.0f) << 16) | (ch(10.0f) << 8) | ch(12.0f);
            }
        }
        if (w < tw) row[w] = 0u;
    }
    tex->UnlockRect(0);

    g_cursor_tex.tex = tex;
    g_cursor_tex.tex_w = tw;
    g_cursor_tex.tex_h = th;
    g_cursor_tex.w = w;
    g_cursor_tex.h = h;
    g_cursor_tex.ox = ox;
    g_cursor_tex.oy = oy;
    g_cursor_tex.scale_key = skey;
    return true;
}

// ================================================================ D3D9 state and the stream

// Applies all static 2D HUD render/TSS/sampler states (starting in textured FVF mode so the first
// atlas batch needs zero mode switches). Recorded once per device into g_hud_state_block.
void emit_hud_base_states(IDirect3DDevice9* d) {
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_LIGHTING, FALSE);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    d->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    d->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
    d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_DEPTHBIAS, 0);
    d->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
    d->SetRenderState(D3DRS_WRAP0, 0);
    d->SetRenderState(D3DRS_ANTIALIASEDLINEENABLE, FALSE);
    d->SetTextureStageState(0, D3DTSS_RESULTARG, D3DTA_CURRENT);
    d->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    d->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    d->SetSamplerState(0, D3DSAMP_MIPMAPLODBIAS, 0);
    d->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);
    d->SetFVF(kFvfTex);
}

void setup_common_state(IDirect3DDevice9* d, int screen_w, int screen_h) {
    DWORD vw = static_cast<DWORD>(std::max(1, screen_w)), vh = static_cast<DWORD>(std::max(1, screen_h));
    IDirect3DSurface9* rt = nullptr;
    if (SUCCEEDED(d->GetRenderTarget(0, &rt)) && rt) {
        D3DSURFACE_DESC desc;
        if (SUCCEEDED(rt->GetDesc(&desc))) {
            vw = std::min(vw, static_cast<DWORD>(desc.Width));
            vh = std::min(vh, static_cast<DWORD>(desc.Height));
        }
        rt->Release();
    }
    D3DVIEWPORT9 vp = {0, 0, vw, vh, 0.0f, 1.0f};
    d->SetViewport(&vp);
    if (!g_hud_state_block && SUCCEEDED(d->BeginStateBlock())) {
        emit_hud_base_states(d);
        if (FAILED(d->EndStateBlock(&g_hud_state_block))) g_hud_state_block = nullptr;
    }
    if (g_hud_state_block) g_hud_state_block->Apply();
    else emit_hud_base_states(d);
}

void set_color_mode(IDirect3DDevice9* d, HudD3D9Pass& pass) {
    if (!pass.mode_textured) return;
    d->SetTexture(0, nullptr);
    pass.device_texture = nullptr;
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    d->SetFVF(kFvfColor);
    pass.mode_textured = false;
}

void set_textured_mode(IDirect3DDevice9* d, HudD3D9Pass& pass) {
    if (pass.mode_textured) return;
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    d->SetFVF(kFvfTex);
    pass.mode_textured = true;
}

void apply_sampler(IDirect3DDevice9* d, int sampler) {
    const DWORD filter = sampler == 1 ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    d->SetSamplerState(0, D3DSAMP_MINFILTER, filter);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, filter);
    d->SetSamplerState(0, D3DSAMP_MIPFILTER, sampler == 1 ? D3DTEXF_LINEAR : D3DTEXF_NONE);
    DWORD lod_bias = 0;
    if (sampler == 1) {
        // Gentle negative LOD bias (-0.12) keeps icons crisp without undersampling thin rings
        // (e.g. 17.5px circular pips) or introducing grainy edges on downscaled artwork.
        const float bias = -0.12f;
        std::memcpy(&lod_bias, &bias, sizeof(lod_bias));
    }
    d->SetSamplerState(0, D3DSAMP_MIPMAPLODBIAS, lod_bias);
}

void flush_stream(HudD3D9Pass& pass) {
    if (!pass.active || pass.stream.empty()) return;
    auto* d = static_cast<IDirect3DDevice9*>(pass.device);
    set_textured_mode(d, pass);
    if (pass.device_texture != pass.texture) {
        d->SetTexture(0, static_cast<IDirect3DTexture9*>(pass.texture));
        pass.device_texture = pass.texture;
    }
    if (pass.device_sampler != pass.sampler) {
        apply_sampler(d, pass.sampler);
        pass.device_sampler = pass.sampler;
    }
    const std::size_t total = pass.stream.size();
    const std::size_t batch = 3 * g_max_batch_tris;
    constexpr std::size_t kDynVbVerts = 65536;
    if (!g_dyn_vb && !g_dyn_vb_failed) {
        if (SUCCEEDED(d->CreateVertexBuffer(static_cast<UINT>(kDynVbVerts * sizeof(TexVertex)),
                                            D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, kFvfTex,
                                            D3DPOOL_DEFAULT, &g_dyn_vb, nullptr)) && g_dyn_vb) {
            g_dyn_vb_verts = kDynVbVerts;
            g_dyn_vb_pos = 0;
        } else {
            g_dyn_vb = nullptr;
            g_dyn_vb_failed = true;
        }
    }
    std::size_t i = 0;
    if (g_dyn_vb && g_dyn_vb_verts >= batch) {
        if (!pass.vb_bound) {
            d->SetStreamSource(0, g_dyn_vb, 0, sizeof(TexVertex));
            pass.vb_bound = true;
        }
        for (; i < total; i += batch) {
            const std::size_t n = std::min(batch, total - i);
            DWORD lock_flags = D3DLOCK_NOOVERWRITE;
            if (g_dyn_vb_pos + n > g_dyn_vb_verts) {
                g_dyn_vb_pos = 0;
                lock_flags = D3DLOCK_DISCARD;
            }
            void* dst = nullptr;
            if (FAILED(g_dyn_vb->Lock(static_cast<UINT>(g_dyn_vb_pos * sizeof(TexVertex)),
                                      static_cast<UINT>(n * sizeof(TexVertex)), &dst, lock_flags)) || !dst) {
                break;
            }
            std::memcpy(dst, pass.stream.data() + i, n * sizeof(TexVertex));
            g_dyn_vb->Unlock();
            d->DrawPrimitive(D3DPT_TRIANGLELIST, static_cast<UINT>(g_dyn_vb_pos), static_cast<UINT>(n / 3));
            g_dyn_vb_pos += n;
            ++pass.draw_calls;
        }
    }
    for (; i < total; i += batch) {
        const std::size_t n = std::min(batch, total - i);
        d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(n / 3), pass.stream.data() + i, sizeof(TexVertex));
        pass.vb_bound = false;
        ++pass.draw_calls;
    }
    pass.stream.clear();
}

void bind_texture(HudD3D9Pass& pass, IDirect3DTexture9* tex, int sampler, bool is_page) {
    if (pass.texture == tex && pass.sampler == sampler) return;
    flush_stream(pass);
    pass.texture = tex;
    pass.sampler = sampler;
    pass.texture_is_page = is_page;
    if (is_page) {
        pass.white_u = 2.0f / static_cast<float>(hud_glyph_atlas().page_size());
        pass.white_v = pass.white_u;
    }
}

// Moves queued shapes into the textured stream (through an atlas page's white block), or draws them
// untextured if no page could be made.
void commit_shapes(HudD3D9Pass& pass) {
    if (!pass.active || pass.verts.empty()) return;
    if (!pass.texture_is_page) {
        HudGlyphAtlas& atlas = hud_glyph_atlas();
        if (atlas.page_count() == 0) atlas.ensure_page();
        IDirect3DTexture9* page = g_atlas_backend.texture(atlas.page_count() - 1);
        if (page) bind_texture(pass, page, 0, true);
    }
    if (!pass.texture_is_page) {
        flush_stream(pass);
        auto* d = static_cast<IDirect3DDevice9*>(pass.device);
        set_color_mode(d, pass);
        const std::size_t batch = 3 * g_max_batch_tris;
        for (std::size_t i = 0; i < pass.verts.size(); i += batch) {
            const std::size_t n = std::min(batch, pass.verts.size() - i);
            d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(n / 3), pass.verts.data() + i, sizeof(HudD3D9ColorVertex));
            pass.vb_bound = false;
            ++pass.draw_calls;
        }
        pass.verts.clear();
        return;
    }
    const std::size_t base = pass.stream.size();
    const std::size_t count = pass.verts.size();
    pass.stream.resize(base + count);
    const float wu = pass.white_u, wv = pass.white_v;
    const HudD3D9ColorVertex* src = pass.verts.data();
    TexVertex* dst = pass.stream.data() + base;
    for (std::size_t i = 0; i < count; ++i) {
        const HudD3D9ColorVertex& c = src[i];
        dst[i] = {c.x, c.y, c.z, c.rhw, c.color, wu, wv};
    }
    pass.verts.clear();
}

// A textured quad into the stream (the texture must be bound): pixels x0, y0 - x1, y1.
inline void push_tex_quad(HudD3D9Pass& pass, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, D3DCOLOR tint) {
    const float lx0 = x0 - 0.5f, ly0 = y0 - 0.5f, lx1 = x1 - 0.5f, ly1 = y1 - 0.5f;
    const std::size_t base = pass.stream.size();
    pass.stream.resize(base + 6);
    TexVertex* v = pass.stream.data() + base;
    v[0] = {lx0, ly0, 0.0f, 1.0f, tint, u0, v0};
    v[1] = {lx1, ly0, 0.0f, 1.0f, tint, u1, v0};
    v[2] = {lx1, ly1, 0.0f, 1.0f, tint, u1, v1};
    v[3] = v[0];
    v[4] = v[2];
    v[5] = {lx0, ly1, 0.0f, 1.0f, tint, u0, v1};
}

void apply_scissor(HudD3D9Pass& pass, bool on, int x0, int y0, int x1, int y1) {
    if (on) {
        x0 = std::max(0, std::min(pass.wide, x0));
        y0 = std::max(0, std::min(pass.tall, y0));
        x1 = std::max(x0, std::min(pass.wide, x1));
        y1 = std::max(y0, std::min(pass.tall, y1));
        // Strict D3D9 drivers reject empty scissor rects (left >= right or top >= bottom) with
        // D3DERR_INVALIDCALL and keep the previous rect; callers skip drawing when clip is empty.
        if (x0 >= x1 || y0 >= y1) return;
    }
    if (on == pass.scissor_on && (!on || (pass.scissor[0] == x0 && pass.scissor[1] == y0 && pass.scissor[2] == x1 && pass.scissor[3] == y1)))
        return;
    commit_shapes(pass);
    flush_stream(pass);
    auto* d = static_cast<IDirect3DDevice9*>(pass.device);
    if (on) {
        RECT rc = {x0, y0, x1, y1};
        d->SetScissorRect(&rc);
        d->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
        pass.scissor[0] = x0;
        pass.scissor[1] = y0;
        pass.scissor[2] = x1;
        pass.scissor[3] = y1;
    } else {
        d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    }
    pass.scissor_on = on;
}

// Culls elements completely outside the screen or their clip rectangle, and elides hardware scissor
// switches whenever the element fits strictly inside both its own clip and the current GPU scissor.
// Returns false if the element is completely invisible and can be skipped.
bool sync_scissor_for_bounds(HudD3D9Pass& pass, float bx0, float by0, float bx1, float by1) {
    if (bx1 <= 0.0f || by1 <= 0.0f || bx0 >= static_cast<float>(pass.wide) || by0 >= static_cast<float>(pass.tall))
        return false;
    if (pass.clip_on) {
        if (pass.clip[0] >= pass.clip[2] || pass.clip[1] >= pass.clip[3]) return false;
        if (bx1 <= static_cast<float>(pass.clip[0]) || by1 <= static_cast<float>(pass.clip[1]) ||
            bx0 >= static_cast<float>(pass.clip[2]) || by0 >= static_cast<float>(pass.clip[3]))
            return false;
    }
    const bool needs_own_clip =
        pass.clip_on && (bx0 < static_cast<float>(pass.clip[0]) || by0 < static_cast<float>(pass.clip[1]) ||
                         bx1 > static_cast<float>(pass.clip[2]) || by1 > static_cast<float>(pass.clip[3]));
    if (needs_own_clip) {
        apply_scissor(pass, true, pass.clip[0], pass.clip[1], pass.clip[2], pass.clip[3]);
        return true;
    }
    const bool fits_current =
        !pass.scissor_on || (bx0 >= static_cast<float>(pass.scissor[0]) && by0 >= static_cast<float>(pass.scissor[1]) &&
                             bx1 <= static_cast<float>(pass.scissor[2]) && by1 <= static_cast<float>(pass.scissor[3]));
    if (!fits_current) {
        if (pass.clip_on) apply_scissor(pass, true, pass.clip[0], pass.clip[1], pass.clip[2], pass.clip[3]);
        else apply_scissor(pass, false, 0, 0, 0, 0);
    }
    return true;
}

// ================================================================ Text from the atlas

// Draws text[start, end) with its pen at (x, y) (pixels; y is the line's top).
void draw_glyph_run(HudD3D9Pass& pass, int font, const wchar_t* text, int start, int end, int x, int y, D3DCOLOR tint) {
    if ((tint >> 24) == 0 || !text || end <= start) return;
    commit_shapes(pass);
    HudGlyphAtlas& atlas = hud_glyph_atlas();
    const float inv = 1.0f / static_cast<float>(atlas.page_size());
    pass.stream.reserve(pass.stream.size() + static_cast<std::size_t>(end - start) * 6);
    int pen2 = x * kTextScale;
    for (int i = start; i < end;) {
        int units = 1;
        const std::uint32_t cp = code_point(text, end, i, units);
        i += units;
        if (cp < 32) continue;
        const HudGlyph* g = atlas.glyph(font, cp, pen2 & 1);
        if (!g) {
            pen2 += atlas.advance2(font, cp);
            continue;
        }
        if (g->w > 0 && g->page >= 0) {
            IDirect3DTexture9* page = g_atlas_backend.texture(g->page);
            if (page) {
                if (pass.texture != page || pass.sampler != 0) bind_texture(pass, page, 0, true);
                const float gx = static_cast<float>((pen2 >> 1) + g->ox), gy = static_cast<float>(y + g->oy);
                push_tex_quad(pass, gx, gy, gx + static_cast<float>(g->w), gy + static_cast<float>(g->h), static_cast<float>(g->x) * inv,
                              static_cast<float>(g->y) * inv, static_cast<float>(g->x + g->w) * inv, static_cast<float>(g->y + g->h) * inv, tint);
            }
        }
        pen2 += g->adv2;
    }
}

// Text turned round its centre or laid along a circle: every letter is a quad of its own, taken from the font at
// twice the size and drawn at half of it, which keeps turned letters sharp. No underline or strikeout.
bool draw_turned_text_d3d9(HudD3D9Pass& pass, HudElement& e, int line_h, int advance, D3DCOLOR tint) {
    HudGlyphAtlas& atlas = hud_glyph_atlas();
    const int weight = e.font_face.empty() ? 700 : e.font_weight;
    const int font = atlas.font(e.font_face, std::min(256, e.size * 2), weight, (e.font_flags & hud_font_italic) != 0, true);
    if (!font) return true;
    const float k = static_cast<float>(line_h) / static_cast<float>(std::max(1, atlas.line_height(font))); // about a half
    const float half_h = static_cast<float>(atlas.line_height(font)) * 0.5f;
    constexpr float rad = 3.14159265358979f / 180.0f;
    const bool arc = e.arc_radius > 0.0f;
    const float cx = e.x * static_cast<float>(pass.wide), cy = e.y * static_cast<float>(pass.tall);
    const float inv = 1.0f / static_cast<float>(atlas.page_size());
    const int length = static_cast<int>(e.text.size());
    // One letter: its middle at (mx, my), turned by (c, s); (lx, ly) the pen from that middle, in the large font's pixels.
    auto letter = [&](std::uint32_t cp, float mx, float my, float c, float s, float lx, float ly) {
        const HudGlyph* g = atlas.glyph(font, cp, 0);
        if (!g || g->w <= 0 || g->page < 0) return;
        IDirect3DTexture9* page = g_atlas_backend.texture(g->page);
        if (!page) return;
        if (pass.texture != page || pass.sampler != 1) bind_texture(pass, page, 1, true);
        const float x0 = (lx + static_cast<float>(g->ox)) * k, y0 = (ly + static_cast<float>(g->oy)) * k;
        const float x1 = x0 + static_cast<float>(g->w) * k, y1 = y0 + static_cast<float>(g->h) * k;
        const float u0 = static_cast<float>(g->x) * inv, v0 = static_cast<float>(g->y) * inv;
        const float u1 = static_cast<float>(g->x + g->w) * inv, v1 = static_cast<float>(g->y + g->h) * inv;
        auto at = [&](float x, float y, float u, float v) { return TexVertex{mx + x * c - y * s - 0.5f, my + x * s + y * c - 0.5f, 0.0f, 1.0f, tint, u, v}; };
        const TexVertex q[4] = {at(x0, y0, u0, v0), at(x1, y0, u1, v0), at(x1, y1, u1, v1), at(x0, y1, u0, v1)};
        const std::size_t base = pass.stream.size();
        pass.stream.resize(base + 6);
        TexVertex* o = pass.stream.data() + base;
        o[0] = q[0]; o[1] = q[1]; o[2] = q[2]; o[3] = q[0]; o[4] = q[2]; o[5] = q[3];
    };
    commit_shapes(pass);
    if (arc) {
        const float r = std::max(1.0f, e.arc_radius * static_cast<float>(pass.tall));
        const float width = static_cast<float>(e.text_wide), reach = r + static_cast<float>(line_h) + static_cast<float>(e.size);
        if (!sync_scissor_for_bounds(pass, cx - reach, cy - reach, cx + reach, cy + reach)) return true;
        float from = 0, span = 0;
        hud_arc_span(e, width, r, from, span);
        const float gap = e.arc_spacing * static_cast<float>(e.size);
        float pen = 0.0f;
        for (int i = 0; i < length && e.text[static_cast<std::size_t>(i)] != L'\n';) {
            int units = 1;
            const std::uint32_t cp = code_point(e.text.c_str(), length, i, units);
            i += units;
            if (cp < 32) continue;
            const float adv = static_cast<float>(atlas.advance2(font, cp)) * 0.5f; // the large font's pixels
            const float deg = (pen + adv * k * 0.5f) / r / rad;
            const float a = (e.arc_inside ? from + span - deg : from + deg) * rad;
            const float turn = e.arc_inside ? a + 3.14159265358979f : a;
            letter(cp, cx + r * std::sin(a), cy - r * std::cos(a), std::cos(turn), std::sin(turn), -adv * 0.5f, -half_h);
            pen += adv * k + gap;
        }
        return true;
    }
    const float w = static_cast<float>(e.text_wide), h = static_cast<float>(e.text_tall);
    const float mx = cx + (e.align == HudAlign::center ? 0.0f : e.align == HudAlign::right ? -w * 0.5f : w * 0.5f);
    const float my = cy + (e.valign == HudVAlign::middle ? 0.0f : e.valign == HudVAlign::bottom ? -h * 0.5f : h * 0.5f);
    const float reach = std::sqrt(w * w + h * h) * 0.5f + static_cast<float>(e.size);
    if (!sync_scissor_for_bounds(pass, mx - reach, my - reach, mx + reach, my + reach)) return true;
    const float c = std::cos(e.angle * rad), s = std::sin(e.angle * rad);
    for (std::size_t n = 0; n < e.layout_lines.size(); ++n) {
        const HudTextLine& l = e.layout_lines[n];
        float lw = 0.0f; // in the large font's pixels
        for (int i = l.start; i < l.end;) { int units = 1; const std::uint32_t cp = code_point(e.text.c_str(), l.end, i, units); i += units; if (cp >= 32) lw += static_cast<float>(atlas.advance2(font, cp)) * 0.5f; }
        float x = e.align == HudAlign::center ? -lw * 0.5f : e.align == HudAlign::right ? w * 0.5f / k - lw : -w * 0.5f / k;
        const float y = (-h * 0.5f + static_cast<float>(static_cast<int>(n) * advance)) / k;
        for (int i = l.start; i < l.end;) {
            int units = 1;
            const std::uint32_t cp = code_point(e.text.c_str(), l.end, i, units);
            i += units;
            if (cp < 32) continue;
            letter(cp, mx, my, c, s, x, y);
            x += static_cast<float>(atlas.advance2(font, cp)) * 0.5f;
        }
    }
    return true;
}

int element_font(HudElement& e) {
    HudGlyphAtlas& atlas = hud_glyph_atlas();
    const std::uint32_t gen = atlas.generation();
    if (e.cached_font_id > 0 && e.cached_font_gen == gen) return e.cached_font_id;
    const bool italic = (e.font_flags & hud_font_italic) != 0;
    const int weight = e.font_face.empty() ? 700 : e.font_weight;
    const int id = atlas.font(e.font_face, e.size, weight, italic);
    e.cached_font_id = id;
    e.cached_font_gen = gen;
    return id;
}

std::uint32_t faint_rgba(std::uint32_t c) { return (c & 0xFFFFFF00u) | ((c & 0xFFu) / 3u); }

// Running widths of an input's characters in pixels (a surrogate pair's width on its first half).
void input_prefix(int font, const std::wstring& text, std::vector<int>& prefix) {
    HudGlyphAtlas& atlas = hud_glyph_atlas();
    const int n = static_cast<int>(text.size());
    prefix.assign(static_cast<std::size_t>(n + 1), 0);
    int sum2 = 0;
    for (int i = 0; i < n;) {
        int units = 1;
        const std::uint32_t cp = code_point(text.c_str(), n, i, units);
        if (cp != L'\n') sum2 += atlas.advance2(font, cp);
        for (int u = 0; u < units; ++u) prefix[static_cast<std::size_t>(i + u + 1)] = (sum2 + 1) / kTextScale;
        i += units;
    }
}

bool draw_input_d3d9(HudD3D9Pass& pass, HudElement& e, int opacity) {
    // Check font before emitting box vertices so a fallback to VGUI never draws the box twice.
    const int font = element_font(e);
    if (!font) return false;
    const int x0 = static_cast<int>(e.x * pass.wide), y0 = static_cast<int>(e.y * pass.tall);
    const int x1 = static_cast<int>((e.x + e.w) * pass.wide), y1 = static_cast<int>((e.y + e.h) * pass.tall);
    const float fx0 = static_cast<float>(x0), fy0 = static_cast<float>(y0), fx1 = static_cast<float>(x1), fy1 = static_cast<float>(y1);
    // Invisible (off screen or outside its clip): nothing is drawn. A pending click still goes on below;
    // the field's inside is then empty too, so it returns before drawing anything.
    const bool box_visible = sync_scissor_for_bounds(pass, fx0 - 2.0f, fy0 - 2.0f, fx1 + 2.0f, fy1 + 2.0f);
    if (!box_visible && e.click_x < 0.0f) return true;
    const bool focused = hud_overlay().focused() == &e;
    const float radius = e.corner_radius * static_cast<float>(pass.tall);
    if (box_visible) {
        if (e.color & 0xFFu) {
            const std::uint32_t c = hud_d3d9_color(e.color, opacity);
            if (radius > 0.0f) {
                const std::uint32_t corners[4] = {c, c, c, c};
                hud_aa_box_fill(pass.verts, (fx0 + fx1) * 0.5f, (fy0 + fy1) * 0.5f, fx1 - fx0, fy1 - fy0, radius, 0.0f, corners);
            } else {
                hud_aa_solid_rect(pass.verts, fx0, fy0, fx1, fy1, c);
            }
        }
        // Respect the caller's configured border color (allows mods to style focus borders cleanly).
        if (e.border & 0xFFu) {
            if (radius > 0.0f)
                hud_aa_box_border(pass.verts, (fx0 + fx1) * 0.5f, (fy0 + fy1) * 0.5f, fx1 - fx0, fy1 - fy0, radius, 0.0f, hud_d3d9_color(e.border, opacity));
            else hud_aa_rect_border(pass.verts, fx0, fy0, fx1, fy1, hud_d3d9_color(e.border, opacity));
        }
    }

    const std::uint32_t ftag = 0x80000000u | static_cast<std::uint32_t>(font); // high bit: not a VGUI HFont

    if (e.text.size() > static_cast<std::size_t>(max_input_chars)) e.text.resize(static_cast<std::size_t>(max_input_chars));
    const int n = static_cast<int>(e.text.size());
    if (e.caret < 0 || e.caret > n) e.caret = n;
    if (e.anchor < 0 || e.anchor > n) e.anchor = e.caret;
    if (e.scroll < 0 || e.scroll > n) e.scroll = 0;

    int th = hud_glyph_atlas().line_height(font);
    if (th <= 0) th = e.size;
    // Atlas font ids are reused after an atlas reset, so the prefix is also keyed by the atlas generation
    // (inputs never use layout_gen otherwise; a later kind change to text resets layout_font instead).
    const std::uint32_t atlas_gen = hud_glyph_atlas().generation();
    if (e.measured != e.text || e.measured_font != ftag || e.layout_gen != atlas_gen || e.prefix.size() != static_cast<std::size_t>(n + 1)) {
        input_prefix(font, e.text, e.prefix);
        e.measured = e.text;
        e.measured_font = ftag;
        e.layout_gen = atlas_gen;
    }
    e.text_tall = th;

    const std::vector<int>& prefix = e.prefix;
    auto width = [&](int from, int to) { return to <= from ? 0 : prefix[static_cast<std::size_t>(to)] - prefix[static_cast<std::size_t>(from)]; };
    auto nearest = [&](int from, int to, int px) {
        int best = from, best_distance = 1 << 30;
        for (int i = from; i <= to; ++i) {
            const int d = width(from, i) - px;
            const int distance = d < 0 ? -d : d;
            if (distance < best_distance) { best_distance = distance; best = i; }
            if (d > 0) break;
        }
        return best;
    };

    const int pad = 4, room = x1 - x0 - 2 * pad - 3;
    // The field's inside, within the element's clip.
    int sx0 = std::max(0, std::min(pass.wide, x0 + 1));
    int sy0 = std::max(0, std::min(pass.tall, y0 + 1));
    int sx1 = std::max(sx0, std::min(pass.wide, x1 - 1));
    int sy1 = std::max(sy0, std::min(pass.tall, y1 - 1));
    if (pass.clip_on) {
        sx0 = std::max(sx0, pass.clip[0]);
        sy0 = std::max(sy0, pass.clip[1]);
        sx1 = std::min(sx1, pass.clip[2]);
        sy1 = std::min(sy1, pass.clip[3]);
    }
    if (sx0 >= sx1 || sy0 >= sy1) return true; // inside completely clipped away: never pass an empty rect to SetScissorRect
    commit_shapes(pass);
    apply_scissor(pass, true, sx0, sy0, sx1, sy1);
    const D3DCOLOR text_tint = hud_d3d9_color(e.text_color, opacity);
    const D3DCOLOR hint_tint = hud_d3d9_color(faint_rgba(e.text_color), opacity);
    const D3DCOLOR select_tint = hud_d3d9_color(0x3070D0C0u, opacity);

    if (e.multiline) {
        e.lines = wrap_lines(e.text, e.prefix, room);
        const int count = static_cast<int>(e.lines.size());
        const int visible = (y1 - y0 - 2 * pad) / th > 0 ? (y1 - y0 - 2 * pad) / th : 1;
        if (e.click_x >= 0 && e.click_y >= 0) {
            int row = e.top_line + (static_cast<int>(e.click_y * pass.tall) - (y0 + pad)) / th;
            if (row < 0) row = 0;
            if (row >= count) row = count - 1;
            const auto& l = e.lines[static_cast<std::size_t>(row)];
            const int best = nearest(l.first, line_end(e.text, l), static_cast<int>(e.click_x * pass.wide) - (x0 + pad));
            e.caret = best;
            if (!e.click_extend) e.anchor = best;
            e.click_x = e.click_y = -1.0f;
        }
        const int caret_line = line_of(e.lines, e.caret);
        if (caret_line < e.top_line) e.top_line = caret_line;
        if (caret_line >= e.top_line + visible) e.top_line = caret_line - visible + 1;
        if (e.top_line > count - 1) e.top_line = count - 1;
        if (e.top_line < 0) e.top_line = 0;
        const int a = e.caret < e.anchor ? e.caret : e.anchor, b = e.caret < e.anchor ? e.anchor : e.caret;
        const int tx = x0 + pad;
        if (e.text.empty() && !e.hint.empty()) draw_glyph_run(pass, font, e.hint.c_str(), 0, static_cast<int>(e.hint.size()), tx, y0 + pad, hint_tint);
        for (int row = e.top_line; row < count && row < e.top_line + visible; ++row) {
            const auto& l = e.lines[static_cast<std::size_t>(row)];
            const int ty = y0 + pad + (row - e.top_line) * th;
            if (focused && a != b) {
                const int sa = a > l.first ? a : l.first, sb = b < l.second ? b : l.second;
                const bool breaks = b > l.second && a <= l.second && l.second < n;
                if (sb > sa || breaks) {
                    hud_aa_solid_rect(pass.verts, static_cast<float>(tx + width(l.first, sa)), static_cast<float>(ty),
                                      static_cast<float>(tx + width(l.first, sb > sa ? sb : sa) + (breaks ? 6 : 1)),
                                      static_cast<float>(ty + th), select_tint);
                }
            }
            int end = l.second;
            if (end > l.first && e.text[static_cast<std::size_t>(end - 1)] == L'\n') --end;
            if (end > l.first) draw_glyph_run(pass, font, e.text.c_str(), l.first, end, tx, ty, text_tint);
            if (focused && row == caret_line && (GetTickCount() / 500) % 2 == 0) {
                const float cx = static_cast<float>(tx + width(l.first, e.caret) + (e.caret > l.first ? 1 : 0));
                const float ctop = static_cast<float>(ty) + std::max(2.0f, static_cast<float>(th) * 0.22f);
                const float cbot = static_cast<float>(ty + th) - std::max(2.0f, static_cast<float>(th) * 0.16f);
                hud_aa_solid_rect(pass.verts, cx, ctop, cx + 1.25f, std::max(ctop + 4.0f, cbot), text_tint);
            }
        }
    } else {
        e.lines.clear();
        if (e.caret < e.scroll) e.scroll = e.caret;
        while (e.scroll < e.caret && width(e.scroll, e.caret) > room) ++e.scroll;
        if (e.scroll > 0 && width(0, n) <= room) e.scroll = 0;
        int end = n;
        while (end > e.scroll && width(e.scroll, end) > room) --end;
        const int shown_w = width(e.scroll, end);
        int tx = x0 + pad;
        if (e.scroll == 0 && shown_w < room) {
            if (e.align == HudAlign::center) tx = x0 + ((x1 - x0) - shown_w) / 2;
            else if (e.align == HudAlign::right) tx = x1 - pad - shown_w;
        }
        if (e.click_x >= 0) {
            const int best = nearest(e.scroll, n, static_cast<int>(e.click_x * pass.wide) - tx);
            e.caret = best;
            if (!e.click_extend) e.anchor = best;
            e.click_x = e.click_y = -1.0f;
        }
        const int ty = y0 + ((y1 - y0) - th) / 2;
        if (focused && e.caret != e.anchor) {
            int a = e.caret < e.anchor ? e.caret : e.anchor, b = e.caret < e.anchor ? e.anchor : e.caret;
            if (a < e.scroll) a = e.scroll;
            if (b > end) b = end;
            if (b > a) {
                hud_aa_solid_rect(pass.verts, static_cast<float>(tx + width(e.scroll, a)), static_cast<float>(ty),
                                  static_cast<float>(tx + width(e.scroll, b) + 1), static_cast<float>(ty + th), select_tint);
            }
        }
        if (end > e.scroll) draw_glyph_run(pass, font, e.text.c_str(), e.scroll, end, tx, ty, text_tint);
        else if (n == 0 && !e.hint.empty()) {
            int htx = x0 + pad;
            if (e.align == HudAlign::center) {
                std::vector<int> hp;
                input_prefix(font, e.hint, hp);
                const int hw = hp.empty() ? 0 : hp.back();
                if (hw < room) htx = x0 + ((x1 - x0) - hw) / 2;
            }
            draw_glyph_run(pass, font, e.hint.c_str(), 0, static_cast<int>(e.hint.size()), htx, ty, hint_tint);
        }
        if (focused && (GetTickCount() / 500) % 2 == 0) {
            const float cx = static_cast<float>(tx + width(e.scroll, e.caret) + (e.caret > e.scroll ? 1 : 0));
            const float ctop = static_cast<float>(ty) + std::max(2.0f, static_cast<float>(th) * 0.22f);
            const float cbot = static_cast<float>(ty + th) - std::max(2.0f, static_cast<float>(th) * 0.16f);
            hud_aa_solid_rect(pass.verts, cx, ctop, cx + 1.25f, std::max(ctop + 4.0f, cbot), text_tint);
        }
    }
    commit_shapes(pass);
    return true;
}

// Ensures e.layout_lines / e.text_wide / e.text_tall are up to date for (font, max2) without
// redoing hud_layout_text on frames where text, font, wrap width and atlas generation are unchanged.
bool ensure_text_layout(HudElement& e, int wide, int& font_out, int& line_h_out, int& advance_out) {
    if (e.text.empty()) {
        if (e.text_wide != 0 || e.text_tall != 0) {
            e.text_wide = e.text_tall = 0;
            hud_overlay().note_layout_changed();
            hud_bridge_sync_text_size(e.owner, e.id.c_str(), 0, 0);
        }
        e.layout_lines.clear();
        font_out = line_h_out = advance_out = 0;
        return true;
    }
    const int font = element_font(e);
    if (!font) return false;
    HudGlyphAtlas& atlas = hud_glyph_atlas();
    const std::uint32_t gen = atlas.generation();
    const int max2 = e.wrap_width > 0.0f ? static_cast<int>(e.wrap_width * static_cast<float>(wide)) * kTextScale : 0;
    if (e.layout_font != font || e.layout_max2 != max2 || e.layout_gen != gen) {
        e.layout_widest = hud_layout_text(atlas, font, e.text.c_str(), static_cast<int>(e.text.size()), max2, e.layout_lines);
        e.layout_font = font;
        e.layout_max2 = max2;
        e.layout_gen = gen;
    }
    const int count = static_cast<int>(e.layout_lines.size());
    const int line_h = atlas.line_height(font);
    const int advance = hud_line_advance(line_h, e.line_spacing);
    int block_w = (e.layout_widest + 1) / kTextScale;
    int block_h = count > 0 ? line_h + (count - 1) * advance : 0;
    if (e.arc_radius > 0.0f && count > 0) { // along a circle: the first line, with its extra room
        const std::size_t end = std::min(e.text.find(L'\n'), e.text.size());
        float w = 0.0f;
        for (int i = 0, letters = 0; i < static_cast<int>(end);) {
            int units = 1;
            const std::uint32_t cp = code_point(e.text.c_str(), static_cast<int>(end), i, units);
            i += units;
            if (cp >= 32) w += static_cast<float>(atlas.advance2(font, cp)) / kTextScale + (letters++ ? e.arc_spacing * static_cast<float>(e.size) : 0.0f);
        }
        block_w = std::max(1, static_cast<int>(w + 0.5f));
        block_h = line_h;
    }
    if (e.text_wide != block_w || e.text_tall != block_h) {
        e.text_wide = block_w;
        e.text_tall = block_h;
        hud_overlay().note_layout_changed();
        hud_bridge_sync_text_size(e.owner, e.id.c_str(), block_w, block_h);
    }
    font_out = font;
    line_h_out = line_h;
    advance_out = advance;
    return true;
}

bool draw_text_d3d9(HudD3D9Pass& pass, HudElement& e, int opacity) {
    int font = 0, line_h = 0, advance = 0;
    if (!ensure_text_layout(e, pass.wide, font, line_h, advance)) return false;
    if (e.text.empty()) return true;
    const D3DCOLOR tint = hud_d3d9_color(e.color, opacity);
    if ((tint >> 24) == 0) return true;
    if (e.arc_radius > 0.0f || e.angle != 0.0f) return draw_turned_text_d3d9(pass, e, line_h, advance, tint);
    const int x0 = static_cast<int>(e.x * pass.wide), y0 = static_cast<int>(e.y * pass.tall);
    const int block_w = e.text_wide, block_h = e.text_tall;
    const int top = e.valign == HudVAlign::middle ? y0 - block_h / 2 : e.valign == HudVAlign::bottom ? y0 - block_h : y0;
    const int left_min = e.align == HudAlign::center ? x0 - block_w / 2 : e.align == HudAlign::right ? x0 - block_w : x0;
    const float margin = static_cast<float>(e.size / 2 + 4);
    if (!sync_scissor_for_bounds(pass, static_cast<float>(left_min) - margin, static_cast<float>(top) - 2.0f,
                                 static_cast<float>(left_min + block_w) + margin, static_cast<float>(top + block_h) + 2.0f))
        return true;
    const int count = static_cast<int>(e.layout_lines.size());
    const int bar = line_h >= 28 ? line_h / 14 : 1;
    for (int k = 0; k < count; ++k) {
        const HudTextLine& l = e.layout_lines[static_cast<std::size_t>(k)];
        const int lw = (l.width2 + 1) / kTextScale;
        const int left = e.align == HudAlign::center ? x0 - lw / 2 : e.align == HudAlign::right ? x0 - lw : x0;
        const int ly = top + k * advance;
        // Lines outside the screen or clip rectangle are skipped whole (long scrolled texts).
        if (ly >= pass.tall || ly + line_h <= 0 || static_cast<float>(left + lw) + margin <= 0.0f ||
            static_cast<float>(left) - margin >= static_cast<float>(pass.wide))
            continue;
        if (pass.clip_on && (ly >= pass.clip[3] || ly + line_h <= pass.clip[1] ||
                             static_cast<float>(left + lw) + margin <= static_cast<float>(pass.clip[0]) ||
                             static_cast<float>(left) - margin >= static_cast<float>(pass.clip[2])))
            continue;
        draw_glyph_run(pass, font, e.text.c_str(), l.start, l.end, left, ly, tint);
        if (e.font_flags & hud_font_underline)
            hud_aa_solid_rect(pass.verts, static_cast<float>(left), static_cast<float>(ly + line_h * 17 / 20), static_cast<float>(left + lw),
                              static_cast<float>(ly + line_h * 17 / 20 + bar), tint);
        if (e.font_flags & hud_font_strikeout)
            hud_aa_solid_rect(pass.verts, static_cast<float>(left), static_cast<float>(ly + line_h * 11 / 20), static_cast<float>(left + lw),
                              static_cast<float>(ly + line_h * 11 / 20 + bar), tint);
    }
    return true;
}

bool draw_sprite_d3d9(HudD3D9Pass& pass, HudElement& e, int opacity) {
    const D3DCOLOR tint = hud_d3d9_color(e.color, opacity);
    if ((tint >> 24) == 0) return true;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float c[8] = {};
    if (e.angle == 0.0f) {
        x0 = e.x * static_cast<float>(pass.wide);
        y0 = e.y * static_cast<float>(pass.tall);
        x1 = (e.x + e.w) * static_cast<float>(pass.wide);
        y1 = (e.y + e.h) * static_cast<float>(pass.tall);
        if (!sync_scissor_for_bounds(pass, x0, y0, x1, y1)) return true;
    } else {
        rotated_corners((e.x + e.w * 0.5f) * pass.wide, (e.y + e.h * 0.5f) * pass.tall, e.w * pass.wide, e.h * pass.tall, e.angle, c);
        const float min_x = std::min(std::min(c[0], c[2]), std::min(c[4], c[6])) - 1.0f;
        const float max_x = std::max(std::max(c[0], c[2]), std::max(c[4], c[6])) + 1.0f;
        const float min_y = std::min(std::min(c[1], c[3]), std::min(c[5], c[7])) - 1.0f;
        const float max_y = std::max(std::max(c[1], c[3]), std::max(c[5], c[7])) + 1.0f;
        if (!sync_scissor_for_bounds(pass, min_x, min_y, max_x, max_y)) return true;
    }
    const SpriteTex* s = sprite_texture(static_cast<IDirect3DDevice9*>(pass.device), e);
    if (!s || !s->tex) return true; // missing or unreadable: logged once, nothing drawn
    const float u0 = e.u0 * s->us, u1 = e.u1 * s->us, v0 = e.v0 * s->vs, v1 = e.v1 * s->vs;
    commit_shapes(pass);
    bind_texture(pass, s->tex, 1, false);
    if (e.angle == 0.0f) {
        push_tex_quad(pass, x0, y0, x1, y1, u0, v0, u1, v1, tint);
        return true;
    }
    const std::size_t base = pass.stream.size();
    pass.stream.resize(base + 6);
    TexVertex* v = pass.stream.data() + base;
    v[0] = {c[0] - 0.5f, c[1] - 0.5f, 0.0f, 1.0f, tint, u0, v0};
    v[1] = {c[2] - 0.5f, c[3] - 0.5f, 0.0f, 1.0f, tint, u1, v0};
    v[2] = {c[4] - 0.5f, c[5] - 0.5f, 0.0f, 1.0f, tint, u1, v1};
    v[3] = v[0];
    v[4] = v[2];
    v[5] = {c[6] - 0.5f, c[7] - 0.5f, 0.0f, 1.0f, tint, u0, v1};
    return true;
}

} // namespace

std::uint32_t hud_d3d9_color(std::uint32_t rgba, int opacity) {
    if (opacity < 0) opacity = 0;
    if (opacity > 255) opacity = 255;
    const std::uint32_t a = ((rgba & 0xFFu) * static_cast<std::uint32_t>(opacity) + 127u) / 255u;
    const std::uint32_t rgb = (rgba >> 8) & 0x00FFFFFFu;
    return (a << 24) | rgb;
}

void hud_aa_solid_rect(std::vector<HudD3D9ColorVertex>& out, float x0, float y0, float x1, float y1, std::uint32_t argb) {
    if ((argb >> 24) == 0 || x1 <= x0 || y1 <= y0) return;
    push_quad(out, make_v(x0, y0, argb), make_v(x1, y0, argb), make_v(x1, y1, argb), make_v(x0, y1, argb));
}

void hud_aa_rect_border(std::vector<HudD3D9ColorVertex>& out, float x0, float y0, float x1, float y1, std::uint32_t argb) {
    if ((argb >> 24) == 0 || x1 <= x0 || y1 <= y0) return;
    hud_aa_solid_rect(out, x0, y0, x1, y0 + 1.0f, argb);
    if (y1 - y0 > 1.0f) hud_aa_solid_rect(out, x0, y1 - 1.0f, x1, y1, argb);
    if (y1 - y0 > 2.0f) {
        hud_aa_solid_rect(out, x0, y0 + 1.0f, x0 + 1.0f, y1 - 1.0f, argb);
        if (x1 - x0 > 1.0f) hud_aa_solid_rect(out, x1 - 1.0f, y0 + 1.0f, x1, y1 - 1.0f, argb);
    }
}

void hud_aa_line(std::vector<HudD3D9ColorVertex>& out, float x0, float y0, float x1, float y1, float width, std::uint32_t argb) {
    if ((argb >> 24) == 0) return;
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (!(len > 1e-4f)) return;
    const float tx = dx / len, ty = dy / len;
    const float nx = -ty, ny = tx;

    const float w = std::max(1.0f, width);
    const float feather = 1.0f;
    const float half_core = std::max(0.0f, (w - feather) * 0.5f);
    const float half_out = half_core + feather;
    const float cap_in = std::min(0.25f, len * 0.25f);
    const float cap_out = 0.75f;

    const float ts[4] = {-cap_out, cap_in, len - cap_in, len + cap_out};
    const bool t_solid[4] = {false, true, true, false};

    float ns[4];
    bool n_solid[4];
    int n_count = 0;
    if (half_core > 1e-4f) {
        ns[0] = -half_out; ns[1] = -half_core; ns[2] = half_core; ns[3] = half_out;
        n_solid[0] = false; n_solid[1] = true; n_solid[2] = true; n_solid[3] = false;
        n_count = 4;
    } else {
        ns[0] = -half_out; ns[1] = 0.0f; ns[2] = half_out;
        n_solid[0] = false; n_solid[1] = true; n_solid[2] = false;
        n_count = 3;
    }

    const std::uint32_t clr = clear_color(argb);
    HudD3D9ColorVertex grid[4][4];
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < n_count; ++j) {
            const float px = x0 + tx * ts[i] + nx * ns[j];
            const float py = y0 + ty * ts[i] + ny * ns[j];
            grid[i][j] = make_v(px, py, (t_solid[i] && n_solid[j]) ? argb : clr);
        }
    }
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < n_count - 1; ++j)
            push_quad(out, grid[i][j], grid[i + 1][j], grid[i + 1][j + 1], grid[i][j + 1]);
}

void hud_aa_polyline(std::vector<HudD3D9ColorVertex>& out, const float* xy, int count, float width, std::uint32_t argb, bool closed) {
    if ((argb >> 24) == 0 || !xy || count < 2) return;
    // Remove consecutive duplicate points so edge normals are always well-defined.
    static std::vector<float> px, py, enx, eny, mx, my;
    px.clear();
    py.clear();
    for (int i = 0; i < count; ++i) {
        const float x = xy[2 * i], y = xy[2 * i + 1];
        if (!px.empty()) {
            const float dx = x - px.back(), dy = y - py.back();
            if (dx * dx + dy * dy < 1e-6f) continue;
        }
        px.push_back(x);
        py.push_back(y);
    }
    if (closed && px.size() > 1) {
        const float dx = px.back() - px.front(), dy = py.back() - py.front();
        if (dx * dx + dy * dy < 1e-6f) {
            px.pop_back();
            py.pop_back();
        }
    }
    const int n = static_cast<int>(px.size());
    if (n < 2) return;
    if (n == 2) {
        hud_aa_line(out, px[0], py[0], px[1], py[1], width, argb);
        return;
    }
    if (closed && n < 3) return;

    const int segs = closed ? n : n - 1;
    enx.resize(static_cast<std::size_t>(segs));
    eny.resize(static_cast<std::size_t>(segs));
    for (int i = 0; i < segs; ++i) {
        const int j = (i + 1) % n;
        const float dx = px[j] - px[i], dy = py[j] - py[i];
        const float inv = 1.0f / std::sqrt(dx * dx + dy * dy);
        enx[i] = -dy * inv;
        eny[i] = dx * inv;
    }

    mx.resize(static_cast<std::size_t>(n));
    my.resize(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        if (!closed && i == 0) {
            mx[i] = enx[0]; my[i] = eny[0];
        } else if (!closed && i == n - 1) {
            mx[i] = enx[segs - 1]; my[i] = eny[segs - 1];
        } else {
            const int prev = (i - 1 + segs) % segs;
            const int next = i % segs;
            miter_vector(enx[prev], eny[prev], enx[next], eny[next], mx[i], my[i]);
        }
    }

    const float w = std::max(1.0f, width);
    const float feather = 1.0f;
    const float half_core = std::max(0.0f, (w - feather) * 0.5f);
    const float half_out = half_core + feather;
    const std::uint32_t clr = clear_color(argb);

    float offs[4];
    std::uint32_t cols[4];
    int bands = 0;
    if (half_core > 1e-4f) {
        offs[0] = -half_out; offs[1] = -half_core; offs[2] = half_core; offs[3] = half_out;
        cols[0] = clr; cols[1] = argb; cols[2] = argb; cols[3] = clr;
        bands = 3;
    } else {
        offs[0] = -half_out; offs[1] = 0.0f; offs[2] = half_out;
        cols[0] = clr; cols[1] = argb; cols[2] = clr;
        bands = 2;
    }

    auto vtx = [&](int idx, int band) -> HudD3D9ColorVertex {
        const int k = idx % n;
        return make_v(px[k] + mx[k] * offs[band], py[k] + my[k] * offs[band], cols[band]);
    };
    for (int i = 0; i < segs; ++i) {
        for (int b = 0; b < bands; ++b)
            push_quad(out, vtx(i, b), vtx(i + 1, b), vtx(i + 1, b + 1), vtx(i, b + 1));
    }
}

void hud_aa_polygon_fill(std::vector<HudD3D9ColorVertex>& out, const float* xy, int count, std::uint32_t argb) {
    if ((argb >> 24) == 0 || !xy || count < 3) return;
    static std::vector<float> px, py, enx, eny;
    static std::vector<HudD3D9ColorVertex> inner, outer;
    px.clear();
    py.clear();
    for (int i = 0; i < count; ++i) {
        const float x = xy[2 * i], y = xy[2 * i + 1];
        if (!px.empty()) {
            const float dx = x - px.back(), dy = y - py.back();
            if (dx * dx + dy * dy < 1e-6f) continue;
        }
        px.push_back(x);
        py.push_back(y);
    }
    if (px.size() > 1) {
        const float dx = px.back() - px.front(), dy = py.back() - py.front();
        if (dx * dx + dy * dy < 1e-6f) {
            px.pop_back();
            py.pop_back();
        }
    }
    const int n = static_cast<int>(px.size());
    if (n < 3) return;

    // Normalize to clockwise in y-down screen coordinates (positive signed area) so outward
    // edge normal of edge i -> i+1 is always (dy / len, -dx / len).
    float area2 = 0.0f;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        area2 += px[i] * py[j] - px[j] * py[i];
    }
    if (std::fabs(area2) < 1e-4f) return;
    if (area2 < 0.0f) {
        std::reverse(px.begin(), px.end());
        std::reverse(py.begin(), py.end());
    }

    float cx = 0.0f, cy = 0.0f;
    for (int i = 0; i < n; ++i) { cx += px[i]; cy += py[i]; }
    cx /= static_cast<float>(n);
    cy /= static_cast<float>(n);

    enx.resize(static_cast<std::size_t>(n));
    eny.resize(static_cast<std::size_t>(n));
    float min_c_dist = 1e9f;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        const float dx = px[j] - px[i], dy = py[j] - py[i];
        const float inv = 1.0f / std::sqrt(dx * dx + dy * dy);
        enx[i] = dy * inv;
        eny[i] = -dx * inv;
        const float dist = (px[i] - cx) * enx[i] + (py[i] - cy) * eny[i];
        if (dist < min_c_dist) min_c_dist = dist;
    }

    const float inset = std::max(0.0f, std::min(0.5f, min_c_dist * 0.45f));
    const float outset = 0.5f;
    const std::uint32_t clr = clear_color(argb);

    inner.resize(static_cast<std::size_t>(n));
    outer.resize(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        const int prev = (i - 1 + n) % n;
        float mx = 0.0f, my = 0.0f;
        miter_vector(enx[prev], eny[prev], enx[i], eny[i], mx, my);
        inner[i] = make_v(px[i] - mx * inset, py[i] - my * inset, argb);
        outer[i] = make_v(px[i] + mx * outset, py[i] + my * outset, clr);
    }

    // Solid interior fan.
    for (int i = 1; i + 1 < n; ++i) push_tri(out, inner[0], inner[i], inner[i + 1]);
    // 1 px Gouraud alpha-feathered perimeter fringe.
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        push_quad(out, inner[i], outer[i], outer[j], inner[j]);
    }
}

void hud_aa_strip_fill(std::vector<HudD3D9ColorVertex>& out, const float* xy, int count, std::uint32_t argb) {
    if ((argb >> 24) == 0 || !xy || count < 4 || (count % 2) != 0) return;
    const int m_raw = count / 2;
    auto ax = [&](int k) { return xy[4 * k + 0]; };
    auto ay = [&](int k) { return xy[4 * k + 1]; };
    auto bx = [&](int k) { return xy[4 * k + 2]; };
    auto by = [&](int k) { return xy[4 * k + 3]; };

    // Detect whether the strip closes back on itself (e.g. a full ring built with hud_strip).
    const float d_a = std::hypot(ax(0) - ax(m_raw - 1), ay(0) - ay(m_raw - 1));
    const float d_b = std::hypot(bx(0) - bx(m_raw - 1), by(0) - by(m_raw - 1));
    const bool closed = (m_raw >= 4 && d_a < 0.5f && d_b < 0.5f);
    const int m = closed ? m_raw - 1 : m_raw;
    const int segs = closed ? m : m - 1;
    if (segs < 1) return;

    // Outward unit normal for each segment of rail A (pointing away from B) and rail B (pointing away from A).
    static std::vector<float> nax, nay, nbx, nby;
    static std::vector<float> a_in_x, a_in_y, a_out_x, a_out_y, b_in_x, b_in_y, b_out_x, b_out_y;
    nax.resize(static_cast<std::size_t>(segs)); nay.resize(static_cast<std::size_t>(segs));
    nbx.resize(static_cast<std::size_t>(segs)); nby.resize(static_cast<std::size_t>(segs));
    for (int k = 0; k < segs; ++k) {
        const int kn = (k + 1) % m;
        const float mid_ab_x = 0.5f * ((ax(k) + ax(kn)) - (bx(k) + bx(kn)));
        const float mid_ab_y = 0.5f * ((ay(k) + ay(kn)) - (by(k) + by(kn)));

        float dax = ax(kn) - ax(k), day = ay(kn) - ay(k);
        float la = std::sqrt(dax * dax + day * day);
        if (la > 1e-4f) {
            float nx = -day / la, ny = dax / la;
            if (nx * mid_ab_x + ny * mid_ab_y < 0.0f) { nx = -nx; ny = -ny; }
            nax[k] = nx; nay[k] = ny;
        } else {
            const float lb = std::sqrt(mid_ab_x * mid_ab_x + mid_ab_y * mid_ab_y);
            nax[k] = lb > 1e-4f ? mid_ab_x / lb : 0.0f;
            nay[k] = lb > 1e-4f ? mid_ab_y / lb : -1.0f;
        }

        float dbx = bx(kn) - bx(k), dby = by(kn) - by(k);
        float lb = std::sqrt(dbx * dbx + dby * dby);
        if (lb > 1e-4f) {
            float nx = -dby / lb, ny = dbx / lb;
            if (nx * mid_ab_x + ny * mid_ab_y > 0.0f) { nx = -nx; ny = -ny; }
            nbx[k] = nx; nby[k] = ny;
        } else {
            const float la2 = std::sqrt(mid_ab_x * mid_ab_x + mid_ab_y * mid_ab_y);
            nbx[k] = la2 > 1e-4f ? -mid_ab_x / la2 : 0.0f;
            nby[k] = la2 > 1e-4f ? -mid_ab_y / la2 : 1.0f;
        }
    }

    // Mitered outward offset vectors per vertex on rail A and rail B.
    a_in_x.resize(m); a_in_y.resize(m); a_out_x.resize(m); a_out_y.resize(m);
    b_in_x.resize(m); b_in_y.resize(m); b_out_x.resize(m); b_out_y.resize(m);
    for (int k = 0; k < m; ++k) {
        float max_v = 0.0f, may_v = 0.0f, mbx_v = 0.0f, mby_v = 0.0f;
        if (!closed && k == 0) {
            max_v = nax[0]; may_v = nay[0];
            mbx_v = nbx[0]; mby_v = nby[0];
        } else if (!closed && k == m - 1) {
            max_v = nax[segs - 1]; may_v = nay[segs - 1];
            mbx_v = nbx[segs - 1]; mby_v = nby[segs - 1];
        } else {
            const int prev = (k - 1 + segs) % segs;
            const int next = k % segs;
            miter_vector(nax[prev], nay[prev], nax[next], nay[next], max_v, may_v);
            miter_vector(nbx[prev], nby[prev], nbx[next], nby[next], mbx_v, mby_v);
        }
        const float thickness = std::hypot(ax(k) - bx(k), ay(k) - by(k));
        const float inset = std::min(0.5f, thickness * 0.4f);
        const float outset = 0.5f;
        a_in_x[k] = ax(k) - max_v * inset;   a_in_y[k] = ay(k) - may_v * inset;
        a_out_x[k] = ax(k) + max_v * outset; a_out_y[k] = ay(k) + may_v * outset;
        b_in_x[k] = bx(k) - mbx_v * inset;   b_in_y[k] = by(k) - mby_v * inset;
        b_out_x[k] = bx(k) + mbx_v * outset; b_out_y[k] = by(k) + mby_v * outset;
    }

    const std::uint32_t clr = clear_color(argb);

    // If open, compute feathered start and end caps perpendicular to the end edges.
    float c0x = 0.0f, c0y = 0.0f, c0_in = 0.0f;
    float c1x = 0.0f, c1y = 0.0f, c1_in = 0.0f;
    if (!closed) {
        auto cap_dir = [&](int end_k, int adj_k, float& nx, float& ny, float& inset_out) {
            const float ex = ax(end_k) - bx(end_k), ey = ay(end_k) - by(end_k);
            const float el = std::sqrt(ex * ex + ey * ey);
            const float rx = 0.5f * ((ax(end_k) - ax(adj_k)) + (bx(end_k) - bx(adj_k)));
            const float ry = 0.5f * ((ay(end_k) - ay(adj_k)) + (by(end_k) - by(adj_k)));
            const float rl = std::sqrt(rx * rx + ry * ry);
            inset_out = std::min(0.5f, rl * 0.35f);
            if (el > 1e-4f) {
                nx = -ey / el; ny = ex / el;
                if (nx * rx + ny * ry < 0.0f) { nx = -nx; ny = -ny; }
            } else if (rl > 1e-4f) {
                nx = rx / rl; ny = ry / rl;
            } else {
                nx = 0.0f; ny = 0.0f; inset_out = 0.0f;
            }
        };
        cap_dir(0, 1, c0x, c0y, c0_in);
        cap_dir(m - 1, m - 2, c1x, c1y, c1_in);
        // Pull the end core vertices slightly inward so the 1 px cap feather straddles the exact end.
        a_in_x[0] -= c0x * c0_in; a_in_y[0] -= c0y * c0_in;
        b_in_x[0] -= c0x * c0_in; b_in_y[0] -= c0y * c0_in;
        a_out_x[0] -= c0x * c0_in; a_out_y[0] -= c0y * c0_in;
        b_out_x[0] -= c0x * c0_in; b_out_y[0] -= c0y * c0_in;

        a_in_x[m - 1] -= c1x * c1_in; a_in_y[m - 1] -= c1y * c1_in;
        b_in_x[m - 1] -= c1x * c1_in; b_in_y[m - 1] -= c1y * c1_in;
        a_out_x[m - 1] -= c1x * c1_in; a_out_y[m - 1] -= c1y * c1_in;
        b_out_x[m - 1] -= c1x * c1_in; b_out_y[m - 1] -= c1y * c1_in;
    }

    // Body quads: solid core + feathered rail A + feathered rail B (zero internal seam feathering).
    for (int k = 0; k < segs; ++k) {
        const int kn = (k + 1) % m;
        const HudD3D9ColorVertex ai0 = make_v(a_in_x[k], a_in_y[k], argb);
        const HudD3D9ColorVertex ai1 = make_v(a_in_x[kn], a_in_y[kn], argb);
        const HudD3D9ColorVertex bi0 = make_v(b_in_x[k], b_in_y[k], argb);
        const HudD3D9ColorVertex bi1 = make_v(b_in_x[kn], b_in_y[kn], argb);
        const HudD3D9ColorVertex ao0 = make_v(a_out_x[k], a_out_y[k], clr);
        const HudD3D9ColorVertex ao1 = make_v(a_out_x[kn], a_out_y[kn], clr);
        const HudD3D9ColorVertex bo0 = make_v(b_out_x[k], b_out_y[k], clr);
        const HudD3D9ColorVertex bo1 = make_v(b_out_x[kn], b_out_y[kn], clr);
        push_quad(out, ai0, bi0, bi1, ai1);
        push_quad(out, ao0, ai0, ai1, ao1);
        push_quad(out, bi0, bo0, bo1, bi1);
    }

    if (!closed) {
        auto emit_cap = [&](int k, float cx_n, float cy_n, float c_in) {
            const float step = c_in + 0.5f;
            const HudD3D9ColorVertex ai = make_v(a_in_x[k], a_in_y[k], argb);
            const HudD3D9ColorVertex bi = make_v(b_in_x[k], b_in_y[k], argb);
            const HudD3D9ColorVertex ao = make_v(a_out_x[k], a_out_y[k], clr);
            const HudD3D9ColorVertex bo = make_v(b_out_x[k], b_out_y[k], clr);
            const HudD3D9ColorVertex ae = make_v(a_in_x[k] + cx_n * step, a_in_y[k] + cy_n * step, clr);
            const HudD3D9ColorVertex be = make_v(b_in_x[k] + cx_n * step, b_in_y[k] + cy_n * step, clr);
            const HudD3D9ColorVertex ac = make_v(a_out_x[k] + cx_n * step, a_out_y[k] + cy_n * step, clr);
            const HudD3D9ColorVertex bc = make_v(b_out_x[k] + cx_n * step, b_out_y[k] + cy_n * step, clr);
            push_quad(out, ae, be, bi, ai);
            push_quad(out, ac, ae, ai, ao);
            push_quad(out, be, bc, bo, bi);
        };
        emit_cap(0, c0x, c0y, c0_in);
        emit_cap(m - 1, c1x, c1y, c1_in);
    }
}

void hud_aa_circle_fill(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float radius, std::uint32_t argb) {
    if ((argb >> 24) == 0 || !(radius > 0.0f)) return;
    const int segs = circle_segments(radius, 360.0f);
    const float r_in = std::max(0.0f, radius - 0.5f);
    const float r_out = r_in + 1.0f;
    const std::uint32_t clr = clear_color(argb);
    const HudD3D9ColorVertex center = make_v(cx, cy, argb);
    const bool has_inner = r_in > 1e-4f;
    out.reserve(out.size() + static_cast<std::size_t>(segs) * (has_inner ? 9u : 3u));

    // Incremental angle recurrence: 2 trig calls total instead of 4 * segs.
    const float step = kTwoPi / static_cast<float>(segs);
    const float dc = std::cos(step), ds = std::sin(step);
    float c0 = 1.0f, s0 = 0.0f;
    for (int i = 0; i < segs; ++i) {
        const float c1 = (i + 1 == segs) ? 1.0f : (c0 * dc - s0 * ds);
        const float s1 = (i + 1 == segs) ? 0.0f : (s0 * dc + c0 * ds);
        const HudD3D9ColorVertex o0 = make_v(cx + c0 * r_out, cy + s0 * r_out, clr);
        const HudD3D9ColorVertex o1 = make_v(cx + c1 * r_out, cy + s1 * r_out, clr);
        if (has_inner) {
            const HudD3D9ColorVertex i0 = make_v(cx + c0 * r_in, cy + s0 * r_in, argb);
            const HudD3D9ColorVertex i1 = make_v(cx + c1 * r_in, cy + s1 * r_in, argb);
            push_tri(out, center, i0, i1);
            push_quad(out, i0, o0, o1, i1);
        } else {
            push_tri(out, center, o0, o1);
        }
        c0 = c1;
        s0 = s1;
    }
}

void hud_aa_circle_border(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float radius, std::uint32_t argb) {
    if ((argb >> 24) == 0 || !(radius > 0.0f)) return;
    const int segs = circle_segments(radius, 360.0f);
    const float r0 = std::max(0.0f, radius - 1.0f);
    const float r1 = radius;
    const float r2 = radius + 1.0f;
    const std::uint32_t clr = clear_color(argb);
    out.reserve(out.size() + static_cast<std::size_t>(segs) * 12u);
    const float step = kTwoPi / static_cast<float>(segs);
    const float dc = std::cos(step), ds = std::sin(step);
    float c0 = 1.0f, s0 = 0.0f;
    for (int i = 0; i < segs; ++i) {
        const float c1 = (i + 1 == segs) ? 1.0f : (c0 * dc - s0 * ds);
        const float s1 = (i + 1 == segs) ? 0.0f : (s0 * dc + c0 * ds);
        const HudD3D9ColorVertex v0a = make_v(cx + c0 * r0, cy + s0 * r0, clr);
        const HudD3D9ColorVertex v0b = make_v(cx + c1 * r0, cy + s1 * r0, clr);
        const HudD3D9ColorVertex v1a = make_v(cx + c0 * r1, cy + s0 * r1, argb);
        const HudD3D9ColorVertex v1b = make_v(cx + c1 * r1, cy + s1 * r1, argb);
        const HudD3D9ColorVertex v2a = make_v(cx + c0 * r2, cy + s0 * r2, clr);
        const HudD3D9ColorVertex v2b = make_v(cx + c1 * r2, cy + s1 * r2, clr);
        push_quad(out, v0a, v0b, v1b, v1a);
        push_quad(out, v1a, v1b, v2b, v2a);
        c0 = c1;
        s0 = s1;
    }
}

void hud_aa_ring_fill(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float r_out, float r_in,
                      float start_deg, float end_deg, std::uint32_t argb) {
    if ((argb >> 24) == 0 || !(r_out > r_in) || !(r_in > 0.0f)) return;
    const float span = end_deg - start_deg;
    const float abs_span = std::fabs(span);
    if (abs_span < 1e-4f) return;

    if (abs_span >= 360.0f - 1e-3f) {
        // Seamless closed ring with 1 px Gouraud alpha feathering on inner and outer edges.
        const int segs = circle_segments(r_out, 360.0f);
        const float band = r_out - r_in;
        const float inset = std::min(0.5f, band * 0.45f);
        const float rs[4] = {std::max(0.0f, r_in - 0.5f), r_in + inset, r_out - inset, r_out + 0.5f};
        const std::uint32_t clr = clear_color(argb);
        const std::uint32_t cols[4] = {clr, argb, argb, clr};
        out.reserve(out.size() + static_cast<std::size_t>(segs) * 18u);
        const float step = kTwoPi / static_cast<float>(segs);
        const float dc = std::cos(step), ds = std::sin(step);
        float c0 = 1.0f, s0 = 0.0f;
        for (int i = 0; i < segs; ++i) {
            const float c1 = (i + 1 == segs) ? 1.0f : (c0 * dc - s0 * ds);
            const float s1 = (i + 1 == segs) ? 0.0f : (s0 * dc + c0 * ds);
            for (int b = 0; b < 3; ++b) {
                const HudD3D9ColorVertex p00 = make_v(cx + c0 * rs[b], cy + s0 * rs[b], cols[b]);
                const HudD3D9ColorVertex p01 = make_v(cx + c0 * rs[b + 1], cy + s0 * rs[b + 1], cols[b + 1]);
                const HudD3D9ColorVertex p10 = make_v(cx + c1 * rs[b], cy + s1 * rs[b], cols[b]);
                const HudD3D9ColorVertex p11 = make_v(cx + c1 * rs[b + 1], cy + s1 * rs[b + 1], cols[b + 1]);
                push_quad(out, p00, p10, p11, p01);
            }
            c0 = c1;
            s0 = s1;
        }
        return;
    }

    // Partial arc: 0 deg = up (0, -1), clockwise (x = cx + r*sin(a), y = cy - r*cos(a)).
    const int segs = circle_segments(r_out, abs_span);
    static std::vector<float> pts;
    pts.clear();
    pts.reserve(static_cast<std::size_t>(segs + 1) * 4);
    const float a0 = start_deg * kDegToRad;
    const float step = (span / static_cast<float>(segs)) * kDegToRad;
    const float dc = std::cos(step), ds = std::sin(step);
    float ca = std::cos(a0), sa = std::sin(a0);
    for (int i = 0; i <= segs; ++i) {
        pts.push_back(cx + r_out * sa);
        pts.push_back(cy - r_out * ca);
        pts.push_back(cx + r_in * sa);
        pts.push_back(cy - r_in * ca);
        const float nca = ca * dc - sa * ds;
        const float nsa = sa * dc + ca * ds;
        ca = nca;
        sa = nsa;
    }
    hud_aa_strip_fill(out, pts.data(), (segs + 1) * 2, argb);
}

void hud_aa_ring_border(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float r_out, float r_in,
                        float start_deg, float end_deg, std::uint32_t argb) {
    if ((argb >> 24) == 0 || !(r_out > r_in) || !(r_in > 0.0f)) return;
    const float span = end_deg - start_deg;
    const float abs_span = std::fabs(span);
    if (abs_span < 1e-4f) return;

    if (abs_span >= 360.0f - 1e-3f) {
        hud_aa_circle_border(out, cx, cy, r_out, argb);
        hud_aa_circle_border(out, cx, cy, r_in, argb);
        return;
    }

    const int segs = circle_segments(r_out, abs_span);
    static std::vector<float> poly, sin_t, cos_t;
    poly.clear();
    poly.reserve(static_cast<std::size_t>(segs + 1) * 4);
    sin_t.resize(static_cast<std::size_t>(segs + 1));
    cos_t.resize(static_cast<std::size_t>(segs + 1));
    const float a0 = start_deg * kDegToRad;
    const float step = (span / static_cast<float>(segs)) * kDegToRad;
    const float dc = std::cos(step), ds = std::sin(step);
    float ca = std::cos(a0), sa = std::sin(a0);
    for (int i = 0; i <= segs; ++i) {
        sin_t[static_cast<std::size_t>(i)] = sa;
        cos_t[static_cast<std::size_t>(i)] = ca;
        poly.push_back(cx + r_out * sa);
        poly.push_back(cy - r_out * ca);
        const float nca = ca * dc - sa * ds;
        const float nsa = sa * dc + ca * ds;
        ca = nca;
        sa = nsa;
    }
    for (int i = segs; i >= 0; --i) {
        poly.push_back(cx + r_in * sin_t[static_cast<std::size_t>(i)]);
        poly.push_back(cy - r_in * cos_t[static_cast<std::size_t>(i)]);
    }
    hud_aa_polyline(out, poly.data(), static_cast<int>(poly.size() / 2), 1.0f, argb, true);
}

// ================================================================ Rounded boxes and gradients

std::uint32_t hud_lerp_color(std::uint32_t a, std::uint32_t b, float t) {
    if (a == b || !(t > 0.0f)) return a;
    if (t >= 1.0f) return b;
    std::uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        const float ca = static_cast<float>((a >> shift) & 0xFFu), cb = static_cast<float>((b >> shift) & 0xFFu);
        const int v = static_cast<int>(ca + (cb - ca) * t + 0.5f);
        out |= static_cast<std::uint32_t>(v < 0 ? 0 : v > 255 ? 255 : v) << shift;
    }
    return out;
}

void hud_gradient_rect(std::vector<HudD3D9ColorVertex>& out, float x0, float y0, float x1, float y1, const std::uint32_t corners[4]) {
    if (x1 <= x0 || y1 <= y0) return;
    if (!((corners[0] | corners[1] | corners[2] | corners[3]) >> 24)) return;
    push_quad(out, make_v(x0, y0, corners[0]), make_v(x1, y0, corners[1]), make_v(x1, y1, corners[2]), make_v(x0, y1, corners[3]));
}

namespace {
// Precomputed unit quarter-circle tables for segs 2..24 (zero cos/sin per rounded rectangle).
struct QuarterLut {
    float c[25][25];
    float s[25][25];
    QuarterLut() {
        for (int segs = 2; segs <= 24; ++segs) {
            for (int i = 0; i <= segs; ++i) {
                const float a = 0.5f * kPi * static_cast<float>(i) / static_cast<float>(segs);
                c[segs][i] = std::cos(a);
                s[segs][i] = std::sin(a);
            }
            c[segs][0] = 1.0f; s[segs][0] = 0.0f;
            c[segs][segs] = 0.0f; s[segs][segs] = 1.0f;
        }
    }
};
const QuarterLut& quarter_lut() {
    static const QuarterLut lut;
    return lut;
}
}

void hud_rounded_rect_outline(float w, float h, float radius, std::vector<float>& out) {
    out.clear();
    if (!(w > 0.0f) || !(h > 0.0f)) return;
    float r = radius > 0.0f ? radius : 0.0f;
    r = std::min(r, std::min(w, h) * 0.5f);
    const float hw = w * 0.5f, hh = h * 0.5f;
    if (r < 0.25f) {
        const float c[8] = {-hw, -hh, hw, -hh, hw, hh, -hw, hh};
        out.assign(c, c + 8);
        return;
    }
    const int segs = std::max(2, std::min(24, static_cast<int>(std::ceil(r * 0.6f)) + 2));
    const QuarterLut& lut = quarter_lut();
    const float* cs = lut.c[segs];
    const float* ss = lut.s[segs];
    out.reserve(static_cast<std::size_t>(4 * (segs + 1)) * 2);
    const float rx = hw - r, ry = hh - r;
    auto push_pt = [&](float px, float py) {
        if (!out.empty()) {
            const float dx = px - out[out.size() - 2], dy = py - out[out.size() - 1];
            if (dx * dx + dy * dy < 1e-6f) return; // the straight sides shrank to nothing
        }
        out.push_back(px);
        out.push_back(py);
    };
    // Clockwise on screen (y down): TL (pi..1.5pi), TR (1.5pi..2pi), BR (0..0.5pi), BL (0.5pi..pi).
    for (int i = 0; i <= segs; ++i) push_pt(-rx - r * cs[i], -ry - r * ss[i]);
    for (int i = 0; i <= segs; ++i) push_pt( rx + r * ss[i], -ry - r * cs[i]);
    for (int i = 0; i <= segs; ++i) push_pt( rx + r * cs[i],  ry + r * ss[i]);
    for (int i = 0; i <= segs; ++i) push_pt(-rx - r * ss[i],  ry + r * cs[i]);
    if (out.size() >= 4) {
        const float dx = out[0] - out[out.size() - 2], dy = out[1] - out[out.size() - 1];
        if (dx * dx + dy * dy < 1e-6f) {
            out.pop_back();
            out.pop_back();
        }
    }
}

namespace {
// The outline turned and moved to the screen, with each point's color from the corner colors (an
// affine blend for two-color gradients: exact along the outline and through the centre fan).
void box_points(float cx, float cy, float w, float h, float radius, float degrees, const std::uint32_t* corners,
                std::vector<float>& pts, std::vector<std::uint32_t>* colors) {
    static std::vector<float> local;
    hud_rounded_rect_outline(w, h, radius, local);
    const std::size_t n = local.size() / 2;
    pts.resize(local.size());
    const bool upright = degrees == 0.0f;
    const float a = upright ? 0.0f : degrees * kDegToRad;
    const float c = upright ? 1.0f : std::cos(a);
    const float s = upright ? 0.0f : std::sin(a);
    if (upright) {
        for (std::size_t i = 0; i < n; ++i) {
            pts[2 * i] = cx + local[2 * i];
            pts[2 * i + 1] = cy + local[2 * i + 1];
        }
    } else {
        for (std::size_t i = 0; i < n; ++i) {
            const float lx = local[2 * i], ly = local[2 * i + 1];
            pts[2 * i] = cx + lx * c - ly * s;
            pts[2 * i + 1] = cy + lx * s + ly * c;
        }
    }
    if (!colors) return;
    colors->resize(n);
    const std::uint32_t c0 = corners[0], c1 = corners[1], c2 = corners[2], c3 = corners[3];
    if (c0 == c1 && c0 == c2 && c0 == c3) {
        std::fill(colors->begin(), colors->end(), c0);
    } else if (c0 == c3 && c1 == c2) { // horizontal 1D gradient
        const float inv_w = w > 0.0f ? 1.0f / w : 0.0f, hw = w * 0.5f;
        for (std::size_t i = 0; i < n; ++i) (*colors)[i] = hud_lerp_color(c0, c1, (local[2 * i] + hw) * inv_w);
    } else if (c0 == c1 && c3 == c2) { // vertical 1D gradient
        const float inv_h = h > 0.0f ? 1.0f / h : 0.0f, hh = h * 0.5f;
        for (std::size_t i = 0; i < n; ++i) (*colors)[i] = hud_lerp_color(c0, c3, (local[2 * i + 1] + hh) * inv_h);
    } else {
        const float inv_w = w > 0.0f ? 1.0f / w : 0.0f, inv_h = h > 0.0f ? 1.0f / h : 0.0f;
        const float hw = w * 0.5f, hh = h * 0.5f;
        for (std::size_t i = 0; i < n; ++i) {
            const float u = (local[2 * i] + hw) * inv_w, v = (local[2 * i + 1] + hh) * inv_h;
            const std::uint32_t top = hud_lerp_color(c0, c1, u);
            const std::uint32_t bottom = hud_lerp_color(c3, c2, u);
            (*colors)[i] = hud_lerp_color(top, bottom, v);
        }
    }
}

void box_fill_from_pts(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float w, float h, const std::uint32_t corners[4],
                       const std::vector<float>& pts, const std::vector<std::uint32_t>& cols) {
    const int n = static_cast<int>(cols.size());
    if (n < 3) return;
    // The outline runs clockwise on screen, so the outward normal of edge i -> i+1 is (dy, -dx).
    static std::vector<float> enx, eny;
    enx.resize(static_cast<std::size_t>(n));
    eny.resize(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        const float dx = pts[2 * j] - pts[2 * i], dy = pts[2 * j + 1] - pts[2 * i + 1];
        const float len = std::sqrt(dx * dx + dy * dy);
        enx[i] = len > 1e-6f ? dy / len : 0.0f;
        eny[i] = len > 1e-6f ? -dx / len : 0.0f;
    }
    const float inset = std::max(0.0f, std::min(0.5f, std::min(w, h) * 0.2f));
    const float outset = 0.5f;
    std::uint32_t mid = 0;
    const std::uint32_t c0 = corners[0], c1 = corners[1], c2 = corners[2], c3 = corners[3];
    if (c0 == c1 && c0 == c2 && c0 == c3) {
        mid = c0;
    } else if ((c0 == c3 && c1 == c2) || (c0 == c1 && c3 == c2)) {
        mid = hud_lerp_color(c0, c2, 0.5f);
    } else {
        float sum[4] = {0, 0, 0, 0};
        for (int i = 0; i < n; ++i)
            for (int k = 0; k < 4; ++k) sum[k] += static_cast<float>((cols[i] >> (8 * k)) & 0xFFu);
        for (int k = 0; k < 4; ++k) mid |= static_cast<std::uint32_t>(std::min(255, static_cast<int>(sum[k] / n + 0.5f))) << (8 * k);
    }
    out.reserve(out.size() + static_cast<std::size_t>(n) * 9u);
    const HudD3D9ColorVertex centre = make_v(cx, cy, mid);
    HudD3D9ColorVertex prev_in = {}, prev_out = {}, first_in = {}, first_out = {};
    for (int i = 0; i <= n; ++i) {
        const int k = i % n;
        const int p = (k - 1 + n) % n;
        float mx = 0.0f, my = 0.0f;
        miter_vector(enx[p], eny[p], enx[k], eny[k], mx, my);
        const float px = pts[2 * k], py = pts[2 * k + 1];
        const HudD3D9ColorVertex vin = i < n ? make_v(px - mx * inset, py - my * inset, cols[k]) : first_in;
        const HudD3D9ColorVertex vout = i < n ? make_v(px + mx * outset, py + my * outset, clear_color(cols[k])) : first_out;
        if (i == 0) {
            first_in = vin;
            first_out = vout;
        } else {
            push_tri(out, centre, prev_in, vin);
            push_quad(out, prev_in, prev_out, vout, vin);
        }
        prev_in = vin;
        prev_out = vout;
    }
}
}

void hud_aa_box_fill(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float w, float h, float radius, float degrees,
                     const std::uint32_t corners[4]) {
    if (!(w > 0.0f) || !(h > 0.0f) || !((corners[0] | corners[1] | corners[2] | corners[3]) >> 24)) return;
    static std::vector<float> pts;
    static std::vector<std::uint32_t> cols;
    box_points(cx, cy, w, h, radius, degrees, corners, pts, &cols);
    box_fill_from_pts(out, cx, cy, w, h, corners, pts, cols);
}

void hud_aa_box_border(std::vector<HudD3D9ColorVertex>& out, float cx, float cy, float w, float h, float radius, float degrees,
                       std::uint32_t argb) {
    if (!(w > 0.0f) || !(h > 0.0f) || (argb >> 24) == 0) return;
    static std::vector<float> pts;
    box_points(cx, cy, w, h, radius, degrees, nullptr, pts, nullptr);
    if (pts.size() < 6) return;
    hud_aa_polyline(out, pts.data(), static_cast<int>(pts.size() / 2), 1.0f, argb, true);
}

// ================================================================ Image files

namespace {
// TGA: uncompressed (2, 3) or RLE (10, 11) true-color or grayscale, 8/24/32 bits.
bool decode_tga(const unsigned char* d, std::size_t size, int& w, int& h, std::vector<std::uint32_t>& px) {
    if (size < 18) return false;
    const int id_len = d[0], cmap_type = d[1], type = d[2];
    const int cmap_len = d[5] | (d[6] << 8), cmap_bits = d[7];
    w = d[12] | (d[13] << 8);
    h = d[14] | (d[15] << 8);
    const int bpp = d[16], desc = d[17];
    if (cmap_type != 0 || (type != 2 && type != 3 && type != 10 && type != 11)) return false;
    const bool gray = type == 3 || type == 11;
    if ((gray && bpp != 8) || (!gray && bpp != 24 && bpp != 32)) return false;
    if (w <= 0 || h <= 0 || w > kMaxImageSide || h > kMaxImageSide) return false;
    std::size_t pos = 18 + static_cast<std::size_t>(id_len) + static_cast<std::size_t>(cmap_len) * ((cmap_bits + 7) / 8);
    const int bytes = bpp / 8;
    const std::size_t count = static_cast<std::size_t>(w) * h;
    px.assign(count, 0u);
    auto read_pixel = [&](std::uint32_t& out) -> bool {
        if (pos + static_cast<std::size_t>(bytes) > size) return false;
        const unsigned char* p = d + pos;
        pos += static_cast<std::size_t>(bytes);
        if (gray) out = 0xFF000000u | (static_cast<std::uint32_t>(p[0]) * 0x010101u);
        else out = (bytes == 4 ? static_cast<std::uint32_t>(p[3]) << 24 : 0xFF000000u) | (static_cast<std::uint32_t>(p[2]) << 16) |
                   (static_cast<std::uint32_t>(p[1]) << 8) | p[0];
        return true;
    };
    std::size_t i = 0;
    if (type == 2 || type == 3) {
        for (; i < count; ++i) if (!read_pixel(px[i])) return false;
    } else {
        while (i < count) {
            if (pos >= size) return false;
            const int header = d[pos++];
            const int run = (header & 0x7F) + 1;
            if (i + static_cast<std::size_t>(run) > count) return false;
            if (header & 0x80) {
                std::uint32_t v = 0;
                if (!read_pixel(v)) return false;
                for (int k = 0; k < run; ++k) px[i++] = v;
            } else {
                for (int k = 0; k < run; ++k) if (!read_pixel(px[i++])) return false;
            }
        }
    }
    if (!(desc & 0x20)) { // stored bottom row first
        for (int j = 0; j < h / 2; ++j)
            std::swap_ranges(px.begin() + static_cast<std::ptrdiff_t>(j) * w, px.begin() + static_cast<std::ptrdiff_t>(j + 1) * w,
                             px.begin() + static_cast<std::ptrdiff_t>(h - 1 - j) * w);
    }
    if (desc & 0x10) { // right to left
        for (int j = 0; j < h; ++j) std::reverse(px.begin() + static_cast<std::ptrdiff_t>(j) * w, px.begin() + static_cast<std::ptrdiff_t>(j + 1) * w);
    }
    return true;
}

bool looks_like_tga(const unsigned char* d, std::size_t size) {
    if (size < 18) return false;
    const int type = d[2], bpp = d[16];
    return d[1] == 0 && (type == 2 || type == 3 || type == 10 || type == 11) && (bpp == 8 || bpp == 24 || bpp == 32);
}

// A TGA's size from its header only.
bool tga_header_size(const unsigned char* d, std::size_t size, int& w, int& h) {
    if (!looks_like_tga(d, size)) return false;
    w = d[12] | (d[13] << 8);
    h = d[14] | (d[15] << 8);
    return w > 0 && h > 0 && w <= kMaxImageSide && h <= kMaxImageSide;
}

// Windows Imaging Component: COM is started for the call and ended again, so the game thread's COM
// state stays as it was.
bool decode_wic(const unsigned char* data, std::size_t size, int& w, int& h, std::vector<std::uint32_t>* px) {
    if (size == 0 || size > 0xFFFFFFFFu) return false;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = false;
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size))) &&
        SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame))) {
        UINT fw = 0, fh = 0;
        if (SUCCEEDED(frame->GetSize(&fw, &fh)) && fw > 0 && fh > 0 && fw <= static_cast<UINT>(kMaxImageSide) && fh <= static_cast<UINT>(kMaxImageSide)) {
            w = static_cast<int>(fw);
            h = static_cast<int>(fh);
            if (!px) {
                ok = true;
            } else if (SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
                       SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                                       WICBitmapPaletteTypeCustom))) {
                px->assign(static_cast<std::size_t>(fw) * fh, 0u);
                ok = SUCCEEDED(converter->CopyPixels(nullptr, fw * 4, fw * fh * 4, reinterpret_cast<BYTE*>(px->data())));
            }
        }
    }
    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
    if (SUCCEEDED(init)) CoUninitialize();
    return ok;
}

struct ImageSize { std::string key; int w, h; bool ok; };
std::vector<ImageSize> g_image_sizes; // hud_image_file_size, at most 256
}

bool hud_decode_image(const unsigned char* data, std::size_t size, int& w, int& h, std::vector<std::uint32_t>& pixels) {
    w = h = 0;
    pixels.clear();
    if (!data || !size) return false;
    if (decode_wic(data, size, w, h, &pixels)) return true;
    if (looks_like_tga(data, size) && decode_tga(data, size, w, h, pixels)) return true;
    w = h = 0;
    pixels.clear();
    return false;
}

void hud_mip_down(const std::vector<std::uint32_t>& src, int w, int h, std::vector<std::uint32_t>& dst, int& dw, int& dh) {
    dw = std::max(1, w / 2);
    dh = std::max(1, h / 2);
    dst.assign(static_cast<std::size_t>(dw) * dh, 0u);
    if (w <= 0 || h <= 0 || src.size() < static_cast<std::size_t>(w) * h) return;

    // Clean premultiplied-alpha 2x2 box downsampler: eliminates negative-lobe ringing/graininess
    // on downscaled icons and keeps thin circular outlines silky-smooth while preventing
    // transparent pixels from darkening edges.
    for (int j = 0; j < dh; ++j) {
        const int y0 = j * 2;
        const int y1 = std::min(y0 + 1, h - 1);
        const std::size_t r0 = static_cast<std::size_t>(y0) * w;
        const std::size_t r1 = static_cast<std::size_t>(y1) * w;
        const std::size_t out_row = static_cast<std::size_t>(j) * dw;
        for (int i = 0; i < dw; ++i) {
            const int x0 = i * 2;
            const int x1 = std::min(x0 + 1, w - 1);
            const std::uint32_t q[4] = {src[r0 + x0], src[r0 + x1], src[r1 + x0], src[r1 + x1]};
            std::uint32_t a_sum = 0, r_sum = 0, g_sum = 0, b_sum = 0;
            for (int k = 0; k < 4; ++k) {
                const std::uint32_t qa = (q[k] >> 24) & 0xFFu;
                a_sum += qa;
                r_sum += ((q[k] >> 16) & 0xFFu) * qa;
                g_sum += ((q[k] >> 8) & 0xFFu) * qa;
                b_sum += (q[k] & 0xFFu) * qa;
            }
            const std::uint32_t out_a = (a_sum + 2u) / 4u;
            if (out_a == 0u || a_sum == 0u) continue;
            const std::uint32_t out_r = std::min(255u, (r_sum + a_sum / 2u) / a_sum);
            const std::uint32_t out_g = std::min(255u, (g_sum + a_sum / 2u) / a_sum);
            const std::uint32_t out_b = std::min(255u, (b_sum + a_sum / 2u) / a_sum);
            dst[out_row + static_cast<std::size_t>(i)] = (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
        }
    }
}

bool hud_prepare_image_file(const char* path) {
    if (!valid_sprite_path(path)) return false;
    const std::string key = path_key(path);
    for (const auto& s : g_sprites) if (s.key == key) return !s.failed;
    for (const auto& p : g_prepared) if (p->key == key) return true;
    if (g_prepared.size() >= kMaxPrepared) return false;
    auto image = std::make_shared<PreparedImage>();
    if (!image->done) return false;
    image->key = key;
    if (!read_game_file(path, image->data, kMaxImageFileBytes)) return false; // the game's file system: this thread only
    auto context = std::make_unique<std::shared_ptr<PreparedImage>>(image);
    g_prepared.push_back(image);
    if (!TrySubmitThreadpoolCallback(prepare_on_worker, context.get(), nullptr)) {
        g_prepared.pop_back();
        return false;
    }
    context.release();
    return true;
}

std::size_t hud_prepared_images(bool wait) {
    std::size_t n = 0;
    for (const auto& p : g_prepared)
        if (WaitForSingleObject(p->done, wait ? INFINITE : 0) == WAIT_OBJECT_0 && !p->levels.empty()) ++n;
    return n;
}

bool hud_image_file_size(const char* path, int& w, int& h) {
    w = h = 0;
    if (!valid_sprite_path(path)) return false;
    const std::size_t plen = std::strlen(path);
    for (const auto& s : g_image_sizes) {
        if (s.key.size() != plen) continue;
        bool eq = true;
        for (std::size_t i = 0; i < plen; ++i) {
            char c = path[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            else if (c == '\\') c = '/';
            if (c != s.key[i]) { eq = false; break; }
        }
        if (eq) {
            w = s.w;
            h = s.h;
            return s.ok;
        }
    }
    const std::string key = path_key(path);
    // The header is enough: the first 256 KB (one open), the whole file only if that was not enough.
    std::vector<unsigned char> head(256u * 1024u);
    unsigned total = 0;
    const int n = read_game_file_start(path, head.data(), static_cast<int>(head.size()), total);
    bool ok = n > 0 && (decode_wic(head.data(), static_cast<std::size_t>(n), w, h, nullptr) || tga_header_size(head.data(), static_cast<std::size_t>(n), w, h));
    if (!ok && n > 0 && total > static_cast<unsigned>(n)) {
        std::string data;
        ok = read_game_file(path, data, kMaxImageFileBytes) && decode_wic(reinterpret_cast<const unsigned char*>(data.data()), data.size(), w, h, nullptr);
    }
    if (!ok) w = h = 0;
    if (g_image_sizes.size() >= 256) g_image_sizes.erase(g_image_sizes.begin());
    g_image_sizes.push_back({key, w, h, ok});
    return ok;
}

// ================================================================ Public API


bool hud_d3d9_begin(void* device, int screen_w, int screen_h, HudD3D9Pass& pass) {
    pass.active = false;
    pass.device = nullptr;
    pass.verts.clear();
    pass.stream.clear();
    if (!device || screen_w <= 0 || screen_h <= 0) return false;
    flush_game_drawing();
    if (!d3d9_save_hud_state(device, pass.saved)) {
        d3d9_restore_hud_state(device, pass.saved);
        return false;
    }
    auto* d = static_cast<IDirect3DDevice9*>(device);
    ensure_device_match(d);
    if (!g_prepared.empty()) try { adopt_prepared(d); } catch (...) {}
    setup_common_state(d, screen_w, screen_h);
    pass.device = device;
    pass.wide = screen_w;
    pass.tall = screen_h;
    pass.mode_textured = true;
    pass.texture = nullptr;
    pass.device_texture = nullptr;
    pass.texture_is_page = false;
    pass.sampler = 0;
    pass.device_sampler = -1;
    pass.vb_bound = false;
    pass.clip_on = false;
    pass.scissor_on = false;
    pass.draw_calls = 0;
    pass.active = true;
    g_active_pass = &pass;
    ++g_frame;
    hud_glyph_atlas().next_frame();
    return true;
}

void hud_d3d9_end(HudD3D9Pass& pass) {
    if (!pass.active) return;
    commit_shapes(pass);
    flush_stream(pass);
    auto* d = static_cast<IDirect3DDevice9*>(pass.device);
    if (pass.device_texture != nullptr) d->SetTexture(0, nullptr);
    d3d9_restore_hud_state(pass.device, pass.saved);
    pass.device = nullptr;
    pass.texture = nullptr;
    pass.device_texture = nullptr;
    pass.device_sampler = -1;
    pass.vb_bound = false;
    pass.texture_is_page = false;
    pass.active = false;
    if (g_active_pass == &pass) g_active_pass = nullptr;
}

void hud_d3d9_set_clip(HudD3D9Pass& pass, bool on, int x0, int y0, int x1, int y1) {
    if (!pass.active) return;
    pass.clip_on = on;
    if (on) {
        pass.clip[0] = std::max(0, std::min(pass.wide, x0));
        pass.clip[1] = std::max(0, std::min(pass.tall, y0));
        pass.clip[2] = std::max(pass.clip[0], std::min(pass.wide, x1));
        pass.clip[3] = std::max(pass.clip[1], std::min(pass.tall, y1));
    }
    // Deferred: hardware scissor is applied lazily in sync_scissor_for_bounds only when an element
    // is actually visible and crosses its clip or the currently active GPU scissor.
}

bool hud_d3d9_draw_element(HudD3D9Pass& pass, HudElement& e, int opacity) {
    if (!pass.active) return false;
    const int wide = pass.wide, tall = pass.tall;
    // Empty clip rectangle (completely off-screen): skip all D3D9 drawing safely (text still updates its size).
    if (pass.clip_on && (pass.clip[0] >= pass.clip[2] || pass.clip[1] >= pass.clip[3])) {
        if (e.kind == HudKind::text) {
            int f = 0, lh = 0, adv = 0;
            return ensure_text_layout(e, wide, f, lh, adv);
        }
        return true;
    }

    if (e.kind == HudKind::box) {
        const bool gradient = e.gradient != HudGradient::none;
        const std::uint32_t c0 = hud_d3d9_color(e.color, opacity);
        const std::uint32_t c1 = gradient ? hud_d3d9_color(e.color2, opacity) : c0;
        const bool fill = ((c0 | c1) >> 24) != 0;
        const bool has_border = (e.border & 0xFFu) != 0 && opacity > 0;
        if (!fill && !has_border) return true;
        std::uint32_t corners[4] = {c0, c0, c0, c0}; // top-left, top-right, bottom-right, bottom-left
        if (e.gradient == HudGradient::horizontal) corners[1] = corners[2] = c1;
        else if (e.gradient == HudGradient::vertical) corners[2] = corners[3] = c1;
        const float radius = e.corner_radius * static_cast<float>(tall);
        if (e.angle == 0.0f && !(radius > 0.0f)) {
            // Whole pixels; the small amount keeps "row 776 of 1080, one high" from landing at 775.9999
            // on one edge only, which made such a line vanish.
            auto pixel = [](float v) { return static_cast<float>(static_cast<int>(v + 0.01f)); };
            const float x0 = pixel(e.x * wide), y0 = pixel(e.y * tall);
            const float x1 = pixel((e.x + e.w) * wide), y1 = pixel((e.y + e.h) * tall);
            if (!sync_scissor_for_bounds(pass, x0, y0, x1, y1)) return true;
            if (fill) {
                if (gradient) hud_gradient_rect(pass.verts, x0, y0, x1, y1, corners);
                else hud_aa_solid_rect(pass.verts, x0, y0, x1, y1, c0);
            }
            if (has_border) hud_aa_rect_border(pass.verts, x0, y0, x1, y1, hud_d3d9_color(e.border, opacity));
            return true;
        }
        float cx, cy, bw, bh;
        if (e.angle == 0.0f) { // upright and rounded: on whole pixels, as square boxes
            const float x0 = static_cast<float>(static_cast<int>(e.x * wide)), y0 = static_cast<float>(static_cast<int>(e.y * tall));
            const float x1 = static_cast<float>(static_cast<int>((e.x + e.w) * wide));
            const float y1 = static_cast<float>(static_cast<int>((e.y + e.h) * tall));
            if (!sync_scissor_for_bounds(pass, x0 - 2.0f, y0 - 2.0f, x1 + 2.0f, y1 + 2.0f)) return true;
            cx = (x0 + x1) * 0.5f;
            cy = (y0 + y1) * 0.5f;
            bw = x1 - x0;
            bh = y1 - y0;
        } else {
            cx = (e.x + e.w * 0.5f) * wide;
            cy = (e.y + e.h * 0.5f) * tall;
            bw = e.w * wide;
            bh = e.h * tall;
            const float rad = std::hypot(bw * 0.5f, bh * 0.5f) + 2.0f;
            if (!sync_scissor_for_bounds(pass, cx - rad, cy - rad, cx + rad, cy + rad)) return true;
        }
        if (fill && has_border) {
            // Compute the outline once and share it between fill and border.
            static std::vector<float> pts;
            static std::vector<std::uint32_t> cols;
            box_points(cx, cy, bw, bh, radius, e.angle, corners, pts, &cols);
            box_fill_from_pts(pass.verts, cx, cy, bw, bh, corners, pts, cols);
            if (pts.size() >= 6)
                hud_aa_polyline(pass.verts, pts.data(), static_cast<int>(pts.size() / 2), 1.0f, hud_d3d9_color(e.border, opacity), true);
        } else if (fill) {
            hud_aa_box_fill(pass.verts, cx, cy, bw, bh, radius, e.angle, corners);
        } else if (has_border) {
            hud_aa_box_border(pass.verts, cx, cy, bw, bh, radius, e.angle, hud_d3d9_color(e.border, opacity));
        }
        return true;
    }

    if (e.kind == HudKind::line) {
        if (e.points.size() < 4 || !(e.color & 0xFFu) || opacity <= 0) return true;
        const float x0 = e.points[0] * wide, y0 = e.points[1] * tall;
        const float x1 = e.points[2] * wide, y1 = e.points[3] * tall;
        const float pad = static_cast<float>(e.thickness) * 0.5f + 2.0f;
        if (!sync_scissor_for_bounds(pass, std::min(x0, x1) - pad, std::min(y0, y1) - pad, std::max(x0, x1) + pad, std::max(y0, y1) + pad))
            return true;
        hud_aa_line(pass.verts, x0, y0, x1, y1, static_cast<float>(e.thickness), hud_d3d9_color(e.color, opacity));
        return true;
    }

    if (e.kind == HudKind::polygon) {
        const int n = static_cast<int>(e.points.size() / 2);
        if (n < 3 || opacity <= 0 || (!(e.color & 0xFFu) && !(e.border & 0xFFu))) return true;
        if (!sync_scissor_for_bounds(pass, e.x * wide - 2.0f, e.y * tall - 2.0f, (e.x + e.w) * wide + 2.0f, (e.y + e.h) * tall + 2.0f))
            return true;
        static std::vector<float> p, ra, rb, o;
        p.resize(e.points.size());
        for (int i = 0; i < n; ++i) {
            p[static_cast<std::size_t>(2 * i)] = e.points[static_cast<std::size_t>(2 * i)] * wide;
            p[static_cast<std::size_t>(2 * i + 1)] = e.points[static_cast<std::size_t>(2 * i + 1)] * tall;
        }
        if (e.color & 0xFFu) {
            const std::uint32_t col = hud_d3d9_color(e.color, opacity);
            if (!e.strip) hud_aa_polygon_fill(pass.verts, p.data(), n, col);
            else hud_aa_strip_fill(pass.verts, p.data(), n, col);
        }
        if (e.border & 0xFFu) {
            const std::uint32_t bcol = hud_d3d9_color(e.border, opacity);
            if (!e.strip) {
                hud_aa_polyline(pass.verts, p.data(), n, 1.0f, bcol, true);
            } else {
                // If the strip closes back on itself, outline both rails cleanly without a seam across the gap.
                const int m_raw = n / 2;
                const float d_a = std::hypot(p[0] - p[static_cast<std::size_t>(4 * (m_raw - 1))],
                                             p[1] - p[static_cast<std::size_t>(4 * (m_raw - 1) + 1)]);
                const float d_b = std::hypot(p[2] - p[static_cast<std::size_t>(4 * (m_raw - 1) + 2)],
                                             p[3] - p[static_cast<std::size_t>(4 * (m_raw - 1) + 3)]);
                if (m_raw >= 4 && d_a < 0.5f && d_b < 0.5f) {
                    ra.clear();
                    rb.clear();
                    for (int k = 0; k < m_raw - 1; ++k) {
                        ra.push_back(p[static_cast<std::size_t>(4 * k)]);
                        ra.push_back(p[static_cast<std::size_t>(4 * k + 1)]);
                        rb.push_back(p[static_cast<std::size_t>(4 * k + 2)]);
                        rb.push_back(p[static_cast<std::size_t>(4 * k + 3)]);
                    }
                    hud_aa_polyline(pass.verts, ra.data(), m_raw - 1, 1.0f, bcol, true);
                    hud_aa_polyline(pass.verts, rb.data(), m_raw - 1, 1.0f, bcol, true);
                } else {
                    strip_outline(p.data(), n, o);
                    hud_aa_polyline(pass.verts, o.data(), static_cast<int>(o.size() / 2), 1.0f, bcol, true);
                }
            }
        }
        return true;
    }

    if (e.kind == HudKind::circle) {
        if (opacity <= 0 || (!(e.color & 0xFFu) && !(e.border & 0xFFu))) return true;
        const float cx = e.x * wide, cy = e.y * tall, r = e.radius * tall;
        if (!sync_scissor_for_bounds(pass, cx - r - 2.0f, cy - r - 2.0f, cx + r + 2.0f, cy + r + 2.0f)) return true;
        if (e.color & 0xFFu) hud_aa_circle_fill(pass.verts, cx, cy, r, hud_d3d9_color(e.color, opacity));
        if (e.border & 0xFFu) hud_aa_circle_border(pass.verts, cx, cy, r, hud_d3d9_color(e.border, opacity));
        return true;
    }

    if (e.kind == HudKind::ring) {
        if (opacity <= 0 || (!(e.color & 0xFFu) && !(e.border & 0xFFu))) return true;
        const float cx = e.x * wide, cy = e.y * tall;
        const float r_out = e.radius * tall, r_in = e.inner_radius * tall;
        if (!sync_scissor_for_bounds(pass, cx - r_out - 2.0f, cy - r_out - 2.0f, cx + r_out + 2.0f, cy + r_out + 2.0f)) return true;
        if (e.color & 0xFFu)
            hud_aa_ring_fill(pass.verts, cx, cy, r_out, r_in, e.start_angle, e.end_angle, hud_d3d9_color(e.color, opacity));
        if (e.border & 0xFFu)
            hud_aa_ring_border(pass.verts, cx, cy, r_out, r_in, e.start_angle, e.end_angle, hud_d3d9_color(e.border, opacity));
        return true;
    }

    if (e.kind == HudKind::text) return draw_text_d3d9(pass, e, opacity);
    if (e.kind == HudKind::input) return draw_input_d3d9(pass, e, opacity);
    if (e.kind == HudKind::sprite) return draw_sprite_d3d9(pass, e, opacity);
    return false;
}

bool hud_d3d9_draw_cursor_in_pass(HudD3D9Pass& pass, float x, float y, int opacity) {
    if (!pass.active || opacity <= 0) return false;
    auto* d = static_cast<IDirect3DDevice9*>(pass.device);
    if (!ensure_cursor_texture(d, pass.tall)) return false;
    const float x0 = std::floor(x) - g_cursor_tex.ox, y0 = std::floor(y) - g_cursor_tex.oy;
    // Above every element: no clip (still elides SetScissorRect if cursor fits inside current scissor).
    pass.clip_on = false;
    if (!sync_scissor_for_bounds(pass, x0, y0, x0 + static_cast<float>(g_cursor_tex.w), y0 + static_cast<float>(g_cursor_tex.h)))
        return true;
    commit_shapes(pass);
    bind_texture(pass, g_cursor_tex.tex, 0, false);
    const D3DCOLOR tint = D3DCOLOR_ARGB(std::min(255, std::max(0, opacity)), 255, 255, 255);
    push_tex_quad(pass, x0, y0, x0 + static_cast<float>(g_cursor_tex.w), y0 + static_cast<float>(g_cursor_tex.h), 0.0f, 0.0f,
                  static_cast<float>(g_cursor_tex.w) / static_cast<float>(g_cursor_tex.tex_w),
                  static_cast<float>(g_cursor_tex.h) / static_cast<float>(g_cursor_tex.tex_h), tint);
    return true;
}

bool hud_d3d9_draw_cursor(void* device, int screen_w, int screen_h, float x, float y, int opacity) {
    if (!device || screen_w <= 0 || screen_h <= 0 || opacity <= 0) return false;
    static HudD3D9Pass pass;
    if (!hud_d3d9_begin(device, screen_w, screen_h, pass)) return false;
    const bool ok = hud_d3d9_draw_cursor_in_pass(pass, x, y, opacity);
    hud_d3d9_end(pass);
    return ok;
}

void hud_d3d9_release_resources() {
    release_d3d9_textures();
    fx_screen_d3d9_release();
    screen_capture_reset();
}

void hud_d3d9_resource_counts(std::size_t& textures, std::size_t& fonts) {
    std::size_t sprites = 0;
    for (const auto& s : g_sprites) if (s.tex) ++sprites;
    textures = g_atlas_backend.pages.size() + sprites + (g_cursor_tex.tex ? 1 : 0);
    fonts = gdi_font_cache().size();
}

bool hud_d3d9_rasterize_text_for_tests(const std::wstring& text, const std::string& face, int size, int weight, bool italic,
                                       int& out_w, int& out_h, int& text_w, int& text_h, std::vector<std::uint8_t>& alpha) {
    RasterText r;
    if (!rasterize_text_2x(text, face, size, weight, italic, r)) return false;
    out_w = r.w;
    out_h = r.h;
    text_w = r.text_w;
    text_h = r.text_h;
    alpha = std::move(r.alpha);
    return true;
}

} // namespace blse
