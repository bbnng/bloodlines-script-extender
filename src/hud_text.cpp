#include "hud_text.h"
#include "translations.h"
#include "game_events.h"
#include "module_check.h"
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

std::string escape_text(const char* text, TextKind kind) {
    std::string out;
    if (!text) return out;
    // Each printf pass halves the percent signs. Measured: top text goes through one pass
    // (the client's _snprintf), console text through two (then Msg(buffer)), center text through
    // three (then the variadic CCenterPrint::Print and the panel it forwards to).
    const char* const percent = kind == TextKind::center ? "%%%%%%%%" : kind == TextKind::console ? "%%%%" : "%%";
    const std::size_t percent_size = std::strlen(percent);
    const std::size_t limit = kind == TextKind::console ? max_text_bytes - 1 : max_text_bytes; // room for "\n"
    for (const char* p = text; *p; ++p) {
        if (*p == '%') {
            if (out.size() + percent_size > limit) break;
            out.append(percent);
            continue;
        }
        // Whole UTF-8 sequences only, so a cut never splits a character.
        std::size_t n = 1;
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c >= 0xF0) n = 4; else if (c >= 0xE0) n = 3; else if (c >= 0xC0) n = 2;
        std::size_t k = 0;
        while (k < n && p[k]) ++k;
        if (k < n || out.size() + n > limit) break; // a truncated sequence at the end is dropped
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

bool show_text(TextKind kind, const char* text) {
    if (!client_print_all || !text || GetCurrentThreadId() != thread || !level_running()) return false;
    const std::string message = escape_text(ui_text(text).c_str(), kind); // "$KEY" translated (b0.5.43)
    return call_print(static_cast<int>(kind), message.c_str());
}
}
