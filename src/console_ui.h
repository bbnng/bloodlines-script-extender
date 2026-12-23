#ifndef BLSE_CONSOLE_UI_H
#define BLSE_CONSOLE_UI_H
// Console overhaul bridge (0.8):
// - Captures all console output via GameUI.dll's IGameConsole ("GameConsole001") Printf/DPrintf/Clear
//   and tags warning/error severity via tier0.dll's SpewOutputFunc.
// - When a plugin enables console overhaul ("console_ui.overhaul" = "1"), suppresses the vanilla
//   CGameConsoleDialog and routes toggleconsole, keyboard/WM_CHAR/mousewheel input, command execution
//   (IVEngineClient::ClientCmd), and live CVar/ConCommand autocomplete over the MessageBus.
// - Owner-tracked: if the plugin that enabled overhaul unloads or crashes, the vanilla console is
//   restored immediately. When disabled ("0", default), vanilla VTMB console behavior is untouched.
#include "console.h"
#include "message_bus.h"
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace blse {

struct ConsoleLine {
    char severity = '0'; // '0'=normal, '1'=dev, '2'=warning, '3'=error, '4'=echo
    std::string text;
};

struct ConsoleCompletion {
    std::string name;
    bool is_cvar = false;
    std::string detail; // current CVar string value, or short help text
};

void init_console_ui(MessageBus& bus, DWORD main_thread, ConsoleRegistry* registry, void (*log)(const char*));
void attach_console_ui(HMODULE engine_dll, HMODULE gameui_dll);
void console_ui_engine_restart();
bool close_game_console();    // the game's own console, if it is open (main_menu_press.cpp); true if it was
void console_ui_tick(); // flushes any queued off-thread lines on the main thread

bool console_overhaul_active(); // true when any plugin enabled overhaul via console_ui.overhaul
bool console_ui_is_open();      // true when plugin reported custom console open via console_ui.state
void console_ui_set_overhaul(Owner owner, bool enabled);
void console_ui_remove_owner(Owner owner);

// Called by input.cpp when toggleconsole or console-open input is intercepted.
void console_ui_publish_toggle(const char* action); // "toggle", "open", or "close"
void console_ui_publish_key(const char* key_name, bool ctrl, bool shift, bool repeat);
void console_ui_publish_char(const char* utf8, std::size_t len);

// Offline-testable helpers
void console_ui_ingest_text(char severity, const char* text);
std::vector<ConsoleLine> console_ui_buffered_lines();
void console_ui_clear_buffer();
std::vector<ConsoleCompletion> console_ui_rank_completions(const std::vector<ConsoleCompletion>& all, const char* prefix, std::size_t limit = 16);
void console_ui_reset_for_tests();

} // namespace blse
#endif
