#include "patch_registry.h"
#include "translations.h"
#include "hud_overlay.h"
#include "build_profile.h"
#include "game_events.h"
#include "input.h"
#include "menus.h"
#include "frame_stats.h"
#include "draw_callbacks.h"
#include "scene_view.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
namespace blse {
namespace {
// vguimatsurface.dll, SHA-256 2ac31c4c6485fa2e11d9f88321ff7d5befaf5988825f5d1751bb31ef6e73ab7c (the
// same file in the Unofficial Patch and the original game). CMatSystemSurface, vtable slots:
constexpr int slot_embedded_panel = 6;  // VPANEL GetEmbeddedPanel()
constexpr int slot_push_current = 8;    // PushMakeCurrent(VPANEL, bool use_insets): that panel's offset and clip
constexpr int slot_pop_current = 9;     // PopMakeCurrent(VPANEL)
constexpr int slot_set_color = 11;     // DrawSetColor(int r, int g, int b, int a)
constexpr int slot_filled_rect = 12;    // DrawFilledRect(int x0, int y0, int x1, int y1)
constexpr int slot_outlined_rect = 13;  // DrawOutlinedRect(int x0, int y0, int x1, int y1): four 1-pixel rects
constexpr int slot_line = 15;           // DrawLine(int x0, int y0, int x1, int y1): 1 pixel (rva 0xd4f0, ret 0x10; b0.5.49)
constexpr int slot_textured_polygon = 36; // DrawTexturedPolygon(int count, Vertex_t*) (rva 0xee10, ret 8; b0.5.49)
constexpr int slot_texture_file = 27;   // DrawSetTextureFile(int id, const char* material, int hardware_filter)
constexpr int slot_set_texture = 31;    // DrawSetTexture(int id)
constexpr int slot_textured_rect = 33;  // DrawTexturedRect(int x0, int y0, int x1, int y1), tinted by DrawSetColor
constexpr int slot_new_texture = 38;    // int CreateNewTextureID(bool procedural)
constexpr int slot_text_font = 17;      // DrawSetTextFont(HFont)
constexpr int slot_text_color = 19;     // DrawSetTextColor(int r, int g, int b, int a)
constexpr int slot_text_pos = 20;       // DrawSetTextPos(int x, int y)
constexpr int slot_print_text = 21;     // DrawPrintText(const wchar_t* text, int length)
constexpr int slot_screen_size = 39;    // GetScreenSize(int& wide, int& tall)
constexpr int slot_create_font = 61;    // HFont CreateFont()
constexpr int slot_add_glyph_set = 62;  // bool AddGlyphSetToFont(font, name, tall, weight, flags, low, high, bool)
constexpr int slot_text_size = 67;      // GetTextSize(HFont, const wchar_t* text, int& wide, int& tall)
// Both paint paths end with `mov ecx,esi; call FinishDrawing (rva 0xd120)`: PaintTraverse(VPANEL)
// (vtable slot 81, the one the engine uses) and PaintTraverseEx (IMatSystemSurface).
constexpr std::uint32_t call_sites[2] = {0x103ff, 0xce79};
constexpr std::uint32_t rva_finish_drawing = 0xd120;
const char* const surface_sha256 = "2ac31c4c6485fa2e11d9f88321ff7d5befaf5988825f5d1751bb31ef6e73ab7c";

typedef void (__fastcall* FinishFn)(void*, void*);
FinishFn finish_drawing = nullptr;
unsigned long draw_thread = 0;
void (*log_fn)(const char*) = nullptr;
void (*tick_fn)() = nullptr;
const char* last_hidden_reason = ""; // never equal to a reason or null at first
int visibility_logs = 0;
bool is_console_screen(const char* screen) { return std::strcmp(screen, "console") == 0; }
bool is_loading_screen(const char* screen) { return std::strcmp(screen, "loading") == 0; }

// Hidden while a game screen covers the HUD (menu, inventory, character screen, dialogs, ...);
// the console is a small window over the game and does not hide it.
// The loading screen (CLoadingDiscPanel) fades out for about a second after "click to continue"
// before it is hidden, while the game's HUD already shows through. Its controller in client.dll
// (SetShown at rva 0x1679c0: `mov al, [shown]`) clears a `shown` byte (rva 0x5fad08) when the fade
// starts. During the fade the panel (pointer at rva 0x5fad00, class CLoadingDiscPanel) paints with
// the opacity at its +0x88 (255 down to 0), revealing the HUD underneath; the overlay is drawn with
// the inverse opacity, so it is revealed at the same rate.
// The loaded image's size (SizeOfImage), 0 if the headers cannot be read.
std::uint32_t image_size(const unsigned char* base) {
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        return nt->Signature == IMAGE_NT_SIGNATURE ? nt->OptionalHeader.SizeOfImage : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
const volatile unsigned char* loading_shown = nullptr;
void* const volatile* loading_panel = nullptr;
bool loading_checked = false;
bool loading_fading() {
    if (!loading_checked) {
        loading_checked = true;
        const auto* client = reinterpret_cast<const unsigned char*>(GetModuleHandleW(L"client.dll"));
        // only inside the image (another client.dll may be smaller; a fault here would end
        // the overlay for the session).
        if (client && image_size(client) < 0x5fad0c) client = nullptr;
        if (client) {
            const unsigned char* code = client + 0x1679c0;
            std::uint32_t operand = 0;
            std::memcpy(&operand, code + 1, 4);
            if (code[0] == 0xA0 && operand == reinterpret_cast<std::uintptr_t>(client) + 0x5fad08) {
                loading_shown = client + 0x5fad08;
                loading_panel = reinterpret_cast<void* const volatile*>(client + 0x5fad00);
            }
        }
        if (log_fn) log_fn(loading_shown ? "HUD overlay: follows the loading screen's fade-out" : "HUD overlay: the loading screen's fade-out is not recognized (client.dll differs); shown when it closes");
    }
    return loading_shown && *loading_shown == 0;
}
// 0..255: how much of the overlay shows (255 = all; less while the loading screen fades out).
int overlay_opacity = 255;
int loading_reveal() {
    if (!loading_panel || !loading_fading()) return 255;
    __try {
        const auto* panel = static_cast<const unsigned char*>(*loading_panel);
        if (!panel) return 255;
        int alpha = *reinterpret_cast<const volatile int*>(panel + 0x88);
        if (alpha < 0) alpha = 0;
        if (alpha > 255) alpha = 255;
        return 255 - alpha;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 255;
    }
}
unsigned scaled_alpha(std::uint32_t c) { return ((c & 0xFF) * static_cast<unsigned>(overlay_opacity) + 127) / 255; }
bool covers_hud(const char* screen) {
    if (!std::strcmp(screen, "console")) return false;
    if (!std::strcmp(screen, "loading") && loading_fading()) return false; // fading out: the HUD is back
    return true;
}
bool failed_font[97] = {};
std::uint32_t fonts[97] = {}; // by size; 0 = not created yet
struct Texture { std::string material; int id; };
std::vector<Texture> textures; // per loaded surface DLL
int white_texture = -1;        // b0.5.49: bound to vgui/white for filled shapes; per loaded surface DLL
struct Vertex { float x, y, u, v; }; // the surface's Vertex_t (ClipPolygon at rva 0x1640: 16-byte stride)

void** vtable_of(void* surface) { return *static_cast<void***>(surface); }

std::uint32_t font_for(void* surface, int size) {
    if (size < 8 || size > 96 || failed_font[size]) return 0;
    if (fonts[size]) return fonts[size];
    void** vt = vtable_of(surface);
    const std::uint32_t font = reinterpret_cast<std::uint32_t (__fastcall*)(void*, void*)>(vt[slot_create_font])(surface, nullptr);
    typedef bool (__fastcall* AddGlyphFn)(void*, void*, std::uint32_t, const char*, int, int, int, int, int, bool);
    const bool ok = font && reinterpret_cast<AddGlyphFn>(vt[slot_add_glyph_set])(surface, nullptr, font, "Tahoma", size, 700, 0, 0, 0xFFFF, false);
    if (!ok) { failed_font[size] = true; return 0; }
    fonts[size] = font;
    return font;
}

// Fonts for game panels (b0.5.37): any face the surface knows (Windows fonts, the game's own), by
// face, size and weight, made once each.
struct NamedFont { std::string face; int size, weight, flags; std::uint32_t font; };
std::vector<NamedFont> named_fonts;
constexpr std::size_t max_named_fonts = 64; // 48 before b0.5.49 (overlay texts use them too)
void* current_surface = nullptr; // the analyzed surface, once a frame was painted

typedef void (__fastcall* SetIntFn)(void*, void*, std::uint32_t);
typedef void (__fastcall* Set2Fn)(void*, void*, int, int);
typedef void (__fastcall* Set4Fn)(void*, void*, int, int, int, int);
typedef void (__fastcall* PrintFn)(void*, void*, const wchar_t*, int);

void set_color(void** vt, void* surface, std::uint32_t c) {
    reinterpret_cast<Set4Fn>(vt[slot_set_color])(surface, nullptr, (c >> 24) & 0xFF, (c >> 16) & 0xFF, (c >> 8) & 0xFF, scaled_alpha(c));
}
void rect(void** vt, void* surface, int slot, int x0, int y0, int x1, int y1) {
    reinterpret_cast<Set4Fn>(vt[slot])(surface, nullptr, x0, y0, x1, y1);
}

std::uint32_t element_font(void* surface, const HudElement& e); // below

bool material_in_use(const std::string& material) {
    for (const auto& e : hud_overlay().elements()) if (e.kind == HudKind::image && e.material == material) return true;
    return false;
}

int texture_for(void** vt, void* surface, const std::string& material) {
    for (const auto& t : textures) if (t.material == material) return t.id;
    typedef void (__fastcall* TextureFileFn)(void*, void*, int, const char*, int);
    // Binds a texture to the material file; the surface loads it when first drawn (a missing one is
    // reported by the game as "--- Missing Vgui material" and drawn as its error texture).
    if (textures.size() >= max_hud_materials) {
        // Full: rebind a texture whose material no element shows any more.
        for (auto& t : textures) {
            if (material_in_use(t.material)) continue;
            reinterpret_cast<TextureFileFn>(vt[slot_texture_file])(surface, nullptr, t.id, material.c_str(), 1);
            t.material = material;
            return t.id;
        }
        return -1;
    }
    const int id = reinterpret_cast<int (__fastcall*)(void*, void*, bool)>(vt[slot_new_texture])(surface, nullptr, false);
    if (id < 0) return -1;
    reinterpret_cast<TextureFileFn>(vt[slot_texture_file])(surface, nullptr, id, material.c_str(), 1);
    textures.push_back({material, id});
    return id;
}

// An arrow pointer at the mouse position, when cursor mode is on and the system pointer is hidden.
void draw_cursor(void** vt, void* surface, int wide, int tall) {
    CURSORINFO info = {};
    info.cbSize = sizeof(info);
    if (GetCursorInfo(&info) && (info.flags & CURSOR_SHOWING) && info.hCursor) return;
    float fx = 0, fy = 0;
    if (!cursor_position(fx, fy)) return;
    const int x = static_cast<int>(fx * wide), y = static_cast<int>(fy * tall);
    const int unit = tall >= 1200 ? 2 : 1;
    // A black arrow one pixel larger on each side, then a white one: rows grow to 12 units wide,
    // then narrow to a point.
    for (int pass = 0; pass < 2; ++pass) {
        set_color(vt, surface, pass == 0 ? 0x000000FFu : 0xFFFFFFFFu);
        const int grow = pass == 0 ? 13 * unit : 11 * unit, rows = pass == 0 ? 19 * unit : 16 * unit, shift = pass == 0 ? unit : 0;
        for (int i = 0; i < rows; ++i) {
            const int width = i < grow ? i + 1 : grow - 2 * (i - grow);
            if (width > 0) rect(vt, surface, slot_filled_rect, x - shift, y + i - shift, x - shift + width, y + i - shift + 1);
        }
    }
}

void text_size(void** vt, void* surface, std::uint32_t font, const wchar_t* text, int& wide, int& tall) {
    typedef void (__fastcall* TextSizeFn)(void*, void*, std::uint32_t, const wchar_t*, int&, int&);
    wide = tall = 0;
    reinterpret_cast<TextSizeFn>(vt[slot_text_size])(surface, nullptr, font, text, wide, tall);
}

void print(void** vt, void* surface, std::uint32_t font, std::uint32_t c, int x, int y, const wchar_t* text, int length) {
    reinterpret_cast<SetIntFn>(vt[slot_text_font])(surface, nullptr, font);
    reinterpret_cast<Set4Fn>(vt[slot_text_color])(surface, nullptr, (c >> 24) & 0xFF, (c >> 16) & 0xFF, (c >> 8) & 0xFF, scaled_alpha(c));
    reinterpret_cast<Set2Fn>(vt[slot_text_pos])(surface, nullptr, x, y);
    reinterpret_cast<PrintFn>(vt[slot_print_text])(surface, nullptr, text, length);
}

// The text color at a third of its opacity: an empty input's hint (b0.5.36).
std::uint32_t faint(std::uint32_t c) { return (c & 0xFFFFFF00u) | ((c & 0xFF) / 3); }

// A multi-line input (b0.5.36): the lines that fit from top_line, the selection on each, the caret
// on its line; a click picks the line from its height, then the character.
template <class Width, class Nearest>
void draw_multiline(void** vt, void* surface, HudElement& e, int x0, int y0, int x1, int y1, std::uint32_t font, int th, bool focused,
                    Width width, Nearest nearest, int screen_w, int screen_h) {
    const int pad = 4, room = x1 - x0 - 2 * pad - 3;
    e.lines = wrap_lines(e.text, e.prefix, room);
    const int count = static_cast<int>(e.lines.size());
    const int visible = (y1 - y0 - 2 * pad) / th > 0 ? (y1 - y0 - 2 * pad) / th : 1;
    if (e.click_x >= 0 && e.click_y >= 0) {
        int row = e.top_line + (static_cast<int>(e.click_y * screen_h) - (y0 + pad)) / th;
        if (row < 0) row = 0;
        if (row >= count) row = count - 1;
        const auto& l = e.lines[static_cast<std::size_t>(row)];
        const int best = nearest(l.first, line_end(e.text, l), static_cast<int>(e.click_x * screen_w) - (x0 + pad));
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
    if (e.text.empty() && !e.hint.empty()) // the hint (one line)
        print(vt, surface, font, faint(e.text_color), tx, y0 + pad, e.hint.c_str(), static_cast<int>(e.hint.size()));
    for (int row = e.top_line; row < count && row < e.top_line + visible; ++row) {
        const auto& l = e.lines[static_cast<std::size_t>(row)];
        const int ty = y0 + pad + (row - e.top_line) * th;
        // Selection: its part on this line (a selected line break shows as a small block).
        if (focused && a != b) {
            const int sa = a > l.first ? a : l.first, sb = b < l.second ? b : l.second;
            const bool breaks = b > l.second && a <= l.second && l.second < static_cast<int>(e.text.size());
            if (sb > sa || breaks) {
                set_color(vt, surface, 0x3070D0C0u);
                rect(vt, surface, slot_filled_rect, tx + width(l.first, sa), ty, tx + width(l.first, sb > sa ? sb : sa) + (breaks ? 6 : 1), ty + th);
            }
        }
        // Printed without a trailing space or line break.
        int end = l.second;
        if (end > l.first && (e.text[static_cast<std::size_t>(end - 1)] == L'\n')) --end;
        if (end > l.first) print(vt, surface, font, e.text_color, tx, ty, e.text.c_str() + l.first, end - l.first);
        if (focused && row == caret_line && (GetTickCount() / 500) % 2 == 0) {
            set_color(vt, surface, e.text_color);
            const int cx = tx + width(l.first, e.caret) + (e.caret > l.first ? 1 : 0);
            rect(vt, surface, slot_filled_rect, cx, ty, cx + 2, ty + th);
        }
    }
}

// A text entry field: background, outline (brighter while focused), the text (its end, if it does
// not fit) and a blinking caret while focused.
void draw_input(void** vt, void* surface, HudElement& e, int x0, int y0, int x1, int y1) {
    const bool focused = hud_overlay().focused() == &e;
    if (e.color & 0xFF) { set_color(vt, surface, e.color); rect(vt, surface, slot_filled_rect, x0, y0, x1, y1); }
    const std::uint32_t border = focused ? 0xFFFFFFFFu : e.border;
    if (border & 0xFF) { set_color(vt, surface, border); rect(vt, surface, slot_outlined_rect, x0, y0, x1, y1); }
    const std::uint32_t font = element_font(surface, e);
    if (!font) return;
    const int pad = 4, room = x1 - x0 - 2 * pad - 3;
    if (e.text.size() > static_cast<std::size_t>(max_input_chars)) e.text.resize(static_cast<std::size_t>(max_input_chars));
    const int n = static_cast<int>(e.text.size());
    if (e.caret < 0 || e.caret > n) e.caret = n;
    if (e.anchor < 0 || e.anchor > n) e.anchor = e.caret;
    if (e.scroll < 0 || e.scroll > n) e.scroll = 0;
    // Width in pixels of text[from, to): each character measured once, again only when the text
    // or the font changes (the surface adds up character widths too).
    if (e.measured != e.text || e.measured_font != font || e.prefix.size() != static_cast<std::size_t>(n + 1)) {
        e.prefix.assign(static_cast<std::size_t>(n + 1), 0);
        for (int i = 0; i < n; ++i) {
            const wchar_t c = e.text[static_cast<std::size_t>(i)];
            const wchar_t one[2] = {c == L'\n' ? L' ' : c, 0};
            int w = 0, h = 0;
            if (c != L'\n') text_size(vt, surface, font, one, w, h);
            e.prefix[static_cast<std::size_t>(i + 1)] = e.prefix[static_cast<std::size_t>(i)] + w;
        }
        e.measured = e.text;
        e.measured_font = font;
    }
    const std::vector<int>& prefix = e.prefix;
    auto width = [&](int from, int to) { return to <= from ? 0 : prefix[static_cast<std::size_t>(to)] - prefix[static_cast<std::size_t>(from)]; };
    int screen_w = 0, screen_h = 0;
    reinterpret_cast<void (__fastcall*)(void*, void*, int&, int&)>(vtable_of(surface)[slot_screen_size])(surface, nullptr, screen_w, screen_h);
    // The character boundary in [from, to] nearest to px pixels from `from`.
    auto nearest = [&](int from, int to, int px) {
        int best = from, best_distance = 1 << 30;
        for (int i = from; i <= to; ++i) {
            const int d = width(from, i) - px;
            const int distance = d < 0 ? -d : d;
            if (distance < best_distance) { best_distance = distance; best = i; }
            if (d > 0) break; // past the click
        }
        return best;
    };
    int th = 0;
    { int ignored = 0; text_size(vt, surface, font, L"X", ignored, th); }
    if (th <= 0) th = e.size;
    if (e.multiline) { draw_multiline(vt, surface, e, x0, y0, x1, y1, font, th, focused, width, nearest, screen_w, screen_h); return; }
    e.lines.clear();
    // A click places the caret at the nearest character boundary (b0.5.26); a drag moves only the caret (b0.5.36).
    if (e.click_x >= 0) {
        const int best = nearest(e.scroll, n, static_cast<int>(e.click_x * screen_w) - (x0 + pad));
        e.caret = best;
        if (!e.click_extend) e.anchor = best;
        e.click_x = e.click_y = -1.0f;
    }
    // Keep the caret in view.
    if (e.caret < e.scroll) e.scroll = e.caret;
    while (e.scroll < e.caret && width(e.scroll, e.caret) > room) ++e.scroll;
    if (e.scroll > 0 && width(0, n) <= room) e.scroll = 0;
    // The visible part: from scroll while it fits.
    int end = n;
    while (end > e.scroll && width(e.scroll, end) > room) --end;
    const int ty = y0 + ((y1 - y0) - th) / 2, tx = x0 + pad;
    // Selection highlight behind the text.
    if (focused && e.caret != e.anchor) {
        int a = e.caret < e.anchor ? e.caret : e.anchor, b = e.caret < e.anchor ? e.anchor : e.caret;
        if (a < e.scroll) a = e.scroll;
        if (b > end) b = end;
        if (b > a) {
            set_color(vt, surface, 0x3070D0C0u);
            rect(vt, surface, slot_filled_rect, tx + width(e.scroll, a), ty, tx + width(e.scroll, b) + 1, ty + th);
        }
    }
    if (end > e.scroll) print(vt, surface, font, e.text_color, tx, ty, e.text.c_str() + e.scroll, end - e.scroll);
    else if (n == 0 && !e.hint.empty()) print(vt, surface, font, faint(e.text_color), tx, ty, e.hint.c_str(), static_cast<int>(e.hint.size()));
    if (focused && (GetTickCount() / 500) % 2 == 0) {
        set_color(vt, surface, e.text_color);
        const int cx = tx + width(e.scroll, e.caret) + (e.caret > e.scroll ? 1 : 0);
        rect(vt, surface, slot_filled_rect, cx, ty, cx + 2, ty + th);
    }
}

// ---------------------------------------------------------------- shapes (b0.5.49)
int white_id(void** vt, void* surface) {
    if (white_texture >= 0) return white_texture;
    const int id = reinterpret_cast<int (__fastcall*)(void*, void*, bool)>(vt[slot_new_texture])(surface, nullptr, false);
    if (id < 0) return -1;
    typedef void (__fastcall* TextureFileFn)(void*, void*, int, const char*, int);
    reinterpret_cast<TextureFileFn>(vt[slot_texture_file])(surface, nullptr, id, "vgui/white", 1); // the surface's own fill material
    white_texture = id;
    return id;
}
// A convex polygon with the texture `texture` (uv in the vertices), tinted by the color set.
// The material system culls polygons wound counter-clockwise on screen (b0.5.49 test: the radial
// wheel's strip quads never filled), so those are reversed: shapes draw in either point order.
void polygon(void** vt, void* surface, int texture, Vertex* v, int count) {
    if (texture < 0 || count < 3) return;
    float area = 0;
    for (int i = 0; i < count; ++i) {
        const Vertex& a = v[i];
        const Vertex& b = v[(i + 1) % count];
        area += a.x * b.y - b.x * a.y;
    }
    if (area < 0) std::reverse(v, v + count);
    reinterpret_cast<SetIntFn>(vt[slot_set_texture])(surface, nullptr, static_cast<std::uint32_t>(texture));
    reinterpret_cast<void (__fastcall*)(void*, void*, int, Vertex*)>(vt[slot_textured_polygon])(surface, nullptr, count, v);
}
int pixel(float v) { return static_cast<int>(v < 0 ? v - 0.5f : v + 0.5f); }
void line(void** vt, void* surface, float x0, float y0, float x1, float y1) {
    rect(vt, surface, slot_line, pixel(x0), pixel(y0), pixel(x1), pixel(y1));
}
// A filled quad from four corners (x, y pairs) in the color set.
void quad(void** vt, void* surface, const float* c) {
    Vertex v[4] = {{c[0], c[1], 0, 0}, {c[2], c[3], 1, 0}, {c[4], c[5], 1, 1}, {c[6], c[7], 0, 1}};
    polygon(vt, surface, white_id(vt, surface), v, 4);
}
// The outline through `count` points (x, y pairs in pixels), closed.
void outline(void** vt, void* surface, const float* p, int count) {
    for (int i = 0; i < count; ++i) {
        const int j = (i + 1) % count;
        line(vt, surface, p[2 * i], p[2 * i + 1], p[2 * j], p[2 * j + 1]);
    }
}

void draw_shape(void** vt, void* surface, const HudElement& e, int wide, int tall) {
    const int n = static_cast<int>(e.points.size() / 2);
    if (n < 2) return;
    std::vector<float> p(e.points.size());
    for (int i = 0; i < n; ++i) { p[2 * i] = e.points[2 * i] * wide; p[2 * i + 1] = e.points[2 * i + 1] * tall; }
    if (e.kind == HudKind::line) {
        if (!(e.color & 0xFF)) return;
        set_color(vt, surface, e.color);
        float c[8];
        if (e.thickness <= 1) line(vt, surface, p[0], p[1], p[2], p[3]);
        else if (line_quad(p[0], p[1], p[2], p[3], static_cast<float>(e.thickness), c)) quad(vt, surface, c);
        return;
    }
    if (e.color & 0xFF) {
        set_color(vt, surface, e.color);
        if (!e.strip) {
            std::vector<Vertex> v(static_cast<std::size_t>(n));
            for (int i = 0; i < n; ++i) v[static_cast<std::size_t>(i)] = {p[2 * i], p[2 * i + 1], 0.5f, 0.5f};
            polygon(vt, surface, white_id(vt, surface), v.data(), n);
        } else {
            for (int i = 0; i + 3 < n; i += 2) { // quads i, i+1, i+3, i+2
                const float c[8] = {p[2 * i], p[2 * i + 1], p[2 * i + 2], p[2 * i + 3], p[2 * i + 6], p[2 * i + 7], p[2 * i + 4], p[2 * i + 5]};
                quad(vt, surface, c);
            }
        }
    }
    if (e.border & 0xFF) {
        set_color(vt, surface, e.border);
        if (!e.strip) { outline(vt, surface, p.data(), n); return; }
        std::vector<float> o;
        strip_outline(p.data(), n, o);
        outline(vt, surface, o.data(), static_cast<int>(o.size() / 2));
    }
}

// A box or image turned around its centre.
void draw_turned(void** vt, void* surface, const HudElement& e, int wide, int tall) {
    float c[8];
    rotated_corners((e.x + e.w / 2) * wide, (e.y + e.h / 2) * tall, e.w * wide, e.h * tall, e.angle, c);
    if (e.kind == HudKind::image) {
        const int id = texture_for(vt, surface, e.material);
        if (id < 0) return;
        set_color(vt, surface, e.color);
        Vertex v[4] = {{c[0], c[1], 0, 0}, {c[2], c[3], 1, 0}, {c[4], c[5], 1, 1}, {c[6], c[7], 0, 1}};
        polygon(vt, surface, id, v, 4);
        return;
    }
    if (e.color & 0xFF) { set_color(vt, surface, e.color); quad(vt, surface, c); }
    if (e.border & 0xFF) { set_color(vt, surface, e.border); outline(vt, surface, c, 4); }
}

// Why the overlay is hidden (null: it shows).
const char* hidden_reason() {
    return !level_running() ? "no level running" : screen_open(covers_hud) ? "a game screen is open"
           : (game_ui_active() && !screen_open(is_console_screen)) ? "the game UI is up" : nullptr;
}

void draw_elements(void* surface) {
    if (GetCurrentThreadId() != draw_thread) return;
    auto& elements = hud_overlay().elements_for_drawing();
    const bool cursor = cursor_mode();
    if (elements.empty() && !cursor) return;
    // Why the overlay is hidden; transitions are logged (the first 40) to compare with the game's HUD.
    const char* hidden = hidden_reason();
    if (hidden != last_hidden_reason) {
        if (log_fn && visibility_logs < 40) {
            ++visibility_logs;
            char line[120];
            sprintf_s(line, "HUD overlay: %s%s", hidden ? "hidden: " : "visible", hidden ? hidden : "");
            log_fn(line);
        }
        last_hidden_reason = hidden;
    }
    // b0.5.46: while hidden, the elements shown in menus are still drawn (fully opaque).
    hud_overlay().set_menus_only(hidden != nullptr);
    if (hidden) {
        bool any = false;
        for (const auto& e : elements) any = any || e.in_menus;
        if (!any) return;
        overlay_opacity = 255;
    } else {
        // Only while the loading screen is still up (fading): otherwise its stored opacity is stale.
        overlay_opacity = screen_open(is_loading_screen) ? loading_reveal() : 255;
        if (overlay_opacity <= 0) return;
    }
    void** vt = vtable_of(surface);
    int wide = 0, tall = 0;
    reinterpret_cast<void (__fastcall*)(void*, void*, int&, int&)>(vt[slot_screen_size])(surface, nullptr, wide, tall);
    if (wide <= 0 || tall <= 0) return;
    hud_overlay().set_screen_size(wide, tall);
    for (auto& e : elements) {
        if (hidden && !e.in_menus) continue;
        const int x0 = static_cast<int>(e.x * wide), y0 = static_cast<int>(e.y * tall);
        if (e.angle != 0 && (e.kind == HudKind::box || e.kind == HudKind::image)) { draw_turned(vt, surface, e, wide, tall); continue; }
        if (e.kind == HudKind::box) {
            const int x1 = static_cast<int>((e.x + e.w) * wide), y1 = static_cast<int>((e.y + e.h) * tall);
            if (e.color & 0xFF) { set_color(vt, surface, e.color); rect(vt, surface, slot_filled_rect, x0, y0, x1, y1); }
            if (e.border & 0xFF) { set_color(vt, surface, e.border); rect(vt, surface, slot_outlined_rect, x0, y0, x1, y1); }
            continue;
        }
        if (e.kind == HudKind::image) {
            const int id = texture_for(vt, surface, e.material);
            if (id < 0) continue;
            reinterpret_cast<SetIntFn>(vt[slot_set_texture])(surface, nullptr, static_cast<std::uint32_t>(id));
            set_color(vt, surface, e.color);
            rect(vt, surface, slot_textured_rect, x0, y0, static_cast<int>((e.x + e.w) * wide), static_cast<int>((e.y + e.h) * tall));
            continue;
        }
        if (e.kind == HudKind::input) {
            draw_input(vt, surface, e, x0, y0, static_cast<int>((e.x + e.w) * wide), static_cast<int>((e.y + e.h) * tall));
            continue;
        }
        if (e.kind == HudKind::line || e.kind == HudKind::polygon) { draw_shape(vt, surface, e, wide, tall); continue; }
        if (e.kind == HudKind::scene) { // models with their own camera; guarded by scene_view itself
            draw_scene(surface, e.owner, e.id.c_str(), x0, y0, static_cast<int>((e.x + e.w) * wide), static_cast<int>((e.y + e.h) * tall), wide, tall);
            continue;
        }
        if (e.text.empty()) { e.text_wide = e.text_tall = 0; continue; }
        const std::uint32_t font = element_font(surface, e);
        if (!font) continue;
        int tw = 0, th = 0;
        text_size(vt, surface, font, e.text.c_str(), tw, th); // for alignment, clicks and hud_size
        e.text_wide = tw;
        e.text_tall = th;
        const int left = e.align == HudAlign::center ? x0 - tw / 2 : e.align == HudAlign::right ? x0 - tw : x0;
        const int top = e.valign == HudVAlign::middle ? y0 - th / 2 : e.valign == HudVAlign::bottom ? y0 - th : y0;
        print(vt, surface, font, e.color, left, top, e.text.c_str(), static_cast<int>(e.text.size()));
        if (e.font_flags & (hud_font_underline | hud_font_strikeout)) {
            const int bar = th >= 28 ? th / 14 : 1;
            set_color(vt, surface, e.color);
            if (e.font_flags & hud_font_underline)
                rect(vt, surface, slot_filled_rect, left, top + th * 17 / 20, left + tw, top + th * 17 / 20 + bar);
            if (e.font_flags & hud_font_strikeout)
                rect(vt, surface, slot_filled_rect, left, top + th * 11 / 20, left + tw, top + th * 11 / 20 + bar);
        }
    }
    if (cursor && !hidden && cursor_pointer_shown()) draw_cursor(vt, surface, wide, tall); // game screens show their own pointer
}

bool draw_guarded(void* surface) {
    __try {
        // The game paints its popups (mod windows among them) last, and PopMakeCurrent of the last one
        // leaves that popup's offset and clip on the surface (b0.5.43): the overlay is drawn from the
        // root panel's state (no offset, the whole screen) instead.
        void** vt = vtable_of(surface);
        const std::uint32_t root = reinterpret_cast<std::uint32_t (__fastcall*)(void*, void*)>(vt[slot_embedded_panel])(surface, nullptr);
        if (root) reinterpret_cast<void (__fastcall*)(void*, void*, std::uint32_t, bool)>(vt[slot_push_current])(surface, nullptr, root, false);
        __try {
            draw_elements(surface);
        } __finally {
            if (root) reinterpret_cast<void (__fastcall*)(void*, void*, std::uint32_t)>(vt[slot_pop_current])(surface, nullptr, root);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// b0.5.49: what native plugins' draw callbacks are told about the frame.
DrawFrame plugin_frame(void* surface) {
    DrawFrame f;
    __try {
        reinterpret_cast<void (__fastcall*)(void*, void*, int&, int&)>(vtable_of(surface)[slot_screen_size])(surface, nullptr, f.width, f.height);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        f.width = f.height = 0;
    }
    const bool console = screen_open(is_console_screen), loading = screen_open(is_loading_screen);
    const char* hidden = hidden_reason();
    if (level_running()) f.flags |= draw_level;
    if (!hidden) f.flags |= draw_hud;
    if (screen_open(covers_hud) || (game_ui_active() && !console)) f.flags |= draw_menu;
    if (console) f.flags |= draw_console;
    if (loading) f.flags |= draw_loading;
    f.overlay_alpha = hidden ? 0 : loading ? loading_reveal() : 255;
    return f;
}
bool run_plugin_draws(const DrawFrame& f) {
    __try { run_draw_callbacks(f); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool plugin_draws_failed = false;

bool disabled = false;
void __fastcall hook_finish_drawing(void* surface, void* edx) {
    current_surface = surface;
    if (GetCurrentThreadId() == draw_thread) frame_mark_now(); // frame-rate figures (b0.5.38)
    // Per painted frame, separate from drawing so a problem in one does not stop the other.
    if (tick_fn && GetCurrentThreadId() == draw_thread) { try { tick_fn(); } catch (...) {} }
    // b0.5.49: plugins' draw callbacks just before and after the overlay (each one is guarded by
    // the plugin manager; a fault in BLSE's own part stops them for good).
    const bool plugin_draws = !plugin_draws_failed && draw_callbacks_active() && GetCurrentThreadId() == draw_thread;
    DrawFrame frame;
    if (plugin_draws) {
        try { frame = plugin_frame(surface); } catch (...) {}
        frame.when = draw_before_overlay;
        if (!run_plugin_draws(frame)) {
            plugin_draws_failed = true;
            if (log_fn) log_fn("HUD overlay: a fault while running plugins' draw callbacks; they are stopped until the game restarts");
        }
    }
    // Everything else is painted; the surface is still in drawing mode.
    if (!disabled) {
        try {
            if (!draw_guarded(surface)) { // a fault while drawing: stop drawing for good
                disabled = true;
                if (log_fn) log_fn("HUD overlay: a fault while drawing; the overlay is disabled until the game restarts");
            }
        } catch (...) {
            disabled = true;
            if (log_fn) log_fn("HUD overlay: a C++ exception while drawing; the overlay is disabled until the game restarts");
        }
    }
    if (plugin_draws && !plugin_draws_failed) {
        frame.when = draw_after_overlay;
        if (!run_plugin_draws(frame)) {
            plugin_draws_failed = true;
            if (log_fn) log_fn("HUD overlay: a fault while running plugins' draw callbacks; they are stopped until the game restarts");
        }
    }
    finish_drawing(surface, edx);
}

bool valid_id(const char* id) {
    if (!id || !*id) return false;
    std::size_t n = 0;
    for (; id[n]; ++n) if (n >= 63 || static_cast<unsigned char>(id[n]) < 32) return false;
    return true;
}

std::wstring widen(const char* utf8) {
    if (!utf8 || !*utf8) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (n <= 1) return std::wstring();
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &w[0], n);
    w.resize(static_cast<std::size_t>(n - 1));
    return w;
}
}

bool parse_color(const char* text, std::uint32_t& color) {
    if (!text || text[0] != '#') return false;
    const std::size_t n = std::strlen(text + 1);
    if (n != 6 && n != 8) return false;
    std::uint32_t v = 0;
    for (std::size_t i = 1; i <= n; ++i) {
        const char c = text[i];
        const int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = (v << 4) | static_cast<std::uint32_t>(d);
    }
    color = n == 6 ? (v << 8) | 0xFF : v;
    return true;
}

const char* describe(HudSet result) {
    switch (result) {
    case HudSet::ok: return "ok";
    case HudSet::invalid: return "invalid element (id 1-63 characters, text up to 255 characters, x, y, width and height 0..1, size 8..96, material 1-127 characters from A-Z a-z 0-9 _ / . -)";
    case HudSet::full: return "too many HUD elements (64)";
    }
    return "unknown result";
}

HudOverlay& hud_overlay() {
    static HudOverlay overlay;
    return overlay;
}

bool valid_material(const char* m) {
    if (!m || !*m || m[0] == '/' || std::strstr(m, "..")) return false;
    for (std::size_t n = 0; m[n]; ++n) {
        const char c = m[n];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '/' || c == '.' || c == '-';
        if (!ok || n >= 127) return false;
    }
    return true;
}

namespace {
void clamp_caret(HudElement& e); // below
bool fraction(float v) { return v >= 0.0f && v <= 1.0f; }
bool extent(float v) { return v > 0.0f && v <= 1.0f; }
}

HudElement* HudOverlay::find_or_add(Owner owner, const char* id, HudSet& result) {
    for (auto& e : elements_) if (e.owner == owner && e.id == id) { result = HudSet::ok; return &e; }
    if (elements_.size() >= max_hud_elements) { result = HudSet::full; return nullptr; }
    HudElement e;
    e.owner = owner;
    e.id = id;
    elements_.push_back(std::move(e));
    result = HudSet::ok;
    return &elements_.back();
}

HudSet HudOverlay::set(Owner owner, const char* id, const char* text_utf8, float x, float y, std::uint32_t color, int size) {
    std::string shown; // "$KEY" translated (b0.5.43); null stays invalid
    if (text_utf8) { shown = ui_text(text_utf8); text_utf8 = shown.c_str(); }
    if (!valid_id(id) || !text_utf8 || std::strlen(text_utf8) > 255 || !fraction(x) || !fraction(y) || size < 8 || size > 96)
        return HudSet::invalid;
    std::wstring text = widen(text_utf8);
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    if (e->kind != HudKind::text || e->text != text || e->size != size) e->text_wide = e->text_tall = 0; // measured again when drawn
    e->kind = HudKind::text; e->text = std::move(text); e->material.clear(); e->points.clear();
    e->x = x; e->y = y; e->w = e->h = 0; e->color = color; e->border = 0; e->size = size;
    return HudSet::ok;
}

HudSet HudOverlay::set_box(Owner owner, const char* id, float x, float y, float w, float h, std::uint32_t color, std::uint32_t border) {
    if (!valid_id(id) || !fraction(x) || !fraction(y) || !extent(w) || !extent(h)) return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    e->kind = HudKind::box; e->text.clear(); e->material.clear(); e->points.clear();
    e->x = x; e->y = y; e->w = w; e->h = h; e->color = color; e->border = border;
    return HudSet::ok;
}

HudSet HudOverlay::set_image(Owner owner, const char* id, const char* material, float x, float y, float w, float h, std::uint32_t color) {
    if (!valid_id(id) || !valid_material(material) || !fraction(x) || !fraction(y) || !extent(w) || !extent(h)) return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    e->kind = HudKind::image; e->text.clear(); e->material = material; e->points.clear();
    e->x = x; e->y = y; e->w = w; e->h = h; e->color = color; e->border = 0;
    return HudSet::ok;
}

HudSet HudOverlay::set_scene(Owner owner, const char* id, float x, float y, float w, float h) {
    if (!valid_id(id) || !fraction(x) || !fraction(y) || !extent(w) || !extent(h)) return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    e->kind = HudKind::scene; e->text.clear(); e->material.clear(); e->points.clear(); e->angle = 0;
    e->x = x; e->y = y; e->w = w; e->h = h; e->color = 0; e->border = 0;
    return HudSet::ok;
}

// ---------------------------------------------------------------- shapes and fonts (b0.5.49)
namespace {
// Any finite position, so shapes may reach past the screen's edges (the surface clips them).
bool coordinate(float v) { return v >= -1.0f && v <= 2.0f; }
// x, y, w, h: the points' bounding box (for hud_size; w and h may be 0 for a straight line).
void bound(HudElement& e) {
    float x0 = e.points[0], y0 = e.points[1], x1 = x0, y1 = y0;
    for (std::size_t i = 2; i + 1 < e.points.size(); i += 2) {
        if (e.points[i] < x0) x0 = e.points[i];
        if (e.points[i] > x1) x1 = e.points[i];
        if (e.points[i + 1] < y0) y0 = e.points[i + 1];
        if (e.points[i + 1] > y1) y1 = e.points[i + 1];
    }
    e.x = x0; e.y = y0; e.w = x1 - x0; e.h = y1 - y0;
}
void make_shape(HudElement& e, HudKind kind) {
    e.kind = kind; e.text.clear(); e.material.clear(); e.angle = 0;
    e.text_wide = e.text_tall = 0;
}
}

HudSet HudOverlay::set_line(Owner owner, const char* id, float x0, float y0, float x1, float y1, std::uint32_t color, int width) {
    if (!valid_id(id) || !coordinate(x0) || !coordinate(y0) || !coordinate(x1) || !coordinate(y1) || width < 1 || width > max_line_width)
        return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    make_shape(*e, HudKind::line);
    e->points.assign({x0, y0, x1, y1});
    e->strip = false; e->color = color; e->border = 0; e->thickness = width;
    bound(*e);
    return HudSet::ok;
}

HudSet HudOverlay::set_polygon(Owner owner, const char* id, const float* xy, int count, std::uint32_t color, std::uint32_t border, bool strip) {
    if (!valid_id(id) || !xy || count < (strip ? 4 : 3) || count > max_shape_points || (strip && count % 2)) return HudSet::invalid;
    for (int i = 0; i < 2 * count; ++i) if (!coordinate(xy[i])) return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    make_shape(*e, HudKind::polygon);
    e->points.assign(xy, xy + 2 * count);
    e->strip = strip; e->color = color; e->border = border; e->thickness = 1;
    bound(*e);
    return HudSet::ok;
}

bool HudOverlay::set_rotation(Owner owner, const char* id, float degrees) {
    if (!(degrees > -1e6f && degrees < 1e6f)) return false; // also NaN
    for (auto& e : elements_) {
        if (e.owner != owner || !id || e.id != id) continue;
        if (e.kind != HudKind::box && e.kind != HudKind::image) return false;
        e.angle = std::fmod(degrees, 360.0f);
        return true;
    }
    return false;
}

bool HudOverlay::set_font(Owner owner, const char* id, const char* face, int weight, int flags) {
    const bool reset = !face || !*face;
    if ((!reset && !valid_font_face(face)) || weight < 100 || weight > 900 || (flags & ~7)) return false;
    for (auto& e : elements_) {
        if (e.owner != owner || !id || e.id != id) continue;
        if (e.kind != HudKind::text && e.kind != HudKind::input) return false;
        e.font_face = reset ? std::string() : std::string(face);
        e.font_weight = reset ? 700 : weight;
        e.font_flags = reset ? 0 : flags;
        e.text_wide = e.text_tall = 0; // measured again when drawn
        return true;
    }
    return false;
}

void rotated_corners(float cx, float cy, float w, float h, float degrees, float out[8]) {
    const float a = degrees * 3.14159265358979f / 180.0f, c = std::cos(a), s = std::sin(a);
    const float dx[4] = {-w / 2, w / 2, w / 2, -w / 2}, dy[4] = {-h / 2, -h / 2, h / 2, h / 2};
    for (int i = 0; i < 4; ++i) {
        out[2 * i] = cx + dx[i] * c - dy[i] * s; // y grows downwards: positive angles turn clockwise
        out[2 * i + 1] = cy + dx[i] * s + dy[i] * c;
    }
}

bool point_in_polygon(const float* xy, int count, float px, float py) {
    bool inside = false;
    for (int i = 0, j = count - 1; i < count; j = i++) {
        const float xi = xy[2 * i], yi = xy[2 * i + 1], xj = xy[2 * j], yj = xy[2 * j + 1];
        if ((yi > py) != (yj > py) && px < (xj - xi) * (py - yi) / (yj - yi) + xi) inside = !inside;
    }
    return inside;
}

bool line_quad(float x0, float y0, float x1, float y1, float width, float out[8]) {
    const float dx = x1 - x0, dy = y1 - y0, length = std::sqrt(dx * dx + dy * dy);
    if (!(length > 0)) return false;
    const float nx = -dy / length * width / 2, ny = dx / length * width / 2; // half the width, across the line
    const float c[8] = {x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny};
    for (int i = 0; i < 8; ++i) out[i] = c[i];
    return true;
}

void strip_outline(const float* xy, int count, std::vector<float>& out) {
    out.clear();
    for (int i = 0; i < count; i += 2) { out.push_back(xy[2 * i]); out.push_back(xy[2 * i + 1]); }
    for (int i = (count % 2 ? count - 2 : count - 1); i >= 1; i -= 2) { out.push_back(xy[2 * i]); out.push_back(xy[2 * i + 1]); }
}

float segment_distance(float x0, float y0, float x1, float y1, float px, float py) {
    const float dx = x1 - x0, dy = y1 - y0, l2 = dx * dx + dy * dy;
    float t = l2 > 0 ? ((px - x0) * dx + (py - y0) * dy) / l2 : 0;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    const float ex = x0 + t * dx - px, ey = y0 + t * dy - py;
    return std::sqrt(ex * ex + ey * ey);
}

bool parse_font_options(const char* text, int& flags) {
    flags = 0;
    if (!text) return true;
    std::string word;
    for (const char* p = text;; ++p) {
        if (*p && *p != ' ' && *p != ',' && *p != '\t') { word += *p; continue; }
        if (!word.empty()) {
            if (!_stricmp(word.c_str(), "italic")) flags |= hud_font_italic;
            else if (!_stricmp(word.c_str(), "underline")) flags |= hud_font_underline;
            else if (!_stricmp(word.c_str(), "strikeout")) flags |= hud_font_strikeout;
            else return false;
            word.clear();
        }
        if (!*p) return true;
    }
}

namespace {
// Whether a shape or a turned box/image covers (x, y) (fractions of a wide x tall screen).
bool shape_hit(const HudElement& e, float x, float y, int wide, int tall) {
    const float px = x * wide, py = y * tall;
    if (e.kind == HudKind::line) {
        const float reach = e.thickness / 2.0f > 3.0f ? e.thickness / 2.0f : 3.0f; // thin lines: a few pixels around
        return segment_distance(e.points[0] * wide, e.points[1] * tall, e.points[2] * wide, e.points[3] * tall, px, py) <= reach;
    }
    if (e.kind == HudKind::polygon) {
        const int n = static_cast<int>(e.points.size() / 2);
        std::vector<float> p(e.points.size());
        for (int i = 0; i < n; ++i) { p[2 * i] = e.points[2 * i] * wide; p[2 * i + 1] = e.points[2 * i + 1] * tall; }
        if (!e.strip) return point_in_polygon(p.data(), n, px, py);
        for (int i = 0; i + 3 < n; i += 2) {
            const float c[8] = {p[2 * i], p[2 * i + 1], p[2 * i + 2], p[2 * i + 3], p[2 * i + 6], p[2 * i + 7], p[2 * i + 4], p[2 * i + 5]};
            if (point_in_polygon(c, 4, px, py)) return true;
        }
        return false;
    }
    float c[8]; // a turned box or image
    rotated_corners((e.x + e.w / 2) * wide, (e.y + e.h / 2) * tall, e.w * wide, e.h * tall, e.angle, c);
    return point_in_polygon(c, 4, px, py);
}
}

bool HudOverlay::set_in_menus(Owner owner, const char* id, bool in_menus) {
    for (auto& e : elements_) {
        if (e.owner != owner || !id || e.id != id) continue;
        e.in_menus = in_menus;
        return true;
    }
    return false;
}

bool HudOverlay::set_clickable(Owner owner, const char* id, bool clickable) {
    for (auto& e : elements_) {
        if (e.owner != owner || !id || e.id != id) continue;
        e.clickable = clickable;
        return true;
    }
    return false;
}

HudSet HudOverlay::set_input(Owner owner, const char* id, float x, float y, float w, float h, const char* text, int size, int max_chars,
                             std::uint32_t background, std::uint32_t border, std::uint32_t text_color) {
    if (!valid_id(id) || !fraction(x) || !fraction(y) || !extent(w) || !extent(h) || size < 8 || size > 96 || max_chars < 1 ||
        max_chars > max_input_chars || (text && std::strlen(text) > 4 * static_cast<std::size_t>(max_input_chars)))
        return HudSet::invalid;
    std::wstring value = text ? widen(text) : std::wstring();
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    const bool fresh = text || e->kind != HudKind::input;
    if (fresh) e->text = std::move(value);
    if (e->text.size() > static_cast<std::size_t>(max_chars)) {
        e->text.resize(static_cast<std::size_t>(max_chars));
        if (!e->text.empty() && e->text.back() >= 0xD800 && e->text.back() <= 0xDBFF) e->text.pop_back(); // never half a pair
    }
    if (fresh) { e->caret = e->anchor = static_cast<int>(e->text.size()); e->scroll = 0; } // caret at the end of new text
    clamp_caret(*e);
    e->kind = HudKind::input; e->material.clear(); e->points.clear();
    e->x = x; e->y = y; e->w = w; e->h = h; e->size = size; e->max_chars = max_chars;
    e->color = background; e->border = border; e->text_color = text_color; e->align = HudAlign::left;
    return HudSet::ok;
}

bool HudOverlay::set_align(Owner owner, const char* id, HudAlign align) {
    for (auto& e : elements_) {
        if (e.owner != owner || !id || e.id != id) continue;
        if (e.kind != HudKind::text) return false;
        e.align = align;
        return true;
    }
    return false;
}

float HudOverlay::left_of(const HudElement& e) const {
    if (e.kind != HudKind::text || e.align == HudAlign::left || wide_ <= 0) return e.x;
    const float w = static_cast<float>(e.text_wide) / static_cast<float>(wide_);
    return e.align == HudAlign::center ? e.x - w / 2 : e.x - w;
}

bool HudOverlay::size_of(Owner owner, const char* id, float& w, float& h) const {
    const HudElement* e = find(owner, id);
    if (!e) return false;
    if (e->kind != HudKind::text) { w = e->w; h = e->h; return true; }
    if (wide_ <= 0 || tall_ <= 0 || (!e->text_tall && !e->text.empty())) return false; // not drawn yet
    w = static_cast<float>(e->text_wide) / static_cast<float>(wide_);
    h = static_cast<float>(e->text_tall) / static_cast<float>(tall_);
    return true;
}

bool HudOverlay::hit_test(float x, float y, std::string& id, Owner& owner) const {
    id.clear();
    owner = 0;
    for (auto it = elements_.rbegin(); it != elements_.rend(); ++it) {
        if (!it->clickable && it->kind != HudKind::input) continue;
        if (menus_only_ && !it->in_menus) continue; // hidden now
        // b0.5.49: shapes and turned boxes/images by their outline (needs the drawn screen size).
        const bool shaped = it->kind == HudKind::line || it->kind == HudKind::polygon ||
                            (it->angle != 0 && (it->kind == HudKind::box || it->kind == HudKind::image));
        if (shaped) {
            if (wide_ <= 0 || tall_ <= 0 || !shape_hit(*it, x, y, wide_, tall_)) continue;
            id = it->id;
            owner = it->owner;
            return true;
        }
        float w = it->w, h = it->h;
        if (it->kind == HudKind::text) {
            if (wide_ <= 0 || tall_ <= 0) continue;
            w = static_cast<float>(it->text_wide) / static_cast<float>(wide_);
            h = static_cast<float>(it->text_tall) / static_cast<float>(tall_);
        }
        const float left = left_of(*it), top = top_of(*it);
        if (x >= left && x < left + w && y >= top && y < top + h) {
            id = it->id;
            owner = it->owner;
            return true;
        }
    }
    return false;
}

const HudElement* HudOverlay::find(Owner owner, const char* id) const {
    if (!id) return nullptr;
    for (const auto& e : elements_) if (e.owner == owner && e.id == id) return &e;
    return nullptr;
}

bool HudOverlay::focus(Owner owner, const char* id) {
    const HudElement* e = find(owner, id);
    if (!e || e->kind != HudKind::input) return false;
    focus_owner_ = owner;
    focus_id_ = id;
    return true;
}

HudElement* HudOverlay::focused() {
    if (focus_id_.empty()) return nullptr;
    for (auto& e : elements_) if (e.owner == focus_owner_ && e.id == focus_id_) return e.kind == HudKind::input ? &e : nullptr;
    return nullptr;
}

namespace {
bool high_surrogate(wchar_t c) { return c >= 0xD800 && c <= 0xDBFF; }
bool low_surrogate(wchar_t c) { return c >= 0xDC00 && c <= 0xDFFF; }
// Keeps the caret and anchor inside the text and off the middle of a surrogate pair.
void clamp_caret(HudElement& e) {
    const int n = static_cast<int>(e.text.size());
    auto fix = [&](int& i) {
        if (i < 0) i = 0;
        if (i > n) i = n;
        if (i > 0 && i < n && low_surrogate(e.text[static_cast<std::size_t>(i)])) --i;
    };
    fix(e.caret);
    fix(e.anchor);
}
bool word_char(wchar_t c) { return c != L' ' && c != L'\t'; }
}

bool HudOverlay::delete_selection() {
    HudElement* e = focused();
    if (!e) return false;
    clamp_caret(*e);
    if (e->caret == e->anchor) return false;
    const int a = e->caret < e->anchor ? e->caret : e->anchor, b = e->caret < e->anchor ? e->anchor : e->caret;
    e->text.erase(static_cast<std::size_t>(a), static_cast<std::size_t>(b - a));
    e->caret = e->anchor = a;
    return true;
}

std::wstring HudOverlay::selection() const {
    const HudElement* e = const_cast<HudOverlay*>(this)->focused();
    if (!e || e->caret == e->anchor) return std::wstring();
    const int a = e->caret < e->anchor ? e->caret : e->anchor, b = e->caret < e->anchor ? e->anchor : e->caret;
    const int n = static_cast<int>(e->text.size());
    if (a < 0 || b > n) return std::wstring();
    return e->text.substr(static_cast<std::size_t>(a), static_cast<std::size_t>(b - a));
}

bool HudOverlay::type(const std::wstring& characters) {
    HudElement* e = focused();
    if (!e) return false;
    std::wstring clean;
    for (std::size_t i = 0; i < characters.size(); ++i) {
        const wchar_t c = characters[i];
        if (e->multiline && (c == L'\r' || c == L'\n')) { // several lines: "\r\n", "\r" and "\n" are one line break
            if (c == L'\r' && i + 1 < characters.size() && characters[i + 1] == L'\n') ++i;
            clean.push_back(L'\n');
        }
        else if (c == L'\r' || c == L'\n' || c == L'\t') clean.push_back(L' '); // one line: pasted line breaks become spaces
        else if (c >= 32 && c != 127) clean.push_back(c);
    }
    if (clean.empty()) return false;
    bool changed = delete_selection();
    clamp_caret(*e);
    const std::size_t room = static_cast<std::size_t>(e->max_chars) > e->text.size() ? static_cast<std::size_t>(e->max_chars) - e->text.size() : 0;
    if (clean.size() > room) {
        clean.resize(room);
        if (!clean.empty() && high_surrogate(clean.back())) clean.pop_back(); // never half a pair
    }
    if (clean.empty()) return changed;
    e->text.insert(static_cast<std::size_t>(e->caret), clean);
    e->caret += static_cast<int>(clean.size());
    e->anchor = e->caret;
    return true;
}

bool HudOverlay::backspace() {
    HudElement* e = focused();
    if (!e) return false;
    if (delete_selection()) return true;
    clamp_caret(*e);
    if (e->caret == 0) return false;
    int from = e->caret - 1;
    if (from > 0 && low_surrogate(e->text[static_cast<std::size_t>(from)]) && high_surrogate(e->text[static_cast<std::size_t>(from - 1)])) --from;
    e->text.erase(static_cast<std::size_t>(from), static_cast<std::size_t>(e->caret - from));
    e->caret = e->anchor = from;
    return true;
}

bool HudOverlay::delete_forward() {
    HudElement* e = focused();
    if (!e) return false;
    if (delete_selection()) return true;
    clamp_caret(*e);
    const int n = static_cast<int>(e->text.size());
    if (e->caret >= n) return false;
    int to = e->caret + 1;
    if (to < n && high_surrogate(e->text[static_cast<std::size_t>(e->caret)]) && low_surrogate(e->text[static_cast<std::size_t>(to)])) ++to;
    e->text.erase(static_cast<std::size_t>(e->caret), static_cast<std::size_t>(to - e->caret));
    e->anchor = e->caret;
    return true;
}

bool HudOverlay::move(Move how, bool select) {
    HudElement* e = focused();
    if (!e) return false;
    clamp_caret(*e);
    const int n = static_cast<int>(e->text.size());
    const int before = e->caret;
    // Without Shift, Left/Right first collapse a selection to its edge.
    if (!select && e->caret != e->anchor && (how == Move::left || how == Move::right)) {
        e->caret = how == Move::left ? (e->caret < e->anchor ? e->caret : e->anchor) : (e->caret > e->anchor ? e->caret : e->anchor);
        e->anchor = e->caret;
        return true;
    }
    int c = e->caret;
    const auto at = [&](int i) { return e->text[static_cast<std::size_t>(i)]; };
    switch (how) {
    case Move::left: if (c > 0) { --c; if (c > 0 && low_surrogate(at(c)) && high_surrogate(at(c - 1))) --c; } break;
    case Move::right: if (c < n) { ++c; if (c < n && low_surrogate(at(c)) && high_surrogate(at(c - 1))) ++c; } break;
    case Move::word_left: while (c > 0 && !word_char(at(c - 1))) --c; while (c > 0 && word_char(at(c - 1))) --c; break;
    case Move::word_right: while (c < n && word_char(at(c))) ++c; while (c < n && !word_char(at(c))) ++c; break;
    case Move::home: case Move::end:
        // In a multi-line input: the start or end of the caret's line.
        if (e->multiline && !e->lines.empty()) {
            const auto& l = e->lines[static_cast<std::size_t>(line_of(e->lines, c))];
            c = how == Move::home ? l.first : line_end(e->text, l);
        } else {
            c = how == Move::home ? 0 : n;
        }
        break;
    case Move::up: case Move::down: {
        // To the same distance from the left on the line above or below (as last drawn).
        if (!e->multiline || e->lines.empty() || e->prefix.size() != static_cast<std::size_t>(n + 1)) { c = how == Move::up ? 0 : n; break; }
        const int k = line_of(e->lines, c);
        const int target = how == Move::up ? k - 1 : k + 1;
        if (target < 0) { c = 0; break; }
        if (target >= static_cast<int>(e->lines.size())) { c = n; break; }
        const auto& from = e->lines[static_cast<std::size_t>(k)];
        const auto& to = e->lines[static_cast<std::size_t>(target)];
        const int px = e->prefix[static_cast<std::size_t>(c)] - e->prefix[static_cast<std::size_t>(from.first)];
        int best = to.first, best_distance = 1 << 30;
        for (int i = to.first, last = line_end(e->text, to); i <= last; ++i) {
            const int d = e->prefix[static_cast<std::size_t>(i)] - e->prefix[static_cast<std::size_t>(to.first)] - px;
            const int distance = d < 0 ? -d : d;
            if (distance < best_distance) { best_distance = distance; best = i; }
        }
        c = best;
        break;
    }
    }
    if (c < 0) c = 0;
    if (c > n) c = n;
    e->caret = c;
    if (!select) e->anchor = c;
    return c != before;
}

void HudOverlay::select_all() {
    HudElement* e = focused();
    if (!e) return;
    e->anchor = 0;
    e->caret = static_cast<int>(e->text.size());
}

void HudOverlay::click_at(float x, float y, bool extend) {
    if (HudElement* e = focused()) {
        // A drag reported before the click itself was placed (both wait for the next paint) must not
        // turn the click into a Shift+click: the selection would start at the old caret.
        if (extend && e->click_x >= 0 && !e->click_extend) return;
        e->click_x = x;
        e->click_y = y;
        e->click_extend = extend;
    }
}

bool HudOverlay::set_hint(Owner owner, const char* id, const char* text) {
    std::string shown;
    if (text) { shown = ui_text(text); text = shown.c_str(); }
    if (text && std::strlen(text) > 1020) return false;
    for (auto& e : elements_) {
        if (e.owner != owner || !id || e.id != id) continue;
        if (e.kind != HudKind::input) return false;
        e.hint = text ? widen(text) : std::wstring();
        return true;
    }
    return false;
}

bool HudOverlay::set_multiline(Owner owner, const char* id, bool multiline) {
    for (auto& e : elements_) {
        if (e.owner != owner || !id || e.id != id) continue;
        if (e.kind != HudKind::input) return false;
        e.multiline = multiline;
        e.top_line = 0;
        if (!multiline) { // one line again: line breaks become spaces
            for (auto& c : e.text) if (c == L'\n') c = L' ';
            e.lines.clear();
        }
        return true;
    }
    return false;
}

std::vector<std::pair<int, int>> wrap_lines(const std::wstring& text, const std::vector<int>& prefix, int room) {
    std::vector<std::pair<int, int>> lines;
    const int n = static_cast<int>(text.size());
    if (prefix.size() != static_cast<std::size_t>(n + 1)) { lines.push_back({0, n}); return lines; }
    auto width = [&](int from, int to) { return prefix[static_cast<std::size_t>(to)] - prefix[static_cast<std::size_t>(from)]; };
    int s = 0;
    for (int guard = 0; guard <= n + 1; ++guard) {
        int i = s, after_space = -1;
        bool line_break = false;
        while (i < n) {
            if (text[static_cast<std::size_t>(i)] == L'\n') { line_break = true; break; }
            if (i > s && width(s, i + 1) > room) break; // at least one character per line
            if (text[static_cast<std::size_t>(i)] == L' ') after_space = i + 1;
            ++i;
        }
        if (i < n && !line_break) { // wraps: after the last space that fits, else here
            const int end = after_space > s && after_space <= i ? after_space : i;
            lines.push_back({s, end});
            s = end;
            continue;
        }
        lines.push_back({s, i});
        if (line_break) { s = i + 1; continue; }
        break;
    }
    if (lines.empty()) lines.push_back({0, n});
    return lines;
}

int line_end(const std::wstring& text, const std::pair<int, int>& line) {
    const int n = static_cast<int>(text.size());
    return line.second < n && line.second > line.first && text[static_cast<std::size_t>(line.second)] != L'\n' ? line.second - 1 : line.second;
}

int line_of(const std::vector<std::pair<int, int>>& lines, int at) {
    int k = 0;
    for (int i = 0; i < static_cast<int>(lines.size()); ++i)
        if (lines[static_cast<std::size_t>(i)].first <= at) k = i;
    return k;
}

bool parse_valign(const char* text, HudVAlign& valign) {
    if (!text) return false;
    if (!_stricmp(text, "top")) valign = HudVAlign::top;
    else if (!_stricmp(text, "middle") || !_stricmp(text, "center") || !_stricmp(text, "centre")) valign = HudVAlign::middle;
    else if (!_stricmp(text, "bottom")) valign = HudVAlign::bottom;
    else return false;
    return true;
}

bool HudOverlay::set_valign(Owner owner, const char* id, HudVAlign valign) {
    for (auto& e : elements_) {
        if (e.owner != owner || !id || e.id != id) continue;
        if (e.kind != HudKind::text) return false;
        e.valign = valign;
        return true;
    }
    return false;
}

float HudOverlay::top_of(const HudElement& e) const {
    if (e.kind != HudKind::text || e.valign == HudVAlign::top || tall_ <= 0) return e.y;
    const float h = static_cast<float>(e.text_tall) / static_cast<float>(tall_);
    return e.valign == HudVAlign::middle ? e.y - h / 2 : e.y - h;
}

bool parse_align(const char* text, HudAlign& align) {
    if (!text) return false;
    if (!_stricmp(text, "left")) align = HudAlign::left;
    else if (!_stricmp(text, "center") || !_stricmp(text, "centre")) align = HudAlign::center;
    else if (!_stricmp(text, "right")) align = HudAlign::right;
    else return false;
    return true;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

bool HudOverlay::remove(Owner owner, const char* id) {
    for (auto it = elements_.begin(); it != elements_.end(); ++it) {
        if (it->owner != owner || !id || it->id != id) continue;
        if (focus_owner_ == owner && focus_id_ == id) clear_focus();
        elements_.erase(it);
        return true;
    }
    return false;
}

void HudOverlay::remove_owner(Owner owner) {
    if (focus_owner_ == owner) clear_focus();
    for (auto it = elements_.begin(); it != elements_.end();) it = it->owner == owner ? elements_.erase(it) : it + 1;
}

bool install_hud_overlay(unsigned long main_thread, const char** reason, void (*log)(const char*), void (*frame_tick)()) {
    if (reason) *reason = "";
    log_fn = log;
    tick_fn = frame_tick;
    loading_checked = false; // client.dll may have been loaded again
    loading_shown = nullptr;
    HMODULE surface = GetModuleHandleW(L"vguimatsurface.dll");
    if (!surface) { if (reason) *reason = "vguimatsurface.dll is not loaded"; return false; }
    auto* base = reinterpret_cast<unsigned char*>(surface);
    auto points_to_hook = [&](std::uint32_t rva) {
        std::int32_t rel = 0;
        std::memcpy(&rel, base + rva + 1, 4);
        return base[rva] == 0xE8 && base + rva + 5 + rel == reinterpret_cast<unsigned char*>(&hook_finish_drawing);
    };
    // Called at every engine start: nothing to do while the patch is in place.
    static unsigned char* patched_base = nullptr;
    if (patched_base == base && points_to_hook(call_sites[0]) && points_to_hook(call_sites[1])) return true;
    wchar_t path[MAX_PATH] = {};
    Sha256 hash = {};
    if (!GetModuleFileNameW(surface, path, MAX_PATH) || !sha256_file(path, hash) || to_hex(hash) != surface_sha256) {
        if (reason) *reason = "vguimatsurface.dll is not the analyzed version";
        return false;
    }
    // Check both call sites before changing either.
    for (const std::uint32_t rva : call_sites) {
        const unsigned char* site = base + rva;
        const std::int32_t expected_rel = static_cast<std::int32_t>(rva_finish_drawing - (rva + 5));
        std::int32_t rel = 0;
        std::memcpy(&rel, site + 1, 4);
        if (site[0] != 0xE8 || rel != expected_rel || site[-2] != 0x8B || site[-1] != 0xCE) {
            if (reason) *reason = "a paint call site differs (another mod may have patched it)";
            return false;
        }
    }
    // A (re)loaded surface DLL: font handles from an earlier copy are meaningless.
    std::memset(fonts, 0, sizeof(fonts));
    std::memset(failed_font, 0, sizeof(failed_font));
    textures.clear();
    white_texture = -1;
    named_fonts.clear();
    current_surface = nullptr;
    disabled = false;
    finish_drawing = reinterpret_cast<FinishFn>(base + rva_finish_drawing);
    draw_thread = main_thread;
    for (const std::uint32_t rva : call_sites) {
        unsigned char* site = base + rva;
        DWORD old = 0;
        if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) { if (reason) *reason = "could not make a call site writable"; return false; }
        const std::int32_t to_hook = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(&hook_finish_drawing) - reinterpret_cast<std::intptr_t>(site + 5));
        std::memcpy(site + 1, &to_hook, 4); // painting runs on this (the main) thread, not concurrently
        DWORD ignored = 0;
        VirtualProtect(site, 5, old, &ignored);
        FlushInstructionCache(GetCurrentProcess(), site, 5);
        claim_internal_patch(site, 5, PatchKind::call, "HUD overlay");
    }
    patched_base = base;
    return true;
}

// ---------------------------------------------------------------- for game panels (b0.5.37)
namespace {
std::uint32_t make_font(void* surface, const char* face, int size, int weight, int flags) {
    __try {
        void** vt = vtable_of(surface);
        const std::uint32_t font = reinterpret_cast<std::uint32_t (__fastcall*)(void*, void*)>(vt[slot_create_font])(surface, nullptr);
        typedef bool (__fastcall* AddGlyphFn)(void*, void*, std::uint32_t, const char*, int, int, int, int, int, bool);
        if (!font || !reinterpret_cast<AddGlyphFn>(vt[slot_add_glyph_set])(surface, nullptr, font, face, size, weight, flags, 0, 0xFFFF, false)) return 0;
        return font;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
bool draw_text_raw(void* surface, std::uint32_t font, std::uint32_t c, int x, int y, const wchar_t* text, int length) {
    __try {
        void** vt = vtable_of(surface);
        reinterpret_cast<SetIntFn>(vt[slot_text_font])(surface, nullptr, font);
        reinterpret_cast<Set4Fn>(vt[slot_text_color])(surface, nullptr, (c >> 24) & 0xFF, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
        reinterpret_cast<Set2Fn>(vt[slot_text_pos])(surface, nullptr, x, y);
        reinterpret_cast<PrintFn>(vt[slot_print_text])(surface, nullptr, text, length);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
int font_tall_raw(void* surface, std::uint32_t font) {
    __try {
        int w = 0, h = 0;
        text_size(vtable_of(surface), surface, font, L"X", w, h);
        return h;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
}

bool valid_font_face(const char* face) {
    if (!face || !*face || std::strlen(face) > 63) return false;
    for (const char* p = face; *p; ++p)
        if (static_cast<unsigned char>(*p) < 32 || *p == '"' || *p == '\\' || *p == '/') return false;
    return true;
}

std::uint32_t hud_font(const char* face, int size, int weight) { return hud_font(face, size, weight, 0); }

// b0.5.49: AddGlyphSetToFont's fifth argument reaches the font's flags (1 italic, 2 underline,
// 4 strikeout as given to CreateFontA).
std::uint32_t hud_font(const char* face, int size, int weight, int flags) {
    if (!valid_font_face(face) || size < 6 || size > 128 || weight < 100 || weight > 900 || (flags & ~7)) return 0;
    for (const auto& f : named_fonts)
        if (f.size == size && f.weight == weight && f.flags == flags && !_stricmp(f.face.c_str(), face)) return f.font;
    if (!current_surface || GetCurrentThreadId() != draw_thread || named_fonts.size() >= max_named_fonts) return 0;
    const std::uint32_t font = make_font(current_surface, face, size, weight, flags);
    named_fonts.push_back({face, size, weight, flags, font}); // a failure is remembered too (0)
    return font;
}

namespace {
// An element's font: its own face if one is set and can be made, else the default (b0.5.49).
std::uint32_t element_font(void* surface, const HudElement& e) {
    if (!e.font_face.empty()) {
        // Underline and strikeout are drawn by the overlay (draw_elements): the surface draws glyphs one
        // by one, so a Windows font's own lines never show (tested b0.5.49).
        const std::uint32_t font = hud_font(e.font_face.c_str(), e.size, e.font_weight, e.font_flags & hud_font_italic);
        if (font) return font;
    }
    return font_for(surface, e.size);
}
}

bool hud_draw_text(std::uint32_t font, std::uint32_t rgba, int x, int y, const wchar_t* text, int length) {
    if (!current_surface || !font || !text || length <= 0 || GetCurrentThreadId() != draw_thread) return false;
    return draw_text_raw(current_surface, font, rgba, x, y, text, length);
}

int hud_font_tall(std::uint32_t font) {
    if (!current_surface || !font || GetCurrentThreadId() != draw_thread) return 0;
    return font_tall_raw(current_surface, font);
}

void hud_resource_counts(std::size_t& texture_count, std::size_t& font_count) {
    texture_count = textures.size() + (white_texture >= 0 ? 1 : 0);
    font_count = named_fonts.size();
    for (const std::uint32_t f : fonts) if (f) ++font_count;
}

void set_hud_surface_for_tests(void* surface, unsigned long thread) {
    current_surface = surface;
    draw_thread = thread;
}
}
