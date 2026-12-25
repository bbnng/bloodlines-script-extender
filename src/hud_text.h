#ifndef BLSE_HUD_TEXT_H
#define BLSE_HUD_TEXT_H
// On-screen text through the game's own TextMsg user message: vampire.dll's
// UTIL_ClientPrintAll(int destination, const char* message, p1, p2, p3, p4) (build-specific, entry
// bytes checked). The client (CHudTextMessage::MsgFunc_TextMsg, client.dll 0x10139f10) formats the
// message with _snprintf (the message is the format) and then, per destination:
//   center  (4) CCenterPrint::Print(this, buffer): variadic, formats again, and so does the panel it
//               forwards to: three printf passes (measured in game)
//   top     (3) CHudChat->Printf("%s", ...): the top-left HUD line    one printf pass
//   console (2) Msg(buffer): the console only (buffer is a format)    two printf passes
// So each '%' becomes 2 (top), 4 (console) or 8 (center) percent signs, console text gets a newline,
// and the text is cut to fit.
// "#word" anywhere is looked up as a localization key by the client (replaced only if it exists).
#include <windows.h>
#include <string>
namespace blse {
enum class TextKind { console = 2, top = 3, center = 4 };
bool text_kind_from_name(const char* name, TextKind& kind); // "center", "top", "console"
bool init_hud_text(HMODULE vampire_dll, const char* build_profile, unsigned long main_thread);
// Shows `text` (UTF-8, or the Windows code page). False if unavailable, called off the main thread,
// or no level is running.
bool show_text(TextKind kind, const char* text);
void hud_text_tick();           // each world frame: text that waited for the loading screen to close
void hud_text_level_shutdown(); // text still waiting belongs to the level that ended
// Exposed for tests: whether text of this kind waits (the console shows it at any time).
bool text_waits(TextKind kind, bool loading_screen);
// Where Python and plugins send text (show_text in the game; tests use fakes).
using TextSink = bool (*)(TextKind kind, const char* text);
constexpr std::size_t max_text_bytes = 190;
// Exposed for tests: the message as sent for `kind` ('%' escaped for the client's printf passes,
// a newline for the console, cut at a UTF-8 character boundary to fit max_text_bytes).
std::string escape_text(const char* text, TextKind kind);
// On-screen text is in the Windows code page on the game's side (an
// e-acute written as UTF-8 cuts the message short, one in the code page shows). Valid UTF-8 with
// characters beyond ASCII is converted (a character the code page lacks becomes '?'); anything else,
// such as text already in the code page, is returned unchanged. `code_page` 0: the system's (CP_ACP).
std::string to_game_text(const std::string& text, unsigned code_page = 0);
}
#endif
