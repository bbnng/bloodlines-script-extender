#ifndef BLSE_MENU_CONTENTS_H
#define BLSE_MENU_CONTENTS_H
// Game menus' contents (b0.5.30-b0.5.31). Every open game screen (see
// menus.h) is a tree of VGUI panels. vgui2.dll's VPanel (verified in vgui2.dll, VPanel vtable
// 0x10023c2c): +4 child count, +0xc child array, +0x10 parent, +0x1c the client panel object,
// +0x20/+0x22 position (short), +0x24/+0x26 size (short), +0x42 visible. The client panel is a
// vgui2::Panel (client.dll and GameUI.dll link the same vgui_controls): +4 its VPANEL, +8 its scheme,
// Panel::GetName returns +0x2c, slot 20 is the deleting destructor and slot 78 OnCommand(const char*)
// (Panel's does nothing; screens and frames override it). Label: TextImage at +0x5c (wide text at
// TextImage +0x1c), slot 107 SetText(const wchar_t*). Button (a Label): slot 147 DoClick (as a mouse
// click: fires its command). TextEntry: 8-bit text, length +0x58, buffer +0x60, slot 107
// SetText(const char*). ImagePanel: image +0x58, name from its settings +0x5c, slot 107
// SetImage(IImage*); images come from vgui2.dll's VGUI_Scheme004 slot 4 GetIScheme(scheme) and the
// scheme's slot 1 GetImage(name), as ImagePanel::ApplySettings does. BLSE creates labels with
// client.dll's operator new (0x101ac650) and Label::Label(parent, name, text) (0x101b1fc0, 0xb8
// bytes), as the game's MessageBox does; each panel BLSE creates gets BLSE's copy of its class's
// vtable, so it is told apart from any other object later. Changes go through VGUI_Panel003: slot 2
// SetPos, 4 SetSize, 13 SetVisible. Each function's code is checked before it is called.
//
// A panel is addressed by its path below the screen: names joined with '/', where an unnamed
// child (or any child) can also be named "#<index>" ("" is the screen itself).
#include "message_bus.h"
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
struct MenuPanel {
    std::string path, cls;   // cls: RTTI class name
    std::string kind;        // "label", "button", "text_entry", "image", "panel" (other vgui2 panels) or ""
    std::string text, image; // text of labels, buttons and text fields (UTF-8); an image panel's image
    std::string command;     // the command a button sends (b0.5.32; "" if none)
    bool label = false;      // it has text
    bool visible = false;
    int x = 0, y = 0, w = 0, h = 0;
};
// The panels of an open screen, the screen first (depth-first, up to 512). False if not open.
bool menu_panels(const char* screen, std::vector<MenuPanel>& out);
enum class MenuResult { ok, not_open, not_found, not_label, wrong_kind, failed };
const char* describe(MenuResult r);
// Labels, buttons and text fields.
MenuResult menu_set_text(const char* screen, const char* path, const char* utf8);
MenuResult menu_set_visible(const char* screen, const char* path, bool visible);
// Moves and/or resizes; a negative w or h keeps the size.
MenuResult menu_move(const char* screen, const char* path, int x, int y, int w, int h);
// Image panels: an image by name, as in the game's .res files (below materials/vgui/).
MenuResult menu_set_image(const char* screen, const char* path, const char* image);
// Buttons: as if clicked.
MenuResult menu_press(const char* screen, const char* path);
// Any panel (usually the screen, path ""): runs its OnCommand(command), the way its buttons do.
MenuResult menu_command(const char* screen, const char* path, const char* command);
// Any panel: the mouse came over it (entered) or left it, as the game's mouse handling tells it.
MenuResult menu_hover(const char* screen, const char* path, bool entered);
// Adds a label named `name` below the panel at `parent_path` (or updates the one this mod added
// before). It lives as long as the screen does, or until removed.
MenuResult menu_add_label(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text,
                          int x, int y, int w, int h);
// b0.5.32: a button (clicking it publishes blse.menu_button: screen, path) and an image panel.
MenuResult menu_add_button(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text,
                           int x, int y, int w, int h);
MenuResult menu_add_image(Owner owner, const char* screen, const char* parent_path, const char* name, const char* image,
                          int x, int y, int w, int h);
// Removes a panel the owner added.
MenuResult menu_remove(Owner owner, const char* screen, const char* path);
// b0.5.36: a text field (TextEntry; several lines if `multiline`); its text is read with menu_panels
// and changed with menu_set_text, like the game's.
MenuResult menu_add_text_entry(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text,
                               int x, int y, int w, int h, bool multiline);
// b0.5.36: a mod's own window: a game Frame (title bar, close button, moved and resized by the player),
// a popup that takes the mouse and keyboard while shown. Its name (1-63 of [A-Za-z0-9_-]) then works
// as a screen for every function above ("" its own panel). Created shown; created again with the same
// name, its title, position and size change. Closing it with its button hides it and publishes
// blse.window_closed (the name). It goes with its owner (Python restart, plugin unload).
MenuResult window_create(Owner owner, const char* name, const char* title, int x, int y, int w, int h);
MenuResult window_show(Owner owner, const char* name, bool visible);
MenuResult window_remove(Owner owner, const char* name);
// True while a mod's window is on screen (cursor mode is on meanwhile, see input_tick).
bool mod_window_shown();
// ... and the keyboard is in one of its text fields.
bool mod_window_typing();
// While `wanted` (a mod's window over play): the game's interface treats the pointer as visible, so windows get clicks.
void mod_window_pointer(bool wanted);
std::vector<std::string> window_names();
// b0.5.37: restyling. Colors as 0xRRGGBBAA (null: unchanged) of any game panel or mod's panel: the
// text color (labels, buttons, text fields) and the background (alpha 0: none). Kept while the panel
// exists (set again when the game's scheme changes them); the latest change wins.
MenuResult menu_set_colors(Owner owner, const char* screen, const char* path, const std::uint32_t* fg, const std::uint32_t* bg);
// A font (face, size in pixels 6-128, weight 100-900) for a label, button or text field; needs the
// HUD overlay (fonts are made through the game's surface once it has drawn a frame).
MenuResult menu_set_font(Owner owner, const char* screen, const char* path, const char* face, int size, int weight);
// Whether the panel draws its outline (its border; a window's frame lines), b0.5.37.
MenuResult menu_set_border(Owner owner, const char* screen, const char* path, bool visible);
// Content alignment on a vgui2::Label / Button (0=nw, 1=n, 2=ne, 3=w, 4=center, 5=e, 6=sw, 7=s, 8=se).
MenuResult menu_set_alignment(Owner owner, const char* screen, const char* path, int align);
// CStudiomodelPanel horizontal camera projection center in normalized screen X (0..1).
MenuResult menu_set_model_center_x(Owner owner, const char* screen, const char* path, float center_x_norm);
// The game's own colors, font and outline again (not_found if the panel was not restyled).
MenuResult menu_reset_style(Owner owner, const char* screen, const char* path);
// A hint shown faintly while a text field this owner added is empty ("" none; up to 255 characters).
MenuResult menu_set_hint(Owner owner, const char* screen, const char* path, const char* hint);
std::size_t menu_style_count();
// Menu sounds: class vtable copies made so far (never freed; stale ones after engine restarts
// included), for blse_debug.
std::size_t menu_sound_copy_count();
// Color byte order conversions (exposed for tests): vgui keeps R, G, B, A bytes in memory.
std::uint32_t rgba_to_panel(std::uint32_t rgba);
std::uint32_t panel_to_rgba(std::uint32_t panel);
// Removes every panel the owner added that still exists (Python restart, plugin unload), and gives
// the panels it restyled their own look back.
void remove_menu_labels(Owner owner);
// Clicks on added buttons in screens that keep the mouse to themselves (the Esc menu): the left
// mouse button is checked at every paint.
void menu_tick();
// An engine restart unloads client.dll and vgui2.dll and loads them again: BLSE deletes every
// window and panel mods made while client.dll's code still exists (from CHLClient::Shutdown,
// slot 1 of its vtable), else VGUI's own shutdown called them in the unloaded code.
const char* install_client_shutdown_hook(void* client_dll);

// b0.5.46: more of the game's own controls, added like labels (they live as long as the screen or
// window does). A checkbox (CheckButton), a slider (Slider, whole numbers minimum..maximum), a
// drop-down (ComboBox, choosing from `items`), a progress bar (ProgressBar, 0..1) and a scrolling
// list (PanelListPanel) whose rows are buttons (clicks are blse.menu_button with the path
// "<list>/<row>"). When the player changes a checkbox, slider or drop-down BLSE added,
// blse.menu_changed is published (screen, path, value; checked at every paint).
MenuResult menu_add_checkbox(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text, bool checked,
                             int x, int y, int w, int h);
MenuResult menu_add_slider(Owner owner, const char* screen, const char* parent_path, const char* name, int minimum, int maximum, int value,
                           int x, int y, int w, int h);
MenuResult menu_add_dropdown(Owner owner, const char* screen, const char* parent_path, const char* name, const std::vector<std::string>& items,
                             const char* selected, int x, int y, int w, int h);
MenuResult menu_add_progress(Owner owner, const char* screen, const char* parent_path, const char* name, float value, int x, int y, int w, int h);
MenuResult menu_add_list(Owner owner, const char* screen, const char* parent_path, const char* name, int x, int y, int w, int h);
// A row (added at the end, or its text changed if it exists); height in pixels (8-512).
MenuResult menu_list_add(Owner owner, const char* screen, const char* list_path, const char* row, const char* text, int height);
MenuResult menu_list_clear(Owner owner, const char* screen, const char* list_path); // removes every row
// The value of a control (BLSE's or the game's own: the options screens' checkboxes and sliders):
// "1"/"0", a slider's number, a progress bar's 0..1, a drop-down's text; wrong_kind for other panels.
MenuResult menu_value(const char* screen, const char* path, std::string& out);
MenuResult menu_set_value(const char* screen, const char* path, const char* value);
MenuResult menu_set_items(Owner owner, const char* screen, const char* path, const std::vector<std::string>& items); // a drop-down's choices
// 0.8: 1 if the open character creation sheet's Accept command will actually start the game
// right now (all 7 point pools in CharEditStatsPanel are 0 and Name is non-empty and not "Unnamed").
bool chargen_can_accept();
// 0.8: VGUI input focus / capture state bitmask (BLSE_MENU_INPUT_TEXT_FOCUS | BLSE_MENU_INPUT_CAPTURE).
int menu_input_flags();

// 0.8: process-split menu/window bridge (WORLD <-> SCREEN for Python).
struct PythonMenuBridgeScope {
    PythonMenuBridgeScope();
    ~PythonMenuBridgeScope();
    PythonMenuBridgeScope(const PythonMenuBridgeScope&) = delete;
    PythonMenuBridgeScope& operator=(const PythonMenuBridgeScope&) = delete;
};
void init_menu_contents_split();
void menu_contents_bridge_sync_screen(const char* screen);
void menu_contents_bridge_screen_closed(const char* screen);
#ifdef BLSE_OFFLINE_TESTS
std::size_t menu_contents_test_replay_size();
#endif
}
#endif
