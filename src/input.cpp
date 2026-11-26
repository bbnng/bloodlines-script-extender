#include "patch_registry.h"
#include "input.h"
#include "blse_api.h"
#include "game_events.h"
#include "hud_overlay.h"
#include "inline_hook.h"
#include "menus.h"
#include "plugin_manager.h"
#include "python_module.h"
#include "split_bridge.h"
#include "split_link.h"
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
int pending_tap[key_count] = {};    // simulated taps: safe points left before the release (0 = none)
Owner tap_owner[key_count] = {};    // who simulated each pending tap (b0.5.34), or holds the key down
bool sim_held[key_count] = {};      // held down by a mod's press_key(key, 'down') until it releases it
bool logged_click = false, logged_first_key = false;
int cursor_logs = 0; // clicks in cursor mode logged (b0.5.36 diagnostics)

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
BOOL WINAPI hook_set_cursor_pos(int x, int y) {
    const bool main = GetCurrentThreadId() == main_thread;
    if (main) sample_mouse();
    const BOOL ok = original_set_cursor_pos(x, y);
    if (main) {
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
CursorRequests cursor_requests;
bool cursor_on = false; // the mouse is released for the cursor
bool cursor_checked = false; // install_cursor succeeded or failed for good (per engine start)
bool level_hooked = false;
// Cursor mode is on and a mod hid the pointer (0.7). Not while the game's own UI is up (the Esc menu,
// its dialogs, the console, a game screen such as the inventory or a conversation): those need their pointer.
// The loading screen does not count: it is still listed while it fades out over the game, and
// cursor mode ends with the level anyway.
bool not_loading(const char* screen) { return std::strcmp(screen, "loading") != 0; }
bool pointer_hidden() {
    return cursor_on && !cursor_requests.pointer_shown() && GetCurrentThreadId() == main_thread && !screen_open(not_loading) &&
           !game_ui_active();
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

bool is_console(const char* screen) { return std::strcmp(screen, "console") == 0; }

// Key_Event runs from the engine's window-message processing, between frames, not inside entity or
// dialogue code, so Python subscribers are called right away (deferring would hold menu keys until
// the next level's first frame).
void publish(const char* topic, const std::string& payload) {
    if (!bus) return;
    try { bus->publish(topic, payload.data(), payload.size()); } catch (...) {}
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
    const char* name = owner == python_owner ? "python" : owner ? PluginManager::plugin_name(owner) : "";
    return name ? name : "";
}

// blse.hud_text_changed / _submit / _cancel for the focused input.
void publish_text(const char* topic, const HudElement& e) {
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

void report_click(int key) {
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

void __cdecl hook_key_event(int key, int down) {
    const KeyEventFn original = original_key_event();
    if (key < 0 || key >= key_count || GetCurrentThreadId() != main_thread) { original(key, down); return; }
    if (!down) {
        const bool was_held = held[key];
        held[key] = false;
        if (consumed[key]) consumed[key] = false; // its press never reached the game
        else original(key, down);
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
    const char* context = input_context(key);
    // b0.5.36: clicks in cursor mode, the first few, with why they go where they go.
    if (cursor_on && is_mouse_key(key) && cursor_logs < 8) {
        ++cursor_logs;
        logf("input: %s in cursor mode: %s (level %d, game screen %d, game UI %d)", key_name(key) ? key_name(key) : "?", context,
             level_running() ? 1 : 0, screen_open() ? 1 : 0, game_ui_active() ? 1 : 0);
    }
    if (!logged_first_key) { logged_first_key = true; logf("input: first key event (%s, %s)", key_name(key) ? key_name(key) : "?", context); }
    bool typing = in_play(context) && hud_overlay().focused() && !is_mouse_key(key);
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
    // b0.5.46: a key that opens a screen a mod blocks does nothing (blse.menu_blocked instead).
    bool screen_blocked = false;
    if (!typing && std::strcmp(context, "game") == 0) {
        std::string binding;
        key_binding(key, binding);
        screen_blocked = menu_key_blocked(key_name(key), binding.c_str());
    }
    consumed[key] = typing || screen_blocked || std::strcmp(context, "cursor") == 0 || (in_play(context) && key_blocks().blocked(key));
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
        if (cursor_on && down && is_mouse_key(key) && cursor_logs < 8) {
            ++cursor_logs;
            logf("input: %s in cursor mode went to the engine's UI (it is active)", key_name(key) ? key_name(key) : "?");
        }
        if (down && !held[key]) {
            held[key] = true;
            consumed[key] = false;
            publish(BLSE_MSG_KEY_DOWN, key_payload(key, screen_open(is_console) ? "console" : "menu"));
        } else if (!down && held[key]) {
            held[key] = false;
            consumed[key] = false; // a press BLSE kept from the game, released in the menu
            publish(BLSE_MSG_KEY_UP, key_payload(key, screen_open(is_console) ? "console" : "menu"));
            if (!control_command[key].empty()) { // its control ends too, or it would stay "down"
                const std::string command = control_command[key];
                control_command[key].clear();
                publish(BLSE_MSG_CONTROL_UP, control_payload(command.c_str(), key));
            }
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
LRESULT CALLBACK text_window_proc(HWND w, UINT message, WPARAM wparam, LPARAM lparam) {
    const Chained* self = nullptr;
    for (int i = 0; i < chained_count; ++i) if (chained[i].window == w) self = &chained[i];
    if (!self) return DefWindowProcW(w, message, wparam, lparam); // cannot happen: only chained windows call this
    const bool unicode_window = self->unicode;
    const WNDPROC previous_proc = self->previous;
    // Cursor mode with the pointer hidden: Windows asks for a pointer at every mouse move; none.
    if (message == WM_SETCURSOR && LOWORD(lparam) == HTCLIENT && pointer_hidden()) {
        SetCursor(nullptr);
        return TRUE;
    }
    if (message == WM_LBUTTONDOWN && cursor_on && cursor_logs < 8 && GetCurrentThreadId() == main_thread) {
        ++cursor_logs;
        logf("input: the game window got a left click in cursor mode");
    }
    if (message == WM_CHAR && GetCurrentThreadId() == main_thread && hud_overlay().focused() && in_play(input_context(0))) {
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
    return unicode_window ? CallWindowProcW(previous_proc, w, message, wparam, lparam) : CallWindowProcA(previous_proc, w, message, wparam, lparam);
}

// Hover: the clickable element under the pointer in cursor mode, reported when it changes.
std::string hover_id;
Owner hover_owner = 0;
void update_hover() {
    std::string id;
    Owner owner = 0;
    float x = 0, y = 0;
    if (cursor_on && cursor_position(x, y)) hud_overlay().hit_test(x, y, id, owner);
    if (id == hover_id && owner == hover_owner) return;
    hover_id = id;
    hover_owner = owner;
    std::string s = id;
    s.push_back('\0');
    s += owner_label(owner);
    publish(BLSE_MSG_HUD_HOVER, s);
}

// The game's UI (vgui2.dll, vguimatsurface.dll) shows the Windows pointer in cursor mode with
// USER32 SetCursor. While a mod hides the pointer, every pointer it sets becomes none.
typedef HCURSOR (WINAPI* SetCursorFn)(HCURSOR);
SetCursorFn original_set_cursor_vgui = nullptr, original_set_cursor_surface = nullptr;
HCURSOR WINAPI hook_set_cursor_vgui(HCURSOR c) {
    return (original_set_cursor_vgui ? original_set_cursor_vgui : ::SetCursor)(pointer_hidden() ? nullptr : c);
}
HCURSOR WINAPI hook_set_cursor_surface(HCURSOR c) {
    return (original_set_cursor_surface ? original_set_cursor_surface : ::SetCursor)(pointer_hidden() ? nullptr : c);
}
void hook_ui_set_cursor() {
    struct Target { const wchar_t* module; void* detour; SetCursorFn* original; };
    const Target targets[] = {
        {L"vgui2.dll", reinterpret_cast<void*>(&hook_set_cursor_vgui), &original_set_cursor_vgui},
        {L"vguimatsurface.dll", reinterpret_cast<void*>(&hook_set_cursor_surface), &original_set_cursor_surface},
    };
    for (const auto& t : targets) {
        HMODULE m = GetModuleHandleW(t.module);
        if (!m) continue;
        if (void* p = patch_import(m, "USER32.dll", "SetCursor", t.detour, "hidden cursor pointer"))
            *t.original = reinterpret_cast<SetCursorFn>(p);
    }
}
// Applies a change of the hidden state at once (Windows keeps the last pointer until something sets one).
bool pointer_was_hidden = false;
void apply_pointer() {
    const bool hidden = pointer_hidden();
    if (hidden == pointer_was_hidden) return;
    pointer_was_hidden = hidden;
    if (hidden) ::SetCursor(nullptr);
    else if (cursor_on) ::SetCursor(LoadCursor(nullptr, IDC_ARROW)); // shown again; the game's UI sets its own at the next move
    // (cursor mode off: the game takes the mouse back and needs no pointer)
}

void __fastcall hook_activate_mouse(void* self, void* edx) {
    if (cursor_on) return; // keep the mouse free while a mod shows the cursor
    original_activate(self, edx);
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
    if (vtable == client_vtable && vtable[slot_activate_mouse] == reinterpret_cast<void*>(&hook_activate_mouse)) { client_object = object; return nullptr; }
    void* activate = vtable[slot_activate_mouse];
    void* deactivate = vtable[slot_deactivate_mouse];
    if (!in_module(activate, L"client.dll") || !client_slot_matches(static_cast<unsigned char*>(activate), 0x40, 1) ||
        !client_slot_matches(static_cast<unsigned char*>(deactivate), 0x44, 0))
        return "client.dll's mouse functions differ from the analyzed ones";
    DWORD old = 0;
    if (!VirtualProtect(&vtable[slot_activate_mouse], sizeof(void*), PAGE_READWRITE, &old)) return "could not make the client vtable writable";
    original_activate = reinterpret_cast<ClientMethod>(activate);
    original_deactivate = reinterpret_cast<ClientMethod>(deactivate);
    vtable[slot_activate_mouse] = reinterpret_cast<void*>(&hook_activate_mouse);
    DWORD ignored = 0;
    VirtualProtect(&vtable[slot_activate_mouse], sizeof(void*), old, &ignored);
    claim_internal_patch(&vtable[slot_activate_mouse], sizeof(void*), PatchKind::pointer, "cursor mode", &activate);
    client_vtable = vtable;
    client_object = object;
    return nullptr;
}

void apply_cursor() {
    const bool want = cursor_requests.active();
    if (want == cursor_on || !client_object || !original_deactivate) return;
    cursor_on = want;
    if (want) {
        // Release what is held for play (e.g. +attack from a held mouse button) and the mouse itself.
        original_deactivate(client_object, nullptr);
        logf("input: cursor mode on");
    } else {
        if (update_mouse) update_mouse(1); // takes the mouse back unless a game screen needs it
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
KeyBlocks& key_blocks() {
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
    if (!level_running() || screen_open() || game_ui_active()) return "menu";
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
        std::memset(pending_tap, 0, sizeof(pending_tap));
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
    cursor_requests.clear(); // an engine start ends cursor mode
    cursor_on = false;
    cursor_checked = false;
    if (!level_hooked) {
        level_hooked = true;
        const Subscription sub = message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, [](const char*, const void*, std::size_t, void*) {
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
    return {true, "key events, key state, bindings, blocking and simulated presses; cursor mode is checked once the client is ready"};
}

bool input_available() { return key_hook != nullptr && keydown != nullptr; }
bool cursor_available() { return client_object != nullptr && original_deactivate != nullptr; }

namespace {
bool mirrored_keys[key_count] = {};
}

void input_set_mirrored_key(int key, bool down) {
    if (key >= 0 && key < key_count) mirrored_keys[key] = down;
}

void input_clear_mirrored_keys() {
    std::memset(mirrored_keys, 0, sizeof(mirrored_keys));
}

std::vector<int> input_held_keys() {
    std::vector<int> out;
    if (!input_available()) return out;
    for (int k = 0; k < key_count; ++k)
        if (held[k] || keydown[k]) out.push_back(k);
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
    if (!input_available() || key < 0 || key >= key_count) return false;
    __try {
        const char* b = keybindings[key];
        if (b) for (std::size_t i = 0; b[i] && i < 1024; ++i) out.push_back(b[i]);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::vector<int> keys_bound_to(const char* command) {
    std::vector<int> keys;
    if (!command || !*command) return keys;
    std::string binding;
    for (int k = 0; k < key_count; ++k)
        if (key_binding(k, binding) && !binding.empty() && same_name(binding.c_str(), command)) keys.push_back(k);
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
    const KeyEventFn original = original_key_event();
    if (!original || key < 0 || key >= key_count || mode < 0 || mode > 2 || GetCurrentThreadId() != main_thread) return false;
    if (mode == 0) {
        pending_tap[key] = 0;
        sim_held[key] = false;
        original(key, 0);
        publish_simulated(key, false, owner);
        return true;
    }
    original(key, 1);
    pending_tap[key] = mode == 2 ? 2 : 0; // released at the second safe point: after a whole game frame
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
        apply_cursor();
        apply_pointer();
        try { update_hover(); } catch (...) {}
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
    const KeyEventFn original = original_key_event();
    for (int k = 0; k < key_count; ++k) {
        if (!pending_tap[k]) continue;
        // Without a running level there are no game frames; painted frames release the tap.
        if (game_frame || !level_running()) --pending_tap[k];
        if (!pending_tap[k]) {
            original(k, 0);
            publish_simulated(k, false, tap_owner[k]);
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
    sample_mouse();
    if (!game_frame && (mouse_dx || mouse_dy)) {
        const long dx = mouse_dx, dy = mouse_dy;
        mouse_dx = mouse_dy = 0;
        if (w && game_in_front(w) && bus && bus->subscriber_count(BLSE_MSG_MOUSE_MOVE)) {
            try {
                float x = 0, y = 0;
                cursor_position(x, y);
                char text[96];
                const int n = sprintf_s(text, "%ld%c%ld%c%.4f%c%.4f%c%s", dx, 0, dy, 0, static_cast<double>(x), 0, static_cast<double>(y), 0,
                                        input_context(key_mouse1));
                if (n > 0) publish(BLSE_MSG_MOUSE_MOVE, std::string(text, static_cast<std::size_t>(n)));
                if (!mouse_logged) {
                    mouse_logged = true;
                    logf("input: first mouse movement reported (%ld, %ld)", dx, dy);
                }
            } catch (...) {}
        }
    }
}

bool set_cursor_mode(Owner owner, bool on) {
    if (!cursor_available() || GetCurrentThreadId() != main_thread) return false;
    if (on && !level_running()) return false;
    cursor_requests.set(owner, on);
    apply_cursor();
    apply_pointer();
    return true;
}

bool cursor_mode() { return cursor_on; }

bool set_cursor_pointer(Owner owner, bool shown) {
    if (!cursor_available() || GetCurrentThreadId() != main_thread) return false;
    cursor_requests.set_pointer(owner, shown);
    apply_pointer();
    return true;
}

bool cursor_pointer_shown() { return cursor_on && cursor_requests.pointer_shown(); }

bool control_active(const char* command) {
    if (!command || !*command) return false;
    for (const auto& c : control_command) if (!c.empty() && !_stricmp(c.c_str(), command)) return true;
    return false;
}

bool game_ui_active() {
    if (!ui_active_a || GetCurrentThreadId() != main_thread) return false;
    __try { return ui_active_a() != 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool cursor_position(float& x, float& y) {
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
void reset_cursor_mode() { cursor_requests.clear(); }

void remove_input_owner(Owner owner) {
    key_blocks().remove_owner(owner);
    cursor_requests.remove_owner(owner);
    // Keys it held down are released at the next safe point (a disabled plugin or a restarted
    // script can no longer release them).
    for (int k = 0; k < key_count; ++k)
        if (sim_held[k] && tap_owner[k] == owner) { sim_held[k] = false; pending_tap[k] = 1; }
}

void input_engine_restart(bool engine_reloaded) {
    // client.dll (always loaded again): no call into the old client object; install_input resets
    // cursor_checked, so the new client is looked at only once it is ready.
    client_object = nullptr;
    cursor_requests.clear();
    cursor_on = false;
    cursor_checked = true;
    drag_id.clear();
    if (!engine_reloaded) return;
    // engine.dll loaded again: its old copy is gone (or another DLL is at its address). Nothing is
    // written; install_input hooks the new copy (key_hook null makes it install again).
    key_hook = nullptr; // never freed, like every hook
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
    std::memset(sim_held, 0, sizeof(sim_held));
    std::memset(consumed, 0, sizeof(consumed));
    std::memset(held, 0, sizeof(held));
    for (auto& c : control_command) c.clear();
}

#ifdef BLSE_OFFLINE_TESTS
void input_test_bind(volatile int* down, char** bindings, void (__cdecl* key_event)(int, int), DWORD thread) {
    static InlineHook placeholder; // input_available() needs a key hook; the calls go to `key_event`
    key_hook = &placeholder;
    test_key_event = key_event;
    keydown = down;
    keybindings = bindings;
    main_thread = thread;
}
int input_test_pending() {
    int n = 0;
    for (int k = 0; k < key_count; ++k) n += (pending_tap[k] ? 1 : 0) + (sim_held[k] ? 1 : 0);
    return n;
}
#endif
}
