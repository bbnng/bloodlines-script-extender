#include "patch_registry.h"
#include "input.h"
#include "blse_api.h"
#include "game_events.h"
#include "game_files.h"
#include "hud_overlay.h"
#include "inline_hook.h"
#include "menu_contents.h"
#include "menus.h"
#include "barter_hud.h"
#include "console_ui.h"
#include "dialog_hud.h"
#include "screen_backdrop.h"
#include "terminal.h"
#include "plugin_manager.h"
#include "python_module.h"
#include "split_bridge.h"
#include "split_link.h"
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#pragma comment(lib, "user32.lib")
namespace blse {
namespace {
// engine.dll of the supported build (the Unofficial Patch's, identical to the analyzed one).
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t engine_preferred_base = 0x20000000;
constexpr std::uint32_t rva_key_event = 0xa38a0;      // void Key_Event(int key, int down)
constexpr std::uint32_t rva_keydown = 0xd5ff50;       // int keydown[256]
constexpr std::uint32_t rva_keybindings = 0xd607c8;   // char* keybindings[256]
constexpr std::uint32_t rva_client = 0x1cc820;        // IBaseClientDLL* (VClient008 from client.dll)
constexpr std::uint32_t rva_update_mouse = 0x10d4f0;  // void (char activate): re-evaluates mouse capture
// sub esp,0x400; push ebx
const unsigned char key_event_prologue[7] = {0x81, 0xEC, 0x00, 0x04, 0x00, 0x00, 0x53};
constexpr std::uint32_t rva_dispatch = 0xfc490;       // void CGame-input::KeyEvent(int key, char down), thiscall
const unsigned char dispatch_prologue[5] = {0x53, 0x56, 0x57, 0x8B, 0xF1}; // push ebx; push esi; push edi; mov esi,ecx
// int IsGameUIActive() / IsConsoleVisible()-like checks the dispatch uses: mov ecx,[global]; test ecx,ecx
constexpr std::uint32_t rva_ui_a = 0x10d560, rva_ui_a_global = 0x13064a4;
constexpr std::uint32_t rva_ui_b = 0x10de20, rva_ui_b_global = 0x1306490;
constexpr int slot_activate_mouse = 13, slot_deactivate_mouse = 14;

// The engine's key name table (engine.dll 0x201a56c0, {name, localized name, key}); printable
// characters 0x21..0x7e are named by themselves.
struct KeyName { const char* name; int key; };
const KeyName key_names[] = {
    {"TAB", 9}, {"ENTER", 13}, {"ESCAPE", 27}, {"SPACE", 32}, {"BACKSPACE", 127}, {"UPARROW", 128}, {"DOWNARROW", 129},
    {"LEFTARROW", 130}, {"RIGHTARROW", 131}, {"ALT", 132}, {"CTRL", 133}, {"SHIFT", 134}, {"F1", 135}, {"F2", 136},
    {"F3", 137}, {"F4", 138}, {"F5", 139}, {"F6", 140}, {"F7", 141}, {"F8", 142}, {"F9", 143}, {"F10", 144}, {"F11", 145},
    {"F12", 146}, {"INS", 147}, {"DEL", 148}, {"PGDN", 149}, {"PGUP", 150}, {"HOME", 151}, {"END", 152},
    {"KP_HOME", 160}, {"KP_UPARROW", 161}, {"KP_PGUP", 162}, {"KP_LEFTARROW", 163}, {"KP_5", 164}, {"KP_RIGHTARROW", 165},
    {"KP_END", 166}, {"KP_DOWNARROW", 167}, {"KP_PGDN", 168}, {"KP_ENTER", 169}, {"KP_INS", 170}, {"KP_DEL", 171},
    {"KP_SLASH", 172}, {"KP_MINUS", 173}, {"KP_PLUS", 174}, {"CAPSLOCK", 175}, {"JOY1", 203}, {"JOY2", 204},
    {"JOY3", 205}, {"JOY4", 206}, {"AUX1", 207}, {"AUX2", 208}, {"AUX3", 209}, {"AUX4", 210}, {"AUX5", 211},
    {"AUX6", 212}, {"AUX7", 213}, {"AUX8", 214}, {"AUX9", 215}, {"AUX10", 216}, {"AUX11", 217}, {"AUX12", 218},
    {"AUX13", 219}, {"AUX14", 220}, {"AUX15", 221}, {"AUX16", 222}, {"AUX17", 223}, {"AUX18", 224}, {"AUX19", 225},
    {"AUX20", 226}, {"AUX21", 227}, {"AUX22", 228}, {"AUX23", 229}, {"AUX24", 230}, {"AUX25", 231}, {"AUX26", 232},
    {"AUX27", 233}, {"AUX28", 234}, {"AUX29", 235}, {"AUX30", 236}, {"AUX31", 237}, {"AUX32", 238},
    {"MWHEELDOWN", 239}, {"MWHEELUP", 240}, {"MOUSE1", 241}, {"MOUSE2", 242}, {"MOUSE3", 243}, {"MOUSE4", 244},
    {"MOUSE5", 245}, {"PAUSE", 255}, {"SEMICOLON", 59}};
char single_names[128][2] = {};

bool same_name(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x = static_cast<char>(x - 32);
        if (y >= 'a' && y <= 'z') y = static_cast<char>(y - 32);
        if (x != y) return false;
    }
    return *a == *b;
}

typedef void (__cdecl* KeyEventFn)(int key, int down);
typedef void (__cdecl* UpdateMouseFn)(char activate);
typedef void (__fastcall* ClientMethod)(void* self, void* edx);

MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
std::uintptr_t engine_base = 0;
InlineHook* key_hook = nullptr;
volatile int* keydown = nullptr;
char** keybindings = nullptr;
UpdateMouseFn update_mouse = nullptr;
bool consumed[key_count] = {};      // presses BLSE kept from the game (until their release)
bool held[key_count] = {};          // as the game reported them, including consumed ones
bool terminal_blocked_char[key_count] = {}; // 0.8: keys blocked in an open terminal (also suppresses matching ASCII WM_CHAR)
int pending_tap[key_count] = {};    // simulated taps: safe points left before the release (0 = none)
int pending_tap_count = 0;          // number of non-zero entries in pending_tap[]
Owner tap_owner[key_count] = {};    // who simulated each pending tap (b0.5.34), or holds the key down
bool sim_held[key_count] = {};      // held down by a mod's press_key(key, 'down') until it releases it
bool logged_click = false, logged_first_key = false;
int cursor_logs = 0; // clicks in cursor mode logged (b0.5.36 diagnostics)

void set_pending_tap(int key, int value) {
    const bool had = pending_tap[key] != 0;
    const bool has = value != 0;
    pending_tap[key] = value;
    if (!had && has) ++pending_tap_count;
    else if (had && !has && pending_tap_count > 0) --pending_tap_count;
}

bool mouse_move_wanted() {
    return bus && bus->subscriber_count(BLSE_MSG_MOUSE_MOVE) > 0;
}

// Mouse movement (b0.5.34). The cursor is read at every tick; while the game looks around with the
// mouse, engine.dll puts it back in the middle with SetCursorPos every frame, so its import is
// replaced: the movement up to that moment is counted and the new position is the next start.
typedef BOOL (WINAPI* SetCursorPosFn)(int, int);
SetCursorPosFn original_set_cursor_pos = nullptr;
POINT mouse_last = {};
bool mouse_known = false;
long mouse_dx = 0, mouse_dy = 0;
bool mouse_logged = false;
void sample_mouse() {
    POINT p = {};
    if (!GetCursorPos(&p)) return;
    if (mouse_known) { mouse_dx += p.x - mouse_last.x; mouse_dy += p.y - mouse_last.y; }
    mouse_last = p;
    mouse_known = true;
}
bool game_mouse_active = false; // true while client.dll's IN_ActivateMouse is active (3D mouselook)
bool allow_internal_recenter = false; // true while BLSE itself runs CInput::ResetMouse()
int mouse_settle_frames = 0; // frames to suppress CInput::AccumulateMouse after cursor mode exits
DWORD mouse_settle_until = 0;
bool allow_game_set_cursor_pos(); // below
BOOL WINAPI hook_set_cursor_pos(int x, int y) {
    const bool main = GetCurrentThreadId() == main_thread;
    if (main && !allow_game_set_cursor_pos()) return TRUE;
    const bool track = main && mouse_move_wanted();
    if (track) sample_mouse();
    const BOOL ok = original_set_cursor_pos(x, y);
    if (track) {
        POINT p = {};
        if (GetCursorPos(&p)) { mouse_last = p; mouse_known = true; } // clipped to the window, maybe
    }
    return ok;
}
bool game_in_front(HWND window) {
    HWND w = GetForegroundWindow();
    return w && w == window;
}

// Cursor mode.
void** client_vtable = nullptr;
ClientMethod original_activate = nullptr, original_deactivate = nullptr;
void* client_object = nullptr;
void** g_input_ptr = nullptr; // client.dll's g_pInput (CInput**)
void** cinput_vtable = nullptr;
ClientMethod original_accumulate_mouse = nullptr;
ClientMethod cinput_reset_mouse = nullptr;
CursorRequests cursor_requests;
bool cursor_on = false; // the mouse is released for the cursor
bool cursor_checked = false; // install_cursor succeeded or failed for good (per engine start)
bool level_hooked = false;
// Cursor mode is on and a mod hid the pointer (0.7). Not while the game's own UI is up (the Esc menu,
// its dialogs, the console, a game screen such as the inventory or a conversation): those need their pointer
// (audit 7). The loading screen does not count: it is still listed while it fades out over the game, and
// cursor mode ends with the level anyway.
bool is_loading(const char* screen) { return std::strcmp(screen, "loading") == 0; }
bool input_tried = false; // install_input ran for the engine.dll that is loaded
bool is_console(const char* screen) { return std::strcmp(screen, "console") == 0; }
bool not_loading(const char* screen) { return std::strcmp(screen, "loading") != 0; }
bool screen_blocks_play(const char* screen) {
    // Fading out over the running game: the player already plays, and keys do what they do in the game.
    if (is_loading(screen) && is_loading_fading()) return false;
    if (std::strcmp(screen, "inventory") == 0 && barter_overlay_active()) return false;
    if (std::strcmp(screen, "dialog") == 0 && dialog_box_hidden()) return false;
    return true;
}
// The loading screen is up (not fading out yet), or no level runs and nothing else is on screen.
bool level_loading() {
    if (screen_open(is_loading)) return !screen_open(is_console);
    return !level_running() && !screen_open() && !game_ui_active();
}
bool pointer_blocks_hide(const char* screen) {
    return not_loading(screen) && screen_blocks_play(screen);
}
bool allow_game_set_cursor_pos() {
    if (GetCurrentThreadId() != main_thread) return true;
    if (allow_internal_recenter) return true;
    // Cursor mode could not be installed (another client.dll): nothing tells when the game has the
    // mouse, so the game's own recentering is left alone (mouselook needs it).
    if (cursor_checked && !client_object) return true;
    if (!game_mouse_active) return false;
    if (!level_running()) return false;
    if (cursor_on) return false;
    if (game_ui_active()) return false;
    if (screen_open(pointer_blocks_hide)) return false;
    if (screen_open(is_loading) && loading_progress() >= 0) return false;
    if (barter_overlay_active()) return false;
    return true;
}
bool pointer_hidden() {
    return cursor_on && !cursor_requests.pointer_shown() && GetCurrentThreadId() == main_thread && !screen_open(pointer_blocks_hide) &&
           !game_ui_active();
}

// Moves the pointer back to where the player left it, once the game no longer keeps it in the middle.
PointerPlace pointer_place;
POINT unparked_from = {};
DWORD unparked_at = 0;
HWND game_window(); // below
void move_pointer(POINT p) {
    ::SetCursorPos(p.x, p.y);
    if (GetCursorPos(&p)) { mouse_last = p; mouse_known = true; } // not a movement of the mouse
}
void park_pointer() {
    if (pointer_place.parked) return;
    HWND w = game_window();
    POINT p = {};
    RECT r = {};
    const bool readable = w && game_in_front(w) && GetCursorPos(&p) && ScreenToClient(w, &p) && GetClientRect(w, &r) && PtInRect(&r, p);
    pointer_place.park(readable, p.x, p.y);
}
void unpark_pointer() {
    if (!pointer_place.parked) return;
    HWND w = game_window();
    RECT r = {};
    POINT p = {};
    if (!w || !game_in_front(w) || !GetClientRect(w, &r) || !GetCursorPos(&unparked_from)) { // another program is in front
        pointer_place.parked = false;
        return;
    }
    if (!pointer_place.unpark(r.right, r.bottom, p.x, p.y) || !ClientToScreen(w, &p)) return;
    move_pointer(p);
    unparked_at = GetTickCount() | 1;
}

void logf(const char* format, ...) {
    if (!log_fn) return;
    char line[300];
    va_list args;
    va_start(args, format);
    vsnprintf_s(line, sizeof(line), _TRUNCATE, format, args);
    va_end(args);
    log_fn(line);
}

// Key_Event runs from the engine's window-message processing, between frames, not inside entity or
// dialogue code, so Python subscribers are called right away (deferring would hold menu keys until
// the next level's first frame).
void publish(const char* topic, const std::string& payload) {
    if (!bus) return;
    try { bus->publish(topic, payload.data(), payload.size()); } catch (...) {}
}
void publish_raw(const char* topic, const void* payload, std::size_t size) {
    if (!bus) return;
    try { bus->publish(topic, payload, size); } catch (...) {}
}

#ifdef BLSE_OFFLINE_TESTS
KeyEventFn test_key_event = nullptr; // input_test_bind
KeyEventFn original_key_event() { return test_key_event ? test_key_event : key_hook ? reinterpret_cast<KeyEventFn>(key_hook->original()) : nullptr; }
#else
KeyEventFn original_key_event() { return key_hook ? reinterpret_cast<KeyEventFn>(key_hook->original()) : nullptr; }
#endif

std::string control_command[key_count]; // the command a press ran, until its release

std::string control_payload(const char* command, int key) {
    std::string s(command);
    s.push_back('\0');
    const char* name = key_name(key);
    char unnamed[16];
    if (!name) { sprintf_s(unnamed, "KEY%d", key); name = unnamed; }
    s += name;
    return s;
}

const char* owner_label(Owner owner) {
    const char* name = (owner == python_owner || owner == remote_python_owner) ? "python" : owner ? PluginManager::plugin_name(owner) : "";
    return name ? name : "";
}

// blse.hud_text_changed / _submit / _cancel for the focused input.
void publish_text(const char* topic, const HudElement& e) {
    if (split_role() == split_screen && e.owner == remote_python_owner)
        hud_bridge_sync_input_text(e.owner, e.id.c_str(), e.text);
    std::string s = e.id;
    s.push_back('\0');
    s += narrow(e.text);
    s.push_back('\0');
    s += owner_label(e.owner);
    publish(topic, s);
}

// The input a left click went down on (b0.5.36): while the button is held, the caret follows the pointer.
Owner drag_owner = 0;
std::string drag_id;
DWORD menu_click_at[3] = {}; // when a press of mouse 1-3 was last reported (cursor or menu mode)

void report_click(int key) {
    if (key >= key_mouse1 && key <= key_mouse1 + 2) {
        menu_click_at[key - key_mouse1] = GetTickCount() | 1;
    }
    float x = 0, y = 0;
    if (!cursor_position(x, y)) return;
    std::string id;
    Owner owner = 0;
    HudOverlay& hud = hud_overlay();
    hud.hit_test(x, y, id, owner);
    if (!logged_click) {
        logged_click = true;
        logf("input: first click in cursor mode (%s at %.3f, %.3f%s%s)", key_name(key), x, y, id.empty() ? "" : " on ", id.c_str());
    }
    // A left click on an input focuses it; a left click anywhere else ends text entry.
    if (key == key_mouse1) {
        HudElement* before = hud.focused();
        const HudElement* target = id.empty() ? nullptr : hud.find(owner, id.c_str());
        if (target && target->kind == HudKind::input) {
            // Shift+click in the focused field extends the selection; dragging selects (b0.5.36).
            const bool extend = held[134] && before == target;
            hud.focus(owner, id.c_str());
            hud.click_at(x, y, extend); // the caret goes where the field was clicked
            drag_owner = owner;
            drag_id = id;
        }
        else if (before) {
            const HudElement copy = *before;
            hud.clear_focus();
            publish_text(BLSE_MSG_HUD_TEXT_CANCEL, copy);
        }
    }
    publish(BLSE_MSG_HUD_CLICK, click_payload(id.c_str(), key, x, y, owner_label(owner)));
}

// 0.8: a click while a game screen, the game menu or the main menu has the mouse, on a HUD element
// shown there (hud_in_menus) and clickable (or an input). The game's own interface gets the click as
// well (BLSE does not take it), and only hits are reported: clicks on the game's own buttons are not
// HUD clicks. Text entry stays in play only (the game's interface has the keyboard in menus).
bool menu_click_key(int key) { return (key >= key_mouse1 && key <= key_mouse1 + 2) || key == key_wheel_up || key == key_wheel_down; }
DWORD polled_click_at[3] = {}; // ... and when one was reported from the mouse itself
int menu_click_logs = 0;
HWND game_window(); // below
void report_menu_click(int key, const char* how = nullptr) {
    if (key >= key_mouse1 && key <= key_mouse1 + 2) {
        const int i = key - key_mouse1;
        const DWORD now = GetTickCount() | 1;
        if (!how && polled_click_at[i] && now - polled_click_at[i] < 300) return; // already reported from the mouse
        menu_click_at[i] = now;
        if (how) polled_click_at[i] = now;
    }
    if (!how) how = "key";
    HudOverlay& hud = hud_overlay();
    if (!hud.menus_only()) return; // the overlay is not hidden by a menu: its elements are not in menus
    float x = 0, y = 0;
    if (!cursor_position(x, y)) return;
    std::string id;
    Owner owner = 0;
    if (!hud.hit_test(x, y, id, owner)) return;
    if (menu_click_logs < 30) {
        ++menu_click_logs;
        logf("input: %s over a menu on HUD element '%s' (%s)", key_name(key) ? key_name(key) : "?", id.c_str(), how);
    }
    publish(BLSE_MSG_HUD_CLICK, click_payload(id.c_str(), key, x, y, owner_label(owner)));
}

// 0.8: at the main menu the game's interface can take mouse buttons before the engine's key
// dispatch sees them, so presses are also read from the mouse itself. A press the key path did not
// report by the next painted frame is reported from here (once).
bool poll_mouse_down[3] = {};
DWORD poll_mouse_pending[3] = {};
void poll_menu_mouse() {
    HWND w = game_window();
    const bool focused = w && GetForegroundWindow() == w;
    const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0; // GetAsyncKeyState reads the physical buttons
    const int vks[3] = {swapped ? VK_RBUTTON : VK_LBUTTON, swapped ? VK_LBUTTON : VK_RBUTTON, VK_MBUTTON};
    for (int i = 0; i < 3; ++i) {
        const bool down = focused && (GetAsyncKeyState(vks[i]) & 0x8000) != 0;
        if (poll_mouse_pending[i]) {
            const DWORD since = poll_mouse_pending[i];
            poll_mouse_pending[i] = 0;
            const DWORD reported = menu_click_at[i];
            if (!reported || static_cast<int>(reported - since) < -150) report_menu_click(key_mouse1 + i, "read from the mouse");
        }
        if (down && !poll_mouse_down[i]) poll_mouse_pending[i] = GetTickCount() | 1;
        poll_mouse_down[i] = down;
    }
}

// Text entry: while an input has focus, keys in play edit it instead of reaching the game
// (characters arrive as WM_CHAR, see text_window_proc). Returns true if `key` was used.
HWND game_window(); // below

// The clipboard as text (CF_UNICODETEXT), or "".
std::wstring clipboard_text() {
    std::wstring out;
    if (!OpenClipboard(game_window())) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* p = static_cast<const wchar_t*>(GlobalLock(h))) {
            for (std::size_t i = 0; p[i] && i < 4096; ++i) out.push_back(p[i]);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}
void set_clipboard_text(const std::wstring& text) {
    if (text.empty() || !OpenClipboard(game_window())) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
        if (auto* p = static_cast<wchar_t*>(GlobalLock(h))) {
            std::memcpy(p, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
        } else GlobalFree(h);
    }
    CloseClipboard();
}

// The numpad keys move the caret only with Num Lock off (with it on they type digits).
bool numpad_navigates() { return (GetKeyState(VK_NUMLOCK) & 1) == 0; }

bool text_key(int key) {
    HudOverlay& hud = hud_overlay();
    HudElement* e = hud.focused();
    if (!e || is_mouse_key(key)) return false;
    const bool shift = held[134], ctrl = held[133];
    bool changed = false;
    using M = HudOverlay::Move;
    const bool pad = numpad_navigates();
    if (key == 127) changed = hud.backspace();                                       // BACKSPACE (auto-repeat too)
    else if (key == 148 || (pad && key == 171)) changed = hud.delete_forward();      // DEL, KP_DEL
    else if (key == 130 || (pad && key == 163)) hud.move(ctrl ? M::word_left : M::left, shift);   // LEFTARROW
    else if (key == 131 || (pad && key == 165)) hud.move(ctrl ? M::word_right : M::right, shift); // RIGHTARROW
    else if (key == 151 || (pad && key == 160)) hud.move(M::home, shift);            // HOME
    else if (key == 152 || (pad && key == 166)) hud.move(M::end, shift);             // END
    else if (key == 128 || (pad && key == 161)) hud.move(M::up, shift);              // UPARROW (b0.5.36)
    else if (key == 129 || (pad && key == 167)) hud.move(M::down, shift);            // DOWNARROW
    else if ((key == 13 || key == 169) && e->multiline && !ctrl) changed = hud.type(L"\n"); // ENTER: a new line (Ctrl+Enter submits)
    else if (ctrl && key == 'a') hud.select_all();
    else if (ctrl && (key == 'c' || key == 'x')) {
        const std::wstring s = hud.selection();
        if (!s.empty()) {
            try { set_clipboard_text(s); } catch (...) {}
            if (key == 'x') changed = hud.delete_selection();
        }
    } else if (ctrl && key == 'v') {
        try { changed = hud.type(clipboard_text()); } catch (...) {}
    } else if (key == 13 || key == 169 || key == 27) { // ENTER, KP_ENTER, ESCAPE
        const HudElement copy = *e;
        hud.clear_focus();
        publish_text(key == 27 ? BLSE_MSG_HUD_TEXT_CANCEL : BLSE_MSG_HUD_TEXT_SUBMIT, copy);
        return true;
    }
    if (changed && hud.focused()) publish_text(BLSE_MSG_HUD_TEXT_CHANGED, *hud.focused());
    return true;
}

bool in_play(const char* context) { return std::strcmp(context, "game") == 0 || std::strcmp(context, "cursor") == 0; }

// 0.8: an input shown over game screens (hud_in_menus) types while a screen is up, as one does in
// play: its keys go to it instead of the screen (a mod's own name or search field in a menu).
bool menu_typed[key_count] = {};  // pressed while typing over a screen (its release is not the screen's either)
bool console_swallowed[key_count] = {}; // 0.7.5: pressed while custom console overhaul captured input
DWORD console_suppress_char_until = 0;  // swallows trailing WM_CHAR from the toggleconsole keystroke

bool is_toggle_console_key(int key) {
    std::string binding;
    if (key_binding(key, binding) && !_stricmp(binding.c_str(), "toggleconsole")) return true;
    return key == 96 && binding.empty(); // fallback backtick when bindings aren't populated yet (e.g. main menu)
}

bool console_ctrl_down() { return held[133] || (GetKeyState(VK_CONTROL) & 0x8000) != 0; }
bool console_shift_down() { return held[134] || (GetKeyState(VK_SHIFT) & 0x8000) != 0; }

// Handles toggleconsole + full keyboard/wheel capture when custom console overhaul is active.
// Returns true if the event was swallowed and must not reach the engine or VGUI.
bool handle_console_overhaul_key(int key, bool down) {
    if (!console_overhaul_active()) {
        if (!down && console_swallowed[key]) { // pressed while the console was open, released after it closed
            console_swallowed[key] = false;
            held[key] = false;
            return true;
        }
        return false;
    }
    if (!down) {
        if (console_swallowed[key]) {
            console_swallowed[key] = false;
            held[key] = false;
            return true;
        }
        return false;
    }
    const bool repeat = held[key];
    if (is_toggle_console_key(key)) {
        held[key] = true;
        console_swallowed[key] = true;
        console_suppress_char_until = GetTickCount() + 150;
        if (!repeat) console_ui_publish_toggle("toggle");
        return true;
    }
    if (!console_ui_is_open()) return false;
    if (!is_mouse_key(key) || key == key_wheel_up || key == key_wheel_down) {
        held[key] = true;
        console_swallowed[key] = true;
        if (const char* kn = key_name(key)) {
            console_ui_publish_key(kn, console_ctrl_down(), console_shift_down(), repeat);
        }
        return true;
    }
    return false;
}

bool menu_typing() {
    if (screen_open(is_console)) return false;
    HudOverlay& hud = hud_overlay();
    const HudElement* e = hud.focused();
    return e && ((e->in_menus && hud.menus_only()) || barter_overlay_active());
}

void __cdecl hook_key_event(int key, int down) {
    const KeyEventFn original = original_key_event();
    if (key < 0 || key >= key_count || GetCurrentThreadId() != main_thread) { original(key, down); return; }
    if (handle_console_overhaul_key(key, down != 0)) return;
    if (!down) {
        const bool was_held = held[key];
        held[key] = false;
        terminal_blocked_char[key] = false;
        if (consumed[key]) consumed[key] = false; // its press never reached the game
        else original(key, down);
        terminal_sync_open();
        if (was_held) publish(BLSE_MSG_KEY_UP, key_payload(key, input_context(key)));
        if (!control_command[key].empty()) {
            const std::string command = control_command[key];
            control_command[key].clear();
            publish(BLSE_MSG_CONTROL_UP, control_payload(command.c_str(), key));
        }
        return;
    }
    if (held[key]) { // auto-repeat
        if (consumed[key]) {
            // Held editing keys repeat: Backspace, Delete, the arrows.
            const bool repeats = key == 127 || key == 148 || key == 130 || key == 131 || key == 171 || key == 163 || key == 165 ||
                                 key == 128 || key == 129 || key == 161 || key == 167 ||
                                 ((key == 13 || key == 169) && hud_overlay().focused() && hud_overlay().focused()->multiline);
            if (repeats && hud_overlay().focused()) text_key(key);
        }
        else {
            original(key, down);
            // A key pressed while the loading screen, a menu or the console had the keyboard is held
            // without a control; its repeats now reach the game, which runs the binding (the player
            // walks on), so the control starts here. Without this, control_state("+forward") said 0
            // until the key was pressed again (the sprint example after leaving an interior).
            if (control_command[key].empty() && std::strcmp(input_context(key), "game") == 0) {
                std::string binding;
                if (key_binding(key, binding) && !binding.empty()) {
                    control_command[key] = binding;
                    publish(BLSE_MSG_CONTROL_DOWN, control_payload(binding.c_str(), key));
                }
            }
        }
        return;
    }
    held[key] = true;
    terminal_sync_open();
    const char* context = input_context(key);
    // b0.5.36: clicks in cursor mode, the first few, with why they go where they go.
    if (cursor_on && is_mouse_key(key) && cursor_logs < 8) {
        ++cursor_logs;
        logf("input: %s in cursor mode: %s (level %d, game screen %d, game UI %d)", key_name(key) ? key_name(key) : "?", context,
             level_running() ? 1 : 0, screen_open() ? 1 : 0, game_ui_active() ? 1 : 0);
    }
    if (!logged_first_key) { logged_first_key = true; logf("input: first key event (%s, %s)", key_name(key) ? key_name(key) : "?", context); }
    // 0.8: also an input over a game screen whose keys reach Key_Event (character creation's sheet).
    bool typing = (in_play(context) || menu_typing()) && hud_overlay().focused() && !is_mouse_key(key);
    // The console key still opens the console while typing (it would type a '`'); the
    // input loses its focus, as with Esc (b0.5.36).
    if (typing) {
        std::string binding;
        if (key_binding(key, binding) && !_stricmp(binding.c_str(), "toggleconsole")) {
            typing = false;
            HudOverlay& hud = hud_overlay();
            const HudElement copy = *hud.focused();
            hud.clear_focus();
            publish_text(BLSE_MSG_HUD_TEXT_CANCEL, copy);
        }
    }
    if (typing) context = "text";
    // The same for a text field in a mod's window: the letters go into the field and do not move the player.
    // Esc and the console key still reach the game.
    bool window_typing = false;
    if (!typing && std::strcmp(context, "game") == 0 && key != 27 && mod_window_typing()) {
        std::string binding;
        window_typing = !(key_binding(key, binding) && !_stricmp(binding.c_str(), "toggleconsole"));
        if (window_typing) context = "text";
    }
    // b0.5.46: a key that opens a screen a mod blocks does nothing (blse.menu_blocked instead).
    bool screen_blocked = false;
    if (!typing && std::strcmp(context, "game") == 0) {
        std::string binding;
        key_binding(key, binding);
        screen_blocked = menu_key_blocked(key_name(key), binding.c_str());
    }
    // While a level loads the game takes such a key too and shows its screen once the level runs. The key
    // does nothing then; no blse.menu_blocked, a mod's own screen has no place over the loading screen.
    else if (!typing && std::strcmp(context, "menu") == 0 && level_loading()) {
        std::string binding;
        key_binding(key, binding);
        screen_blocked = menu_key_blocked(key_name(key), binding.c_str(), false);
    }
    // 0.8: keys a mod blocked in open computer terminals (separate from gameplay key_blocks).
    const bool terminal_blocked = !typing && std::strcmp(context, "menu") == 0 && terminal_open() && !game_ui_active() &&
                                  terminal_key_blocks().blocked(key);
    // 0.8: in menu context, key 0 is an unmapped key (Win/Apps/Media) that vanilla CVMainMenu::KeyEvent
    // erroneously matches against button 0's default hotkey 0 (starting a New Game). Also honor explicit
    // menu_block_key() blocks in menu context without altering gameplay block_key() semantics.
    const bool menu_swallowed = !typing && std::strcmp(context, "menu") == 0 &&
                                (key == 0 || (!screen_open(is_console) && menu_key_blocks().blocked(key)));
    consumed[key] = typing || window_typing || screen_blocked || terminal_blocked || menu_swallowed || std::strcmp(context, "cursor") == 0 || (in_play(context) && key_blocks().blocked(key));
    terminal_blocked_char[key] = terminal_blocked;
    if (!consumed[key]) original(key, down);
    publish(BLSE_MSG_KEY_DOWN, key_payload(key, context));
    // Control events (b0.5.26): the command the press ran, whichever key it is bound to.
    if (!consumed[key] && std::strcmp(context, "game") == 0) {
        std::string binding;
        if (key_binding(key, binding) && !binding.empty()) {
            control_command[key] = binding;
            publish(BLSE_MSG_CONTROL_DOWN, control_payload(binding.c_str(), key));
        }
    }
    if (typing) text_key(key);
    else if (std::strcmp(context, "cursor") == 0 && ((key >= key_mouse1 && key <= key_mouse1 + 2) || key == key_wheel_up || key == key_wheel_down))
        report_click(key); // the wheel too: for scrolling lists in mod panels
    else if (std::strcmp(context, "menu") == 0 && menu_click_key(key))
        report_menu_click(key); // 0.8: elements shown over game screens and the main menu
}

// The engine's key dispatch (thiscall, 0xfc490, ret 8): while the game menu or another engine UI is
// up it drops most keys before Key_Event. Those are reported here as "menu" (sharing `held` with
// hook_key_event, so a key that does reach Key_Event is reported once).
typedef int (__cdecl* UiCheckFn)();
UiCheckFn ui_active_a = nullptr, ui_active_b = nullptr;
InlineHook* dispatch_hook = nullptr;
typedef void (__fastcall* DispatchFn)(void*, void*, int, int);
void __fastcall hook_dispatch(void* self, void* edx, int key, int down_arg) {
    if (key >= 0 && key < key_count && GetCurrentThreadId() == main_thread && ui_active_a && ui_active_b &&
        (ui_active_a() != 0 || (ui_active_b() & 0xFF))) { // as the dispatch tests them (the second returns a byte)
        const bool down = (down_arg & 0xFF) != 0;
        if (handle_console_overhaul_key(key, down)) return;
        if (cursor_on && down && is_mouse_key(key) && cursor_logs < 8) {
            ++cursor_logs;
            logf("input: %s in cursor mode went to the engine's UI (it is active)", key_name(key) ? key_name(key) : "?");
        }
        // Typing into an input over the screen: the screen never sees these keys, their releases
        // included (also after Enter or Esc ended the typing).
        bool wants_menu_type = !is_mouse_key(key) && ((down && menu_typing()) || (!down && menu_typed[key]));
        if (wants_menu_type && down) {
            std::string binding;
            if (key_binding(key, binding) && !_stricmp(binding.c_str(), "toggleconsole")) {
                HudOverlay& hud = hud_overlay();
                if (const HudElement* f = hud.focused()) {
                    const HudElement copy = *f;
                    hud.clear_focus();
                    publish_text(BLSE_MSG_HUD_TEXT_CANCEL, copy);
                }
                wants_menu_type = false;
            }
        }
        if (wants_menu_type) {
            if (down) {
                const bool first = !menu_typed[key];
                menu_typed[key] = true;
                held[key] = true;
                if (first) publish(BLSE_MSG_KEY_DOWN, key_payload(key, "text"));
                const bool repeats = key == 127 || key == 148 || key == 130 || key == 131 || key == 171 || key == 163 || key == 165 ||
                                     key == 128 || key == 129 || key == 161 || key == 167 ||
                                     ((key == 13 || key == 169) && hud_overlay().focused() && hud_overlay().focused()->multiline);
                if (first || repeats) text_key(key);
            } else {
                menu_typed[key] = false;
                held[key] = false;
                publish(BLSE_MSG_KEY_UP, key_payload(key, "text"));
            }
            return;
        }
        if (down && !held[key]) {
            held[key] = true;
            const bool console = screen_open(is_console);
            const bool barter_takeover = !console && !game_ui_active() && barter_overlay_active();
            const bool barter_click = barter_takeover && menu_click_key(key);
            const bool swallow_menu_key = !console && (key == 0 || menu_key_blocks().blocked(key) ||
                                                       barter_click || (barter_takeover && key_blocks().blocked(key)));
            consumed[key] = swallow_menu_key;
            publish(BLSE_MSG_KEY_DOWN, key_payload(key, console ? "console" : (barter_click ? "cursor" : "menu")));
            if (barter_click) report_click(key);
            else if (!console && menu_click_key(key)) report_menu_click(key); // 0.8: the game menu and the main menu
            if (swallow_menu_key) return;
        } else if (!down && held[key]) {
            held[key] = false;
            const bool was_consumed = consumed[key];
            consumed[key] = false; // a press BLSE kept from the game, released in the menu
            publish(BLSE_MSG_KEY_UP, key_payload(key, screen_open(is_console) ? "console" : "menu"));
            if (!control_command[key].empty()) { // its control ends too, or it would stay "down"
                const std::string command = control_command[key];
                control_command[key].clear();
                publish(BLSE_MSG_CONTROL_UP, control_payload(command.c_str(), key));
            }
            if (was_consumed) return;
        }
    }
    reinterpret_cast<DispatchFn>(dispatch_hook->original())(self, edx, key, down_arg);
}

// Typed characters for the focused input. The game window's procedure is chained once per window.
// Every window BLSE chained, with the procedure it replaced (a window can be recreated).
struct Chained { HWND window; WNDPROC previous; bool unicode; };
Chained chained[8] = {};
int chained_count = 0;
HWND subclassed_window = nullptr;
char lead_byte = 0;
HCURSOR effective_native_cursor(); // below

// Mouse buttons in cursor mode come from the window messages themselves. engine.dll reports a release only
// with the next mouse movement (its WM_LBUTTONUP handler still counts the button as held) and does not know
// double clicks, so with a pointer that stays where it is every click after the first was lost.
// True if the message was used: the game and its interface do not see it.
bool routed_button[5] = {}; // pressed this way: the release comes this way too
bool route_cursor_button(UINT message, WPARAM wparam) {
    int button = 0;
    bool down = false;
    if (!mouse_button_message(message, wparam, button, down)) return false;
    const int key = key_mouse1 + button;
    // A mod's window over play: the game's interface has to see the click (checkboxes, sliders, text fields),
    // unless it hits one of the mods' HUD elements, which are drawn over windows.
    if (down && mod_window_shown()) {
        float x = 0, y = 0;
        std::string id;
        Owner owner = 0;
        if (cursor_position(x, y)) hud_overlay().hit_test(x, y, id, owner);
        if (id.empty()) return false;
    }
    if (down ? !(cursor_on && std::strcmp(input_context(key), "cursor") == 0) : !routed_button[button]) return false;
    if (down && held[key]) hook_key_event(key, 0); // its last release was not reported: this is a new press
    routed_button[button] = down;
    hook_key_event(key, down ? 1 : 0);
    return true;
}
LRESULT CALLBACK text_window_proc(HWND w, UINT message, WPARAM wparam, LPARAM lparam) {
    const Chained* self = nullptr;
    for (int i = 0; i < chained_count; ++i) if (chained[i].window == w) self = &chained[i];
    if (!self) return DefWindowProcW(w, message, wparam, lparam); // cannot happen: only chained windows call this
    const bool unicode_window = self->unicode;
    const WNDPROC previous_proc = self->previous;
    // Cursor mode with the pointer hidden (or a silent take from a container): Windows asks for a pointer at every mouse move; none.
    if (message == WM_SETCURSOR && LOWORD(lparam) == HTCLIENT) {
        if (pointer_hidden() || (GetCurrentThreadId() == main_thread && barter_overlay_active() && !cursor_on)) {
            SetCursor(nullptr);
            return TRUE;
        }
        if (GetCurrentThreadId() == main_thread && (cursor_on || !level_running() || screen_open(pointer_blocks_hide) || game_ui_active())) {
            if (HCURSOR hc = effective_native_cursor()) {
                SetCursor(hc);
                return TRUE;
            }
        }
    }
    // Full Container / Shop overlay takeover: VGUI's hidden VBarterUI still receives Win32 mouse clicks
    // and would swallow them before Key_Event sees them. Route clicks directly to BLSE's HUD overlay.
    if (GetCurrentThreadId() == main_thread && cursor_on && barter_overlay_active() &&
        !game_ui_active() && !screen_open(is_console)) {
        if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) {
            held[key_mouse1] = true;
            report_click(key_mouse1);
            return 0;
        }
        if (message == WM_LBUTTONUP) {
            held[key_mouse1] = false;
            return 0;
        }
        if (message == WM_RBUTTONDOWN || message == WM_RBUTTONDBLCLK) {
            held[key_mouse1 + 1] = true;
            report_click(key_mouse1 + 1);
            return 0;
        }
        if (message == WM_RBUTTONUP) {
            held[key_mouse1 + 1] = false;
            return 0;
        }
        if (message == WM_MBUTTONDOWN || message == WM_MBUTTONDBLCLK) {
            held[key_mouse1 + 2] = true;
            report_click(key_mouse1 + 2);
            return 0;
        }
        if (message == WM_MBUTTONUP) {
            held[key_mouse1 + 2] = false;
            return 0;
        }
        if (message == WM_MOUSEWHEEL) {
            const short delta = GET_WHEEL_DELTA_WPARAM(wparam);
            if (delta != 0) report_click(delta > 0 ? key_wheel_up : key_wheel_down);
            return 0;
        }
    }
    if (GetCurrentThreadId() == main_thread && route_cursor_button(message, wparam))
        return message == WM_XBUTTONDOWN || message == WM_XBUTTONUP || message == WM_XBUTTONDBLCLK ? TRUE : 0;
    if (message == WM_LBUTTONDOWN && cursor_on && cursor_logs < 8 && GetCurrentThreadId() == main_thread) {
        ++cursor_logs;
        logf("input: the game window got a left click in cursor mode");
    }
    if (message == WM_CHAR && GetCurrentThreadId() == main_thread && console_overhaul_active()) {
        if (console_suppress_char_until != 0) {
            const int remaining = static_cast<int>(console_suppress_char_until - GetTickCount());
            console_suppress_char_until = 0;
            if (remaining > 0) return 0; // swallow trailing char from toggleconsole press
        }
        if (console_ui_is_open()) {
            wchar_t c[2] = {};
            int n = 0;
            if (unicode_window) { c[0] = static_cast<wchar_t>(wparam); n = 1; }
            else {
                const char b = static_cast<char>(wparam & 0xFF);
                if (lead_byte) { const char pair[2] = {lead_byte, b}; lead_byte = 0; n = MultiByteToWideChar(CP_ACP, 0, pair, 2, c, 2); }
                else if (IsDBCSLeadByte(static_cast<BYTE>(b))) { lead_byte = b; return 0; }
                else n = MultiByteToWideChar(CP_ACP, 0, &b, 1, c, 2);
            }
            if (n > 0 && c[0] >= 0x20 && c[0] != 0x7F) {
                char utf8[16] = {};
                const int ulen = WideCharToMultiByte(CP_UTF8, 0, c, n, utf8, sizeof(utf8), nullptr, nullptr);
                if (ulen > 0) console_ui_publish_char(utf8, static_cast<std::size_t>(ulen));
            }
            return 0;
        }
    }
    if (message == WM_CHAR && GetCurrentThreadId() == main_thread && hud_overlay().focused() && (in_play(input_context(0)) || menu_typing())) {
        wchar_t c[2] = {};
        int n = 0;
        if (unicode_window) { c[0] = static_cast<wchar_t>(wparam); n = 1; }
        else {
            const char b = static_cast<char>(wparam & 0xFF);
            if (lead_byte) { const char pair[2] = {lead_byte, b}; lead_byte = 0; n = MultiByteToWideChar(CP_ACP, 0, pair, 2, c, 2); }
            else if (IsDBCSLeadByte(static_cast<BYTE>(b))) { lead_byte = b; return 0; }
            else n = MultiByteToWideChar(CP_ACP, 0, &b, 1, c, 2);
        }
        if (n > 0 && (c[0] == L'\r' || c[0] == L'\n')) n = 0; // Enter is handled as a key (a new line or submit)
        if (n > 0) {
            try {
                if (hud_overlay().type(std::wstring(c, static_cast<std::size_t>(n)))) publish_text(BLSE_MSG_HUD_TEXT_CHANGED, *hud_overlay().focused());
            } catch (...) {}
        }
        return 0; // not for the console or the game
    }
    // 0.8: swallow matching ASCII/TAB WM_CHAR for keys explicitly blocked in an open terminal
    // (never touches unblocked keys or non-ASCII localized characters).
    if (message == WM_CHAR && GetCurrentThreadId() == main_thread && terminal_open() && !game_ui_active() && !screen_open(is_console)) {
        int ch = static_cast<int>(wparam & 0xFFFFu);
        if (ch >= 'A' && ch <= 'Z') ch += 32;
        if ((ch == 9 || (ch >= 0x20 && ch < 0x7F)) && terminal_blocked_char[ch]) return 0;
    }
    return unicode_window ? CallWindowProcW(previous_proc, w, message, wparam, lparam) : CallWindowProcA(previous_proc, w, message, wparam, lparam);
}

// Hover: the clickable element under the pointer in cursor mode, reported when it changes. 0.8: also
// over elements shown in menus (hud_in_menus) while a game screen or menu hides the overlay.
std::string hover_id;
Owner hover_owner = 0;
float last_hover_x = -1.0f, last_hover_y = -1.0f;
std::uint32_t last_hover_version = 0;
bool last_hover_active = false;
void update_hover() {
    const HudOverlay& hud = hud_overlay();
    const bool active = cursor_on || hud.menus_only();
    float x = -1.0f, y = -1.0f;
    const bool has_pos = active && cursor_position(x, y);
    const std::uint32_t ver = hud.layout_version();
    if (has_pos == last_hover_active && (!has_pos || (x == last_hover_x && y == last_hover_y && ver == last_hover_version)))
        return;
    last_hover_active = has_pos;
    last_hover_x = x;
    last_hover_y = y;
    last_hover_version = ver;
    std::string id;
    Owner owner = 0;
    if (has_pos) hud.hit_test(x, y, id, owner);
    if (id == hover_id && owner == hover_owner) return;
    hover_id = id;
    hover_owner = owner;
    std::string s = id;
    s.push_back('\0');
    s += owner_label(owner);
    publish(BLSE_MSG_HUD_HOVER, s);
}

// The game's UI (vgui2.dll, vguimatsurface.dll) shows the Windows pointer in cursor mode with
// USER32 SetCursor. While a mod hides the pointer, every pointer it sets becomes none; while a mod
// provides a custom hardware cursor (0.8), non-null UI cursors use it for zero-lag native rendering.
HCURSOR custom_cursor = nullptr;
Owner custom_cursor_owner = 0;
std::string custom_cursor_path;
int custom_cursor_px = 0;
DWORD custom_cursor_last_try = 0;
int blse_show_cursor_adds = 0;
int cached_cursor_px = 0;
DWORD cached_cursor_px_at = 0;
bool native_cursor_dirty = true;
bool native_cursor_is_visible = false;
DWORD last_cursor_sync_at = 0;
bool cursor_ui_was_blocked = false;

int desired_cursor_px() {
    // Match Windows' native hardware cursor size (32px at 100% DPI, 48px at 150%, 64px at 200%)
    // so DWM renders 1:1 physical pixels with zero resampling blur.
    const DWORD now = GetTickCount() | 1;
    if (cached_cursor_px && (now - cached_cursor_px_at) < 2000) return cached_cursor_px;
    const int sys = GetSystemMetrics(SM_CXCURSOR);
    cached_cursor_px = (sys >= 32 && sys <= 96) ? sys : 32;
    cached_cursor_px_at = now;
    return cached_cursor_px;
}

void destroy_custom_cursor() {
    if (custom_cursor) {
        DestroyCursor(custom_cursor);
        custom_cursor = nullptr;
    }
    custom_cursor_px = 0;
    custom_cursor_last_try = 0;
}

void ensure_custom_cursor_loaded() {
    if (custom_cursor_path.empty() || GetCurrentThreadId() != main_thread) return;
    const int want_px = desired_cursor_px();
    if (custom_cursor && custom_cursor_px == want_px) return;
    const DWORD now = GetTickCount() | 1;
    if (!custom_cursor && custom_cursor_last_try && (now - custom_cursor_last_try) < 250) return;
    custom_cursor_last_try = now;
    std::string bytes;
    if (!read_game_file(custom_cursor_path.c_str(), bytes, 512 * 1024) || bytes.empty()) return;
    HCURSOR hc = create_cursor_from_cur_bytes(bytes.data(), bytes.size(), want_px);
    if (!hc) return;
    destroy_custom_cursor();
    custom_cursor = hc;
    custom_cursor_px = want_px;
}

HCURSOR effective_native_cursor() {
    ensure_custom_cursor_loaded();
    if (custom_cursor) return custom_cursor;
    return cursor_on ? LoadCursor(nullptr, IDC_ARROW) : nullptr;
}

void sync_native_cursor_visibility(bool want_visible) {
    if (GetCurrentThreadId() != main_thread) return;
    if (want_visible) {
        CURSORINFO ci = {};
        ci.cbSize = sizeof(ci);
        const bool ok = GetCursorInfo(&ci) != FALSE;
        bool showing = ok && (ci.flags & CURSOR_SHOWING) != 0;
        if (!showing) {
            for (int i = 0; i < 16; ++i) {
                const int cnt = ::ShowCursor(TRUE);
                ++blse_show_cursor_adds;
                if (cnt >= 0) {
                    showing = true;
                    break;
                }
            }
        }
        HCURSOR cur_hc = ok ? ci.hCursor : nullptr;
        if (HCURSOR hc = effective_native_cursor()) {
            if (!ok || cur_hc != hc) {
                ::SetCursor(hc);
                cur_hc = hc;
            }
        }
        native_cursor_is_visible = showing && cur_hc != nullptr;
        native_cursor_dirty = false;
        last_cursor_sync_at = GetTickCount() | 1;
    } else {
        while (blse_show_cursor_adds > 0) {
            ::ShowCursor(FALSE);
            --blse_show_cursor_adds;
        }
        native_cursor_is_visible = false;
        native_cursor_dirty = true;
        last_cursor_sync_at = 0;
    }
}

typedef HCURSOR (WINAPI* SetCursorFn)(HCURSOR);
typedef int (WINAPI* ShowCursorFn)(BOOL);
SetCursorFn original_set_cursor_vgui = nullptr, original_set_cursor_surface = nullptr;
SetCursorPosFn original_set_cursor_pos_vgui = nullptr, original_set_cursor_pos_surface = nullptr;
ShowCursorFn original_show_cursor_vgui = nullptr, original_show_cursor_surface = nullptr;
BOOL WINAPI hook_set_cursor_pos_vgui(int x, int y) {
    if (GetCurrentThreadId() == main_thread && !allow_game_set_cursor_pos()) return TRUE;
    SetCursorPosFn orig = original_set_cursor_pos_vgui ? original_set_cursor_pos_vgui : ::SetCursorPos;
    return orig(x, y);
}
BOOL WINAPI hook_set_cursor_pos_surface(int x, int y) {
    if (GetCurrentThreadId() == main_thread && !allow_game_set_cursor_pos()) return TRUE;
    SetCursorPosFn orig = original_set_cursor_pos_surface ? original_set_cursor_pos_surface : ::SetCursorPos;
    return orig(x, y);
}
int WINAPI hook_show_cursor_vgui(BOOL show) {
    ShowCursorFn orig = original_show_cursor_vgui ? original_show_cursor_vgui : ::ShowCursor;
    const int r = orig(show);
    if (GetCurrentThreadId() == main_thread) {
        if (show && (pointer_hidden() || (barter_overlay_active() && !cursor_on))) {
            ::SetCursor(nullptr);
        } else if (!show && cursor_on && !pointer_hidden()) {
            native_cursor_dirty = true;
        }
    }
    return r;
}
int WINAPI hook_show_cursor_surface(BOOL show) {
    ShowCursorFn orig = original_show_cursor_surface ? original_show_cursor_surface : ::ShowCursor;
    const int r = orig(show);
    if (GetCurrentThreadId() == main_thread) {
        if (show && (pointer_hidden() || (barter_overlay_active() && !cursor_on))) {
            ::SetCursor(nullptr);
        } else if (!show && cursor_on && !pointer_hidden()) {
            native_cursor_dirty = true;
        }
    }
    return r;
}
HCURSOR WINAPI hook_set_cursor_vgui(HCURSOR c) {
    SetCursorFn orig = original_set_cursor_vgui ? original_set_cursor_vgui : ::SetCursor;
    if (pointer_hidden() || (barter_overlay_active() && !cursor_on)) return orig(nullptr);
    if (c) {
        if (!custom_cursor_path.empty()) ensure_custom_cursor_loaded();
        return orig(custom_cursor ? custom_cursor : c);
    }
    if (cursor_on && !pointer_hidden()) {
        if (HCURSOR hc = effective_native_cursor()) return orig(hc);
    }
    return orig(c);
}
HCURSOR WINAPI hook_set_cursor_surface(HCURSOR c) {
    SetCursorFn orig = original_set_cursor_surface ? original_set_cursor_surface : ::SetCursor;
    if (pointer_hidden() || (barter_overlay_active() && !cursor_on)) return orig(nullptr);
    if (c) {
        if (!custom_cursor_path.empty()) ensure_custom_cursor_loaded();
        return orig(custom_cursor ? custom_cursor : c);
    }
    if (cursor_on && !pointer_hidden()) {
        if (HCURSOR hc = effective_native_cursor()) return orig(hc);
    }
    return orig(c);
}
void hook_ui_set_cursor() {
    if (original_set_cursor_vgui && original_set_cursor_pos_vgui && original_show_cursor_vgui &&
        original_set_cursor_surface && original_set_cursor_pos_surface && original_show_cursor_surface)
        return;
    struct Target {
        const wchar_t* module;
        void* detour; SetCursorFn* original;
        void* pos_detour; SetCursorPosFn* pos_original;
        void* show_detour; ShowCursorFn* show_original;
    };
    const Target targets[] = {
        {L"vgui2.dll", reinterpret_cast<void*>(&hook_set_cursor_vgui), &original_set_cursor_vgui,
         reinterpret_cast<void*>(&hook_set_cursor_pos_vgui), &original_set_cursor_pos_vgui,
         reinterpret_cast<void*>(&hook_show_cursor_vgui), &original_show_cursor_vgui},
        {L"vguimatsurface.dll", reinterpret_cast<void*>(&hook_set_cursor_surface), &original_set_cursor_surface,
         reinterpret_cast<void*>(&hook_set_cursor_pos_surface), &original_set_cursor_pos_surface,
         reinterpret_cast<void*>(&hook_show_cursor_surface), &original_show_cursor_surface},
    };
    for (const auto& t : targets) {
        HMODULE m = GetModuleHandleW(t.module);
        if (!m) continue;
        // Once per loaded DLL (input_engine_restart clears the originals): without the import, or with the
        // detour already there, Windows' own function stands in, so the import table is not searched again.
        if (!*t.original) {
            void* p = patch_import(m, "USER32.dll", "SetCursor", t.detour, "hidden cursor pointer");
            *t.original = p ? reinterpret_cast<SetCursorFn>(p) : &::SetCursor;
        }
        if (!*t.pos_original) {
            void* p = patch_import(m, "USER32.dll", "SetCursorPos", t.pos_detour, "suppress UI cursor recenter");
            *t.pos_original = p ? reinterpret_cast<SetCursorPosFn>(p) : &::SetCursorPos;
        }
        if (!*t.show_original) {
            void* p = patch_import(m, "USER32.dll", "ShowCursor", t.show_detour, "suppress silent UI cursor flash");
            *t.show_original = p ? reinterpret_cast<ShowCursorFn>(p) : &::ShowCursor;
        }
    }
}
// Applies a change of the hidden state at once (Windows keeps the last pointer until something sets one).
bool pointer_was_hidden = false;
void apply_pointer() {
    const bool hidden = pointer_hidden();
    if (hidden == pointer_was_hidden) return;
    pointer_was_hidden = hidden;
    if (hidden) {
        sync_native_cursor_visibility(false);
        ::SetCursor(nullptr);
        // Cursor mode that starts without a pointer (a mod that reads movements) keeps it in the middle.
        if (cursor_on && unparked_at && GetTickCount() - unparked_at < 100) {
            move_pointer(unparked_from);
            pointer_place.parked = true;
        }
        unparked_at = 0;
    } else if (cursor_on) {
        sync_native_cursor_visibility(true);
    }
    // (cursor mode off: the game takes the mouse back and needs no pointer)
}

// Resets CInput's accumulated mouse deltas (+0x54/+0x58) and centers vgui::input() via CInput::ResetMouse()
// so moving/clicking during dialogue or menus can never rotate the camera when gameplay resumes.
void reset_cinput_mouse(void* inp_override = nullptr) {
    __try {
        void* inp = inp_override ? inp_override : (g_input_ptr ? *g_input_ptr : nullptr);
        if (!inp) return;
        *reinterpret_cast<int*>(static_cast<unsigned char*>(inp) + 0x54) = 0;
        *reinterpret_cast<int*>(static_cast<unsigned char*>(inp) + 0x58) = 0;
        if (cinput_reset_mouse && level_running() && !game_ui_active() && !screen_open(pointer_blocks_hide)) {
            park_pointer();
            const bool prev = allow_internal_recenter;
            allow_internal_recenter = true;
            cinput_reset_mouse(inp, nullptr);
            allow_internal_recenter = prev;
            POINT p = {};
            if (GetCursorPos(&p)) { mouse_last = p; mouse_known = true; }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        allow_internal_recenter = false;
    }
}

void arm_mouse_settle() {
    mouse_settle_frames = 3;
    mouse_settle_until = GetTickCount() + 65;
}

void __fastcall hook_accumulate_mouse(void* self, void* edx) {
    if (cursor_on) {
        __try {
            *reinterpret_cast<int*>(static_cast<unsigned char*>(self) + 0x54) = 0;
            *reinterpret_cast<int*>(static_cast<unsigned char*>(self) + 0x58) = 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return;
    }
    const bool settling = mouse_settle_frames > 0 ||
                          (mouse_settle_until != 0 && static_cast<int>(mouse_settle_until - GetTickCount()) > 0);
    if (settling) {
        if (mouse_settle_frames > 0) --mouse_settle_frames;
        reset_cinput_mouse(self);
        return;
    }
    mouse_settle_until = 0;
    if (original_accumulate_mouse) original_accumulate_mouse(self, edx);
}

void __fastcall hook_activate_mouse(void* self, void* edx) {
    if (cursor_on) return; // keep the mouse free while a mod shows the cursor
    const bool was_active = game_mouse_active;
    game_mouse_active = true;
    if (!was_active) {
        // Only arm the settle window on an actual inactive -> active transition (e.g. exiting dialogue/menu);
        // the engine calls IN_ActivateMouse every frame during gameplay.
        arm_mouse_settle();
        park_pointer();
        const bool prev = allow_internal_recenter;
        allow_internal_recenter = true;
        original_activate(self, edx);
        allow_internal_recenter = prev;
        reset_cinput_mouse();
        return;
    }
    original_activate(self, edx);
}

void __fastcall hook_deactivate_mouse(void* self, void* edx) {
    game_mouse_active = false;
    original_deactivate(self, edx);
    if (!cursor_on) unpark_pointer();
}

// The client's slot code, with the two absolute addresses masked: mov ecx,[input]; mov eax,[ecx];
// call [eax+0x40 or 0x44]; mov ecx,[obj]; push 1 or 0; mov edx,[ecx]; call [edx+0x10]; ret
bool client_slot_matches(const unsigned char* code, unsigned char input_slot, unsigned char flag) {
    const unsigned char pattern[] = {0x8B, 0x0D, 0, 0, 0, 0, 0x8B, 0x01, 0xFF, 0x50, input_slot, 0x8B, 0x0D, 0, 0, 0, 0,
                                     0x6A, flag, 0x8B, 0x11, 0xFF, 0x52, 0x10, 0xC3};
    __try {
        for (std::size_t i = 0; i < sizeof(pattern); ++i) {
            if ((i >= 2 && i < 6) || (i >= 13 && i < 17)) continue;
            if (code[i] != pattern[i]) return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool in_module(const void* p, const wchar_t* module) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(p), &m)) return false;
    return m && m == GetModuleHandleW(module);
}

bool jumps_to_hook(std::uintptr_t engine) {
    const auto* code = reinterpret_cast<const unsigned char*>(engine + rva_key_event);
    std::int32_t rel = 0;
    std::memcpy(&rel, code + 1, 4);
    return code[0] == 0xE9 && code + 5 + rel == reinterpret_cast<const unsigned char*>(&hook_key_event);
}

// Swaps the client's IN_ActivateMouse slot. Separate from the key hook: a different client.dll
// only loses cursor mode.
const char* install_cursor(std::uintptr_t engine) {
    void* object = *reinterpret_cast<void**>(engine + rva_client);
    if (!object) return "the client interface is not set yet";
    void** vtable = *static_cast<void***>(object);
    if (!in_module(vtable, L"client.dll")) return "the client interface is not client.dll's";
    if (vtable == client_vtable && vtable[slot_activate_mouse] == reinterpret_cast<void*>(&hook_activate_mouse) &&
        vtable[slot_deactivate_mouse] == reinterpret_cast<void*>(&hook_deactivate_mouse)) { client_object = object; return nullptr; }
    void* activate = vtable[slot_activate_mouse];
    void* deactivate = vtable[slot_deactivate_mouse];
    if (!in_module(activate, L"client.dll") || !client_slot_matches(static_cast<unsigned char*>(activate), 0x40, 1) ||
        !client_slot_matches(static_cast<unsigned char*>(deactivate), 0x44, 0))
        return "client.dll's mouse functions differ from the analyzed ones";
    DWORD old = 0;
    if (!VirtualProtect(&vtable[slot_activate_mouse], 2 * sizeof(void*), PAGE_READWRITE, &old)) return "could not make the client vtable writable";
    original_activate = reinterpret_cast<ClientMethod>(activate);
    original_deactivate = reinterpret_cast<ClientMethod>(deactivate);
    vtable[slot_activate_mouse] = reinterpret_cast<void*>(&hook_activate_mouse);
    vtable[slot_deactivate_mouse] = reinterpret_cast<void*>(&hook_deactivate_mouse);
    DWORD ignored = 0;
    VirtualProtect(&vtable[slot_activate_mouse], 2 * sizeof(void*), old, &ignored);
    claim_internal_patch(&vtable[slot_activate_mouse], sizeof(void*), PatchKind::pointer, "cursor mode", &activate);
    claim_internal_patch(&vtable[slot_deactivate_mouse], sizeof(void*), PatchKind::pointer, "cursor mode", &deactivate);
    client_vtable = vtable;
    client_object = object;
    // Hook CInput::AccumulateMouse (slot 14) and cache CInput::ResetMouse (slot 25) via the verified
    // `mov ecx, [g_pInput]` operand inside client.dll's IN_ActivateMouse wrapper.
    g_input_ptr = nullptr;
    cinput_vtable = nullptr;
    original_accumulate_mouse = nullptr;
    cinput_reset_mouse = nullptr;
    __try {
        void** inp_slot = nullptr;
        std::memcpy(&inp_slot, static_cast<const unsigned char*>(activate) + 2, sizeof(inp_slot));
        if (inp_slot && in_module(inp_slot, L"client.dll")) {
            void* inp = *inp_slot;
            void** ivt = inp ? *static_cast<void***>(inp) : nullptr;
            if (ivt && in_module(ivt, L"client.dll") && in_module(ivt[14], L"client.dll") && in_module(ivt[25], L"client.dll")) {
                g_input_ptr = inp_slot;
                cinput_reset_mouse = reinterpret_cast<ClientMethod>(ivt[25]);
                if (ivt[14] != reinterpret_cast<void*>(&hook_accumulate_mouse)) {
                    DWORD iold = 0;
                    if (VirtualProtect(&ivt[14], sizeof(void*), PAGE_READWRITE, &iold)) {
                        void* orig_acc = ivt[14];
                        original_accumulate_mouse = reinterpret_cast<ClientMethod>(orig_acc);
                        ivt[14] = reinterpret_cast<void*>(&hook_accumulate_mouse);
                        DWORD ign = 0;
                        VirtualProtect(&ivt[14], sizeof(void*), iold, &ign);
                        claim_internal_patch(&ivt[14], sizeof(void*), PatchKind::pointer, "cursor mode settle", &orig_acc);
                        cinput_vtable = ivt;
                    }
                } else {
                    cinput_vtable = ivt;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    game_mouse_active = level_running() && !cursor_on && !game_ui_active() && !screen_open(not_loading) &&
                        !(screen_open(is_loading) && loading_progress() >= 0);
    return nullptr;
}

void apply_cursor() {
    const bool want = cursor_requests.active();
    if (want == cursor_on || !client_object || !original_deactivate) return;
    cursor_on = want;
    if (want) {
        // Release what is held for play (e.g. +attack from a held mouse button) and the mouse itself.
        game_mouse_active = false;
        original_deactivate(client_object, nullptr);
        unpark_pointer();
        sync_native_cursor_visibility(!pointer_hidden());
        logf("input: cursor mode on");
    } else {
        sync_native_cursor_visibility(false);
        park_pointer();
        arm_mouse_settle();
        reset_cinput_mouse();
        if (update_mouse) update_mouse(1); // takes the mouse back unless a game screen needs it
        reset_cinput_mouse();
        logf("input: cursor mode off");
    }
}

// The main thread's largest visible window (the game's), cached while it stays valid.
HWND cached_window = nullptr;
HWND game_window() {
    if (cached_window && IsWindow(cached_window) && IsWindowVisible(cached_window)) return cached_window;
    struct Find { HWND best; LONG area; } f = {nullptr, 0};
    EnumThreadWindows(main_thread, [](HWND w, LPARAM p) -> BOOL {
        auto* find = reinterpret_cast<Find*>(p);
        RECT r = {};
        if (!IsWindowVisible(w) || !GetClientRect(w, &r)) return TRUE;
        const LONG area = (r.right - r.left) * (r.bottom - r.top);
        if (area > find->area) { find->area = area; find->best = w; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&f));
    cached_window = f.best;
    return f.best;
}
}

bool mouse_button_message(unsigned message, std::uintptr_t wparam, int& button, bool& down) {
    const int side = ((wparam >> 16) & 0xFFFF) == XBUTTON2 ? 4 : 3;
    switch (message) {
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: button = 0; down = true; return true;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: button = 1; down = true; return true;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: button = 2; down = true; return true;
    case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: button = side; down = true; return true;
    case WM_LBUTTONUP: button = 0; down = false; return true;
    case WM_RBUTTONUP: button = 1; down = false; return true;
    case WM_MBUTTONUP: button = 2; down = false; return true;
    case WM_XBUTTONUP: button = side; down = false; return true;
    default: return false;
    }
}

int key_from_name(const char* name) {
    if (!name || !*name) return -1;
    if (!name[1]) {
        unsigned char c = static_cast<unsigned char>(name[0]);
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c + 32);
        return c > 0x20 && c < 0x7f ? c : -1;
    }
    for (const auto& k : key_names) if (same_name(name, k.name)) return k.key;
    // "KEY<n>": how BLSE reports keys without a name (key_payload).
    if ((name[0] == 'K' || name[0] == 'k') && (name[1] == 'E' || name[1] == 'e') && (name[2] == 'Y' || name[2] == 'y') && name[3]) {
        int n = 0;
        for (const char* p = name + 3; *p; ++p) {
            if (*p < '0' || *p > '9' || n > 25) return -1;
            n = n * 10 + (*p - '0');
        }
        return n < key_count ? n : -1;
    }
    return -1;
}

const char* key_name(int key) {
    for (const auto& k : key_names) if (k.key == key) return k.name;
    if (key > 0x20 && key < 0x7f && !(key >= 'A' && key <= 'Z')) {
        single_names[key][0] = static_cast<char>(key);
        return single_names[key];
    }
    return nullptr;
}

void KeyBlocks::set(Owner owner, int key, bool blocked) {
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->owner != owner || it->key != key) continue;
        if (!blocked) entries_.erase(it);
        return;
    }
    if (blocked) entries_.push_back({owner, key});
}
void KeyBlocks::remove_owner(Owner owner) {
    for (auto it = entries_.begin(); it != entries_.end();) it = it->owner == owner ? entries_.erase(it) : it + 1;
}
bool KeyBlocks::blocked(int key) const {
    for (const auto& e : entries_) if (e.key == key) return true;
    return false;
}

std::vector<int> KeyBlocks::keys_for(Owner owner) const {
    std::vector<int> out;
    for (const auto& e : entries_) if (e.owner == owner) out.push_back(e.key);
    return out;
}
KeyBlocks& key_blocks() {
    static KeyBlocks blocks;
    return blocks;
}
KeyBlocks& terminal_key_blocks() {
    static KeyBlocks blocks;
    return blocks;
}
KeyBlocks& menu_key_blocks() {
    static KeyBlocks blocks;
    return blocks;
}

void CursorRequests::set(Owner owner, bool on) {
    for (auto it = owners_.begin(); it != owners_.end(); ++it) {
        if (*it != owner) continue;
        if (!on) owners_.erase(it);
        return;
    }
    if (on) owners_.push_back(owner);
}
void CursorRequests::set_pointer(Owner owner, bool shown) {
    for (auto it = no_pointer_.begin(); it != no_pointer_.end(); ++it) {
        if (*it != owner) continue;
        if (shown) no_pointer_.erase(it);
        return;
    }
    if (!shown) no_pointer_.push_back(owner);
}
bool CursorRequests::pointer_shown() const {
    for (Owner o : owners_) {
        bool hidden = false;
        for (Owner h : no_pointer_) if (h == o) { hidden = true; break; }
        if (!hidden) return true;
    }
    return false;
}
void CursorRequests::remove_owner(Owner owner) { set(owner, false); set_pointer(owner, true); }

const char* input_context(int key) {
    if (screen_open(is_console)) return "console";
    if (!level_running() || screen_open(screen_blocks_play) || game_ui_active()) return "menu";
    return cursor_on && is_mouse_key(key) ? "cursor" : "game";
}

std::string key_payload(int key, const char* context) {
    const char* name = key_name(key);
    char unnamed[16];
    if (!name) { sprintf_s(unnamed, "KEY%d", key); name = unnamed; }
    std::string s(name);
    s.push_back('\0');
    s += context ? context : "";
    return s;
}

std::string click_payload(const char* id, int button, float x, float y, const char* owner) {
    char numbers[64];
    sprintf_s(numbers, "%.4f", x);
    std::string s(id ? id : "");
    s.push_back('\0');
    const char* name = key_name(button);
    s += name ? name : "";
    s.push_back('\0');
    s += numbers;
    s.push_back('\0');
    sprintf_s(numbers, "%.4f", y);
    s += numbers;
    s.push_back('\0');
    s += owner ? owner : "";
    return s;
}

InputResult install_input(const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    log_fn = log;
    input_tried = true;
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    const auto engine = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"engine.dll"));
    if (!engine) return {false, "engine.dll is not loaded"};
    bus = &message_bus;
    main_thread = thread;
    if (!key_hook || engine != engine_base || !jumps_to_hook(engine)) { // first start, or engine.dll was loaded again
        if (engine != engine_base) { key_hook = nullptr; keydown = nullptr; keybindings = nullptr; } // the old engine's
        auto* hook = new InlineHook(); // never freed: the engine may be inside the trampoline
        const HookResult r = hook->install(reinterpret_cast<void*>(engine + rva_key_event), key_event_prologue, sizeof(key_event_prologue),
                                           reinterpret_cast<void*>(&hook_key_event));
        if (r != HookResult::installed) return {false, describe(r)};
        key_hook = hook;
        engine_base = engine;
        keydown = reinterpret_cast<volatile int*>(engine + rva_keydown);
        keybindings = reinterpret_cast<char**>(engine + rva_keybindings);
        // The engine's mouse update reads the client pointer with an absolute address; check it.
        const auto* update = reinterpret_cast<const unsigned char*>(engine + rva_update_mouse);
        std::uint32_t operand = 0;
        std::memcpy(&operand, update + 1, 4);
        update_mouse = update[0] == 0xA1 && operand == engine + rva_client ? reinterpret_cast<UpdateMouseFn>(engine + rva_update_mouse) : nullptr;
        std::memset(consumed, 0, sizeof(consumed));
        std::memset(held, 0, sizeof(held));
        std::memset(menu_typed, 0, sizeof(menu_typed));
        std::memset(terminal_blocked_char, 0, sizeof(terminal_blocked_char));
        std::memset(pending_tap, 0, sizeof(pending_tap));
        pending_tap_count = 0;
        std::memset(sim_held, 0, sizeof(sim_held));
        for (auto& c : control_command) c.clear();
        // Mouse movement: engine.dll's SetCursorPos (b0.5.34).
        if (void* p = patch_import(reinterpret_cast<HMODULE>(engine), "USER32.dll", "SetCursorPos",
                                   reinterpret_cast<void*>(&hook_set_cursor_pos), "mouse movement"))
            original_set_cursor_pos = reinterpret_cast<SetCursorPosFn>(p);
        else if (!original_set_cursor_pos)
            logf("input: mouse movement is not reported while the game looks around (engine.dll's SetCursorPos import differs)");
        mouse_known = false;
        // Optional: keys while the game menu is open.
        const auto checks_global = [&](std::uint32_t rva, std::uint32_t global) {
            const auto* code = reinterpret_cast<const unsigned char*>(engine + rva);
            std::uint32_t operand = 0;
            std::memcpy(&operand, code + 2, 4);
            return code[0] == 0x8B && code[1] == 0x0D && operand == engine + global && code[6] == 0x85 && code[7] == 0xC9;
        };
        ui_active_a = ui_active_b = nullptr;
        if (checks_global(rva_ui_a, rva_ui_a_global) && checks_global(rva_ui_b, rva_ui_b_global)) {
            auto* d = new InlineHook(); // never freed, like the key hook
            const HookResult dr = d->install(reinterpret_cast<void*>(engine + rva_dispatch), dispatch_prologue, sizeof(dispatch_prologue),
                                             reinterpret_cast<void*>(&hook_dispatch));
            if (dr == HookResult::installed) {
                dispatch_hook = d;
                ui_active_a = reinterpret_cast<UiCheckFn>(engine + rva_ui_a);
                ui_active_b = reinterpret_cast<UiCheckFn>(engine + rva_ui_b);
            } else logf("input: keys in the game menu are not reported (%s)", describe(dr));
        } else logf("input: keys in the game menu are not reported (engine code differs)");
    }
    client_object = nullptr; // checked again (the client may have been reloaded) at the next tick
    mouse_settle_frames = 0;
    mouse_settle_until = 0;
    allow_internal_recenter = false;
    cursor_requests.clear(); // an engine start ends cursor mode
    cursor_on = false;
    game_mouse_active = false;
    cursor_checked = false;
    hook_ui_set_cursor();
    if (!level_hooked) {
        level_hooked = true;
        const Subscription sub = message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, [](const char*, const void*, std::size_t, void*) {
            game_mouse_active = false;
            reset_cursor_mode();
            // Text entry ends with the level too (the cursor to click elsewhere is gone).
            HudOverlay& hud = hud_overlay();
            if (const HudElement* f = hud.focused()) {
                const HudElement copy = *f;
                hud.clear_focus();
                try { publish_text(BLSE_MSG_HUD_TEXT_CANCEL, copy); } catch (...) {}
            }
        }, nullptr);
        if (!sub) logf("input: internal error: could not watch level shutdowns (cursor mode will not end at level changes)");
    }
    if (!custom_cursor_path.empty()) {
        hook_ui_set_cursor();
        custom_cursor_last_try = 0;
        ensure_custom_cursor_loaded();
        if (custom_cursor && !pointer_hidden() && (cursor_on || !level_running() || screen_open(not_loading) || game_ui_active())) {
            ::SetCursor(custom_cursor);
        }
    }
    return {true, "key events, key state, bindings, blocking and simulated presses; cursor mode is checked once the client is ready"};
}

bool input_pending() { return !input_tried; }
bool input_available() { return key_hook != nullptr && keydown != nullptr; }
bool cursor_available() { return client_object != nullptr && original_deactivate != nullptr; }

namespace {
bool mirrored_keys[key_count] = {};
std::string mirrored_controls[key_count];
std::string mirrored_bindings[key_count];
bool has_mirrored_bindings = false;
bool world_cursor_watch_wanted = false;
bool world_cursor_watch_sent = false;
bool screen_cursor_watch = false;
float mirrored_cursor_x = 0.0f, mirrored_cursor_y = 0.0f;
bool has_mirrored_cursor = false;
float last_sent_cursor_x = -99.0f, last_sent_cursor_y = -99.0f;
bool input_split_wired = false;
bool world_cursor_on = false;
bool world_cursor_pointer = true;
bool remote_cursor_pending = false;
bool remote_cursor_pending_pointer = true;

enum : std::uint8_t {
    input_op_cursor = 1,
    input_op_block_key = 2,
    input_op_clear_blocks = 3,
    input_op_press_key = 4,
    input_op_owner_gone = 5,
    input_op_cursor_image = 6,
    input_op_bindings = 7,
    input_op_cursor_watch = 8,
    input_op_cursor_pos = 9,
};

void send_world_cursor() {
    if (split_role() != split_world || !split_linked()) return;
    LinkWriter w;
    w.u8(input_op_cursor);
    w.u8(world_cursor_on ? 1u : 0u);
    w.u8(world_cursor_pointer ? 1u : 0u);
    split_bridge_send("input", w);
}

void request_cursor_watch() {
    if (split_role() != split_world) return;
    world_cursor_watch_wanted = true;
    if (!world_cursor_watch_sent && split_linked()) {
        LinkWriter w;
        w.u8(input_op_cursor_watch);
        if (split_bridge_send("input", w)) world_cursor_watch_sent = true;
    }
}

void send_cursor_pos_if_changed() {
    if (split_role() != split_screen || !split_linked() || !screen_cursor_watch) return;
    float x = 0.0f, y = 0.0f;
    if (!cursor_position(x, y)) return;
    if (std::fabs(x - last_sent_cursor_x) < 0.0002f && std::fabs(y - last_sent_cursor_y) < 0.0002f) return;
    LinkWriter w;
    w.u8(input_op_cursor_pos);
    w.f32(x);
    w.f32(y);
    if (split_bridge_send("input", w)) {
        last_sent_cursor_x = x;
        last_sent_cursor_y = y;
    }
}
}

void input_set_mirrored_key(int key, bool down) {
    if (key >= 0 && key < key_count) mirrored_keys[key] = down;
}

void input_set_mirrored_control(int key, const char* command) {
    if (key < 0 || key >= key_count) return;
    if (command && *command) mirrored_controls[key] = command;
    else mirrored_controls[key].clear();
}

void input_clear_mirrored_keys() {
    std::memset(mirrored_keys, 0, sizeof(mirrored_keys));
    for (int k = 0; k < key_count; ++k) mirrored_controls[k].clear();
}

std::vector<int> input_held_keys() {
    std::vector<int> out;
    if (!input_available()) return out;
    for (int k = 0; k < key_count; ++k)
        if (held[k] || keydown[k]) out.push_back(k);
    return out;
}

std::vector<std::pair<int, std::string>> input_active_controls() {
    std::vector<std::pair<int, std::string>> out;
    if (!input_available()) return out;
    for (int k = 0; k < key_count; ++k)
        if (!control_command[k].empty()) out.emplace_back(k, control_command[k]);
    return out;
}

int key_state(int key) {
    if (split_role() == split_world) {
        if (key < 0 || key >= key_count || !split_linked()) return -1;
        split_bridge_request_key_mirror();
        return mirrored_keys[key] ? 1 : 0;
    }
    if (!input_available() || key < 0 || key >= key_count) return -1;
    return held[key] || keydown[key] ? 1 : 0;
}

bool key_binding(int key, std::string& out) {
    out.clear();
    if (split_role() == split_world) {
        if (key < 0 || key >= key_count || !split_linked()) return false;
        out = mirrored_bindings[key];
        return true;
    }
    if (!input_available() || key < 0 || key >= key_count) return false;
    __try {
        const char* b = keybindings[key];
        if (b) for (std::size_t i = 0; b[i] && i < 1024; ++i) out.push_back(b[i]);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

namespace {
int scan_bound_keys_raw(const char* command, int* out, int cap) {
    int n = 0;
    __try {
        for (int k = 0; k < key_count; ++k) {
            const char* b = keybindings[k];
            if (b && *b && same_name(b, command)) {
                if (n < cap) out[n++] = k;
                if (n == cap) break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}
}

int first_key_bound_to(const char* command) {
    if (!command || !*command) return -1;
    if (split_role() == split_world) {
        if (!split_linked()) return -1;
        for (int k = 0; k < key_count; ++k)
            if (!mirrored_bindings[k].empty() && same_name(mirrored_bindings[k].c_str(), command)) return k;
        return -1;
    }
    if (!input_available()) return -1;
    int key = -1;
    return scan_bound_keys_raw(command, &key, 1) > 0 ? key : -1;
}

std::vector<int> keys_bound_to(const char* command) {
    std::vector<int> keys;
    if (!command || !*command) return keys;
    if (split_role() == split_world) {
        if (!split_linked()) return keys;
        for (int k = 0; k < key_count; ++k)
            if (!mirrored_bindings[k].empty() && same_name(mirrored_bindings[k].c_str(), command)) keys.push_back(k);
        return keys;
    }
    if (!input_available()) return keys;
    int found[key_count];
    const int n = scan_bound_keys_raw(command, found, key_count);
    keys.assign(found, found + n);
    return keys;
}

namespace {
void publish_simulated(int key, bool down, Owner owner) {
    if (!bus || (!bus->subscriber_count(BLSE_MSG_KEY_SIMULATED) && !split_wanted(BLSE_MSG_KEY_SIMULATED))) return;
    try {
        std::string s = key_payload(key, down ? "down" : "up");
        s.push_back('\0');
        s += owner_label(owner);
        publish(BLSE_MSG_KEY_SIMULATED, s);
    } catch (...) {}
}
}

bool press_key(int key, int mode, Owner owner) {
    if (split_role() == split_world && owner == python_owner) {
        if (key < 0 || key >= key_count || mode < 0 || mode > 2 || !split_linked()) return false;
        LinkWriter w;
        w.u8(input_op_press_key);
        w.i16(static_cast<std::int16_t>(key));
        w.u8(static_cast<std::uint8_t>(mode));
        return split_bridge_send("input", w);
    }
    const KeyEventFn original = original_key_event();
    if (!original || key < 0 || key >= key_count || mode < 0 || mode > 2 || GetCurrentThreadId() != main_thread) return false;
    if (mode == 0) {
        set_pending_tap(key, 0);
        sim_held[key] = false;
        original(key, 0);
        publish_simulated(key, false, owner);
        return true;
    }
    original(key, 1);
    set_pending_tap(key, mode == 2 ? 2 : 0); // released at the second safe point: after a whole game frame
    sim_held[key] = mode == 1;
    tap_owner[key] = owner;
    publish_simulated(key, true, owner);
    return true;
}

void input_tick(bool game_frame) {
    if (!input_available() || GetCurrentThreadId() != main_thread) return;
    if (!cursor_checked) {
        const char* problem = install_cursor(engine_base);
        if (!problem) { cursor_checked = true; hook_ui_set_cursor(); logf("input: cursor mode available"); }
        else if (std::strcmp(problem, "the client interface is not set yet") != 0) {
            cursor_checked = true;
            client_object = nullptr;
            logf("input: cursor mode unavailable: %s", problem);
        }
    }
    // Mouse capture changes only at game frames and on request, not while the surface paints.
    if (game_frame) {
        // A mod's window over play takes the mouse. The game frees it only for its own screens: the view
        // would turn behind the window and a click on its button would fire the weapon.
        const bool window = level_running() && mod_window_shown();
        cursor_requests.set(internal_owner, window);
        apply_cursor();
        mod_window_pointer(window);
        apply_pointer();
        try { update_hover(); } catch (...) {}
    } else if (hud_overlay().menus_only() || (!hover_id.empty() && !cursor_on)) {
        // 0.8: menus (the main menu has no game frames, a game screen pauses them): hover at painted
        // frames, and its end once the menu closes.
        try { update_hover(); } catch (...) {}
    }
    if (!game_frame) {
        const bool barter_active = barter_overlay_active();
        const bool ui_active = game_ui_active();
        const bool ptr_hidden = pointer_hidden();
        const bool ptr_blocked = screen_open(pointer_blocks_hide);
        if (!custom_cursor_path.empty()) {
            hook_ui_set_cursor();
            HCURSOR prev_cursor = custom_cursor;
            ensure_custom_cursor_loaded();
            if (custom_cursor && custom_cursor != prev_cursor && !ptr_hidden &&
                !(barter_active && !cursor_on) &&
                (cursor_on || !level_running() || ptr_blocked || ui_active)) {
                ::SetCursor(custom_cursor);
                native_cursor_dirty = true;
            }
        }
        if (barter_active && !cursor_on && !ui_active && !screen_open(is_console)) {
            ::SetCursor(nullptr);
        }
        if (cursor_on && !ptr_hidden && !ptr_blocked && !ui_active) {
            const DWORD now = GetTickCount() | 1;
            if (native_cursor_dirty || cursor_ui_was_blocked || !last_cursor_sync_at || (now - last_cursor_sync_at) >= 250) {
                sync_native_cursor_visibility(true);
            }
        }
        cursor_ui_was_blocked = cursor_on && (ptr_blocked || ui_active);
        // The pointer shows (a loading screen, a menu) and the game did not say that it let go of the mouse.
        if (pointer_place.parked && !game_mouse_active && !cursor_on && !barter_active &&
            (!level_running() || ui_active || ptr_blocked))
            unpark_pointer();
        if (hud_overlay().menus_only()) poll_menu_mouse();
        else for (int i = 0; i < 3; ++i) { poll_mouse_down[i] = false; poll_mouse_pending[i] = 0; }
    }
    // Typed characters for text entry: chain the game window's procedure (once per window).
    HWND w = game_window();
    if (w && w != subclassed_window) {
        subclassed_window = w; // tried once per window
        bool known = false;
        for (int i = 0; i < chained_count; ++i) known = known || chained[i].window == w;
        if (!known && chained_count < 8) {
            const bool unicode = IsWindowUnicode(w) != FALSE;
            chained[chained_count] = {w, nullptr, unicode};
            ++chained_count; // listed before the swap: messages may arrive during it
            const LONG_PTR proc = reinterpret_cast<LONG_PTR>(&text_window_proc);
            const LONG_PTR old = unicode ? GetWindowLongPtrW(w, GWLP_WNDPROC) : GetWindowLongPtrA(w, GWLP_WNDPROC);
            chained[chained_count - 1].previous = reinterpret_cast<WNDPROC>(old);
            if (old && (unicode ? SetWindowLongPtrW(w, GWLP_WNDPROC, proc) : SetWindowLongPtrA(w, GWLP_WNDPROC, proc)))
                logf("input: text entry ready (%s window)", unicode ? "Unicode" : "ANSI");
            else logf("input: text entry unavailable (the game window procedure could not be chained)");
        }
    }
    if (pending_tap_count > 0) {
        const KeyEventFn original = original_key_event();
        const bool can_release = game_frame || !level_running() || screen_open() || game_ui_active();
        if (can_release) {
            for (int k = 0; k < key_count; ++k) {
                if (!pending_tap[k]) continue;
                // Without a running level (or while paused in a menu/screen) there are no game frames;
                // painted frames release the tap so simulated keys never stay stuck down.
                set_pending_tap(k, pending_tap[k] - 1);
                if (!pending_tap[k]) {
                    original(k, 0);
                    publish_simulated(k, false, tap_owner[k]);
                }
            }
        }
    }
    // Dragging in a focused input selects text (b0.5.36).
    if (!drag_id.empty()) {
        HudOverlay& hud = hud_overlay();
        const HudElement* f = hud.focused();
        float x = 0, y = 0;
        if (!held[key_mouse1] || !cursor_on || !f || f->owner != drag_owner || f->id != drag_id) drag_id.clear();
        else if (!game_frame && cursor_position(x, y)) hud.click_at(x, y, true);
    }
    // Mouse movement: sampled at every tick, reported at most once per painted frame.
    if (remote_cursor_pending && split_role() == split_screen && split_linked() && level_running()) {
        if (set_cursor_mode(remote_python_owner, true)) {
            set_cursor_pointer(remote_python_owner, remote_cursor_pending_pointer);
            remote_cursor_pending = false;
        }
    }
    if (!game_frame) send_cursor_pos_if_changed();
    if (mouse_move_wanted()) {
        sample_mouse();
        if (!game_frame && (mouse_dx || mouse_dy)) {
            const long dx = mouse_dx, dy = mouse_dy;
            mouse_dx = mouse_dy = 0;
            if (w && game_in_front(w)) {
                try {
                    float x = 0, y = 0;
                    cursor_position(x, y);
                    char text[96];
                    const int n = sprintf_s(text, "%ld%c%ld%c%.4f%c%.4f%c%s", dx, 0, dy, 0, static_cast<double>(x), 0, static_cast<double>(y), 0,
                                            input_context(key_mouse1));
                    if (n > 0) publish_raw(BLSE_MSG_MOUSE_MOVE, text, static_cast<std::size_t>(n));
                    if (!mouse_logged) {
                        mouse_logged = true;
                        logf("input: first mouse movement reported (%ld, %ld)", dx, dy);
                    }
                } catch (...) {}
            }
        }
    } else if (mouse_known || mouse_dx || mouse_dy) {
        mouse_known = false;
        mouse_dx = mouse_dy = 0;
    }
}

bool set_cursor_mode(Owner owner, bool on) {
    if (split_role() == split_world && owner == python_owner) {
        if (on && !world_level_running()) return false;
        world_cursor_on = on;
        if (on) request_cursor_watch();
        send_world_cursor();
        return true;
    }
    if (!cursor_available() || GetCurrentThreadId() != main_thread) return false;
    if (on && !level_running()) return false;
    cursor_requests.set(owner, on);
    apply_cursor();
    apply_pointer();
    return true;
}

bool cursor_mode() { return split_role() == split_world ? world_cursor_on : cursor_on; }

bool set_cursor_pointer(Owner owner, bool shown) {
    if (split_role() == split_world && owner == python_owner) {
        world_cursor_pointer = shown;
        send_world_cursor();
        return true;
    }
    if (!cursor_available() || GetCurrentThreadId() != main_thread) return false;
    cursor_requests.set_pointer(owner, shown);
    apply_pointer();
    return true;
}

bool cursor_pointer_shown() { return split_role() == split_world ? (world_cursor_on && world_cursor_pointer) : (cursor_on && cursor_requests.pointer_shown()); }

bool native_cursor_showing() {
    if (GetCurrentThreadId() == main_thread && !native_cursor_dirty && last_cursor_sync_at != 0) {
        const DWORD now = GetTickCount() | 1;
        if ((now - last_cursor_sync_at) < 250) return native_cursor_is_visible;
    }
    CURSORINFO info = {};
    info.cbSize = sizeof(info);
    const bool showing = GetCursorInfo(&info) && (info.flags & CURSOR_SHOWING) && info.hCursor;
    if (GetCurrentThreadId() == main_thread) {
        native_cursor_is_visible = showing;
        native_cursor_dirty = false;
        last_cursor_sync_at = GetTickCount() | 1;
    }
    return showing;
}

HCURSOR create_cursor_from_cur_bytes(const void* data, std::size_t size, int target_px) {
    if (!data || size < 22) return nullptr;
    const auto* b = static_cast<const unsigned char*>(data);
    const std::uint16_t reserved = static_cast<std::uint16_t>(b[0] | (b[1] << 8));
    const std::uint16_t type = static_cast<std::uint16_t>(b[2] | (b[3] << 8));
    const std::uint16_t count = static_cast<std::uint16_t>(b[4] | (b[5] << 8));
    if (reserved != 0 || type != 2 || count == 0 || size < 6u + 16u * count) return nullptr;
    int best_idx = -1;
    int best_diff = 1 << 30;
    for (int i = 0; i < count; ++i) {
        const unsigned char* e = b + 6 + i * 16;
        const int w = e[0] ? e[0] : 256;
        const std::uint32_t res_bytes = *reinterpret_cast<const std::uint32_t*>(e + 8);
        const std::uint32_t res_off = *reinterpret_cast<const std::uint32_t*>(e + 12);
        if (res_bytes < 40 || res_off > size || res_bytes > size - res_off) continue;
        const int diff = (w >= target_px) ? (w - target_px) : ((target_px - w) * 2);
        if (diff < best_diff) {
            best_diff = diff;
            best_idx = i;
        }
    }
    if (best_idx < 0) return nullptr;
    const unsigned char* e = b + 6 + best_idx * 16;
    const int ew = e[0] ? e[0] : 256;
    const int eh = e[1] ? e[1] : 256;
    const std::uint16_t hx = static_cast<std::uint16_t>(e[4] | (e[5] << 8));
    const std::uint16_t hy = static_cast<std::uint16_t>(e[6] | (e[7] << 8));
    const std::uint32_t res_bytes = *reinterpret_cast<const std::uint32_t*>(e + 8);
    const std::uint32_t res_off = *reinterpret_cast<const std::uint32_t*>(e + 12);
    // Win32 RT_CURSOR resource buffer = 4-byte LOCALHEADER {WORD hx, WORD hy} + DIB bytes
    std::vector<BYTE> buf(4u + res_bytes);
    buf[0] = static_cast<BYTE>(hx & 0xFF);
    buf[1] = static_cast<BYTE>((hx >> 8) & 0xFF);
    buf[2] = static_cast<BYTE>(hy & 0xFF);
    buf[3] = static_cast<BYTE>((hy >> 8) & 0xFF);
    std::memcpy(buf.data() + 4, b + res_off, res_bytes);
    return reinterpret_cast<HCURSOR>(
        CreateIconFromResourceEx(buf.data(), static_cast<DWORD>(buf.size()), FALSE, 0x00030000, ew, eh, LR_DEFAULTCOLOR));
}

bool set_cursor_image(Owner owner, const char* path) {
    if (split_role() == split_world && owner == python_owner) {
        custom_cursor_owner = (path && *path) ? owner : 0;
        custom_cursor_path = (path && *path) ? path : "";
        if (split_linked()) {
            LinkWriter w;
            w.u8(input_op_cursor_image);
            w.str(custom_cursor_path);
            split_bridge_send("input", w);
        }
        return true;
    }
    if (split_refuse_window_feature("custom cursor", "this is the world process of the split; the window lives in the game window's process")) return false;
    if (main_thread != 0 && GetCurrentThreadId() != main_thread) return false;
    if (!path || !*path) {
        if (custom_cursor_owner == owner || owner == 0) {
            custom_cursor_owner = 0;
            custom_cursor_path.clear();
            destroy_custom_cursor();
            native_cursor_dirty = true;
            if (main_thread != 0 && !pointer_hidden() && (cursor_on || !level_running() || screen_open(not_loading) || game_ui_active())) {
                ::SetCursor(LoadCursor(nullptr, IDC_ARROW));
            }
        }
        return true;
    }
    unsigned char first[4];
    unsigned total = 0;
    if (main_thread != 0 && read_game_file_start("scripts/titles.txt", first, sizeof(first), total) > 0) { // the game's files can be read by now
        std::string bytes;
        HCURSOR probe = nullptr;
        const bool found = read_game_file(path, bytes, 512 * 1024) && !bytes.empty();
        if (found) probe = create_cursor_from_cur_bytes(bytes.data(), bytes.size(), desired_cursor_px());
        if (!probe) { // the pointer in use (another mod's too) stays
            if (log_fn) {
                char line[400];
                sprintf_s(line, "hud_cursor_image: %.260s %s", path, found ? "is not a Windows cursor (.cur)" : "not found");
                log_fn(line);
            }
            return false;
        }
        DestroyCursor(probe);
    }
    custom_cursor_owner = owner;
    custom_cursor_path = path;
    destroy_custom_cursor();
    native_cursor_dirty = true;
    if (main_thread != 0) {
        hook_ui_set_cursor();
        ensure_custom_cursor_loaded();
        if (custom_cursor && !pointer_hidden() && (cursor_on || !level_running() || screen_open(not_loading) || game_ui_active())) {
            ::SetCursor(custom_cursor);
        }
    }
    return true;
}

bool control_active(const char* command) {
    if (!command || !*command) return false;
    if (split_role() == split_world) {
        if (!split_linked()) return false;
        split_bridge_request_key_mirror();
        for (int k = 0; k < key_count; ++k) {
            if (!mirrored_controls[k].empty() && !_stricmp(mirrored_controls[k].c_str(), command)) return true;
        }
        return false;
    }
    for (const auto& c : control_command) if (!c.empty() && !_stricmp(c.c_str(), command)) return true;
    return false;
}

bool game_ui_active() {
    if (!ui_active_a || GetCurrentThreadId() != main_thread) return false;
    __try { return ui_active_a() != 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool cursor_position(float& x, float& y) {
    if (split_role() == split_world) {
        if (!split_linked()) return false;
        request_cursor_watch();
        if (!has_mirrored_cursor) return false;
        x = mirrored_cursor_x;
        y = mirrored_cursor_y;
        return true;
    }
    HWND w = game_window();
    POINT p = {};
    RECT r = {};
    if (!w || !GetCursorPos(&p) || !ScreenToClient(w, &p) || !GetClientRect(w, &r) || r.right <= 0 || r.bottom <= 0) return false;
    x = static_cast<float>(p.x) / static_cast<float>(r.right);
    y = static_cast<float>(p.y) / static_cast<float>(r.bottom);
    return true;
}

// Both may run inside game code (level shutdown, a plugin being disabled after a crash): the mouse is
// taken back at the next game frame.
void reset_cursor_mode() {
    cursor_requests.clear();
    remote_cursor_pending = false;
    remote_cursor_pending_pointer = true;
    if (split_role() == split_world && world_cursor_on) {
        world_cursor_on = false;
        send_world_cursor();
    }
}

void remove_input_owner(Owner owner) {
    key_blocks().remove_owner(owner);
    terminal_key_blocks().remove_owner(owner);
    menu_key_blocks().remove_owner(owner);
    cursor_requests.remove_owner(owner);
    if (custom_cursor_owner == owner && owner != 0) {
        custom_cursor_owner = 0;
        custom_cursor_path.clear();
        destroy_custom_cursor();
    }
    if (split_role() == split_world && owner == python_owner) {
        world_cursor_on = false;
        world_cursor_pointer = true;
        if (split_linked()) {
            LinkWriter w;
            w.u8(input_op_owner_gone);
            split_bridge_send("input", w);
        }
        return;
    }
    // Keys it held down are released at the next safe point (a disabled plugin or a restarted
    // script can no longer release them).
    for (int k = 0; k < key_count; ++k)
        if (sim_held[k] && tap_owner[k] == owner) { sim_held[k] = false; set_pending_tap(k, 1); }
}

void input_engine_restart(bool engine_reloaded) {
    // client.dll (always loaded again): no call into the old client object; install_input resets
    // cursor_checked, so the new client is looked at only once it is ready.
    sync_native_cursor_visibility(false);
    cached_cursor_px = 0;
    cached_cursor_px_at = 0;
    cursor_ui_was_blocked = false;
    std::memset(routed_button, 0, sizeof(routed_button));
    client_object = nullptr;
    g_input_ptr = nullptr;
    cinput_vtable = nullptr;
    original_accumulate_mouse = nullptr;
    cinput_reset_mouse = nullptr;
    // vgui2.dll and vguimatsurface.dll come with client.dll and are loaded again with it, also where
    // engine.dll stays (Steam): install_input hooks the new copies.
    original_set_cursor_vgui = original_set_cursor_surface = nullptr;
    original_set_cursor_pos_vgui = original_set_cursor_pos_surface = nullptr;
    original_show_cursor_vgui = original_show_cursor_surface = nullptr;
    std::memset(console_swallowed, 0, sizeof(console_swallowed));
    console_suppress_char_until = 0;
    cursor_requests.clear();
    cursor_on = false;
    game_mouse_active = false;
    cursor_checked = true;
    drag_id.clear();
    world_cursor_watch_wanted = false;
    world_cursor_watch_sent = false;
    screen_cursor_watch = false;
    has_mirrored_cursor = false;
    has_mirrored_bindings = false;
    remote_cursor_pending = false;
    remote_cursor_pending_pointer = true;
    for (int k = 0; k < key_count; ++k) {
        mirrored_bindings[k].clear();
        mirrored_controls[k].clear();
    }
    if (!engine_reloaded) return;
    // engine.dll loaded again: its old copy is gone (or another DLL is at its address). Nothing is
    // written; install_input hooks the new copy (key_hook null makes it install again).
    key_hook = nullptr; // never freed, like every hook
    input_tried = false; // scripts run again before install_input: their key blocks are taken as at the first start
    dispatch_hook = nullptr;
    keydown = nullptr;
    keybindings = nullptr;
    update_mouse = nullptr;
    ui_active_a = ui_active_b = nullptr;
    engine_base = 0;
#ifdef BLSE_OFFLINE_TESTS
    test_key_event = nullptr;
#endif
    std::memset(pending_tap, 0, sizeof(pending_tap)); // pressed in the old engine; the new one starts with all keys up
    pending_tap_count = 0;
    std::memset(sim_held, 0, sizeof(sim_held));
    std::memset(consumed, 0, sizeof(consumed));
    std::memset(held, 0, sizeof(held));
    std::memset(menu_typed, 0, sizeof(menu_typed));
    std::memset(terminal_blocked_char, 0, sizeof(terminal_blocked_char));
    for (auto& c : control_command) c.clear();
}

// ================================================================ 0.8: split-link input bridge
namespace {
void send_input_snapshot_impl(bool clear_first) {
    if (split_role() != split_world || !split_linked()) return;
    if (clear_first) {
        LinkWriter wc;
        wc.u8(input_op_owner_gone);
        split_bridge_send("input", wc);
    }
    if (world_cursor_on || !world_cursor_pointer) send_world_cursor();
    auto replay_blocks = [](int kind, const KeyBlocks& kb) {
        for (int k : kb.keys_for(python_owner)) {
            LinkWriter w;
            w.u8(input_op_block_key);
            w.u8(static_cast<std::uint8_t>(kind));
            w.i16(static_cast<std::int16_t>(k));
            w.u8(1u);
            split_bridge_send("input", w);
        }
    };
    replay_blocks(0, key_blocks());
    replay_blocks(1, terminal_key_blocks());
    replay_blocks(2, menu_key_blocks());
    if (custom_cursor_owner == python_owner && !custom_cursor_path.empty()) {
        LinkWriter w;
        w.u8(input_op_cursor_image);
        w.str(custom_cursor_path);
        split_bridge_send("input", w);
    }
    if (world_cursor_watch_wanted && !world_cursor_watch_sent) {
        LinkWriter w;
        w.u8(input_op_cursor_watch);
        if (split_bridge_send("input", w)) world_cursor_watch_sent = true;
    }
}

void on_input_link_msg(LinkReader& r) {
    const std::uint8_t op = r.u8();
    if (!r.ok()) return;
    if (split_role() == split_screen) {
        switch (op) {
        case input_op_cursor: {
            const bool on = r.u8() != 0;
            const bool pointer = r.u8() != 0;
            if (!r.at_end()) return;
            const bool show_ptr = !on || pointer;
            if (on) {
                const bool applied = set_cursor_mode(remote_python_owner, true);
                remote_cursor_pending = !applied;
                remote_cursor_pending_pointer = show_ptr;
                if (applied) set_cursor_pointer(remote_python_owner, show_ptr);
            } else {
                remote_cursor_pending = false;
                remote_cursor_pending_pointer = true;
                set_cursor_mode(remote_python_owner, false);
                set_cursor_pointer(remote_python_owner, true);
            }
            break;
        }
        case input_op_block_key: {
            const std::uint8_t kind = r.u8();
            const int key = r.i16();
            const bool blocked = r.u8() != 0;
            if (!r.at_end() || key < 0 || key >= key_count) return;
            if (kind == 0) key_blocks().set(remote_python_owner, key, blocked);
            else if (kind == 1) terminal_key_blocks().set(remote_python_owner, key, blocked);
            else if (kind == 2) menu_key_blocks().set(remote_python_owner, key, blocked);
            break;
        }
        case input_op_clear_blocks: {
            const std::uint8_t kind = r.u8();
            if (!r.at_end()) return;
            key_blocks().remove_owner(remote_python_owner);
            terminal_key_blocks().remove_owner(remote_python_owner);
            if (kind != 0) menu_key_blocks().remove_owner(remote_python_owner);
            break;
        }
        case input_op_press_key: {
            const int key = r.i16();
            const int mode = r.u8();
            if (!r.at_end() || key < 0 || key >= key_count || mode < 0 || mode > 2) return;
            press_key(key, mode, remote_python_owner);
            break;
        }
        case input_op_owner_gone:
            if (!r.at_end()) return;
            remote_cursor_pending = false;
            remote_cursor_pending_pointer = true;
            remove_input_owner(remote_python_owner);
            break;
        case input_op_cursor_image: {
            const std::string path = r.str();
            if (!r.at_end()) return;
            set_cursor_image(remote_python_owner, path.empty() ? nullptr : path.c_str());
            break;
        }
        case input_op_cursor_watch:
            if (!r.at_end()) return;
            screen_cursor_watch = true;
            last_sent_cursor_x = last_sent_cursor_y = -99.0f;
            send_cursor_pos_if_changed();
            break;
        default: break;
        }
    } else if (split_role() == split_world) {
        switch (op) {
        case input_op_bindings: {
            const std::uint16_t n = r.u16();
            if (n > key_count) return;
            std::string next[key_count];
            for (std::uint16_t i = 0; i < n && r.ok(); ++i) {
                const std::uint8_t k = r.u8();
                const std::string b = r.str();
                next[k] = b;
            }
            if (!r.at_end()) return;
            for (int k = 0; k < key_count; ++k) mirrored_bindings[k] = std::move(next[k]);
            has_mirrored_bindings = true;
            break;
        }
        case input_op_cursor_pos: {
            const float x = r.f32();
            const float y = r.f32();
            if (!r.at_end()) return;
            mirrored_cursor_x = x;
            mirrored_cursor_y = y;
            has_mirrored_cursor = true;
            break;
        }
        default: break;
        }
    }
}

void on_input_link_up() {
    if (split_role() == split_world) {
        send_input_snapshot_impl(true);
    } else if (split_role() == split_screen) {
        input_bridge_sync_bindings();
    }
}

void on_input_link_down() {
    if (split_role() == split_screen) {
        screen_cursor_watch = false;
        last_sent_cursor_x = last_sent_cursor_y = -99.0f;
        remote_cursor_pending = false;
        remote_cursor_pending_pointer = true;
    } else if (split_role() == split_world) {
        world_cursor_watch_sent = false;
        has_mirrored_cursor = false;
        has_mirrored_bindings = false;
        for (int k = 0; k < key_count; ++k) mirrored_bindings[k].clear();
    }
}

void on_input_snapshot() { send_input_snapshot_impl(false); }

void on_input_drop() {
    if (split_role() == split_screen) {
        remote_cursor_pending = false;
        remote_cursor_pending_pointer = true;
        remove_input_owner(remote_python_owner);
    }
}
}

void init_input_split() {
    if (input_split_wired) return;
    input_split_wired = true;
    split_bridge_on("input", on_input_link_msg);
    split_bridge_on_link(on_input_link_up, on_input_link_down);
    split_bridge_snapshot(on_input_snapshot);
    split_bridge_on_drop(on_input_drop);
}

void input_bridge_block_key(int kind, int key, bool blocked) {
    if (split_role() != split_world || !split_linked() || key < 0 || key >= key_count) return;
    LinkWriter w;
    w.u8(input_op_block_key);
    w.u8(static_cast<std::uint8_t>(kind));
    w.i16(static_cast<std::int16_t>(key));
    w.u8(blocked ? 1u : 0u);
    split_bridge_send("input", w);
}

void input_bridge_clear_blocks(int kind) {
    if (split_role() != split_world || !split_linked()) return;
    LinkWriter w;
    w.u8(input_op_clear_blocks);
    w.u8(static_cast<std::uint8_t>(kind));
    split_bridge_send("input", w);
}

void input_bridge_sync_bindings() {
    if (split_role() != split_screen || !split_linked() || !input_available()) return;
    std::vector<std::pair<std::uint8_t, std::string>> list;
    std::string b;
    for (int k = 0; k < key_count; ++k) {
        if (key_binding(k, b) && !b.empty()) list.emplace_back(static_cast<std::uint8_t>(k), b);
    }
    LinkWriter w;
    w.u8(input_op_bindings);
    w.u16(static_cast<std::uint16_t>(list.size()));
    for (const auto& item : list) {
        w.u8(item.first);
        w.str(item.second);
    }
    split_bridge_send("input", w);
}

#ifdef BLSE_OFFLINE_TESTS
void input_test_bind(volatile int* down, char** bindings, void (__cdecl* key_event)(int, int), DWORD thread, MessageBus* message_bus) {
    static InlineHook placeholder; // input_available() needs a key hook; the calls go to `key_event`
    key_hook = &placeholder;
    test_key_event = key_event;
    keydown = down;
    keybindings = bindings;
    main_thread = thread;
    if (message_bus) bus = message_bus;
    std::memset(consumed, 0, sizeof(consumed));
    std::memset(held, 0, sizeof(held));
    std::memset(menu_typed, 0, sizeof(menu_typed));
    std::memset(terminal_blocked_char, 0, sizeof(terminal_blocked_char));
    std::memset(console_swallowed, 0, sizeof(console_swallowed));
    console_suppress_char_until = 0;
}
void input_test_key_event(int key, int down) {
    hook_key_event(key, down);
}
bool input_test_window_button(unsigned message, std::uintptr_t wparam, bool cursor) {
    const bool was = cursor_on;
    cursor_on = cursor;
    const bool used = route_cursor_button(message, wparam);
    cursor_on = was;
    return used;
}
int input_test_pending() {
    int n = 0;
    for (int k = 0; k < key_count; ++k) n += (pending_tap[k] ? 1 : 0) + (sim_held[k] ? 1 : 0);
    return n;
}
#endif
}
