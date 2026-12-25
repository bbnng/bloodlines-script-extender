#include "hud_text.h"
#include "translations.h"
#include "game_events.h"
#include "menus.h"
#include "module_check.h"
#include "split_link.h"
#include <cstring>
namespace blse {
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
// Profile vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd: UTIL_ClientPrintAll, cdecl, six arguments.
constexpr std::size_t rva_client_print_all = 0x1ce440;
const unsigned char prologue[7] = {0x83, 0xEC, 0x2C, 0x8D, 0x4C, 0x24, 0x00}; // sub esp,2Ch; lea ecx,[esp]

typedef void (__cdecl* ClientPrintAllFn)(int, const char*, const char*, const char*, const char*, const char*);
ClientPrintAllFn client_print_all = nullptr;
unsigned long thread = 0;

bool call_print(int destination, const char* message) {
    __try {
        client_print_all(destination, message, nullptr, nullptr, nullptr, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
}

bool text_kind_from_name(const char* name, TextKind& kind) {
    if (!name) return false;
    if (!_stricmp(name, "center")) kind = TextKind::center;
    else if (!_stricmp(name, "top")) kind = TextKind::top;
    else if (!_stricmp(name, "console")) kind = TextKind::console;
    else return false;
    return true;
}

// The first character after the printf directive that starts just after a '%' at `p`: what the
// CRT reads as its conversion character, if the directive gets that far. Everything a directive
// can hold before it is skipped, in any order: flags, width and precision (digits, '*', '.') and
// size prefixes (h l L w F N I, and j z t of newer runtimes). This is wider than the game's CRT on
// purpose ("%*5s" and "%.*5s" are a width/precision of '*' and digits, which the stricter
// parser before missed; vstdlib.dll's CRT is not available to check): a guard too many only shows
// a dot, one too few crashes the game. 0 if the text ends.
const char* directive_end(const char* p) {
    while (*p && std::strchr(" #+-0123456789*.hlLwFNIjzt", *p)) ++p;
    return p;
}

std::string escape_text(const char* text, TextKind kind) {
    std::string out;
    if (!text) return out;
    // Each printf pass halves the percent signs. Measured: top text goes through one pass
    // (the client's _snprintf), console text through two (then Msg(buffer)), center text through
    // three (then the variadic CCenterPrint::Print and the panel it forwards to).
    const char* const percent = kind == TextKind::center ? "%%%%%%%%" : kind == TextKind::console ? "%%%%" : "%%";
    const std::size_t percent_size = std::strlen(percent);
    // On screen the game formats the shown text once more, with no arguments: vguimatsurface
    // converts the panel's text to ANSI and passes it to its variadic text function as a format
    // (vguimatsurface.dll+0x10740 calls +0x10cd0, Q_vsnprintf). A shown "%s" read a junk argument
    // there and crashed the game in vstdlib.dll. Only the directives
    // that read memory through that argument can crash: %s %S %Z and %n (also with flags, width or
    // size, "% s", "%5ls"). Those get a byte 0xA0 right after the '%', which printf copies as text
    // (the game's font shows it as a dot; a space after the '%' becomes it). Every other '%' is
    // shown exactly as written: "50% done" only makes that pass print a number into its buffer.
    // A "%%" pair is shown as written too: that pass reads it as one literal '%'.
    // A directive that does not end in a conversion character but in a '%' ("%5%", "% %") makes
    // that pass print the '%' and start a new directive with the next character: "%5%%s" there is
    // "%5%" and then "%s", not "%5" and a "%%" pair. Such a '%' gets the guard too, so the pass
    // starts afresh where this loop does.
    const bool on_screen = kind != TextKind::console;
    const std::size_t limit = kind == TextKind::console ? max_text_bytes - 1 : max_text_bytes; // room for "\n"
    for (const char* p = text; *p; ++p) {
        if (*p == '%') {
            if (on_screen && p[1] == '%') {
                if (out.size() + 2 * percent_size > limit) break;
                out.append(percent);
                out.append(percent);
                ++p;
                continue;
            }
            const char* end = on_screen ? directive_end(p + 1) : p + 1;
            const char type = on_screen ? *end : 0;
            const bool guard = type && (std::strchr("sSZn", type) || (type == '%' && end > p + 1));
            if (out.size() + percent_size + (guard ? 1 : 0) > limit) break;
            out.append(percent);
            if (guard) {
                out.push_back('\xA0');
                if (p[1] == ' ') ++p; // the space itself becomes the no-break space
            }
            continue;
        }
        // Whole UTF-8 sequences only, so a cut never splits a character.
        std::size_t n = 1;
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c >= 0xF0) n = 4; else if (c >= 0xE0) n = 3; else if (c >= 0xC0) n = 2;
        std::size_t k = 0;
        while (k < n && p[k]) ++k;
        if (k < n) {
            // Console text is UTF-8: a truncated sequence at the end is dropped. On-screen text is in
            // the Windows code page (to_game_text): a last byte such as 0xE9 is a letter ("Caf\xE9",
            // it was dropped, and with it the last letter of most Cyrillic texts).
            if (!on_screen) break;
            n = 1;
        }
        // A malformed prefix must never swallow an ASCII '%' and bypass its escaping. Other bytes
        // pass unchanged (scripts may write the Windows code page): an invalid lead byte is one byte.
        for (std::size_t j = 1; j < n; ++j)
            if ((static_cast<unsigned char>(p[j]) & 0xC0) != 0x80) { n = 1; break; }
        if (out.size() + n > limit) break;
        out.append(p, n);
        p += n - 1;
    }
    if (kind == TextKind::console) out.push_back('\n');
    return out;
}
bool init_hud_text(HMODULE vampire, const char* profile, unsigned long main_thread) {
    client_print_all = nullptr;
    if (!vampire || !profile || std::strcmp(profile, supported_profile)) return false;
    auto* target = reinterpret_cast<unsigned char*>(vampire) + rva_client_print_all;
    if (!is_module_code(vampire, target) || std::memcmp(target, prologue, sizeof(prologue)) != 0) return false;
    client_print_all = reinterpret_cast<ClientPrintAllFn>(target);
    thread = main_thread;
    return true;
}

std::string to_game_text(const std::string& text, unsigned code_page) {
    bool ascii = true;
    for (unsigned char c : text) if (c >= 0x80) { ascii = false; break; }
    if (ascii || text.size() > 0x7fffffff) return text;
    const int size = static_cast<int>(text.size());
    const int wide = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (wide <= 0) return text; // not UTF-8: already the code page (or bytes passed on as they are)
    std::wstring w(static_cast<std::size_t>(wide), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, &w[0], wide) != wide) return text;
    // No best fit: a character the code page lacks becomes '?', never a look-alike such as '%'.
    const UINT page = code_page ? code_page : CP_ACP;
    const int bytes = WideCharToMultiByte(page, WC_NO_BEST_FIT_CHARS, w.data(), wide, nullptr, 0, "?", nullptr);
    if (bytes <= 0) return text;
    std::string out(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(page, WC_NO_BEST_FIT_CHARS, w.data(), wide, &out[0], bytes, "?", nullptr) != bytes) return text;
    return out;
}

namespace {
// Text shown while the loading screen is up (blse.level_init, blse.after_load): the game drops it, as
// the player is not in the level yet. It waits here and is sent when the loading screen closes.
struct Waiting { TextKind kind; std::string message; };
std::vector<Waiting> waiting;
constexpr std::size_t max_waiting_texts = 32;
bool loading_screen_up() { return screen_open([](const char* name) { return std::strcmp(name, "loading") == 0; }); }
}

bool show_text(TextKind kind, const char* text) {
    if (split_refuse_world_feature("on-screen text", "this is the game window's process of the split; the world process shows the text (its copy of the script makes the same call)")) return false;
    if (!client_print_all || !text || GetCurrentThreadId() != thread || !world_level_running()) return false;
    const std::string message = escape_text((kind == TextKind::console ? ui_text(text) : to_game_text(ui_text(text))).c_str(), kind); // "$KEY" translated (b0.5.43)
    if (text_waits(kind, loading_screen_up())) {
        try { if (waiting.size() < max_waiting_texts) waiting.push_back({kind, message}); } catch (...) { return false; }
        return true;
    }
    return call_print(static_cast<int>(kind), message.c_str());
}

bool text_waits(TextKind kind, bool loading_screen) { return loading_screen && kind != TextKind::console; }

void hud_text_tick() {
    if (waiting.empty() || GetCurrentThreadId() != thread || !world_level_running() || loading_screen_up()) return;
    std::vector<Waiting> now;
    now.swap(waiting);
    for (const auto& w : now) call_print(static_cast<int>(w.kind), w.message.c_str());
}

void hud_text_level_shutdown() { waiting.clear(); }
}
