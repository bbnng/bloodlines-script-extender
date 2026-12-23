// Main menu presses that arrive: see main_menu_press.h.
#include "main_menu_press.h"
#include "console_ui.h"
#include "menus.h"
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
namespace blse {
namespace {
void (*log_fn)(const char*) = nullptr;
int log_lines = 0;
void logf(const char* format, ...) {
    if (!log_fn || log_lines >= 60) return;
    ++log_lines;
    char line[256];
    va_list args;
    va_start(args, format);
    vsnprintf_s(line, sizeof(line), _TRUNCATE, format, args);
    va_end(args);
    log_fn(line);
}

// client.dll, relative to the press function (+0x675E0): the same in the original and the Unofficial Patch's.
//   +0x675E0 press(id): if (!blocked()) { act(id); click sound }
//   +0x65C90 blocked(), +0x67750 run(id): the action itself, which the menu's paint calls after its fade-out
constexpr std::intptr_t to_blocked = 0x65C90 - 0x675E0, to_run = 0x67750 - 0x675E0;
const unsigned char press_code[4] = {0x56, 0x8B, 0xF1, 0xE8};
const unsigned char run_code[10] = {0x8B, 0x44, 0x24, 0x04, 0x56, 0x83, 0xF8, 0x0B, 0x8B, 0xF1};
struct Part { int at; int size; unsigned char code[8]; };
// blocked()'s instructions around the addresses read from it
const Part blocked_code[] = {
    {0x00, 7, {0x56, 0x57, 0x8B, 0xF9, 0x8B, 0x07, 0xFF}}, {0x06, 3, {0xFF, 0x50, 0x58}}, // the menu's IsVisible
    {0x12, 2, {0x8B, 0x0D}}, {0x1A, 3, {0xFF, 0x52, 0x60}},                               // GameUI slot 24: Load
    {0x2E, 3, {0xFF, 0x50, 0x64}}, {0x42, 3, {0xFF, 0x52, 0x68}},                         // 25: Save, 26: Options
    {0x4E, 1, {0xA1}}, {0x5F, 2, {0x39, 0x35}}, {0x6C, 2, {0x39, 0x35}},                  // three questions
    {0x79, 2, {0x8B, 0x0D}}, {0x81, 3, {0xFF, 0x50, 0x18}},                               // the engine: console visible
    {0x8D, 6, {0x8B, 0x8F, 0xE8, 0x02, 0x00, 0x00}},                                      // the press being worked on
};
constexpr int at_gameui = 0x14, at_question_a = 0x4F, at_question_b = 0x61, at_question_c = 0x6E, at_engine = 0x7B;
constexpr std::size_t menu_pending = 0x2E8, menu_alpha = 0x2D8, menu_alpha_target = 0x2DC,
                      menu_state = 0x190; // 0: main menu, 1 and 2: in a level
constexpr int slot_visible = 22, ui_options = 15, ui_load = 17, ui_save = 18, ui_close_windows = 23,
              ui_load_open = 24, ui_save_open = 25, ui_options_open = 26, engine_console_visible = 6;

typedef bool(__fastcall* AskFn)(void*, void*);
typedef void(__fastcall* DoFn)(void*, void*);
typedef void(__fastcall* PressFn)(void*, void*, int);

struct Parts { void* gameui; void* engine; int* question[3]; };

// The functions below have no C++ objects (SEH).
bool find_parts(void* press, Parts& out) {
    __try {
        const auto* p = static_cast<const unsigned char*>(press);
        if (std::memcmp(p, press_code, sizeof(press_code))) return false;
        const unsigned char* blocked = p + to_blocked;
        if (p + 8 + *reinterpret_cast<const std::int32_t*>(p + 4) != blocked) return false;
        for (const Part& part : blocked_code)
            if (std::memcmp(blocked + part.at, part.code, part.size)) return false;
        const auto global = [&](int at) { return *reinterpret_cast<void* const*>(blocked + at); };
        out.gameui = *static_cast<void* const*>(global(at_gameui));
        out.engine = *static_cast<void* const*>(global(at_engine));
        out.question[0] = static_cast<int*>(global(at_question_a));
        out.question[1] = static_cast<int*>(global(at_question_b));
        out.question[2] = static_cast<int*>(global(at_question_c));
        return out.gameui && out.engine;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* slot(void* object, int n) { return (*static_cast<void***>(object))[n]; }
bool ask(void* object, int n) { return reinterpret_cast<AskFn>(slot(object, n))(object, nullptr); }
void tell(void* object, int n) { reinterpret_cast<DoFn>(slot(object, n))(object, nullptr); }

MenuBlock blocked_by(const Parts& parts, void* menu) {
    __try {
        if (!ask(menu, slot_visible)) return MenuBlock::hidden;
        if (ask(parts.gameui, ui_load_open)) return MenuBlock::load_window;
        if (ask(parts.gameui, ui_save_open)) return MenuBlock::save_window;
        if (ask(parts.gameui, ui_options_open)) return MenuBlock::options_window;
        for (const int* q : parts.question) if (*q == -1) return MenuBlock::question;
        if (ask(parts.engine, engine_console_visible)) return MenuBlock::console;
        if (*reinterpret_cast<const int*>(static_cast<unsigned char*>(menu) + menu_pending) != -1) return MenuBlock::busy;
        return MenuBlock::none;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return MenuBlock::unreadable; }
}
void* menu_in(void* const* menu_global) {
    __try { return menu_global ? *menu_global : nullptr; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool call_press(void* press, void* menu, int id) {
    __try { reinterpret_cast<PressFn>(press)(menu, nullptr, id); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int pending_of(void* menu) {
    __try { return *reinterpret_cast<const int*>(static_cast<unsigned char*>(menu) + menu_pending); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool close_windows(const Parts& parts) { // the game's own: closes its windows, answers its questions with Cancel
    __try { tell(parts.gameui, ui_close_windows); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void forget_questions(const Parts& parts) {
    __try { for (int* q : parts.question) if (*q == -1) *q = 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void forget_pending(void* menu) {
    __try {
        auto* m = static_cast<unsigned char*>(menu);
        *reinterpret_cast<int*>(m + menu_pending) = -1;
        // Its fade-out stops too: at its end the menu would close, and with it the window opened instead.
        if (*reinterpret_cast<float*>(m + menu_alpha_target) <= 0.0f) {
            *reinterpret_cast<float*>(m + menu_alpha_target) = 255.0f;
            if (*reinterpret_cast<float*>(m + menu_alpha) < 1.0f) *reinterpret_cast<float*>(m + menu_alpha) = 1.0f;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
bool run_directly(const Parts& parts, void* press, void* menu, int id) {
    __try {
        if (id == 1) { tell(parts.gameui, ui_load); return true; }
        if (id == 3) { tell(parts.gameui, ui_save); return true; }
        if (id == 4) { tell(parts.gameui, ui_options); return true; }
        // New Game, Multiplayer, Quit, Continue. Reload (2) and Main Menu (9) only after the game's question.
        if (id != 0 && id != 5 && id != 10 && id != 11) return false;
        if (id == 11) { // Continue closes the menu: only over a level, which the game checks before this point
            const int state = *reinterpret_cast<const int*>(static_cast<unsigned char*>(menu) + menu_state);
            if (state != 1 && state != 2) return false;
        }
        unsigned char* run = static_cast<unsigned char*>(press) + to_run;
        if (std::memcmp(run, run_code, sizeof(run_code))) return false;
        reinterpret_cast<PressFn>(run)(menu, nullptr, id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

const char* button_name(int id) {
    static const char* const names[] = {"New Game", "Load Game", "Reload", "Save Game", "Options", "Multiplayer",
                                        "Manual", "Tutorial", "Intro", "Main Menu", "Quit", "Continue"};
    return id >= 0 && id < 12 ? names[id] : "?";
}
bool window_on_screen() {
    for (const char* name : {"load_game", "save_game", "options", "confirm", "notice"})
        if (open_screen_panel(name)) return true;
    // The game's console, opened by the player. (While a mod draws the console, the game's is always a leftover.)
    return !console_overhaul_active() && open_screen_panel("console") != 0;
}
bool opens_window(int id) { return id == 1 || id == 3 || id == 4; }

// A press that is followed until its action has begun.
struct Followed {
    void* const* menu_global;
    void* press;
    int id;
    bool taken;       // the game took it; else it is tried again
    DWORD since;
};
Followed followed = {};
bool following = false;
constexpr DWORD retry_for = 700, busy_for = 3000, window_within = 1500, action_within = 6000; // ms; the game's fade-out takes 2 s

void clear_block(MenuBlock block, const Parts& parts, void* menu) {
    switch (block) {
    case MenuBlock::load_window: case MenuBlock::save_window: case MenuBlock::options_window: close_windows(parts); break;
    case MenuBlock::question: forget_questions(parts); break;
    case MenuBlock::console: close_game_console(); break;
    default: break; // busy: the menu may be fading out just now, so it is given time (run_followed)
    }
}
// Clears what blocks although nothing is on screen (each kind once), then presses. True: the game took it.
bool try_press(const Parts& parts, void* menu, void* press, int id) {
    MenuBlock last = MenuBlock::none;
    for (int i = 0; i < 6; ++i) {
        const MenuBlock block = blocked_by(parts, menu);
        if (block == MenuBlock::none) return call_press(press, menu, id);
        if (block == last || block == MenuBlock::hidden || block == MenuBlock::unreadable) return false;
        clear_block(block, parts, menu);
        last = block;
    }
    return false;
}
void run_followed(const Parts& parts, void* menu, const char* why) {
    const int id = followed.id;
    void* const press = followed.press;
    following = false; // before: the action may paint
    forget_pending(menu);
    const bool ok = run_directly(parts, press, menu, id);
    logf("main menu: %s: %s; %s", button_name(id), why, ok ? "its action was run directly" : "nothing more could be done");
}
}

const char* menu_block_name(MenuBlock block) {
    switch (block) {
    case MenuBlock::none: return "nothing";
    case MenuBlock::hidden: return "the menu counts as hidden";
    case MenuBlock::load_window: return "the Load Game window counts as open";
    case MenuBlock::save_window: return "the Save Game window counts as open";
    case MenuBlock::options_window: return "the Options window counts as open";
    case MenuBlock::question: return "a question counts as unanswered";
    case MenuBlock::console: return "the game's own console is open";
    case MenuBlock::busy: return "an earlier press is not finished";
    default: return "the game's state could not be read";
    }
}

void init_main_menu_press(void (*log)(const char*)) { log_fn = log; log_lines = 0; following = false; }
void main_menu_press_engine_restart() { following = false; }

MenuBlock main_menu_block(void* const* menu_global, void* press) {
    Parts parts = {};
    void* const menu = menu_in(menu_global);
    return menu && find_parts(press, parts) ? blocked_by(parts, menu) : MenuBlock::unreadable;
}

bool main_menu_press(void* const* menu_global, void* press, int id) {
    void* const menu = menu_in(menu_global);
    if (!menu || !press) return false;
    Parts parts = {};
    if (!find_parts(press, parts)) { // another client.dll: pressed as it is
        logf("main menu: %s pressed (the menu's code is not the known one: its answer is not checked)", button_name(id));
        return call_press(press, menu, id);
    }
    const MenuBlock block = blocked_by(parts, menu);
    if (block != MenuBlock::none && window_on_screen()) {
        logf("main menu: %s not pressed: a window or question is open", button_name(id));
        return false;
    }
    if (following && block == MenuBlock::busy && followed.taken && pending_of(menu) == followed.id) { // fading out
        if (id == followed.id) return true;
        logf("main menu: %s not pressed: the menu is closing for %s", button_name(id), button_name(followed.id));
        return false;
    }
    const bool taken = try_press(parts, menu, press, id);
    if (block != MenuBlock::none)
        logf("main menu: %s was blocked: %s, but nothing is on screen; %s", button_name(id), menu_block_name(block),
             taken ? "cleared, the game took the press" : "trying again");
    else
        logf("main menu: %s pressed", button_name(id));
    followed = {menu_global, press, id, taken, GetTickCount()};
    following = true;
    return true;
}

void main_menu_press_tick(unsigned long now) {
    if (!following) return;
    void* const menu = menu_in(followed.menu_global);
    Parts parts = {};
    if (!menu || !find_parts(followed.press, parts)) { following = false; return; }
    if (!open_screen_panel("game_menu")) { following = false; return; } // it closed: New Game, Continue, Main Menu ...
    const DWORD since = now - followed.since;
    if (!followed.taken) {
        if (window_on_screen()) { following = false; return; }
        if (try_press(parts, menu, followed.press, followed.id)) {
            logf("main menu: %s: the game took the press after %lu ms", button_name(followed.id), since);
            followed.taken = true;
            followed.since = now;
        } else {
            // An earlier press may be real: the menu closes at the end of its fade-out, and this press ends with it.
            const MenuBlock block = blocked_by(parts, menu);
            if (since <= (block == MenuBlock::busy ? busy_for : retry_for)) return;
            char why[160];
            sprintf_s(why, "still blocked (%s)", menu_block_name(block));
            run_followed(parts, menu, why);
        }
        return;
    }
    if (opens_window(followed.id)) {
        const MenuBlock block = blocked_by(parts, menu);
        const bool open = window_on_screen() || block == MenuBlock::load_window || block == MenuBlock::save_window ||
                          block == MenuBlock::options_window;
        if (open || block == MenuBlock::hidden) following = false;
        else if (since > window_within) run_followed(parts, menu, "the game took the press but opened no window");
        return;
    }
    if (pending_of(menu) != followed.id) following = false; // its action ran (or the game asks first)
    else if (since > action_within) run_followed(parts, menu, "the game took the press but did not act on it");
}
}
