#include "python_strings.h"
#include "patch_registry.h"
#include <windows.h>
#include <intrin.h>
#include <cstdio>
#include <cstring>

namespace blse {
namespace {
using RunStringFn = py::Object* (__cdecl*)(const char*, int, py::Object*, py::Object*);
RunStringFn original_run = nullptr;
void (*log_fn)(const char*) = nullptr;
std::uintptr_t vampire_base = 0;
unsigned notes = 0;
constexpr unsigned max_notes = 100; // per game start; the same failure can repeat every frame

void note(const char* code, void* caller) {
    if (!log_fn || notes >= max_notes) return;
    ++notes;
    try {
        const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(caller);
        char where[48];
        if (vampire_base && at > vampire_base) sprintf_s(where, "vampire.dll+0x%x", static_cast<unsigned>(at - vampire_base));
        else sprintf_s(where, "0x%p", caller);
        std::string line = "Python: game code run as a string failed (called from ";
        line += where;
        line += "): ";
        line += code_for_log(code, 400);
        if (notes == max_notes) line += " (no more of these notes until the game restarts)";
        log_fn(line.c_str());
    } catch (...) {}
}

py::Object* __cdecl hook_run_string(const char* code, int start, py::Object* globals, py::Object* locals) {
    py::Object* result = original_run(code, start, globals, locals);
    if (result) return result;
    if (!is_ccmd_read(code)) note(code, _ReturnAddress()); // the game prints the traceback after this
    return result;
}
}

bool is_ccmd_read(const char* code) {
    static const char prefix[] = "__main__.ccmd.";
    if (!code || std::strncmp(code, prefix, sizeof(prefix) - 1) != 0) return false;
    const char* name = code + sizeof(prefix) - 1;
    if (!*name) return false;
    for (const char* c = name; *c; ++c)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_')) return false;
    return true;
}

std::string code_for_log(const char* code, std::size_t limit) {
    if (!code) return "(none)";
    std::string out;
    for (const char* p = code; *p && out.size() < limit; ++p) {
        if (*p == '\r') continue;
        if (*p == '\n') { if (p[1]) out += " | "; continue; }
        out += *p == '\t' ? ' ' : *p;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.size() >= limit) out += "...";
    return out;
}

bool install_string_error_notes(void* vampire, const py::Api&, void (*log)(const char*)) {
    if (!vampire) return false;
    log_fn = log;
    vampire_base = reinterpret_cast<std::uintptr_t>(vampire);
    if (void* p = patch_import(static_cast<HMODULE>(vampire), "vampire_python21.dll", "PyRun_String",
                               reinterpret_cast<void*>(&hook_run_string), "failed game Python strings logged"))
        original_run = reinterpret_cast<RunStringFn>(p);
    return original_run != nullptr;
}
}
