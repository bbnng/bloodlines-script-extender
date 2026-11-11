#include "crash_report.h"
#include <psapi.h>
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "game_events.h"
#include "log.h"
#include "message_bus.h"
#include "plugin_manager.h"
#include "python_module.h"
namespace blse {
namespace {
// tier0.dll: void AddCrashHandler(const char* name, void (*fn)(void* file), int priority) keeps
// the name pointer; Crash_printf(file, format, ...) buffers into the crash file.
typedef void (__cdecl* AddCrashHandlerFn)(const char*, void (__cdecl*)(void*), int);
CrashPrintf game_printf = nullptr;
CrashReportInfo installed = {};
bool registered = false;

struct Printer { CrashPrintf print; void* file; int count; };

void print_plugin(const char* name, bool crashed, void* context) {
    auto* p = static_cast<Printer*>(context);
    p->print(p->file, "  %s%s\n", name, crashed ? " (disabled after a crash)" : "");
    ++p->count;
}

void print_line(const char* line, void* context) {
    auto* p = static_cast<Printer*>(context);
    p->print(p->file, "  %s\n", line);
    ++p->count;
}

void write_recorded_exception(CrashPrintf print, void* file);
volatile LONG game_report_written = 0; // the game's crash log was written (its handler ran)
void __cdecl crash_section(void* file) {
    game_report_written = 1;
    if (!game_printf) return;
    write_crash_section(game_printf, file, installed, GetCurrentThreadId());
    write_recorded_exception(game_printf, file);
}
}

void write_crash_section(CrashPrintf print, void* file, const CrashReportInfo& info, DWORD crashing_thread) {
    if (!print) return;
    print(file, "BLSE %s, build %s\n", info.version ? info.version : "?", info.build_profile ? info.build_profile : "unknown");
    if (crashing_thread == info.main_thread) print(file, "Crashed on the game's main thread.\n");
    else print(file, "Crashed on another thread (id %lu; the game's main thread is %lu).\n", crashing_thread, info.main_thread);
    const char* map = current_map();
    print(file, "Map: %s\n", map && *map ? map : "(no level running)");

    unsigned long owner_thread = 0;
    const Owner owner = crash_owner(&owner_thread);
    if (!owner || owner == internal_owner || owner_thread != crashing_thread) {
        print(file, "Mod code running: none (the crash happened in the game or in BLSE itself)\n");
    } else if (owner == python_owner) {
        print(file, "Mod code running: Python (a blse subscriber, console command or blse_native call)\n");
    } else {
        const char* name = PluginManager::plugin_name(owner);
        print(file, "Mod code running: native plugin '%s'\n", name ? name : "?");
    }
    const char* topics[max_publish_depth];
    const int n = crashing_thread == info.main_thread ? delivering_topics(topics, max_publish_depth) : 0;
    if (!n) print(file, "BLSE events being delivered: none\n");
    else {
        print(file, "BLSE events being delivered (outermost first):");
        for (int i = 0; i < n; ++i) print(file, " %s", topics[i] ? topics[i] : "?");
        print(file, "\n");
    }
    Printer p = {print, file, 0};
    print(file, "Plugins:\n");
    PluginManager::for_each_plugin(print_plugin, &p);
    if (!p.count) print(file, "  (none)\n");
    print(file, "Last BLSE log lines:\n");
    p.count = 0;
    log::recent(print_line, &p);
    if (!p.count) print(file, "  (none)\n");
}

// ---------------------------------------------------------------- BLSE's own crash log
namespace {
// Everything below runs while the process is crashing, possibly with little stack left (a stack
// overflow): static buffers, no heap, one report at a time.
CrashReportInfo thread_info = {};
wchar_t crash_dir[MAX_PATH] = {};
LPTOP_LEVEL_EXCEPTION_FILTER previous_filter = nullptr; // installed before BLSE (the game's)
LPTOP_LEVEL_EXCEPTION_FILTER other_filter = nullptr;    // installed after BLSE and replaced again by reassert
volatile LONG writing = 0;
bool filter_installed = false;
typedef BOOL (WINAPI* MiniDumpWriteDumpFn)(HANDLE, DWORD, HANDLE, int, const void*, const void*, const void*);
struct DumpExceptionInfo { DWORD ThreadId; EXCEPTION_POINTERS* ExceptionPointers; BOOL ClientPointers; };
MiniDumpWriteDumpFn write_dump = nullptr;
char text[2048];
char module_text[MAX_PATH * 2];
wchar_t module_path[MAX_PATH];
HMODULE modules[1024];
constexpr std::size_t keep_reports = 10;

void __cdecl file_printf(void* file, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    const int n = _vsnprintf_s(text, sizeof(text), _TRUNCATE, format, ap);
    va_end(ap);
    DWORD written = 0;
    WriteFile(static_cast<HANDLE>(file), text, n < 0 ? static_cast<DWORD>(std::strlen(text)) : static_cast<DWORD>(n), &written, nullptr);
}

const char* exception_name(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
    case EXCEPTION_INT_OVERFLOW: return "integer overflow";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "floating-point divide by zero";
    case EXCEPTION_FLT_INVALID_OPERATION: return "floating-point invalid operation";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case EXCEPTION_BREAKPOINT: return "breakpoint";
    case 0xE06D7363: return "C++ exception not caught";
    case 0xC0000409: return "stack buffer overrun (security check)";
    case 0xC0000374: return "heap corruption";
    }
    return "unknown";
}

// The file name (without extension) of the module that `where` found last, for plugin matching.
char module_stem[MAX_PATH];
struct PluginMatch { const char* stem; const char* name; };
void match_plugin(const char* name, bool, void* context) {
    auto* m = static_cast<PluginMatch*>(context);
    if (!m->name && !_stricmp(name, m->stem)) m->name = name;
}

// "vampire.dll+0x1234" for an address inside a loaded module, else "?". Into module_text.
const char* where(std::uintptr_t address) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(address), &m) || !m) return "?";
    const DWORD n = GetModuleFileNameW(m, module_path, MAX_PATH);
    const wchar_t* name = module_path;
    for (DWORD i = 0; i < n; ++i) if (module_path[i] == L'\\' || module_path[i] == L'/') name = module_path + i + 1;
    char narrow[MAX_PATH];
    if (!n || !WideCharToMultiByte(CP_UTF8, 0, name, -1, narrow, sizeof(narrow), nullptr, nullptr)) strcpy_s(narrow, "?");
    sprintf_s(module_text, "%s+0x%x", narrow, static_cast<unsigned>(address - reinterpret_cast<std::uintptr_t>(m)));
    strcpy_s(module_stem, narrow);
    if (char* dot = std::strrchr(module_stem, '.')) *dot = 0;
    return module_text;
}

bool executable(std::uintptr_t address) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(reinterpret_cast<const void*>(address), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    return (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0 &&
           mbi.Type == MEM_IMAGE;
}

// True if the bytes before `address` are a call instruction (so `address` is a return address).
bool after_call(std::uintptr_t address) {
    if (address < 0x10000 || !executable(address - 7)) return false;
    __try {
        const auto* p = reinterpret_cast<const unsigned char*>(address);
        if (p[-5] == 0xE8) return true;                                       // call rel32
        if (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10 && (p[-1] & 0xC0) == 0xC0) return true; // call reg
        if (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10 && (p[-1] & 0xC7) != 0x05 && (p[-1] & 0xC0) == 0x00) return true; // call [reg]
        if (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10 && (p[-2] & 0xC0) == 0x40) return true; // call [reg+disp8]
        if (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10 && ((p[-5] & 0xC0) == 0x80 || (p[-5] & 0xC7) == 0x05)) return true; // disp32
        if (p[-4] == 0xFF && (p[-3] & 0x38) == 0x10 && (p[-3] & 0x07) == 0x04 && (p[-3] & 0xC0) == 0x40) return true; // [sib+disp8]
        if (p[-7] == 0xFF && (p[-6] & 0x38) == 0x10 && (p[-6] & 0x07) == 0x04 && (p[-6] & 0xC0) == 0x80) return true; // [sib+disp32]
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// Committed, accessible memory for [p, p + n).
bool readable(std::uintptr_t p, std::size_t n) {
    if (p < 0x10000) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(reinterpret_cast<const void*>(p), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return p + n <= reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}
bool in_image(std::uintptr_t p) {
    MEMORY_BASIC_INFORMATION mbi;
    return p >= 0x10000 && VirtualQuery(reinterpret_cast<const void*>(p), &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT && mbi.Type == MEM_IMAGE;
}

// "Class" or "Namespace::Class" from an MSVC type name ".?AVClass@Namespace@@" (templates stay raw).
void class_from_rtti(const char* name, char* out, std::size_t size) {
    out[0] = 0;
    if (std::strncmp(name, ".?AV", 4) && std::strncmp(name, ".?AU", 4)) return;
    const char* s = name + 4;
    const char* parts[8];
    std::size_t lengths[8], count = 0;
    while (*s && *s != '@' && count < 8) {
        const char* at = std::strchr(s, '@');
        if (!at) break;
        parts[count] = s;
        lengths[count] = static_cast<std::size_t>(at - s);
        ++count;
        s = at + 1;
    }
    std::size_t n = 0;
    for (std::size_t i = count; i-- > 0;) {
        for (std::size_t k = 0; k < lengths[i] && n + 1 < size; ++k) out[n++] = parts[i][k];
        if (i && n + 2 < size) { out[n++] = ':'; out[n++] = ':'; }
    }
    out[n < size ? n : size - 1] = 0;
}

// The RTTI class of the object at `p` (its first field a vtable whose [-1] is a complete object
// locator), into `out`; false if `p` is not such an object. No allocation.
bool object_class(std::uintptr_t p, char* out, std::size_t size) {
    __try {
        if (!readable(p, 4)) return false;
        const std::uintptr_t vt = *reinterpret_cast<const std::uintptr_t*>(p);
        if (!in_image(vt) || !readable(vt - 4, 4)) return false;
        const std::uintptr_t col = *reinterpret_cast<const std::uintptr_t*>(vt - 4);
        if (!in_image(col) || !readable(col, 20) || *reinterpret_cast<const std::uint32_t*>(col) != 0) return false;
        const std::uintptr_t td = *reinterpret_cast<const std::uintptr_t*>(col + 12);
        if (!in_image(td) || !readable(td + 8, 64)) return false;
        char name[64];
        std::memcpy(name, reinterpret_cast<const char*>(td + 8), sizeof(name));
        name[sizeof(name) - 1] = 0;
        class_from_rtti(name, out, size);
        return out[0] != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Printable text (4..60 characters, NUL-terminated) at `p`, quoted into `out`.
bool text_at(std::uintptr_t p, char* out, std::size_t size) {
    __try {
        if (!readable(p, 1)) return false;
        std::size_t n = 0;
        const auto* s = reinterpret_cast<const unsigned char*>(p);
        while (n < 61 && readable(p + n, 1) && s[n] >= 32 && s[n] < 127) ++n;
        if (n < 4 || n > 60 || !readable(p + n, 1) || s[n] != 0) return false;
        if (size < n + 3) return false;
        out[0] = '"';
        std::memcpy(out + 1, s, n);
        out[n + 1] = '"';
        out[n + 2] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

char value_text[160];
// What a register or stack value points to: code (module+offset), an object (its class) or text.
const char* describe_value(std::uintptr_t v) {
    char inner[128];
    value_text[0] = 0;
    if (executable(v)) { sprintf_s(value_text, "code %.150s", where(v)); return value_text; }
    if (object_class(v, inner, sizeof(inner))) { sprintf_s(value_text, "object of class %s", inner); return value_text; }
    if (text_at(v, inner, sizeof(inner))) { sprintf_s(value_text, "text %s", inner); return value_text; }
    return value_text;
}

void write_registers(CrashPrintf print, void* file, const CONTEXT* c) {
    const struct { const char* name; DWORD value; } regs[] = {{"EAX", c->Eax}, {"EBX", c->Ebx}, {"ECX", c->Ecx}, {"EDX", c->Edx},
                                                               {"ESI", c->Esi}, {"EDI", c->Edi}, {"EBP", c->Ebp}, {"ESP", c->Esp},
                                                               {"EIP", c->Eip}};
    print(file, "\nRegisters (what they point to, if BLSE can tell):\n");
    for (const auto& r : regs) {
        const char* d = r.name[1] == 'S' && r.name[2] == 'P' ? "" : describe_value(r.value);
        print(file, "  %s=%08lx  %s\n", r.name, r.value, d);
    }
    print(file, "  EFLAGS=%08lx\n", c->EFlags);
}

// Objects and text referenced from the top of the stack.
void write_stack_values(CrashPrintf print, void* file, const CONTEXT* c) {
    print(file, "\nObjects and text on the stack (first 0x200 bytes):\n");
    int shown = 0;
    for (std::uintptr_t at = c->Esp & ~static_cast<std::uintptr_t>(3); at < c->Esp + 0x200 && shown < 24; at += 4) {
        std::uintptr_t value = 0;
        if (!readable(at, 4)) break;
        __try { value = *reinterpret_cast<const std::uintptr_t*>(at); } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        if (executable(value)) continue; // return addresses are listed separately
        char inner[128];
        if (object_class(value, inner, sizeof(inner))) print(file, "  [esp+0x%03x] 0x%08x  object of class %s\n", static_cast<unsigned>(at - c->Esp), static_cast<unsigned>(value), inner);
        else if (text_at(value, inner, sizeof(inner))) print(file, "  [esp+0x%03x] 0x%08x  text %s\n", static_cast<unsigned>(at - c->Esp), static_cast<unsigned>(value), inner);
        else continue;
        ++shown;
    }
    if (!shown) print(file, "  (none found)\n");
}

void write_stack(CrashPrintf print, void* file, const CONTEXT* c) {
    print(file, "\nStack (return addresses found on the stack, innermost first; some may be stale):\n");
    const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    std::uintptr_t sp = c->Esp, top = reinterpret_cast<std::uintptr_t>(tib->StackBase);
    if (sp < reinterpret_cast<std::uintptr_t>(tib->StackLimit) || sp >= top) { print(file, "  (the stack pointer is outside this thread's stack)\n"); return; }
    int shown = 0;
    for (std::uintptr_t at = sp & ~static_cast<std::uintptr_t>(3); at + 4 <= top && shown < 48 && at - sp < 0x10000; at += 4) {
        std::uintptr_t value = 0;
        __try { value = *reinterpret_cast<const std::uintptr_t*>(at); } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        if (!after_call(value)) continue;
        print(file, "  [esp+0x%04x] 0x%08x  %s\n", static_cast<unsigned>(at - sp), static_cast<unsigned>(value), where(value));
        ++shown;
    }
    if (!shown) print(file, "  (none found)\n");
}

// The state of the last fatal-type exception on the main thread, recorded when it was raised (the
// game's crash log is written later, from its own handler, without the registers).
CONTEXT recorded_context;
EXCEPTION_RECORD recorded_record;
volatile DWORD recorded_at = 0;
volatile LONG recorded = 0;
LONG CALLBACK record_exception(EXCEPTION_POINTERS* ex) {
    if (!ex || !ex->ExceptionRecord || !ex->ContextRecord || GetCurrentThreadId() != installed.main_thread) return EXCEPTION_CONTINUE_SEARCH;
    switch (ex->ExceptionRecord->ExceptionCode) {
    // Raised routinely and handled: C++ exceptions, debugger output and thread names, breakpoints.
    // Stack overflows are skipped too: there is no room left for copying.
    case 0xE06D7363: case 0x40010006: case 0x4001000A: case 0x406D1388: case EXCEPTION_BREAKPOINT:
    case EXCEPTION_SINGLE_STEP: case EXCEPTION_STACK_OVERFLOW: case EXCEPTION_DATATYPE_MISALIGNMENT:
        break;
    default:
        std::memcpy(&recorded_context, ex->ContextRecord, sizeof(CONTEXT));
        std::memcpy(&recorded_record, ex->ExceptionRecord, sizeof(EXCEPTION_RECORD));
        recorded_at = GetTickCount();
        recorded = 1;
        break;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void write_recorded_exception(CrashPrintf print, void* file) {
    if (!recorded || GetCurrentThreadId() != installed.main_thread || GetTickCount() - recorded_at > 10000) return;
    const auto address = reinterpret_cast<std::uintptr_t>(recorded_record.ExceptionAddress);
    print(file, "\nThe last exception on this thread (most likely the crash): 0x%08lX (%s) at 0x%08x  %s\n",
          recorded_record.ExceptionCode, exception_name(recorded_record.ExceptionCode), static_cast<unsigned>(address), where(address));
    if (recorded_record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && recorded_record.NumberParameters >= 2) {
        const ULONG_PTR kind = recorded_record.ExceptionInformation[0];
        print(file, "  %s address 0x%08x\n", kind == 0 ? "reading" : kind == 1 ? "writing" : "executing", static_cast<unsigned>(recorded_record.ExceptionInformation[1]));
    }
    write_registers(print, file, &recorded_context);
    write_stack(print, file, &recorded_context);
    write_stack_values(print, file, &recorded_context);
}

void write_modules(HANDLE file) {
    file_printf(file, "\nModules:\n");
    DWORD needed = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) { file_printf(file, "  (unavailable)\n"); return; }
    const DWORD count = needed / sizeof(HMODULE) < 1024 ? needed / sizeof(HMODULE) : 1024;
    for (DWORD i = 0; i < count; ++i) {
        MODULEINFO mi = {};
        K32GetModuleInformation(GetCurrentProcess(), modules[i], &mi, sizeof(mi));
        const DWORD n = GetModuleFileNameW(modules[i], module_path, MAX_PATH);
        if (!n || !WideCharToMultiByte(CP_UTF8, 0, module_path, -1, module_text, sizeof(module_text), nullptr, nullptr)) strcpy_s(module_text, "?");
        file_printf(file, "  0x%08x %8x  %s\n", static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(modules[i])), static_cast<unsigned>(mi.SizeOfImage), module_text);
    }
}

void write_report(HANDLE file, EXCEPTION_POINTERS* ex) {
    const EXCEPTION_RECORD* r = ex->ExceptionRecord;
    SYSTEMTIME t;
    GetLocalTime(&t);
    if (game_report_written)
        file_printf(file, "BLSE crash log (the game also wrote its own crash log for this crash, crash(<time>).log next to Vampire.exe; this one adds the details below and a minidump)\n");
    else file_printf(file, "BLSE crash log (written by BLSE for a crash the game's own crash log does not cover)\n");
    file_printf(file, "Time: %04u-%02u-%02u %02u:%02u:%02u, process %lu\n\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, GetCurrentProcessId());
    file_printf(file, "Exception 0x%08lX (%s)", r->ExceptionCode, exception_name(r->ExceptionCode));
    if ((r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) && r->NumberParameters >= 2) {
        const ULONG_PTR kind = r->ExceptionInformation[0];
        file_printf(file, ": %s address 0x%08x", kind == 0 ? "reading" : kind == 1 ? "writing" : "executing", static_cast<unsigned>(r->ExceptionInformation[1]));
    }
    const auto address = reinterpret_cast<std::uintptr_t>(r->ExceptionAddress);
    file_printf(file, "\nAt 0x%08x  %s\n", static_cast<unsigned>(address), where(address));
    if (std::strcmp(module_text, "?") != 0) {
        PluginMatch match = {module_stem, nullptr};
        PluginManager::for_each_plugin(match_plugin, &match);
        if (match.name) file_printf(file, "The crash is in the code of the BLSE plugin '%s'.\n", match.name);
        else if (!_stricmp(module_stem, "blse")) file_printf(file, "The crash is in BLSE itself (blse.vtm).\n");
    }
    file_printf(file, "Thread %lu\n", GetCurrentThreadId());
    if (const CONTEXT* c = ex->ContextRecord) {
        write_registers(file_printf, file, c);
        write_stack(file_printf, file, c);
        write_stack_values(file_printf, file, c);
    }
    file_printf(file, "\n-----[ BLSE ]-----\n");
    write_crash_section(file_printf, file, thread_info, GetCurrentThreadId());
    write_modules(file);
}

HANDLE create(const wchar_t* path) {
    return CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

bool write_guarded(EXCEPTION_POINTERS* ex, const wchar_t* path) {
    HANDLE file = create(path);
    if (file == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    __try { write_report(file, ex); } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    CloseHandle(file);
    return ok;
}

wchar_t report_path[MAX_PATH + 64];
wchar_t dump_path[MAX_PATH + 64];

LONG WINAPI crash_filter(EXCEPTION_POINTERS* ex) {
    static volatile LONG depth = 0;
    if (InterlockedIncrement(&depth) > 1) {
        // Called again by other_filter, which chains to the filter it replaced (this one).
        InterlockedDecrement(&depth);
        return previous_filter ? previous_filter(ex) : EXCEPTION_CONTINUE_SEARCH;
    }
    if (ex && ex->ExceptionRecord && InterlockedExchange(&writing, 1) == 0) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        swprintf_s(report_path, L"%scrash-%04u-%02u-%02u_%02u-%02u-%02u.log", crash_dir, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        swprintf_s(dump_path, L"%scrash-%04u-%02u-%02u_%02u-%02u-%02u.dmp", crash_dir, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        const bool logged = write_guarded(ex, report_path);
        if (write_dump) {
            HANDLE file = create(dump_path);
            if (file != INVALID_HANDLE_VALUE) {
                DumpExceptionInfo info = {GetCurrentThreadId(), ex, FALSE};
                BOOL dumped = FALSE;
                __try { dumped = write_dump(GetCurrentProcess(), GetCurrentProcessId(), file, 0 /* MiniDumpNormal */, &info, nullptr, nullptr); }
                __except (EXCEPTION_EXECUTE_HANDLER) { dumped = FALSE; }
                CloseHandle(file);
                if (!dumped) DeleteFileW(dump_path);
            }
        }
        if (logged) {
            wchar_t line[MAX_PATH + 128];
            swprintf_s(line, L"BLSE: crash log written to %s\n", report_path);
            OutputDebugStringW(line);
        }
        InterlockedExchange(&writing, 0);
    }
    const LPTOP_LEVEL_EXCEPTION_FILTER next = other_filter ? other_filter : previous_filter;
    const LONG result = next ? next(ex) : EXCEPTION_CONTINUE_SEARCH;
    InterlockedDecrement(&depth);
    return result;
}

// Keeps the newest `keep_reports` crash-*.log files (and their .dmp files).
void prune_reports() {
    struct Entry { FILETIME time; wchar_t name[MAX_PATH]; };
    static Entry entries[256];
    std::size_t count = 0;
    wchar_t pattern[MAX_PATH + 16];
    swprintf_s(pattern, L"%scrash-*.log", crash_dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (count < 256) { entries[count].time = fd.ftLastWriteTime; wcscpy_s(entries[count].name, fd.cFileName); ++count; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (count <= keep_reports) return;
    std::sort(entries, entries + count, [](const Entry& a, const Entry& b) { return CompareFileTime(&a.time, &b.time) > 0; });
    for (std::size_t i = keep_reports; i < count; ++i) {
        wchar_t path[MAX_PATH * 2];
        swprintf_s(path, L"%s%s", crash_dir, entries[i].name);
        DeleteFileW(path);
        const std::size_t n = wcslen(path);
        if (n > 4) { wcscpy_s(path + n - 4, 5, L".dmp"); DeleteFileW(path); }
    }
}
}

bool install_thread_crash_log(const CrashReportInfo& info, const std::wstring& directory, const char** reason) {
    if (reason) *reason = "";
    if (filter_installed) return true;
    if (directory.empty() || directory.size() >= MAX_PATH - 40) { if (reason) *reason = "the BLSE folder path is too long"; return false; }
    wcscpy_s(crash_dir, directory.c_str());
    thread_info = info;
    // Loaded now: loading a DLL while crashing is unreliable.
    if (HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll"))
        write_dump = reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump"));
    prune_reports();
    previous_filter = SetUnhandledExceptionFilter(crash_filter);
    if (previous_filter == crash_filter) previous_filter = nullptr;
    filter_installed = true;
    return true;
}

void reassert_thread_crash_log() {
    if (!filter_installed) return;
    const LPTOP_LEVEL_EXCEPTION_FILTER current = SetUnhandledExceptionFilter(crash_filter);
    // Someone replaced the filter: theirs runs after ours now.
    if (current && current != crash_filter && current != previous_filter) other_filter = current;
}

bool write_thread_crash_log(EXCEPTION_POINTERS* ex, const wchar_t* path) {
    if (!ex || !ex->ExceptionRecord || !path) return false;
    return write_guarded(ex, path);
}

bool install_crash_report(const CrashReportInfo& info, const char** reason) {
    if (reason) *reason = "";
    if (registered) return true;
    HMODULE tier0 = GetModuleHandleW(L"tier0.dll");
    if (!tier0) { if (reason) *reason = "tier0.dll is not loaded"; return false; }
    auto add = reinterpret_cast<AddCrashHandlerFn>(GetProcAddress(tier0, "AddCrashHandler"));
    auto print = reinterpret_cast<CrashPrintf>(GetProcAddress(tier0, "Crash_printf"));
    if (!add || !print) { if (reason) *reason = "tier0.dll has no AddCrashHandler/Crash_printf"; return false; }
    installed = info;
    game_printf = print;
    add("BLSE", crash_section, 0);
    registered = true;
    // Called last among vectored handlers; only copies the state of fatal-type exceptions.
    AddVectoredExceptionHandler(0, record_exception);
    return true;
}

void describe_crash_value(std::uintptr_t value, char* out, std::size_t size) {
    if (!out || !size) return;
    strncpy_s(out, size, describe_value(value), _TRUNCATE);
}
}
