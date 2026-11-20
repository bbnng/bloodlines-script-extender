#ifndef BLSE_HUD_OVERLAY_H
#define BLSE_HUD_OVERLAY_H
// HUD overlay: text, boxes and images that mods place on screen and update, drawn by BLSE every frame after
// the game's own interface. vguimatsurface.dll's CMatSystemSurface::PaintTraverse paints the
// whole panel tree and then calls its drawing cleanup (call sites +0x103ff and, in PaintTraverseEx,
// +0xce79); BLSE redirects those calls, draws its elements with the surface's own functions (fonts, text color, position, print),
// and then runs the cleanup. Only for the analyzed vguimatsurface.dll (identified by SHA-256).
// Boxes use DrawSetColor/DrawFilledRect/DrawOutlinedRect, images a texture bound to a material
// file (CreateNewTextureID, DrawSetTextureFile, DrawSetTexture, DrawTexturedRect). In cursor mode
// (input.h) BLSE draws a mouse pointer when the system one is hidden.
// Shapes (b0.5.49): slot 15 DrawLine (1 pixel) and slot 36 DrawTexturedPolygon(int count,
// Vertex_t* {float x, y, u, v}) (a triangle fan, clipped by the surface); filled shapes use a texture
// bound to the material vgui/white. Lines wider than a pixel, polygons, strips (rings and arcs) and
// boxes or images turned by an angle are drawn as polygons.
#include "message_bus.h"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
namespace blse {
// input: a text entry field (b0.5.25): a box with editable text; focused by a click in cursor mode.
// line, polygon (b0.5.49): a line between two points; a filled convex polygon or a strip of quads.
// scene: a rectangle where game models are drawn with their own camera and lights; the
// scene itself (camera, lights, models) is kept by scene_view.h under the same owner and id.
enum class HudKind { text, box, image, input, line, polygon, scene };
enum class HudAlign { left = 0, center = 1, right = 2 };
enum class HudVAlign { top = 0, middle = 1, bottom = 2 };
struct HudElement {
    Owner owner = 0;
    std::string id;       // 1-63 characters, unique per owner
    HudKind kind = HudKind::text;
    std::wstring text;    // text and input: converted from UTF-8
    std::string material; // image: a material path under materials/, without ".vmt"
    float x = 0, y = 0;   // fractions of the screen (0..1): the top-left corner (text: see align)
    float w = 0, h = 0;   // box, image and input: size as fractions of the screen (0..1)
    std::uint32_t color = 0xFFFFFFFFu;  // 0xRRGGBBAA: text color, box fill, image tint, input background
    std::uint32_t border = 0;           // box and input: 1-pixel outline color (alpha 0 = none)
    std::uint32_t text_color = 0xFFFFFFFFu; // input: its text
    int size = 24;        // text and input: font height in pixels (8..96)
    int max_chars = 0;    // input: longest text in characters (1..255)
    HudAlign align = HudAlign::left; // text: x is the left edge, the center or the right edge
    HudVAlign valign = HudVAlign::top; // text: y is the top, the middle or the bottom (b0.5.26)
    bool clickable = false;          // inputs are always clickable
    bool in_menus = false;           // b0.5.46: also drawn (and clicked) over game screens and without a level
    int text_wide = 0, text_tall = 0;   // text: measured size in pixels at the last draw
    // input (b0.5.26): caret and selection anchor (character indexes; equal = no selection), the
    // first visible character, and a click to place the caret at (x fraction; < 0 = none).
    int caret = 0, anchor = 0, scroll = 0;
    float click_x = -1.0f;
    // b0.5.36: several lines (wrapped at word boundaries and at line breaks; Enter starts a new
    // line, Ctrl+Enter submits); a click's height; a drag or Shift+click moves only the caret
    // (selecting); the first visible line.
    bool multiline = false;
    std::wstring hint;    // shown faintly while the input is empty (b0.5.36)
    float click_y = -1.0f;
    bool click_extend = false;
    int top_line = 0;
    // Filled when drawn: the character widths' running sums for `measured` in `measured_font`, and
    // (multiline) the lines as [start, end) character ranges, for Up/Down.
    std::vector<int> prefix;
    std::wstring measured;
    std::uint32_t measured_font = 0;
    std::vector<std::pair<int, int>> lines;
    // b0.5.49: line and polygon points as x, y pairs (fractions of the screen); a strip draws
    // the points as quads (0 1 3 2, 2 3 5 4, ...); line width in pixels; boxes and images turned by
    // `angle` degrees (clockwise) around their centre.
    std::vector<float> points;
    bool strip = false;
    int thickness = 1;
    float angle = 0;
    // b0.5.49: text and inputs in a chosen font ("" = the default Tahoma bold).
    std::string font_face;
    int font_weight = 700;
    int font_flags = 0;
};
// Geometry for shapes (b0.5.49), in pixels with y down.
// The corners of a w x h rectangle centred on (cx, cy), turned `degrees` clockwise: top-left,
// top-right, bottom-right, bottom-left as x, y pairs.
void rotated_corners(float cx, float cy, float w, float h, float degrees, float out[8]);
// Whether (px, py) lies inside the polygon (even-odd rule; points on an edge may go either way).
bool point_in_polygon(const float* xy, int count, float px, float py);
// The four corners of a line `width` pixels wide from (x0, y0) to (x1, y1); false if it has no length.
bool line_quad(float x0, float y0, float x1, float y1, float width, float out[8]);
// A strip's outline (its even points forward, then its odd points back) as x, y pairs.
void strip_outline(const float* xy, int count, std::vector<float>& out);
// Distance from (px, py) to the segment.
float segment_distance(float x0, float y0, float x1, float y1, float px, float py);
constexpr int max_shape_points = 128; // points of a polygon or strip
constexpr int max_line_width = 32;
// Font option flags (the surface passes them to CreateFontA).
enum HudFontFlag { hud_font_italic = 1, hud_font_underline = 2, hud_font_strikeout = 4 };
// "italic underline strikeout" in any combination and case, separated by spaces or commas ("" none).
bool parse_font_options(const char* text, int& flags);
// Multi-line inputs (b0.5.36): the lines of `text` as [start, end) ranges, given each character's
// running width (`prefix`, n + 1 entries) and the room in pixels. Lines end at a line break (not
// included) or wrap after the last space that fits (else before the character that does not fit,
// at least one per line). Text ending in a line break has an empty last line. Never empty.
std::vector<std::pair<int, int>> wrap_lines(const std::wstring& text, const std::vector<int>& prefix, int room);
// The line holding character index `at` (at a wrap, the next line; at a line break, the line it ends).
int line_of(const std::vector<std::pair<int, int>>& lines, int at);
// The last caret position on a line: before the space a wrapped line ends with (its end is the next
// line's start, where the caret would show), else its end.
int line_end(const std::wstring& text, const std::pair<int, int>& line);
constexpr std::size_t max_hud_elements = 64;
constexpr int max_input_chars = 1023; // b0.5.36 (255 before)
// UTF-16 to UTF-8.
std::string narrow(const std::wstring& text);
// "left", "center", "right" (any case).
bool parse_align(const char* text, HudAlign& align);
// "top", "middle", "bottom" (any case; "center" is accepted for middle).
bool parse_valign(const char* text, HudVAlign& valign);
constexpr std::size_t max_hud_materials = 32; // different images in use at once
enum class HudSet { ok, invalid, full };
// "#RRGGBB" (opaque) or "#RRGGBBAA" -> 0xRRGGBBAA.
bool parse_color(const char* text, std::uint32_t& color);
const char* describe(HudSet result);
// A material path: 1-127 characters from [A-Za-z0-9_/.-], relative (no leading '/', no "..").
bool valid_material(const char* material);

// The element store (main thread). Tests use it directly; the runtime has one instance.
// Elements are drawn in the order they were first created (later ones on top); setting an
// existing id again keeps its place, even when its kind changes.
class HudOverlay {
public:
    HudSet set(Owner owner, const char* id, const char* text_utf8, float x, float y, std::uint32_t color, int size);
    HudSet set_box(Owner owner, const char* id, float x, float y, float w, float h, std::uint32_t color, std::uint32_t border);
    HudSet set_image(Owner owner, const char* id, const char* material, float x, float y, float w, float h, std::uint32_t color);
    // A 3D scene's rectangle (scene_view.h keeps what is drawn in it).
    HudSet set_scene(Owner owner, const char* id, float x, float y, float w, float h);
    // b0.5.49. A line (width 1..32 pixels).
    HudSet set_line(Owner owner, const char* id, float x0, float y0, float x1, float y1, std::uint32_t color, int width);
    // A filled polygon (3..128 points as x, y pairs, convex) or a strip (4..128 points, an even
    // count) with an optional 1-pixel outline (alpha 0 = none).
    HudSet set_polygon(Owner owner, const char* id, const float* xy, int count, std::uint32_t color, std::uint32_t border, bool strip);
    // Turns a box or image around its centre (degrees, clockwise; 0 = upright). False if it does not
    // exist, is another kind or the angle is not finite.
    bool set_rotation(Owner owner, const char* id, float degrees);
    // b0.5.49. The font of a text element or input: a face ("" or null: the default font),
    // weight 100..900 and HudFontFlag bits. False if it does not exist, is another kind or invalid.
    bool set_font(Owner owner, const char* id, const char* face, int weight, int flags);
    // A text entry field. `text` null keeps the current text of an existing field (a new one starts
    // empty); longer text is cut to `max_chars`.
    HudSet set_input(Owner owner, const char* id, float x, float y, float w, float h, const char* text, int size, int max_chars,
                     std::uint32_t background, std::uint32_t border, std::uint32_t text_color);
    // Clicks on a clickable element are reported in cursor mode. False if the element does not exist.
    bool set_clickable(Owner owner, const char* id, bool clickable);
    // b0.5.46: the element is also drawn while game screens are open, the game's menu is up or no
    // level runs (the main menu). False if the element does not exist.
    bool set_in_menus(Owner owner, const char* id, bool in_menus);
    // Set while drawing: the overlay is hidden, so only elements shown in menus are drawn and clicked.
    void set_menus_only(bool on) { menus_only_ = on; }
    bool menus_only() const { return menus_only_; }
    // Alignment of a text element. False if it does not exist or is not text.
    bool set_align(Owner owner, const char* id, HudAlign align);
    bool set_valign(Owner owner, const char* id, HudVAlign valign);
    // The element's top edge as drawn (vertical alignment applied), as a fraction of the screen.
    float top_of(const HudElement& e) const;
    bool remove(Owner owner, const char* id);
    void remove_owner(Owner owner);
    // The topmost clickable element (or input) at (x, y) (fractions of the screen); false (and id
    // empty) if none. Text elements use the size measured when they were last drawn on a screen of
    // the last drawn size.
    bool hit_test(float x, float y, std::string& id, Owner& owner) const;
    // The element's size as fractions of the screen; text as last drawn. False if unknown.
    bool size_of(Owner owner, const char* id, float& w, float& h) const;
    // The element's left edge as drawn (text alignment applied), as a fraction of the screen.
    float left_of(const HudElement& e) const;
    // Text entry focus: at most one input has it. focus() returns false if there is no such input.
    bool focus(Owner owner, const char* id);
    void clear_focus() { focus_owner_ = 0; focus_id_.clear(); }
    HudElement* focused();
    const HudElement* find(Owner owner, const char* id) const;
    // Edits the focused input; true if its text changed. Typing replaces the selection.
    bool type(const std::wstring& characters);
    bool backspace();
    bool delete_forward();
    // Caret movement in the focused input (b0.5.26); `select` extends the selection (Shift).
    // up/down (b0.5.36): to the line above/below in a multi-line input (first/last line: start/end).
    enum class Move { left, right, word_left, word_right, home, end, up, down };
    bool move(Move how, bool select);
    // A multi-line input (b0.5.36); false if there is no such input.
    bool set_multiline(Owner owner, const char* id, bool multiline);
    // A hint shown faintly while the input is empty (b0.5.36; "" none); false if there is no such input.
    bool set_hint(Owner owner, const char* id, const char* text_utf8);
    void select_all();
    // The focused input's selected text ("" if none).
    std::wstring selection() const;
    // Removes the selection; true if there was one.
    bool delete_selection();
    // A click at (x, y) (fractions of the screen) in the focused input: the caret goes to the nearest
    // character when the input is next drawn; with `extend` (a drag, Shift+click) the selection's
    // other end stays where it was.
    void click_at(float x, float y, bool extend = false);
    const std::vector<HudElement>& elements() const { return elements_; }
    std::vector<HudElement>& elements_for_drawing() { return elements_; }
    void set_screen_size(int wide, int tall) { wide_ = wide; tall_ = tall; }
    // The screen size in pixels as last drawn (b0.5.49: round shapes need the aspect); false before
    // the first frame was drawn.
    bool screen_size(int& wide, int& tall) const { wide = wide_; tall = tall_; return wide_ > 0 && tall_ > 0; }
private:
    HudElement* find_or_add(Owner owner, const char* id, HudSet& result);
    std::vector<HudElement> elements_;
    int wide_ = 0, tall_ = 0;
    Owner focus_owner_ = 0;
    std::string focus_id_;
    bool menus_only_ = false;
};
HudOverlay& hud_overlay();

// Redirects the paint calls; call at every engine start (a no-op while the patch is in place).
// Elements are drawn on `main_thread` while a level runs and no game screen other than the console
// is open. False with a reason if vguimatsurface.dll is not the analyzed one.
// `frame_tick` (may be null) runs on every painted frame, before drawing.
bool install_hud_overlay(unsigned long main_thread, const char** reason, void (*log)(const char*), void (*frame_tick)() = nullptr);

// For game panels (b0.5.37), through the game's own drawing surface once the overlay has painted a
// frame (main thread). A font by face ("Tahoma", a game font), size in pixels (6-128) and weight
// (100-900), made once and kept; 0 if it cannot be made (yet).
bool valid_font_face(const char* face);
std::uint32_t hud_font(const char* face, int size, int weight);
// With HudFontFlag bits (b0.5.49); kept apart from the same font without them.
std::uint32_t hud_font(const char* face, int size, int weight, int flags);
// Text at (x, y) of what is being painted (inside a panel's Paint: relative to the panel).
bool hud_draw_text(std::uint32_t font, std::uint32_t rgba, int x, int y, const wchar_t* text, int length);
int hud_font_tall(std::uint32_t font);
void set_hud_surface_for_tests(void* surface, unsigned long thread);
// For blse_debug: textures bound to materials (with vgui/white) and fonts made so far.
// Both are capped: 32 + 1 textures, 89 sized default fonts + 64 named fonts.
void hud_resource_counts(std::size_t& textures, std::size_t& fonts);
}
#endif
