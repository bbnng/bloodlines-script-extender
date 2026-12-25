#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "patch_registry.h"
#include "translations.h"
#include "hud_overlay.h"
#include "screen_capture.h"
#include "build_profile.h"
#include "game_events.h"
#include "input.h"
#include "menus.h"
#include "menu_contents.h"
#include "frame_stats.h"
#include "draw_callbacks.h"
#include "hud_d3d9.h"
#include "barter_hud.h"
#include "scene_view.h"
#include "python_module.h"
#include "split_bridge.h"
#include "split_link.h"
#include <windows.h>
#include <intrin.h>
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
// PaintTraverse is re-entrant: vgui2::ListPanel::Paint calls ISurface::PaintTraverse(cell) once
// per visible cell (about 40 times a frame in the Save/Load list). Its matching
// `mov ecx,esi; call StartDrawing (rva 0xcfc0)` at rva 0x10354 is hooked too, to track nesting depth and run the
// overlay and per-frame tick only when the outermost PaintTraverse finishes.
constexpr std::uint32_t rva_start_drawing_call = 0x10354;
constexpr std::uint32_t rva_start_drawing = 0xcfc0;
constexpr std::uint32_t call_sites[2] = {0x103ff, 0xce79};
constexpr std::uint32_t rva_finish_drawing = 0xd120;
const char* const surface_sha256 = "2ac31c4c6485fa2e11d9f88321ff7d5befaf5988825f5d1751bb31ef6e73ab7c";

typedef void (__fastcall* FinishFn)(void*, void*);
FinishFn start_drawing = nullptr;
FinishFn finish_drawing = nullptr;
int paint_depth = 0;
const void* paint_outermost = nullptr; // the outermost StartDrawing call's place on the stack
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
DWORD reveal_since = 0, reveal_seen = 0; // when this fade was first and last seen; first 0: none
int loading_reveal() {
    if (!loading_panel || !loading_fading()) { reveal_since = 0; return 255; }
    __try {
        const auto* panel = static_cast<const unsigned char*>(*loading_panel);
        if (!panel) { reveal_since = 0; return 255; }
        int alpha = *reinterpret_cast<const volatile int*>(panel + 0x88);
        if (alpha < 0) alpha = 0;
        if (alpha > 255) alpha = 255;
        if (alpha == 0) { reveal_since = 0; return 255; }
        const DWORD now = GetTickCount();
        // Asked for in every frame of a fade: after a gap it is the next level's.
        if (!reveal_since || now - reveal_seen > 500) reveal_since = now ? now : 1;
        reveal_seen = now;
        return reveal_with_patience(255 - alpha, now - reveal_since);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 255;
    }
}
unsigned scaled_alpha(std::uint32_t c) { return ((c & 0xFF) * static_cast<unsigned>(overlay_opacity) + 127) / 255; }
bool covers_hud(const char* screen) {
    if (!std::strcmp(screen, "console")) return false;
    if (!std::strcmp(screen, "loading") && loading_fading()) return false; // fading out: the HUD is back
    if (!std::strcmp(screen, "inventory") && (barter_overlay_active() || barter_suppresses_inventory_cover())) return false; // 0.8: mod replaces Shop/Loot UI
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
    if (native_cursor_showing()) return;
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
    const std::uint32_t border = e.border;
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

// VGUI fallbacks for circle and ring when Direct3D 9 is unavailable.
void draw_circle_vgui(void** vt, void* surface, const HudElement& e, int wide, int tall) {
    const float cx = e.x * wide, cy = e.y * tall, r = e.radius * tall;
    if (!(r > 0.0f)) return;
    constexpr int segs = 48;
    constexpr float two_pi = 6.28318530717958647692f;
    if (e.color & 0xFF) {
        set_color(vt, surface, e.color);
        std::vector<Vertex> v(segs);
        for (int i = 0; i < segs; ++i) {
            const float a = two_pi * i / segs;
            v[static_cast<std::size_t>(i)] = {cx + r * std::cos(a), cy + r * std::sin(a), 0.5f, 0.5f};
        }
        polygon(vt, surface, white_id(vt, surface), v.data(), segs);
    }
    if (e.border & 0xFF) {
        set_color(vt, surface, e.border);
        std::vector<float> p(segs * 2);
        for (int i = 0; i < segs; ++i) {
            const float a = two_pi * i / segs;
            p[static_cast<std::size_t>(2 * i)] = cx + r * std::cos(a);
            p[static_cast<std::size_t>(2 * i + 1)] = cy + r * std::sin(a);
        }
        outline(vt, surface, p.data(), segs);
    }
}

void draw_ring_vgui(void** vt, void* surface, const HudElement& e, int wide, int tall) {
    const float cx = e.x * wide, cy = e.y * tall;
    const float r_out = e.radius * tall, r_in = e.inner_radius * tall;
    const float span = e.end_angle - e.start_angle;
    const float abs_span = std::fabs(span);
    if (!(r_out > r_in) || !(r_in > 0.0f) || abs_span < 1e-4f) return;
    const bool full = abs_span >= 360.0f - 1e-3f;
    const int segs = full ? 48 : (static_cast<int>(std::ceil(48.0f * abs_span / 360.0f)) > 4 ? static_cast<int>(std::ceil(48.0f * abs_span / 360.0f)) : 4);
    constexpr float deg_to_rad = 3.14159265358979323846f / 180.0f;
    std::vector<float> outer_pts, inner_pts;
    outer_pts.reserve(static_cast<std::size_t>(segs + 1) * 2);
    inner_pts.reserve(static_cast<std::size_t>(segs + 1) * 2);
    for (int i = 0; i <= segs; ++i) {
        const float a = (full ? (360.0f * i / segs) : (e.start_angle + span * i / segs)) * deg_to_rad;
        const float sa = std::sin(a), ca = std::cos(a);
        outer_pts.push_back(cx + r_out * sa);
        outer_pts.push_back(cy - r_out * ca);
        inner_pts.push_back(cx + r_in * sa);
        inner_pts.push_back(cy - r_in * ca);
    }
    if (e.color & 0xFF) {
        set_color(vt, surface, e.color);
        for (int i = 0; i < segs; ++i) {
            const float c[8] = {outer_pts[2 * i], outer_pts[2 * i + 1], inner_pts[2 * i], inner_pts[2 * i + 1],
                                inner_pts[2 * (i + 1)], inner_pts[2 * (i + 1) + 1], outer_pts[2 * (i + 1)], outer_pts[2 * (i + 1) + 1]};
            quad(vt, surface, c);
        }
    }
    if (e.border & 0xFF) {
        set_color(vt, surface, e.border);
        if (full) {
            outline(vt, surface, outer_pts.data(), segs);
            outline(vt, surface, inner_pts.data(), segs);
        } else {
            std::vector<float> p;
            p.reserve(static_cast<std::size_t>(segs + 1) * 4);
            for (int i = 0; i <= segs; ++i) { p.push_back(outer_pts[2 * i]); p.push_back(outer_pts[2 * i + 1]); }
            for (int i = segs; i >= 0; --i) { p.push_back(inner_pts[2 * i]); p.push_back(inner_pts[2 * i + 1]); }
            outline(vt, surface, p.data(), static_cast<int>(p.size() / 2));
        }
    }
}

// The element's clip rectangle in pixels: floor of the start, ceiling of the end.
void clip_pixels(const HudElement& e, int wide, int tall, int& x0, int& y0, int& x1, int& y1) {
    x0 = static_cast<int>(std::floor(e.clip_x * wide));
    y0 = static_cast<int>(std::floor(e.clip_y * tall));
    x1 = static_cast<int>(std::ceil((e.clip_x + e.clip_w) * wide));
    y1 = static_cast<int>(std::ceil((e.clip_y + e.clip_h) * tall));
}

// A rounded box through the surface (no Direct3D 9): its outline as one convex polygon, no gradient.
void draw_rounded_vgui(void** vt, void* surface, const HudElement& e, int wide, int tall) {
    const int x0 = static_cast<int>(e.x * wide), y0 = static_cast<int>(e.y * tall);
    const int x1 = static_cast<int>((e.x + e.w) * wide), y1 = static_cast<int>((e.y + e.h) * tall);
    static std::vector<float> outline_points;
    hud_rounded_rect_outline(static_cast<float>(x1 - x0), static_cast<float>(y1 - y0), e.corner_radius * tall, outline_points);
    const int n = static_cast<int>(outline_points.size() / 2);
    if (n < 3) return;
    const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
    for (int i = 0; i < n; ++i) { outline_points[2 * i] += cx; outline_points[2 * i + 1] += cy; }
    if (e.color & 0xFF) {
        set_color(vt, surface, e.color);
        std::vector<Vertex> v(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) v[static_cast<std::size_t>(i)] = {outline_points[2 * i], outline_points[2 * i + 1], 0.5f, 0.5f};
        polygon(vt, surface, white_id(vt, surface), v.data(), n);
    }
    if (e.border & 0xFF) { set_color(vt, surface, e.border); outline(vt, surface, outline_points.data(), n); }
}

// A text's measured size (used by hit tests): a change bumps the layout version so the idle hover
// cache in input.cpp tests again even while the cursor stays still.
void set_measured_size(HudElement& e, int w, int h) {
    if (e.text_wide == w && e.text_tall == h) return;
    e.text_wide = w;
    e.text_tall = h;
    hud_overlay().note_layout_changed();
    hud_bridge_sync_text_size(e.owner, e.id.c_str(), w, h);
}

// Text with line breaks or wrapping through the surface: lines from the surface's own character widths.
void draw_text_lines_vgui(void** vt, void* surface, HudElement& e, std::uint32_t font, int x0, int y0, int wide) {
    const int n = static_cast<int>(e.text.size());
    if (e.measured != e.text || e.measured_font != font || e.prefix.size() != static_cast<std::size_t>(n + 1)) {
        e.prefix.assign(static_cast<std::size_t>(n + 1), 0);
        for (int i = 0; i < n; ++i) {
            const wchar_t c = e.text[static_cast<std::size_t>(i)];
            const wchar_t one[2] = {c, 0};
            int w = 0, h = 0;
            if (c != L'\n') text_size(vt, surface, font, one, w, h);
            e.prefix[static_cast<std::size_t>(i + 1)] = e.prefix[static_cast<std::size_t>(i)] + w;
        }
        e.measured = e.text;
        e.measured_font = font;
    }
    int th = 0;
    { int ignored = 0; text_size(vt, surface, font, L"X", ignored, th); }
    if (th <= 0) th = e.size;
    const int room = e.wrap_width > 0 ? static_cast<int>(e.wrap_width * wide) : (1 << 29);
    const auto lines = wrap_lines(e.text, e.prefix, room);
    const int advance = static_cast<int>(th * (e.line_spacing > 0 ? e.line_spacing : 1.0f) + 0.5f);
    const int count = static_cast<int>(lines.size());
    int widest = 0;
    std::vector<std::pair<int, int>> shown(lines.size()); // without trailing spaces and line breaks
    for (int k = 0; k < count; ++k) {
        int a = lines[static_cast<std::size_t>(k)].first, b = lines[static_cast<std::size_t>(k)].second;
        while (b > a && (e.text[static_cast<std::size_t>(b - 1)] == L' ' || e.text[static_cast<std::size_t>(b - 1)] == L'\n')) --b;
        shown[static_cast<std::size_t>(k)] = {a, b};
        widest = std::max(widest, e.prefix[static_cast<std::size_t>(b)] - e.prefix[static_cast<std::size_t>(a)]);
    }
    const int block_h = count > 0 ? th + (count - 1) * advance : 0;
    set_measured_size(e, widest, block_h);
    const int top = e.valign == HudVAlign::middle ? y0 - block_h / 2 : e.valign == HudVAlign::bottom ? y0 - block_h : y0;
    const int bar = th >= 28 ? th / 14 : 1;
    for (int k = 0; k < count; ++k) {
        const auto& l = shown[static_cast<std::size_t>(k)];
        if (l.second <= l.first) continue;
        const int lw = e.prefix[static_cast<std::size_t>(l.second)] - e.prefix[static_cast<std::size_t>(l.first)];
        const int left = e.align == HudAlign::center ? x0 - lw / 2 : e.align == HudAlign::right ? x0 - lw : x0;
        const int ly = top + k * advance;
        print(vt, surface, font, e.color, left, ly, e.text.c_str() + l.first, l.second - l.first);
        if (e.font_flags & (hud_font_underline | hud_font_strikeout)) {
            set_color(vt, surface, e.color);
            if (e.font_flags & hud_font_underline)
                rect(vt, surface, slot_filled_rect, left, ly + th * 17 / 20, left + lw, ly + th * 17 / 20 + bar);
            if (e.font_flags & hud_font_strikeout)
                rect(vt, surface, slot_filled_rect, left, ly + th * 11 / 20, left + lw, ly + th * 11 / 20 + bar);
        }
    }
}

void draw_element_vgui(void** vt, void* surface, HudElement& e, int wide, int tall) {
    if (e.kind == HudKind::text && e.arc_radius > 0) { // the surface cannot turn letters: straight, at its place on the circle
        const float a = (e.arc_angle + e.angle) * 3.14159265358979f / 180.0f, r = e.arc_radius * tall;
        HudElement flat = e;
        flat.arc_radius = 0;
        flat.angle = 0;
        flat.x = e.x + r * std::sin(a) / static_cast<float>(wide);
        flat.y = e.y - r * std::cos(a) / static_cast<float>(tall);
        flat.valign = HudVAlign::middle;
        draw_element_vgui(vt, surface, flat, wide, tall);
        set_measured_size(e, flat.text_wide, flat.text_tall);
        return;
    }
    const int x0 = static_cast<int>(e.x * wide), y0 = static_cast<int>(e.y * tall);
    // The surface cannot clip to a rectangle of its own: elements wholly outside the clip are skipped,
    // upright boxes and images are cut to it, the rest is drawn whole.
    int cx0 = 0, cy0 = 0, cx1 = wide, cy1 = tall;
    if (e.has_clip) {
        clip_pixels(e, wide, tall, cx0, cy0, cx1, cy1);
        float bx0 = e.x * wide, by0 = e.y * tall, bx1 = (e.x + e.w) * wide, by1 = (e.y + e.h) * tall;
        if (e.kind == HudKind::text) {
            bx0 = hud_overlay().left_of(e) * wide; by0 = hud_overlay().top_of(e) * tall;
            bx1 = bx0 + e.text_wide; by1 = by0 + e.text_tall;
        } else if (e.kind == HudKind::circle || e.kind == HudKind::ring) {
            const float r = e.radius * tall;
            bx0 = e.x * wide - r; by0 = e.y * tall - r; bx1 = e.x * wide + r; by1 = e.y * tall + r;
        }
        const bool sized = !(e.kind == HudKind::text && e.text_tall == 0); // a text not measured yet is drawn once
        if (sized && e.angle == 0 && (bx1 <= cx0 || by1 <= cy0 || bx0 >= cx1 || by0 >= cy1)) return;
    }
    if (e.angle != 0 && (e.kind == HudKind::box || e.kind == HudKind::image)) { draw_turned(vt, surface, e, wide, tall); return; }
    if (e.kind == HudKind::box) {
        if (e.corner_radius > 0) { draw_rounded_vgui(vt, surface, e, wide, tall); return; }
        int x1 = static_cast<int>((e.x + e.w) * wide), y1 = static_cast<int>((e.y + e.h) * tall);
        int bx0 = x0, by0 = y0;
        const bool cut = e.has_clip && (bx0 < cx0 || by0 < cy0 || x1 > cx1 || y1 > cy1);
        if (cut) { bx0 = std::max(bx0, cx0); by0 = std::max(by0, cy0); x1 = std::min(x1, cx1); y1 = std::min(y1, cy1); }
        if (x1 <= bx0 || y1 <= by0) return;
        if (e.color & 0xFF) { set_color(vt, surface, e.color); rect(vt, surface, slot_filled_rect, bx0, by0, x1, y1); }
        if ((e.border & 0xFF) && !cut) { set_color(vt, surface, e.border); rect(vt, surface, slot_outlined_rect, bx0, by0, x1, y1); }
        return;
    }
    if (e.kind == HudKind::image) {
        const int id = texture_for(vt, surface, e.material);
        if (id < 0) return;
        const int x1 = static_cast<int>((e.x + e.w) * wide), y1 = static_cast<int>((e.y + e.h) * tall);
        if (e.has_clip && (x0 < cx0 || y0 < cy0 || x1 > cx1 || y1 > cy1)) {
            // The visible part with matching texture coordinates, as a textured polygon.
            const int ax0 = std::max(x0, cx0), ay0 = std::max(y0, cy0), ax1 = std::min(x1, cx1), ay1 = std::min(y1, cy1);
            if (ax1 <= ax0 || ay1 <= ay0 || x1 <= x0 || y1 <= y0) return;
            const float u0 = static_cast<float>(ax0 - x0) / (x1 - x0), u1 = static_cast<float>(ax1 - x0) / (x1 - x0);
            const float v0 = static_cast<float>(ay0 - y0) / (y1 - y0), v1 = static_cast<float>(ay1 - y0) / (y1 - y0);
            set_color(vt, surface, e.color);
            Vertex v[4] = {{static_cast<float>(ax0), static_cast<float>(ay0), u0, v0}, {static_cast<float>(ax1), static_cast<float>(ay0), u1, v0},
                           {static_cast<float>(ax1), static_cast<float>(ay1), u1, v1}, {static_cast<float>(ax0), static_cast<float>(ay1), u0, v1}};
            polygon(vt, surface, id, v, 4);
            return;
        }
        reinterpret_cast<SetIntFn>(vt[slot_set_texture])(surface, nullptr, static_cast<std::uint32_t>(id));
        set_color(vt, surface, e.color);
        rect(vt, surface, slot_textured_rect, x0, y0, x1, y1);
        return;
    }
    if (e.kind == HudKind::sprite) return; // image files need Direct3D 9
    if (e.kind == HudKind::input) {
        draw_input(vt, surface, e, x0, y0, static_cast<int>((e.x + e.w) * wide), static_cast<int>((e.y + e.h) * tall));
        return;
    }
    if (e.kind == HudKind::line || e.kind == HudKind::polygon) { draw_shape(vt, surface, e, wide, tall); return; }
    if (e.kind == HudKind::circle) { draw_circle_vgui(vt, surface, e, wide, tall); return; }
    if (e.kind == HudKind::ring) { draw_ring_vgui(vt, surface, e, wide, tall); return; }
    if (e.kind == HudKind::scene) { // models with their own camera; guarded by scene_view itself
        draw_scene(surface, e.owner, e.id.c_str(), x0, y0, static_cast<int>((e.x + e.w) * wide), static_cast<int>((e.y + e.h) * tall), wide, tall);
        return;
    }
    if (e.text.empty()) { set_measured_size(e, 0, 0); return; }
    const std::uint32_t font = element_font(surface, e);
    if (!font) return;
    if (e.wrap_width > 0 || e.text.find(L'\n') != std::wstring::npos) { draw_text_lines_vgui(vt, surface, e, font, x0, y0, wide); return; }
    int tw = 0, th = 0;
    text_size(vt, surface, font, e.text.c_str(), tw, th); // for alignment, clicks and hud_size
    set_measured_size(e, tw, th);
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

bool d3d9_eligible(HudKind kind) {
    return kind != HudKind::image && kind != HudKind::scene;
}
// Elements only the Direct3D 9 renderer can draw (no surface fallback).
bool d3d9_only(HudKind kind) { return kind == HudKind::sprite; }

HudD3D9Pass* active_d3d9_pass = nullptr;
bool cursor_drawn_this_frame = false;
void end_active_d3d9_pass() {
    if (active_d3d9_pass && active_d3d9_pass->active) hud_d3d9_end(*active_d3d9_pass);
    active_d3d9_pass = nullptr;
}

bool want_blse_cursor_now(float& fx, float& fy) {
    if (!cursor_mode() || !cursor_pointer_shown()) return false;
    if (native_cursor_showing()) return false;
    return cursor_position(fx, fy);
}

// 0.8: the screens that show the game's own mouse pointer. A conversation ("dialog") and an
// in-game computer terminal ("terminal", 0.8) are listed as screens for menu events, but have no
// pointer: cursor mode's pointer is drawn over them.
bool shows_own_pointer(const char* screen) {
    return std::strcmp(screen, "dialog") != 0 && std::strcmp(screen, "terminal") != 0 && covers_hud(screen);
}
bool game_pointer_up() {
    return !level_running() || screen_open(shows_own_pointer) || (game_ui_active() && !screen_open(is_console_screen));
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
    if (elements.empty() && !cursor && !hud_overlay().menus_only()) return;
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
    if (elements.empty() && !cursor) return;
    int hud_opacity = 255;
    if (hidden) {
        if (!hud_overlay().has_in_menus()) return;
        hud_opacity = 0;
    } else {
        // Only while the loading screen is still up (fading): otherwise its stored opacity is stale.
        // Elements marked in_menus (front-end overlays and screen transitions) stay fully opaque (255).
        hud_opacity = screen_open(is_loading_screen) ? loading_reveal() : 255;
        if (hud_opacity <= 0 && !hud_overlay().has_in_menus()) return;
    }
    overlay_opacity = hud_opacity > 0 ? hud_opacity : 255;
    void** vt = vtable_of(surface);
    int wide = 0, tall = 0;
    reinterpret_cast<void (__fastcall*)(void*, void*, int&, int&)>(vt[slot_screen_size])(surface, nullptr, wide, tall);
    if (wide <= 0 || tall <= 0) return;
    hud_overlay().set_screen_size(wide, tall);
    hud_bridge_sync_screen_size(wide, tall);
    const bool any_visible = (hidden || hud_opacity <= 0) ? hud_overlay().has_in_menus() : !elements.empty();
    // When no BLSE_DRAW_AFTER_OVERLAY callbacks exist, coalesce the cursor into the same D3D9 pass
    // (one CreateStateBlock instead of two per frame).
    float cfx = 0, cfy = 0;
    const bool coalesce_cursor = !hidden && hud_opacity > 0 && !draw_callbacks_active_phase(draw_after_overlay) && want_blse_cursor_now(cfx, cfy);
    if (!any_visible && !coalesce_cursor) return;
    // Use Direct3D 9 for anti-aliased shapes and 2x supersampled text when available; VGUI images
    // and 3D scenes close the D3D9 pass so exact back-to-front element order is preserved.
    void* d3d = d3d9_device();
    static HudD3D9Pass pass;
    active_d3d9_pass = &pass;
    // By layer (z), then creation order.
    const std::vector<std::size_t>& order = hud_overlay().draw_order();
    for (const std::size_t index : order) {
        if (index >= elements.size()) continue;
        HudElement& e = elements[index];
        if ((hidden || hud_opacity <= 0) && !e.in_menus) continue;
        const int elem_opacity = e.in_menus ? 255 : hud_opacity;
        overlay_opacity = elem_opacity;
        if (d3d && d3d9_eligible(e.kind)) {
            if (!pass.active && !hud_d3d9_begin(d3d, wide, tall, pass)) d3d = nullptr;
            if (pass.active) {
                int cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
                if (e.has_clip) clip_pixels(e, wide, tall, cx0, cy0, cx1, cy1);
                hud_d3d9_set_clip(pass, e.has_clip, cx0, cy0, cx1, cy1);
                if (hud_d3d9_draw_element(pass, e, elem_opacity)) continue;
                hud_d3d9_end(pass);
            }
        } else if (pass.active) {
            hud_d3d9_end(pass);
        }
        if (d3d9_only(e.kind)) continue;
        draw_element_vgui(vt, surface, e, wide, tall);
    }
    overlay_opacity = hud_opacity;
    if (coalesce_cursor) {
        if (d3d) {
            if (!pass.active && !hud_d3d9_begin(d3d, wide, tall, pass)) d3d = nullptr;
            if (pass.active && hud_d3d9_draw_cursor_in_pass(pass, cfx * wide, cfy * tall, overlay_opacity))
                cursor_drawn_this_frame = true;
        }
        if (!cursor_drawn_this_frame) {
            if (pass.active) hud_d3d9_end(pass);
            draw_cursor(vt, surface, wide, tall);
            cursor_drawn_this_frame = true;
        }
    }
    end_active_d3d9_pass();
}

// Known from the first painted frame on, also while no mod shows anything: mods ask for the screen size and
// measure texts before they make their first element.
void note_screen_size(void* surface) {
    __try {
        int wide = 0, tall = 0;
        reinterpret_cast<void (__fastcall*)(void*, void*, int&, int&)>(vtable_of(surface)[slot_screen_size])(surface, nullptr, wide, tall);
        if (wide <= 0 || tall <= 0) return;
        hud_overlay().set_screen_size(wide, tall);
        hud_bridge_sync_screen_size(wide, tall);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool draw_guarded(void* surface) {
    if (GetCurrentThreadId() != draw_thread) return true;
    note_screen_size(surface);
    auto& elements = hud_overlay().elements_for_drawing();
    const bool cursor = cursor_mode();
    if (elements.empty() && !cursor) {
        if (hud_overlay().menus_only()) hud_overlay().set_menus_only(hidden_reason() != nullptr);
        return true;
    }
    if (const char* hidden = hidden_reason()) {
        if (!hud_overlay().has_in_menus()) {
            if (hidden != last_hidden_reason) {
                if (log_fn && visibility_logs < 40) {
                    ++visibility_logs;
                    char line[120];
                    sprintf_s(line, "HUD overlay: hidden: %s", hidden);
                    log_fn(line);
                }
                last_hidden_reason = hidden;
            }
            hud_overlay().set_menus_only(true);
            return true;
        }
    }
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
            end_active_d3d9_pass();
            if (root) reinterpret_cast<void (__fastcall*)(void*, void*, std::uint32_t)>(vt[slot_pop_current])(surface, nullptr, root);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Top-layer cursor pointer drawn after BLSE_DRAW_AFTER_OVERLAY so it always sits above both BLSE
// HUD elements and plugins' D3D9 panels (unless hidden with hud_cursor_pointer).
void draw_top_cursor(void* surface) {
    if (cursor_drawn_this_frame || GetCurrentThreadId() != draw_thread) return;
    float fx = 0, fy = 0;
    if (!want_blse_cursor_now(fx, fy)) return;
    if (hidden_reason() && game_pointer_up()) return; // game screens and the Esc menu show their own pointer
    const int opacity = screen_open(is_loading_screen) ? loading_reveal() : 255;
    if (opacity <= 0) return;
    void** vt = vtable_of(surface);
    int wide = 0, tall = 0;
    reinterpret_cast<void (__fastcall*)(void*, void*, int&, int&)>(vt[slot_screen_size])(surface, nullptr, wide, tall);
    if (wide <= 0 || tall <= 0) return;
    hud_overlay().set_screen_size(wide, tall);
    hud_bridge_sync_screen_size(wide, tall);
    if (void* d3d = d3d9_device()) {
        if (hud_d3d9_draw_cursor(d3d, wide, tall, fx * wide, fy * tall, opacity)) return;
    }
    overlay_opacity = opacity;
    const std::uint32_t root = reinterpret_cast<std::uint32_t (__fastcall*)(void*, void*)>(vt[slot_embedded_panel])(surface, nullptr);
    if (root) reinterpret_cast<void (__fastcall*)(void*, void*, std::uint32_t, bool)>(vt[slot_push_current])(surface, nullptr, root, false);
    __try {
        draw_cursor(vt, surface, wide, tall);
    } __finally {
        if (root) reinterpret_cast<void (__fastcall*)(void*, void*, std::uint32_t)>(vt[slot_pop_current])(surface, nullptr, root);
    }
}

bool draw_top_cursor_guarded(void* surface) {
    if (cursor_drawn_this_frame || GetCurrentThreadId() != draw_thread || !cursor_mode() || !cursor_pointer_shown()) return true;
    __try {
        draw_top_cursor(surface);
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
void __fastcall hook_start_drawing(void* surface, void* edx) {
    if (GetCurrentThreadId() == draw_thread) {
        // Nested calls are deeper on the stack (lower addresses). A call that is not means an exception
        // left the outer PaintTraverse without its FinishDrawing: this one is the outermost again, else
        // the overlay and the per-frame work would never run any more.
        const void* here = _AddressOfReturnAddress();
        if (paint_depth > 0 && here >= paint_outermost) paint_depth = 0;
        if (paint_depth++ == 0) paint_outermost = here;
    }
    start_drawing(surface, edx);
}

void run_finish_drawing_overlay(void* surface, void* edx) {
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
    cursor_drawn_this_frame = false;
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
    if (!disabled) {
        try {
            if (!draw_top_cursor_guarded(surface)) {
                disabled = true;
                if (log_fn) log_fn("HUD overlay: a fault while drawing the cursor; the overlay is disabled until the game restarts");
            }
        } catch (...) {
            disabled = true;
            if (log_fn) log_fn("HUD overlay: a C++ exception while drawing the cursor; the overlay is disabled until the game restarts");
        }
    }
    finish_drawing(surface, edx);
    if (GetCurrentThreadId() == draw_thread) { try { screen_capture_frame_end(); } catch (...) {} } // blse_screenshot
}

void __fastcall hook_finish_drawing_traverse(void* surface, void* edx) {
    if (GetCurrentThreadId() == draw_thread) {
        if (paint_depth > 0) --paint_depth;
        if (paint_depth > 0) {
            finish_drawing(surface, edx);
            return;
        }
    }
    run_finish_drawing_overlay(surface, edx);
}

void __fastcall hook_finish_drawing_ex(void* surface, void* edx) {
    if (GetCurrentThreadId() == draw_thread && paint_depth > 0) {
        finish_drawing(surface, edx);
        return;
    }
    run_finish_drawing_overlay(surface, edx);
}

bool valid_id(const char* id) {
    if (!id || !*id) return false;
    std::size_t n = 0;
    for (; id[n]; ++n) if (n >= 63 || static_cast<unsigned char>(id[n]) < 32) return false;
    return true;
}

void widen_into(const char* utf8, std::wstring& out) {
    if (!utf8 || !*utf8) { out.clear(); return; }
    // Fast ASCII path: zero Win32 calls and reuses `out`'s existing buffer.
    std::size_t len = 0;
    bool ascii = true;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(utf8); *p; ++p, ++len) {
        if (*p >= 0x80u) { ascii = false; break; }
    }
    if (ascii) {
        out.resize(len);
        for (std::size_t i = 0; i < len; ++i) out[i] = static_cast<wchar_t>(static_cast<unsigned char>(utf8[i]));
        return;
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (n <= 1) { out.clear(); return; }
    out.resize(static_cast<std::size_t>(n));
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &out[0], n);
    out.resize(static_cast<std::size_t>(n - 1));
}

std::wstring widen(const char* utf8) {
    std::wstring w;
    widen_into(utf8, w);
    return w;
}

bool ascii_equals_wide(const std::wstring& cur, const char* utf8) {
    const std::size_t n = cur.size();
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        if (!c || c >= 0x80u || static_cast<wchar_t>(c) != cur[i]) return false;
    }
    return utf8[n] == '\0';
}

// 32-bit FNV-1a (BLSE is an x86 DLL: size_t is 32 bits, so 64-bit FNV constants would be truncated).
std::size_t hash_owner_id(Owner owner, const char* id) {
    std::uint32_t h = 2166136261u;
    const std::uint32_t o = static_cast<std::uint32_t>(owner);
    for (int k = 0; k < 4; ++k) {
        h ^= (o >> (8 * k)) & 0xFFu;
        h *= 16777619u;
    }
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(id); *p; ++p) {
        h ^= *p;
        h *= 16777619u;
    }
    h ^= h >> 15; // the index uses the low 11 bits: fold the better-mixed high bits in
    return static_cast<std::size_t>(h);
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
    case HudSet::invalid: return "invalid element (id 1-63 characters, text up to 4095 bytes, x, y, width and height 0..1, size 8..96, material 1-127 characters from A-Z a-z 0-9 _ / . -)";
    case HudSet::full: return "too many HUD elements (1024)";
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

HudOverlay::HudOverlay() {
    std::memset(index_slots_, -1, sizeof(index_slots_));
}

std::size_t HudOverlay::find_index(Owner owner, const char* id) const {
    if (!id || elements_.empty()) return npos_index;
    const std::size_t mask = index_buckets - 1;
    std::size_t slot = hash_owner_id(owner, id) & mask;
    for (std::size_t probe = 0; probe < index_buckets; ++probe) {
        const std::int16_t idx = index_slots_[slot];
        if (idx < 0) return npos_index;
        const HudElement& e = elements_[static_cast<std::size_t>(idx)];
        if (e.owner == owner && e.id == id) return static_cast<std::size_t>(idx);
        slot = (slot + 1) & mask;
    }
    return npos_index;
}

void HudOverlay::index_insert(std::size_t idx) {
    const HudElement& e = elements_[idx];
    const std::size_t mask = index_buckets - 1;
    std::size_t slot = hash_owner_id(e.owner, e.id.c_str()) & mask;
    while (index_slots_[slot] >= 0) slot = (slot + 1) & mask;
    index_slots_[slot] = static_cast<std::int16_t>(idx);
}

void HudOverlay::rebuild_index() {
    std::memset(index_slots_, -1, sizeof(index_slots_));
    nonzero_z_count_ = 0;
    in_menus_count_ = 0;
    for (std::size_t i = 0; i < elements_.size(); ++i) {
        index_insert(i);
        if (elements_[i].z != 0) ++nonzero_z_count_;
        if (elements_[i].in_menus) ++in_menus_count_;
    }
}

HudElement* HudOverlay::find_or_add(Owner owner, const char* id, HudSet& result) {
    const std::size_t existing = find_index(owner, id);
    if (existing != npos_index) { result = HudSet::ok; return &elements_[existing]; }
    if (elements_.size() >= max_hud_elements) { result = HudSet::full; return nullptr; }
    if (elements_.capacity() < 64) elements_.reserve(64);
    HudElement e;
    e.owner = owner;
    e.id = id;
    elements_.push_back(std::move(e));
    index_insert(elements_.size() - 1);
    order_dirty_ = true;
    clickable_dirty_ = true;
    ++layout_version_;
    result = HudSet::ok;
    return &elements_.back();
}

HudElement* HudOverlay::find_mutable(Owner owner, const char* id) {
    const std::size_t idx = find_index(owner, id);
    return idx != npos_index ? &elements_[idx] : nullptr;
}

const std::vector<std::size_t>& HudOverlay::draw_order() const {
    if (order_dirty_ || order_.size() != elements_.size()) {
        order_.resize(elements_.size());
        for (std::size_t i = 0; i < order_.size(); ++i) order_[i] = i;
        // Skip stable_sort (and its heap temp buffer) completely when all elements are on layer 0.
        if (nonzero_z_count_ > 0) {
            std::stable_sort(order_.begin(), order_.end(), [this](std::size_t a, std::size_t b) { return elements_[a].z < elements_[b].z; });
        }
        order_dirty_ = false;
        clickable_dirty_ = true;
    }
    return order_;
}

void HudOverlay::ensure_clickable_order() const {
    const std::vector<std::size_t>& order = draw_order();
    if (!clickable_dirty_) return;
    clickable_order_.clear();
    for (const std::size_t idx : order) {
        const HudElement& e = elements_[idx];
        if (e.clickable || e.kind == HudKind::input) clickable_order_.push_back(idx);
    }
    clickable_dirty_ = false;
}

bool HudOverlay::inside_clip(const HudElement& e, float x, float y) {
    return !e.has_clip || (x >= e.clip_x && x < e.clip_x + e.clip_w && y >= e.clip_y && y < e.clip_y + e.clip_h);
}

bool HudOverlay::set_z(Owner owner, const char* id, int z) {
    if (z < min_hud_z || z > max_hud_z) return false;
    HudElement* e = find_mutable(owner, id);
    if (!e) return false;
    if (e->z != z) {
        if (e->z == 0 && z != 0) ++nonzero_z_count_;
        else if (e->z != 0 && z == 0 && nonzero_z_count_ > 0) --nonzero_z_count_;
        e->z = z;
        order_dirty_ = true;
        clickable_dirty_ = true;
        ++layout_version_;
    }
    return true;
}

bool HudOverlay::set_clip(Owner owner, const char* id, float x, float y, float w, float h) {
    if (!(x >= -1.0f && x <= 2.0f) || !(y >= -1.0f && y <= 2.0f) || !(w > 0.0f && w <= 3.0f) || !(h > 0.0f && h <= 3.0f)) return false;
    HudElement* e = find_mutable(owner, id);
    if (!e) return false;
    if (!e->has_clip || e->clip_x != x || e->clip_y != y || e->clip_w != w || e->clip_h != h) ++layout_version_;
    e->has_clip = true;
    e->clip_x = x; e->clip_y = y; e->clip_w = w; e->clip_h = h;
    return true;
}

bool HudOverlay::clear_clip(Owner owner, const char* id) {
    HudElement* e = find_mutable(owner, id);
    if (!e) return false;
    if (e->has_clip) ++layout_version_;
    e->has_clip = false;
    e->clip_x = e->clip_y = e->clip_w = e->clip_h = 0;
    return true;
}

bool HudOverlay::set_corner_radius(Owner owner, const char* id, float radius) {
    if (!(radius >= 0.0f && radius <= 0.5f)) return false;
    HudElement* e = find_mutable(owner, id);
    if (!e || (e->kind != HudKind::box && e->kind != HudKind::input)) return false;
    if (e->corner_radius != radius) ++layout_version_;
    e->corner_radius = radius;
    return true;
}

bool HudOverlay::set_gradient(Owner owner, const char* id, HudGradient gradient, std::uint32_t color2) {
    if (gradient != HudGradient::none && gradient != HudGradient::horizontal && gradient != HudGradient::vertical) return false;
    HudElement* e = find_mutable(owner, id);
    if (!e || e->kind != HudKind::box) return false;
    e->gradient = gradient;
    e->color2 = gradient == HudGradient::none ? 0 : color2;
    return true;
}

bool HudOverlay::set_wrap(Owner owner, const char* id, float max_width, float line_spacing) {
    if (!(max_width >= 0.0f && max_width <= 1.0f) || !(line_spacing >= 0.5f && line_spacing <= 4.0f)) return false;
    HudElement* e = find_mutable(owner, id);
    if (!e || e->kind != HudKind::text) return false;
    if (e->wrap_width != max_width || e->line_spacing != line_spacing) {
        e->text_wide = e->text_tall = 0; // measured again when drawn
        e->layout_font = 0;
        ++layout_version_;
    }
    e->wrap_width = max_width;
    e->line_spacing = line_spacing;
    return true;
}

HudSet HudOverlay::set_sprite(Owner owner, const char* id, const char* path, float x, float y, float w, float h, std::uint32_t color) {
    if (!valid_id(id) || !valid_sprite_path(path) || !fraction(x) || !fraction(y) || !extent(w) || !extent(h)) return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    const bool kind_changed = e->kind != HudKind::sprite;
    if (kind_changed && e->kind == HudKind::input) clickable_dirty_ = true;
    if (kind_changed || e->path != path) {
        e->u0 = e->v0 = 0; e->u1 = e->v1 = 1; // a new image: all of it
        e->path = path;
        e->cached_sprite_gen = 0;
    }
    if (kind_changed) { e->text.clear(); e->material.clear(); e->points.clear(); e->layout_font = 0; }
    if (kind_changed || e->x != x || e->y != y || e->w != w || e->h != h) ++layout_version_;
    e->kind = HudKind::sprite;
    e->x = x; e->y = y; e->w = w; e->h = h; e->color = color; e->border = 0;
    return HudSet::ok;
}

bool HudOverlay::set_sprite_uv(Owner owner, const char* id, float u0, float v0, float u1, float v1) {
    for (const float v : {u0, v0, u1, v1}) if (!(v >= -4.0f && v <= 4.0f)) return false;
    HudElement* e = find_mutable(owner, id);
    if (!e || e->kind != HudKind::sprite) return false;
    e->u0 = u0; e->v0 = v0; e->u1 = u1; e->v1 = v1;
    return true;
}

HudSet HudOverlay::set(Owner owner, const char* id, const char* text_utf8, float x, float y, std::uint32_t color, int size) {
    std::string shown; // "$KEY" translated (b0.5.43); null stays invalid
    if (text_utf8 && text_utf8[0] == '$') { shown = ui_text(text_utf8); text_utf8 = shown.c_str(); }
    if (!valid_id(id) || !text_utf8 || std::strlen(text_utf8) > max_hud_text_bytes || !fraction(x) || !fraction(y) || size < 8 || size > 96)
        return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    const bool kind_changed = e->kind != HudKind::text;
    if (kind_changed && e->kind == HudKind::input) clickable_dirty_ = true;
    bool text_changed = true;
    if (!kind_changed && ascii_equals_wide(e->text, text_utf8)) {
        text_changed = false;
    } else {
        std::wstring next;
        if (!kind_changed && !e->text.empty()) {
            // Widen into a temporary only when non-ASCII or checking equality; for pure ASCII widen directly if changed.
            widen_into(text_utf8, next);
            text_changed = (next != e->text);
            if (text_changed) e->text = std::move(next);
        } else {
            widen_into(text_utf8, e->text);
        }
    }
    const bool size_changed = e->size != size;
    if (kind_changed || text_changed || size_changed) {
        e->text_wide = e->text_tall = 0; // measured again when drawn
        e->layout_font = 0;
        if (size_changed) e->cached_font_id = 0;
        ++layout_version_;
    } else if (e->x != x || e->y != y) {
        ++layout_version_;
    }
    if (kind_changed) { e->material.clear(); e->points.clear(); e->angle = 0; e->arc_radius = 0; }
    e->kind = HudKind::text;
    e->x = x; e->y = y; e->w = e->h = 0; e->color = color; e->border = 0; e->size = size;
    return HudSet::ok;
}

HudSet HudOverlay::set_box(Owner owner, const char* id, float x, float y, float w, float h, std::uint32_t color, std::uint32_t border) {
    if (!valid_id(id) || !fraction(x) || !fraction(y) || !extent(w) || !extent(h)) return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    const bool kind_changed = e->kind != HudKind::box;
    if (kind_changed && e->kind == HudKind::input) clickable_dirty_ = true;
    if (kind_changed) { e->text.clear(); e->material.clear(); e->points.clear(); e->layout_font = 0; }
    if (kind_changed || e->x != x || e->y != y || e->w != w || e->h != h) ++layout_version_;
    e->kind = HudKind::box;
    e->x = x; e->y = y; e->w = w; e->h = h; e->color = color; e->border = border;
    return HudSet::ok;
}

HudSet HudOverlay::set_image(Owner owner, const char* id, const char* material, float x, float y, float w, float h, std::uint32_t color) {
    if (!valid_id(id) || !valid_material(material) || !fraction(x) || !fraction(y) || !extent(w) || !extent(h)) return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    const bool kind_changed = e->kind != HudKind::image;
    if (kind_changed && e->kind == HudKind::input) clickable_dirty_ = true;
    if (kind_changed) { e->text.clear(); e->points.clear(); e->layout_font = 0; }
    if (kind_changed || e->x != x || e->y != y || e->w != w || e->h != h) ++layout_version_;
    e->kind = HudKind::image; e->material = material;
    e->x = x; e->y = y; e->w = w; e->h = h; e->color = color; e->border = 0;
    return HudSet::ok;
}

HudSet HudOverlay::set_scene(Owner owner, const char* id, float x, float y, float w, float h) {
    if (!valid_id(id) || !fraction(x) || !fraction(y) || !extent(w) || !extent(h)) return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    const bool kind_changed = e->kind != HudKind::scene;
    if (kind_changed && e->kind == HudKind::input) clickable_dirty_ = true;
    if (kind_changed) { e->text.clear(); e->material.clear(); e->points.clear(); e->layout_font = 0; }
    if (kind_changed || e->x != x || e->y != y || e->w != w || e->h != h) ++layout_version_;
    e->kind = HudKind::scene; e->angle = 0;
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
    e.layout_font = 0;
}
}

HudSet HudOverlay::set_line(Owner owner, const char* id, float x0, float y0, float x1, float y1, std::uint32_t color, int width) {
    if (!valid_id(id) || !coordinate(x0) || !coordinate(y0) || !coordinate(x1) || !coordinate(y1) || width < 1 || width > max_line_width)
        return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    if (e->kind == HudKind::input) clickable_dirty_ = true;
    make_shape(*e, HudKind::line);
    e->points.assign({x0, y0, x1, y1});
    e->strip = false; e->color = color; e->border = 0; e->thickness = width;
    bound(*e);
    ++layout_version_;
    return HudSet::ok;
}

HudSet HudOverlay::set_polygon(Owner owner, const char* id, const float* xy, int count, std::uint32_t color, std::uint32_t border, bool strip) {
    if (!valid_id(id) || !xy || count < (strip ? 4 : 3) || count > max_shape_points || (strip && count % 2)) return HudSet::invalid;
    for (int i = 0; i < 2 * count; ++i) if (!coordinate(xy[i])) return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    if (e->kind == HudKind::input) clickable_dirty_ = true;
    make_shape(*e, HudKind::polygon);
    e->points.assign(xy, xy + 2 * count);
    e->strip = strip; e->color = color; e->border = border; e->thickness = 1;
    bound(*e);
    ++layout_version_;
    return HudSet::ok;
}

HudSet HudOverlay::set_circle(Owner owner, const char* id, float cx, float cy, float radius, std::uint32_t color, std::uint32_t border) {
    if (!valid_id(id) || !coordinate(cx) || !coordinate(cy) || !(radius > 0.0f && radius <= 2.0f)) return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    if (e->kind == HudKind::input) clickable_dirty_ = true;
    make_shape(*e, HudKind::circle);
    e->points.clear();
    e->x = cx; e->y = cy; e->w = 2.0f * radius; e->h = 2.0f * radius;
    e->radius = radius; e->inner_radius = 0.0f; e->start_angle = 0.0f; e->end_angle = 360.0f;
    e->strip = false; e->color = color; e->border = border; e->thickness = 1;
    ++layout_version_;
    return HudSet::ok;
}

HudSet HudOverlay::set_ring(Owner owner, const char* id, float cx, float cy, float radius, float inner_radius, std::uint32_t color,
                            std::uint32_t border, float start_angle, float end_angle) {
    if (!valid_id(id) || !coordinate(cx) || !coordinate(cy) || !(inner_radius > 0.0f && radius > inner_radius && radius <= 2.0f) ||
        !(start_angle > -1e6f && start_angle < 1e6f) || !(end_angle > -1e6f && end_angle < 1e6f))
        return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    if (e->kind == HudKind::input) clickable_dirty_ = true;
    make_shape(*e, HudKind::ring);
    e->points.clear();
    e->x = cx; e->y = cy; e->w = 2.0f * radius; e->h = 2.0f * radius;
    e->radius = radius; e->inner_radius = inner_radius; e->start_angle = start_angle; e->end_angle = end_angle;
    e->strip = false; e->color = color; e->border = border; e->thickness = 1;
    ++layout_version_;
    return HudSet::ok;
}

bool HudOverlay::set_rotation(Owner owner, const char* id, float degrees) {
    if (!(degrees > -1e6f && degrees < 1e6f)) return false; // also NaN
    HudElement* e = find_mutable(owner, id);
    if (!e || (e->kind != HudKind::box && e->kind != HudKind::image && e->kind != HudKind::sprite && e->kind != HudKind::text)) return false;
    const float a = std::fmod(degrees, 360.0f);
    if (e->angle != a) { e->angle = a; ++layout_version_; }
    return true;
}

bool HudOverlay::set_text_arc(Owner owner, const char* id, float radius, float angle, float spacing, bool inside) {
    if (!(radius >= 0.0f && radius <= 2.0f) || !(angle > -1e6f && angle < 1e6f) || !(spacing >= -0.5f && spacing <= 4.0f)) return false; // also NaN
    HudElement* e = find_mutable(owner, id);
    if (!e || e->kind != HudKind::text) return false;
    const float a = std::fmod(angle, 360.0f);
    if (e->arc_radius == radius && e->arc_angle == a && e->arc_spacing == spacing && e->arc_inside == inside) return true;
    e->arc_radius = radius;
    e->arc_angle = a;
    e->arc_spacing = spacing;
    e->arc_inside = inside;
    e->text_wide = e->text_tall = 0; // measured again when drawn
    e->layout_font = 0;
    ++layout_version_;
    return true;
}

bool HudOverlay::set_font(Owner owner, const char* id, const char* face, int weight, int flags) {
    const bool reset = !face || !*face;
    if ((!reset && !valid_font_face(face)) || weight < 100 || weight > 900 || (flags & ~7)) return false;
    HudElement* e = find_mutable(owner, id);
    if (!e || (e->kind != HudKind::text && e->kind != HudKind::input)) return false;
    const int new_w = reset ? 700 : weight;
    const int new_f = reset ? 0 : flags;
    const bool same = (reset ? e->font_face.empty() : e->font_face == face) && e->font_weight == new_w && e->font_flags == new_f;
    if (!same) {
        e->font_face = reset ? std::string() : std::string(face);
        e->font_weight = new_w;
        e->font_flags = new_f;
        e->text_wide = e->text_tall = 0; // measured again when drawn
        e->cached_font_id = 0;
        e->layout_font = 0;
        ++layout_version_;
    }
    return true;
}

void hud_arc_span(const HudElement& e, float width, float radius, float& from, float& span) {
    span = radius > 0.0f ? std::min(360.0f, width / radius * 180.0f / 3.14159265358979f) : 0.0f;
    const float at = e.arc_angle + e.angle;
    if (e.align == HudAlign::center) from = at - span / 2;
    else from = (e.align == HudAlign::left) != e.arc_inside ? at : at - span; // read clockwise, inside: the other way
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

bool valid_sprite_path(const char* p) {
    if (!p || !*p || p[0] == '/' || p[0] == '\\' || std::strstr(p, "..") || std::strchr(p, ':')) return false;
    std::size_t n = 0;
    for (; p[n]; ++n) {
        const char c = p[n];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '/' || c == '\\' ||
                        c == '.' || c == '-' || c == ' ';
        if (!ok || n >= 259) return false;
    }
    const char* dot = std::strrchr(p, '.');
    if (!dot) return false;
    for (const char* ext : {".png", ".bmp", ".jpg", ".jpeg", ".gif", ".tif", ".tiff", ".tga"})
        if (!_stricmp(dot, ext)) return true;
    return false;
}

bool point_in_rounded_rect(float cx, float cy, float w, float h, float r, float degrees, float px, float py) {
    if (!(w > 0) || !(h > 0)) return false;
    const float dx = px - cx, dy = py - cy;
    float lx, ly;
    if (degrees == 0.0f) {
        lx = std::fabs(dx);
        ly = std::fabs(dy);
    } else {
        // Into the box's own frame (turned back).
        const float a = -degrees * 3.14159265358979f / 180.0f, c = std::cos(a), s = std::sin(a);
        lx = std::fabs(dx * c - dy * s);
        ly = std::fabs(dx * s + dy * c);
    }
    const float hw = w / 2, hh = h / 2;
    if (lx > hw || ly > hh) return false;
    if (r > hw) r = hw;
    if (r > hh) r = hh;
    if (!(r > 0) || lx <= hw - r || ly <= hh - r) return true;
    const float ex = lx - (hw - r), ey = ly - (hh - r);
    return ex * ex + ey * ey <= r * r;
}

bool parse_gradient(const char* text, HudGradient& gradient) {
    if (!text) return false;
    if (!_stricmp(text, "horizontal")) gradient = HudGradient::horizontal;
    else if (!_stricmp(text, "vertical")) gradient = HudGradient::vertical;
    else if (!_stricmp(text, "none") || !*text) gradient = HudGradient::none;
    else return false;
    return true;
}

bool hud_measure_text(const char* text_utf8, int size, const char* face, int weight, int flags, int max_width_px, float line_spacing,
                      int& w, int& h, int* lines) {
    w = h = 0;
    if (lines) *lines = 0;
    const bool named = face && *face;
    if (!text_utf8 || std::strlen(text_utf8) > max_hud_text_bytes || size < 8 || size > 96 || (named && !valid_font_face(face)) ||
        weight < 0 || weight > 900 || (weight > 0 && weight < 100) || (flags & ~7) || max_width_px < 0 ||
        !(line_spacing >= 0.5f && line_spacing <= 4.0f))
        return false;
    std::string shown;
    if (text_utf8[0] == '$') { shown = ui_text(text_utf8); text_utf8 = shown.c_str(); } // "$KEY" translated, as hud_set does
    static std::wstring scratch_text;
    widen_into(text_utf8, scratch_text);
    const int w8 = weight > 0 ? weight : named ? 400 : 700;
    // As drawn: the default font is Tahoma bold whatever the weight asked (hud_font gives it back).
    return hud_measure_text_px(scratch_text, named ? std::string(face) : std::string(), size, named ? w8 : 700, (flags & hud_font_italic) != 0,
                               max_width_px, line_spacing, w, h, lines);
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
        if (x < e.x || x > e.x + e.w || y < e.y || y > e.y + e.h) return false; // fast AABB rejection
        const int n = static_cast<int>(e.points.size() / 2);
        if (n > max_shape_points) return false;
        float p[2 * max_shape_points]; // hit-tested every frame for hover: no allocation
        for (int i = 0; i < n; ++i) { p[2 * i] = e.points[2 * i] * wide; p[2 * i + 1] = e.points[2 * i + 1] * tall; }
        if (!e.strip) return point_in_polygon(p, n, px, py);
        for (int i = 0; i + 3 < n; i += 2) {
            const float c[8] = {p[2 * i], p[2 * i + 1], p[2 * i + 2], p[2 * i + 3], p[2 * i + 6], p[2 * i + 7], p[2 * i + 4], p[2 * i + 5]};
            if (point_in_polygon(c, 4, px, py)) return true;
        }
        return false;
    }
    if (e.kind == HudKind::text) {
        const float w = static_cast<float>(e.text_wide), h = static_cast<float>(e.text_tall);
        if (e.arc_radius > 0) { // the piece of the ring it covers
            const float r = e.arc_radius * tall, dx = px - e.x * wide, dy = py - e.y * tall;
            if (!(r > 0.0f) || std::fabs(std::sqrt(dx * dx + dy * dy) - r) > h / 2) return false;
            float from = 0, span = 0;
            hud_arc_span(e, w, r, from, span);
            const float at = std::fmod(std::atan2(dx, -dy) * 180.0f / 3.14159265358979f - from + 1080.0f, 360.0f);
            return at <= span;
        }
        float t[8];
        rotated_corners(hud_overlay().left_of(e) * wide + w / 2, hud_overlay().top_of(e) * tall + h / 2, w, h, e.angle, t);
        return point_in_polygon(t, 4, px, py);
    }
    if (e.kind == HudKind::circle) {
        const float dx = px - e.x * wide, dy = py - e.y * tall, r = e.radius * tall;
        return dx * dx + dy * dy <= r * r;
    }
    if (e.kind == HudKind::ring) {
        const float dx = px - e.x * wide, dy = py - e.y * tall;
        const float r_out = e.radius * tall, r_in = e.inner_radius * tall;
        const float d2 = dx * dx + dy * dy;
        if (d2 < r_in * r_in || d2 > r_out * r_out) return false;
        const float span = e.end_angle - e.start_angle;
        const float abs_span = std::fabs(span);
        if (abs_span < 1e-4f) return false;
        if (abs_span >= 360.0f - 1e-3f) return true;
        constexpr float rad_to_deg = 180.0f / 3.14159265358979323846f;
        float ang = std::atan2(dx, -dy) * rad_to_deg; // 0 = up, clockwise
        if (ang < 0.0f) ang += 360.0f;
        float delta = std::fmod(span > 0.0f ? (ang - e.start_angle) : (e.start_angle - ang), 360.0f);
        if (delta < 0.0f) delta += 360.0f;
        return delta <= abs_span;
    }
    if ((e.kind == HudKind::box || e.kind == HudKind::input) && e.corner_radius > 0) // rounded corners
        return point_in_rounded_rect((e.x + e.w / 2) * wide, (e.y + e.h / 2) * tall, e.w * wide, e.h * tall, e.corner_radius * tall,
                                     e.kind == HudKind::box ? e.angle : 0.0f, px, py);
    float c[8]; // a turned box, image or sprite
    rotated_corners((e.x + e.w / 2) * wide, (e.y + e.h / 2) * tall, e.w * wide, e.h * tall, e.angle, c);
    return point_in_polygon(c, 4, px, py);
}
}

bool HudOverlay::set_in_menus(Owner owner, const char* id, bool in_menus) {
    HudElement* e = find_mutable(owner, id);
    if (!e) return false;
    if (e->in_menus != in_menus) {
        if (in_menus) ++in_menus_count_;
        else if (in_menus_count_ > 0) --in_menus_count_;
        e->in_menus = in_menus;
        ++layout_version_;
    }
    return true;
}

bool HudOverlay::set_clickable(Owner owner, const char* id, bool clickable) {
    HudElement* e = find_mutable(owner, id);
    if (!e) return false;
    if (e->clickable != clickable) {
        e->clickable = clickable;
        clickable_dirty_ = true;
        ++layout_version_;
    }
    return true;
}

HudSet HudOverlay::set_input(Owner owner, const char* id, float x, float y, float w, float h, const char* text, int size, int max_chars,
                             std::uint32_t background, std::uint32_t border, std::uint32_t text_color) {
    if (!valid_id(id) || !fraction(x) || !fraction(y) || !extent(w) || !extent(h) || size < 8 || size > 96 || max_chars < 1 ||
        max_chars > max_input_chars || (text && std::strlen(text) > 4 * static_cast<std::size_t>(max_input_chars)))
        return HudSet::invalid;
    HudSet r;
    HudElement* e = find_or_add(owner, id, r);
    if (!e) return r;
    const bool kind_changed = e->kind != HudKind::input;
    const bool fresh = text || kind_changed;
    if (fresh) widen_into(text, e->text);
    if (e->text.size() > static_cast<std::size_t>(max_chars)) {
        e->text.resize(static_cast<std::size_t>(max_chars));
        if (!e->text.empty() && e->text.back() >= 0xD800 && e->text.back() <= 0xDBFF) e->text.pop_back(); // never half a pair
    }
    if (fresh) { e->caret = e->anchor = static_cast<int>(e->text.size()); e->scroll = 0; } // caret at the end of new text
    clamp_caret(*e);
    if (kind_changed) { clickable_dirty_ = true; e->material.clear(); e->points.clear(); e->layout_font = 0; }
    if (e->size != size) e->cached_font_id = 0;
    if (kind_changed || e->x != x || e->y != y || e->w != w || e->h != h) ++layout_version_;
    e->kind = HudKind::input;
    e->x = x; e->y = y; e->w = w; e->h = h; e->size = size; e->max_chars = max_chars;
    e->color = background; e->border = border; e->text_color = text_color; e->align = HudAlign::left;
    return HudSet::ok;
}

bool HudOverlay::set_align(Owner owner, const char* id, HudAlign align) {
    HudElement* e = find_mutable(owner, id);
    if (!e || (e->kind != HudKind::text && e->kind != HudKind::input)) return false;
    if (e->align != align) { e->align = align; ++layout_version_; }
    return true;
}

float HudOverlay::left_of(const HudElement& e) const {
    if (e.kind != HudKind::text || e.align == HudAlign::left || wide_ <= 0) return e.x;
    const float w = static_cast<float>(e.text_wide) / static_cast<float>(wide_);
    return e.align == HudAlign::center ? e.x - w / 2 : e.x - w;
}

bool HudOverlay::size_of(Owner owner, const char* id, float& w, float& h) const {
    const HudElement* e = find(owner, id);
    if (!e) return false;
    if (e->kind == HudKind::circle || e->kind == HudKind::ring) {
        h = 2.0f * e->radius;
        w = (wide_ > 0 && tall_ > 0) ? h * static_cast<float>(tall_) / static_cast<float>(wide_) : h;
        return true;
    }
    if (e->kind != HudKind::text) { w = e->w; h = e->h; return true; } // boxes, images, sprites, inputs, scenes, shapes
    if (wide_ <= 0 || tall_ <= 0 || (!e->text_tall && !e->text.empty())) return false; // not drawn yet
    w = static_cast<float>(e->text_wide) / static_cast<float>(wide_);
    h = static_cast<float>(e->text_tall) / static_cast<float>(tall_);
    return true;
}

bool HudOverlay::hit_test(float x, float y, std::string& id, Owner& owner) const {
    id.clear();
    owner = 0;
    ensure_clickable_order();
    if (clickable_order_.empty()) return false;
    // Topmost first: only clickable elements and inputs, in reverse drawing order.
    for (auto index = clickable_order_.rbegin(); index != clickable_order_.rend(); ++index) {
        const HudElement* it = &elements_[*index];
        if (menus_only_ && !it->in_menus) continue; // hidden now
        if (!inside_clip(*it, x, y)) continue;      // clipped away: the click goes to what is below
        // b0.5.49: shapes and turned boxes/images by their outline (needs the drawn screen size).
        const bool shaped = it->kind == HudKind::line || it->kind == HudKind::polygon ||
                            it->kind == HudKind::circle || it->kind == HudKind::ring ||
                            (it->kind == HudKind::text && it->text_tall > 0 && (it->arc_radius > 0 || it->angle != 0)) ||
                            (it->angle != 0 && (it->kind == HudKind::box || it->kind == HudKind::image || it->kind == HudKind::sprite)) ||
                            ((it->kind == HudKind::box || it->kind == HudKind::input) && it->corner_radius > 0);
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
    const std::size_t idx = find_index(owner, id);
    return idx != npos_index ? &elements_[idx] : nullptr;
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
    HudElement* e = find_mutable(focus_owner_, focus_id_.c_str());
    return e && e->kind == HudKind::input ? e : nullptr;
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
    if (text && text[0] == '$') { shown = ui_text(text); text = shown.c_str(); }
    if (text && std::strlen(text) > 1020) return false;
    HudElement* e = find_mutable(owner, id);
    if (!e || e->kind != HudKind::input) return false;
    widen_into(text, e->hint);
    return true;
}

bool HudOverlay::set_multiline(Owner owner, const char* id, bool multiline) {
    HudElement* e = find_mutable(owner, id);
    if (!e || e->kind != HudKind::input) return false;
    e->multiline = multiline;
    e->top_line = 0;
    if (!multiline) { // one line again: line breaks become spaces
        for (auto& c : e->text) if (c == L'\n') c = L' ';
        e->lines.clear();
    }
    return true;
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
    HudElement* e = find_mutable(owner, id);
    if (!e || e->kind != HudKind::text) return false;
    if (e->valign != valign) { e->valign = valign; ++layout_version_; }
    return true;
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
    const std::size_t idx = find_index(owner, id);
    if (idx == npos_index) return false;
    if (focus_owner_ == owner && focus_id_ == id) clear_focus();
    elements_.erase(elements_.begin() + static_cast<std::ptrdiff_t>(idx));
    rebuild_index();
    order_dirty_ = true;
    clickable_dirty_ = true;
    ++layout_version_;
    return true;
}

void HudOverlay::remove_owner(Owner owner) {
    if (focus_owner_ == owner) clear_focus();
    const std::size_t before = elements_.size();
    elements_.erase(std::remove_if(elements_.begin(), elements_.end(), [owner](const HudElement& e) { return e.owner == owner; }), elements_.end());
    if (elements_.size() != before) {
        rebuild_index();
        order_dirty_ = true;
        clickable_dirty_ = true;
        ++layout_version_;
    }
}

bool install_hud_overlay(unsigned long main_thread, const char** reason, void (*log)(const char*), void (*frame_tick)()) {
    if (reason) *reason = "";
    log_fn = log;
    tick_fn = frame_tick;
    loading_checked = false; // client.dll may have been loaded again
    loading_shown = nullptr;
    loading_panel = nullptr;
    reveal_since = 0;
    HMODULE surface = GetModuleHandleW(L"vguimatsurface.dll");
    if (!surface) { if (reason) *reason = "vguimatsurface.dll is not loaded"; return false; }
    auto* base = reinterpret_cast<unsigned char*>(surface);
    auto points_to = [&](std::uint32_t rva, void* target) {
        std::int32_t rel = 0;
        std::memcpy(&rel, base + rva + 1, 4);
        return base[rva] == 0xE8 && base + rva + 5 + rel == reinterpret_cast<unsigned char*>(target);
    };
    // Called at every engine start: nothing to do while the patch is in place.
    static unsigned char* patched_base = nullptr;
    if (patched_base == base && points_to(rva_start_drawing_call, reinterpret_cast<void*>(&hook_start_drawing)) &&
        points_to(call_sites[0], reinterpret_cast<void*>(&hook_finish_drawing_traverse)) &&
        points_to(call_sites[1], reinterpret_cast<void*>(&hook_finish_drawing_ex)))
        return true;
    wchar_t path[MAX_PATH] = {};
    Sha256 hash = {};
    if (!GetModuleFileNameW(surface, path, MAX_PATH) || !sha256_file(path, hash) || to_hex(hash) != surface_sha256) {
        if (reason) *reason = "vguimatsurface.dll is not the analyzed version";
        return false;
    }
    // Check StartDrawing and both FinishDrawing call sites before changing any of them.
    {
        const unsigned char* site = base + rva_start_drawing_call;
        const std::int32_t expected_rel = static_cast<std::int32_t>(rva_start_drawing - (rva_start_drawing_call + 5));
        std::int32_t rel = 0;
        std::memcpy(&rel, site + 1, 4);
        if (site[0] != 0xE8 || rel != expected_rel || site[-2] != 0x8B || site[-1] != 0xCE) {
            if (reason) *reason = "the StartDrawing paint call site differs (another mod may have patched it)";
            return false;
        }
    }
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
    hud_d3d9_release_resources();
    current_surface = nullptr;
    disabled = false;
    paint_depth = 0;
    start_drawing = reinterpret_cast<FinishFn>(base + rva_start_drawing);
    finish_drawing = reinterpret_cast<FinishFn>(base + rva_finish_drawing);
    draw_thread = main_thread;
    auto patch_call = [&](std::uint32_t rva, void* target) {
        unsigned char* site = base + rva;
        DWORD old = 0;
        if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return false;
        const std::int32_t to_hook = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(target) - reinterpret_cast<std::intptr_t>(site + 5));
        std::memcpy(site + 1, &to_hook, 4); // painting runs on this (the main) thread, not concurrently
        DWORD ignored = 0;
        VirtualProtect(site, 5, old, &ignored);
        FlushInstructionCache(GetCurrentProcess(), site, 5);
        claim_internal_patch(site, 5, PatchKind::call, "HUD overlay");
        return true;
    };
    if (!patch_call(rva_start_drawing_call, reinterpret_cast<void*>(&hook_start_drawing)) ||
        !patch_call(call_sites[0], reinterpret_cast<void*>(&hook_finish_drawing_traverse)) ||
        !patch_call(call_sites[1], reinterpret_cast<void*>(&hook_finish_drawing_ex))) {
        if (reason) *reason = "could not make a call site writable";
        return false;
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
    std::size_t d3d_tex = 0, d3d_fonts = 0;
    hud_d3d9_resource_counts(d3d_tex, d3d_fonts);
    texture_count += d3d_tex;
    font_count += d3d_fonts;
}

void set_hud_surface_for_tests(void* surface, unsigned long thread) {
    current_surface = surface;
    draw_thread = thread;
}

bool is_loading_fading() { return loading_fading(); }

// ================================================================ 0.8: split-link HUD overlay bridge
bool HudOverlay::apply_remote_element(Owner owner, const HudElement& src, bool replace_input_text) {
    if (!valid_id(src.id.c_str())) return false;
    HudSet r = HudSet::ok;
    const bool existed = find_index(owner, src.id.c_str()) != npos_index;
    HudElement* e = find_or_add(owner, src.id.c_str(), r);
    if (!e || r != HudSet::ok) return false;
    const bool same_kind = existed && e->kind == src.kind;
    if (existed) {
        if (e->z != 0 && src.z == 0 && nonzero_z_count_ > 0) --nonzero_z_count_;
        else if (e->z == 0 && src.z != 0) ++nonzero_z_count_;
        if (e->in_menus && !src.in_menus && in_menus_count_ > 0) --in_menus_count_;
        else if (!e->in_menus && src.in_menus) ++in_menus_count_;
    } else {
        if (src.z != 0) ++nonzero_z_count_;
        if (src.in_menus) ++in_menus_count_;
    }
    const bool keep_input_text = same_kind && src.kind == HudKind::input && !replace_input_text;
    const std::wstring saved_text = keep_input_text ? e->text : std::wstring();
    const int saved_caret = e->caret, saved_anchor = e->anchor, saved_scroll = e->scroll, saved_top = e->top_line;
    const int saved_tw = same_kind ? e->text_wide : 0;
    const int saved_th = same_kind ? e->text_tall : 0;
    const bool text_same = same_kind && e->text == src.text && e->size == src.size &&
                           e->font_face == src.font_face && e->font_weight == src.font_weight &&
                           e->font_flags == src.font_flags && e->wrap_width == src.wrap_width &&
                           e->line_spacing == src.line_spacing && e->arc_radius == src.arc_radius && e->arc_spacing == src.arc_spacing;
    const bool sprite_same = same_kind && e->path == src.path;
    e->kind = src.kind;
    if (!keep_input_text) {
        e->text = src.text;
        if (src.kind == HudKind::input) {
            e->caret = e->anchor = static_cast<int>(e->text.size());
            e->scroll = 0;
            e->top_line = 0;
        }
    } else {
        e->text = saved_text;
        e->caret = saved_caret;
        e->anchor = saved_anchor;
        e->scroll = saved_scroll;
        e->top_line = saved_top;
        if (src.max_chars > 0 && e->text.size() > static_cast<std::size_t>(src.max_chars))
            e->text.resize(static_cast<std::size_t>(src.max_chars));
        clamp_caret(*e);
    }
    e->material = src.material;
    e->path = src.path;
    e->x = src.x; e->y = src.y; e->w = src.w; e->h = src.h;
    e->color = src.color; e->border = src.border; e->text_color = src.text_color; e->color2 = src.color2;
    e->size = src.size; e->max_chars = src.max_chars;
    e->align = src.align; e->valign = src.valign;
    e->clickable = src.clickable;
    e->in_menus = src.in_menus;
    e->multiline = src.multiline;
    e->hint = src.hint;
    e->points = src.points;
    e->strip = src.strip;
    e->thickness = src.thickness;
    e->angle = src.angle;
    e->font_face = src.font_face;
    e->font_weight = src.font_weight;
    e->font_flags = src.font_flags;
    e->radius = src.radius;
    e->inner_radius = src.inner_radius;
    e->start_angle = src.start_angle;
    e->end_angle = src.end_angle;
    e->z = src.z;
    e->has_clip = src.has_clip;
    e->clip_x = src.clip_x; e->clip_y = src.clip_y; e->clip_w = src.clip_w; e->clip_h = src.clip_h;
    e->corner_radius = src.corner_radius;
    e->gradient = src.gradient;
    e->wrap_width = src.wrap_width;
    e->line_spacing = src.line_spacing;
    e->arc_radius = src.arc_radius; e->arc_angle = src.arc_angle; e->arc_spacing = src.arc_spacing; e->arc_inside = src.arc_inside;
    e->u0 = src.u0; e->v0 = src.v0; e->u1 = src.u1; e->v1 = src.v1;
    if (text_same) {
        e->text_wide = saved_tw;
        e->text_tall = saved_th;
    } else {
        e->text_wide = e->text_tall = 0;
        e->cached_font_id = 0;
        e->layout_font = 0;
        e->measured.clear();
        e->measured_font = 0;
    }
    if (!sprite_same) e->cached_sprite_idx = static_cast<std::size_t>(-1);
    order_dirty_ = true;
    clickable_dirty_ = true;
    ++layout_version_;
    return true;
}

bool HudOverlay::set_remote_text_size(Owner owner, const char* id, int wide, int tall) {
    HudElement* e = find_mutable(owner, id);
    if (!e || e->kind != HudKind::text) return false;
    e->text_wide = wide;
    e->text_tall = tall;
    return true;
}

bool HudOverlay::set_remote_input_text(Owner owner, const char* id, const char* utf8) {
    HudElement* e = find_mutable(owner, id);
    if (!e || e->kind != HudKind::input) return false;
    widen_into(utf8 ? utf8 : "", e->text);
    if (e->max_chars > 0 && e->text.size() > static_cast<std::size_t>(e->max_chars))
        e->text.resize(static_cast<std::size_t>(e->max_chars));
    e->caret = e->anchor = static_cast<int>(e->text.size());
    e->scroll = 0;
    return true;
}

namespace {
enum : std::uint8_t {
    hud_op_upsert = 1,
    hud_op_remove = 2,
    hud_op_clear = 3,
    hud_op_focus = 4,
    hud_op_input_text = 5,
    hud_op_screen_size = 6,
    hud_op_text_size = 7,
};
bool hud_split_wired = false;
int last_sent_sw = 0, last_sent_sh = 0;

void write_hud_upsert(LinkWriter& w, const HudElement& e, bool replace_input_text) {
    w.u8(hud_op_upsert);
    w.str(e.id);
    w.u8(static_cast<std::uint8_t>(e.kind));
    w.u8(replace_input_text ? 1u : 0u);
    w.str(narrow(e.text));
    w.str(e.material);
    w.str(e.path);
    w.f32(e.x); w.f32(e.y); w.f32(e.w); w.f32(e.h);
    w.u32(e.color); w.u32(e.border); w.u32(e.text_color); w.u32(e.color2);
    w.i32(e.size); w.i32(e.max_chars); w.i32(e.thickness); w.i32(e.font_weight); w.i32(e.font_flags); w.i32(e.z);
    const std::uint8_t flags = (e.clickable ? 1u : 0u) | (e.in_menus ? 2u : 0u) | (e.multiline ? 4u : 0u) |
                               (e.strip ? 8u : 0u) | (e.has_clip ? 16u : 0u) | (e.arc_inside ? 32u : 0u);
    w.u8(flags);
    w.u8(static_cast<std::uint8_t>(e.align));
    w.u8(static_cast<std::uint8_t>(e.valign));
    w.u8(static_cast<std::uint8_t>(e.gradient));
    w.str(narrow(e.hint));
    w.str(e.font_face);
    w.f32(e.angle); w.f32(e.radius); w.f32(e.inner_radius); w.f32(e.start_angle); w.f32(e.end_angle);
    w.f32(e.clip_x); w.f32(e.clip_y); w.f32(e.clip_w); w.f32(e.clip_h);
    w.f32(e.corner_radius); w.f32(e.wrap_width); w.f32(e.line_spacing);
    w.f32(e.arc_radius); w.f32(e.arc_angle); w.f32(e.arc_spacing);
    w.f32(e.u0); w.f32(e.v0); w.f32(e.u1); w.f32(e.v1);
    const std::size_t n = e.points.size() <= static_cast<std::size_t>(max_shape_points * 2) ? e.points.size() : static_cast<std::size_t>(max_shape_points * 2);
    w.u16(static_cast<std::uint16_t>(n));
    for (std::size_t i = 0; i < n; ++i) w.f32(e.points[i]);
}

bool read_hud_upsert(LinkReader& r, HudElement& e, bool& replace_input_text) {
    e = HudElement();
    e.id = r.str();
    const std::uint8_t kind = r.u8();
    if (kind > static_cast<std::uint8_t>(HudKind::sprite)) return false;
    e.kind = static_cast<HudKind>(kind);
    replace_input_text = r.u8() != 0;
    const std::string text_u8 = r.str();
    widen_into(text_u8.c_str(), e.text);
    e.material = r.str();
    e.path = r.str();
    e.x = r.f32(); e.y = r.f32(); e.w = r.f32(); e.h = r.f32();
    e.color = r.u32(); e.border = r.u32(); e.text_color = r.u32(); e.color2 = r.u32();
    e.size = r.i32(); e.max_chars = r.i32(); e.thickness = r.i32(); e.font_weight = r.i32(); e.font_flags = r.i32(); e.z = r.i32();
    const std::uint8_t flags = r.u8();
    e.clickable = (flags & 1u) != 0;
    e.in_menus = (flags & 2u) != 0;
    e.multiline = (flags & 4u) != 0;
    e.strip = (flags & 8u) != 0;
    e.has_clip = (flags & 16u) != 0;
    e.arc_inside = (flags & 32u) != 0;
    const std::uint8_t align = r.u8();
    const std::uint8_t valign = r.u8();
    const std::uint8_t grad = r.u8();
    if (align > 2 || valign > 2 || grad > 2) return false;
    e.align = static_cast<HudAlign>(align);
    e.valign = static_cast<HudVAlign>(valign);
    e.gradient = static_cast<HudGradient>(grad);
    const std::string hint_u8 = r.str();
    widen_into(hint_u8.c_str(), e.hint);
    e.font_face = r.str();
    e.angle = r.f32(); e.radius = r.f32(); e.inner_radius = r.f32(); e.start_angle = r.f32(); e.end_angle = r.f32();
    e.clip_x = r.f32(); e.clip_y = r.f32(); e.clip_w = r.f32(); e.clip_h = r.f32();
    e.corner_radius = r.f32(); e.wrap_width = r.f32(); e.line_spacing = r.f32();
    e.arc_radius = r.f32(); e.arc_angle = r.f32(); e.arc_spacing = r.f32();
    e.u0 = r.f32(); e.v0 = r.f32(); e.u1 = r.f32(); e.v1 = r.f32();
    const std::uint16_t n = r.u16();
    if (n > static_cast<std::uint16_t>(max_shape_points * 2)) return false;
    e.points.resize(n);
    for (std::uint16_t i = 0; i < n && r.ok(); ++i) e.points[i] = r.f32();
    return r.at_end();
}

void send_hud_snapshot_impl(bool send_clear_first) {
    if (split_role() != split_world || !split_linked()) return;
    if (send_clear_first) {
        LinkWriter wc;
        wc.u8(hud_op_clear);
        split_bridge_send("hud", wc);
    }
    HudOverlay& hud = hud_overlay();
    for (const auto& e : hud.elements()) {
        if (e.owner != python_owner) continue;
        LinkWriter w;
        write_hud_upsert(w, e, true);
        split_bridge_send("hud", w);
    }
    if (const HudElement* f = hud.focused(); f && f->owner == python_owner) {
        LinkWriter wf;
        wf.u8(hud_op_focus);
        wf.str(f->id);
        split_bridge_send("hud", wf);
    }
}

void on_hud_link_msg(LinkReader& r) {
    const std::uint8_t op = r.u8();
    if (!r.ok()) return;
    if (split_role() == split_screen) {
        HudOverlay& hud = hud_overlay();
        switch (op) {
        case hud_op_upsert: {
            HudElement e;
            bool replace_text = true;
            if (!read_hud_upsert(r, e, replace_text)) return;
            if (hud.apply_remote_element(remote_python_owner, e, replace_text) && e.kind == HudKind::scene)
                scene_store().add(remote_python_owner, e.id.c_str());
            break;
        }
        case hud_op_remove: {
            const std::string id = r.str();
            if (!r.at_end() || id.empty()) return;
            hud.remove(remote_python_owner, id.c_str());
            break;
        }
        case hud_op_clear:
            if (!r.at_end()) return;
            hud.remove_owner(remote_python_owner);
            break;
        case hud_op_focus: {
            const std::string id = r.str();
            if (!r.at_end()) return;
            if (id.empty()) {
                const HudElement* f = hud.focused();
                if (f && f->owner == remote_python_owner) hud.clear_focus();
            } else {
                hud.focus(remote_python_owner, id.c_str());
            }
            break;
        }
        default: break;
        }
    } else if (split_role() == split_world) {
        HudOverlay& hud = hud_overlay();
        switch (op) {
        case hud_op_input_text: {
            const std::string id = r.str();
            const std::string text = r.str();
            if (!r.at_end() || id.empty()) return;
            hud.set_remote_input_text(python_owner, id.c_str(), text.c_str());
            break;
        }
        case hud_op_screen_size: {
            const int sw = r.i32();
            const int sh = r.i32();
            if (!r.at_end() || sw <= 0 || sh <= 0) return;
            hud.set_screen_size(sw, sh);
            break;
        }
        case hud_op_text_size: {
            const std::string id = r.str();
            const int tw = r.i32();
            const int th = r.i32();
            if (!r.at_end() || id.empty() || tw < 0 || th < 0) return;
            hud.set_remote_text_size(python_owner, id.c_str(), tw, th);
            break;
        }
        default: break;
        }
    }
}

void on_hud_link_up() {
    if (split_role() == split_world) {
        send_hud_snapshot_impl(true);
    } else if (split_role() == split_screen) {
        last_sent_sw = last_sent_sh = 0;
        int w = 0, h = 0;
        if (hud_overlay().screen_size(w, h)) hud_bridge_sync_screen_size(w, h);
    }
}

void on_hud_link_down() {
    if (split_role() == split_screen) last_sent_sw = last_sent_sh = 0;
}

void on_hud_snapshot() { send_hud_snapshot_impl(false); }

void on_hud_drop() {
    if (split_role() == split_screen) hud_overlay().remove_owner(remote_python_owner);
}
}

void init_hud_overlay_split() {
    if (hud_split_wired) return;
    hud_split_wired = true;
    split_bridge_on("hud", on_hud_link_msg);
    split_bridge_on_link(on_hud_link_up, on_hud_link_down);
    split_bridge_snapshot(on_hud_snapshot);
    split_bridge_on_drop(on_hud_drop);
}

void hud_bridge_sync_element(const HudOverlay& hud, Owner owner, const char* id, bool replace_input_text) {
    if (split_role() != split_world || owner != python_owner || !split_linked() || !id) return;
    const HudElement* e = hud.find(owner, id);
    if (!e) return;
    LinkWriter w;
    write_hud_upsert(w, *e, replace_input_text);
    split_bridge_send("hud", w);
}

void hud_bridge_remove(Owner owner, const char* id) {
    if (split_role() != split_world || owner != python_owner || !split_linked() || !id) return;
    LinkWriter w;
    w.u8(hud_op_remove);
    w.str(id);
    split_bridge_send("hud", w);
}

void hud_bridge_clear(Owner owner) {
    if (split_role() != split_world || owner != python_owner || !split_linked()) return;
    LinkWriter w;
    w.u8(hud_op_clear);
    split_bridge_send("hud", w);
}

void hud_bridge_focus(Owner owner, const char* id) {
    if (split_role() != split_world || owner != python_owner || !split_linked()) return;
    LinkWriter w;
    w.u8(hud_op_focus);
    w.str(id ? id : "");
    split_bridge_send("hud", w);
}

void hud_bridge_sync_input_text(Owner owner, const char* id, const std::wstring& text) {
    if (split_role() != split_screen || owner != remote_python_owner || !split_linked() || !id) return;
    LinkWriter w;
    w.u8(hud_op_input_text);
    w.str(id);
    w.str(narrow(text));
    split_bridge_send("hud", w);
}

void hud_bridge_sync_screen_size(int wide, int tall) {
    if (split_role() != split_screen || !split_linked() || wide <= 0 || tall <= 0) return;
    if (wide == last_sent_sw && tall == last_sent_sh) return;
    LinkWriter w;
    w.u8(hud_op_screen_size);
    w.i32(wide);
    w.i32(tall);
    if (split_bridge_send("hud", w)) {
        last_sent_sw = wide;
        last_sent_sh = tall;
    }
}

void hud_bridge_sync_text_size(Owner owner, const char* id, int wide, int tall) {
    if (split_role() != split_screen || owner != remote_python_owner || !split_linked() || !id) return;
    LinkWriter w;
    w.u8(hud_op_text_size);
    w.str(id);
    w.i32(wide);
    w.i32(tall);
    split_bridge_send("hud", w);
}
}
