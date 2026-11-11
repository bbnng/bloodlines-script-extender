#ifndef BLSE_INPUT_H
#define BLSE_INPUT_H
// Keyboard and mouse input (b0.5.24).
//
// Every key and mouse button reaches engine.dll's Key_Event(int key, int down) (cdecl, rva
// 0xa38a0): the window procedure turns WM_KEYDOWN/WM_*BUTTON*/WM_MOUSEWHEEL into engine key
// numbers and calls it, unless the game menu (Esc) is open. Key_Event runs the key's binding
// ("+jump" ...) or passes the key to the console. BLSE hooks it to publish blse.key_down /
// blse.key_up, to block keys for mods, and calls the original to simulate presses. Key numbers are
// the engine's (Quake-style): printable characters are their ASCII code (letters in lower case),
// the rest are named by the engine's table (F1, MOUSE1, KP_ENTER, ...), which BLSE copies so the
// names do not depend on the game's localized key names (vdata/system/keynames.txt).
// The bindings are engine.dll's `char* keybindings[256]` (rva 0xd607c8).
//
// Cursor mode: the client's IN_ActivateMouse / IN_DeactivateMouse (VClient008 vtable slots 13 and
// 14) take and release the mouse for looking around. In cursor mode BLSE releases it, keeps the
// engine from taking it back (slot 13 is swapped while BLSE is installed), consumes mouse buttons
// in play and reports clicks on clickable HUD elements (blse.hud_click).
#include "message_bus.h"
#include <windows.h>
#include <string>
#include <vector>
namespace blse {
constexpr int key_count = 256;
constexpr int key_mouse1 = 241, key_mouse5 = 245, key_wheel_down = 239, key_wheel_up = 240;
// The engine key number for `name` (case-insensitive; one printable character or a name from the
// engine's table such as "F5", "MOUSE1", "KP_ENTER", "SPACE"), or -1.
int key_from_name(const char* name);
// The canonical name of key `key` ("a", "5", "F5", "MOUSE1", ...), or null if it has none.
const char* key_name(int key);
inline bool is_mouse_key(int key) { return key >= key_wheel_down && key <= key_mouse5; }

// Keys blocked by mods (per owner). A blocked key's press in play does not reach the game.
class KeyBlocks {
public:
    void set(Owner owner, int key, bool blocked);
    void remove_owner(Owner owner);
    bool blocked(int key) const;
    std::size_t size() const { return entries_.size(); }
private:
    struct Entry { Owner owner; int key; };
    std::vector<Entry> entries_;
};
KeyBlocks& key_blocks();

// Mods that asked for cursor mode. It is on while any owner wants it.
class CursorRequests {
public:
    void set(Owner owner, bool on);
    void remove_owner(Owner owner);
    void clear() { owners_.clear(); }
    bool active() const { return !owners_.empty(); }
private:
    std::vector<Owner> owners_;
};

// Where a key event happened: "game" (playing), "cursor" (a mouse button in cursor mode),
// "console", or "menu" (a game screen is open, or no level runs).
const char* input_context(int key);
// The payload of blse.key_down / blse.key_up: key name, NUL, context.
std::string key_payload(int key, const char* context);
// The payload of blse.hud_click: id, button, x, y, owner ("python" or the plugin's name), NUL-separated.
std::string click_payload(const char* id, int button, float x, float y, const char* owner);

struct InputResult { bool installed; const char* reason; };
// Hooks Key_Event and swaps the client's mouse-activation slot. Build-specific (engine.dll offsets,
// bytes checked); client.dll's code is checked separately and only cursor mode depends on it.
// Call at every engine start once client.dll is loaded (a no-op while installed).
InputResult install_input(const char* build_profile, MessageBus& bus, DWORD main_thread, void (*log)(const char*));
bool input_available();
bool cursor_available();
// 1 if the key is held (as the game saw it, including keys BLSE blocked), 0 if not, -1 if unavailable.
int key_state(int key);
// The command bound to `key` ("" if none). False if unavailable.
bool key_binding(int key, std::string& out);
// The keys bound to exactly `command` (case-insensitive), in key-number order.
std::vector<int> keys_bound_to(const char* command);
// Simulated input: mode 0 releases, 1 presses and holds, 2 taps (press now, release after the next
// game frame). Runs the key's binding or console input as a real press would; not reported as
// blse.key_down/key_up and not blocked. Main thread only. False if unavailable.
bool press_key(int key, int mode, Owner owner = 0); // b0.5.34: reported as blse.key_simulated with the owner
// Releases simulated taps that are due. Call at every safe point and every painted frame.
void input_tick(bool game_frame);
// Cursor mode for `owner`. False if unavailable. Main thread only.
bool set_cursor_mode(Owner owner, bool on);
bool cursor_mode();
// True while a key whose press ran `command` (its binding, e.g. "+jump") is held (b0.5.26).
bool control_active(const char* command);
// True while the engine's game UI is up: the Esc menu and its dialogs, and loading screens
// (including "click to continue" after a level change). The HUD overlay is hidden then.
bool game_ui_active();
// The mouse position as fractions of the game window's client area. False if unknown.
bool cursor_position(float& x, float& y);
// Ends cursor mode for everyone (level shutdown, engine restart) and forgets an owner's blocks.
void reset_cursor_mode();
void remove_input_owner(Owner owner);
}
#endif
