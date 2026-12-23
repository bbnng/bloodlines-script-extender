#include "console_ui.h"
#include "module_check.h"
#include "patch_registry.h"
#include "split_link.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>

namespace blse {
namespace {

constexpr std::size_t kMaxBufferedLines = 512;
constexpr int kMaxWalkNodes = 16384;

typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
typedef int (__cdecl* SpewOutputFn)(int, const char*);
typedef SpewOutputFn (__cdecl* GetSpewOutputFn)();
typedef void (__cdecl* SetSpewOutputFn)(SpewOutputFn);

// IGameConsole ("GameConsole001") vtable slots verified in GameUI.dll:
//   0: char __thiscall Activate()
//   1: char __thiscall Hide()
//   2: char __thiscall Clear()
//   3: char __thiscall IsConsoleVisible()
//   4: int  __cdecl    Printf(this, const char* msg)
//   5: int  __cdecl    DPrintf(this, const char* msg)
typedef char (__fastcall* ConsoleActivateFn)(void*, void*);
typedef char (__fastcall* ConsoleHideFn)(void*, void*);
typedef char (__fastcall* ConsoleClearFn)(void*, void*);
typedef char (__fastcall* ConsoleIsVisibleFn)(void*, void*);
typedef int  (__cdecl* ConsolePrintfFn)(void*, const char*);

// IVEngineClient ("VEngineClient006") slot 28 (+112): ClientCmd(const char*)
typedef void (__fastcall* ClientCmdFn)(void*, void*, const char*);

// ICvar ("VEngineCvar001"): slot 3 GetCommands(), ConCommandBase slot 1 IsCommand()
typedef void* (__fastcall* GetCommandsFn)(void*, void*);
typedef bool (__fastcall* IsCommandFn)(void*, void*);
constexpr std::size_t kOffParent = 4, kOffNext = 8, kOffName = 0x10, kOffHelp = 0x14, kOffString = 0x20;

MessageBus* g_bus = nullptr;
DWORD g_main_thread = 0;
ConsoleRegistry* g_registry = nullptr;
void (*g_log)(const char*) = nullptr;

std::atomic<bool> g_overhaul_enabled{false};
std::atomic<bool> g_console_open{false};
std::vector<Owner> g_overhaul_owners;
HMODULE g_game_console_module = nullptr;
bool g_bus_subscribed = false;

std::mutex g_buf_mutex;
std::deque<ConsoleLine> g_lines;
std::string g_partial_line;
char g_partial_sev = '0';
std::vector<ConsoleLine> g_pending_publish;
std::atomic<bool> g_has_pending_publish{false};

// Active hooks / engine interfaces
void* g_game_console = nullptr;
void** g_game_console_vt = nullptr;
ConsoleActivateFn g_orig_activate = nullptr;
ConsoleHideFn g_orig_hide = nullptr;
ConsoleClearFn g_orig_clear = nullptr;
ConsolePrintfFn g_orig_printf = nullptr;
ConsolePrintfFn g_orig_dprintf = nullptr;

void* g_engine_client = nullptr;
void* g_icvar = nullptr;

SpewOutputFn g_orig_spew = nullptr;
bool g_spew_hooked = false; // since this engine start
thread_local int g_active_spew_type = -1; // -1 none, 0 msg, 1 warn, 2 assert, 3 err, 4 log

void logf(const char* fmt, ...) {
    if (!g_log) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    g_log(buf);
}

std::string lower_ascii(const char* s) {
    std::string out;
    if (!s) return out;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        out.push_back(static_cast<char>(std::tolower(*p)));
    }
    return out;
}

void publish_line_now(const ConsoleLine& ln) {
    if (!g_bus || !g_overhaul_enabled.load(std::memory_order_relaxed)) return;
    if (g_bus->subscriber_count("blse.console.line") == 0) return;
    std::string payload;
    payload.reserve(1 + ln.text.size());
    payload.push_back(ln.severity);
    payload.append(ln.text);
    try { g_bus->publish("blse.console.line", payload.data(), payload.size()); } catch (...) {}
}

void flush_pending_on_main_thread() {
    if (!g_has_pending_publish.load(std::memory_order_acquire) || !g_bus || GetCurrentThreadId() != g_main_thread) return;
    std::vector<ConsoleLine> batch;
    {
        std::lock_guard<std::mutex> lock(g_buf_mutex);
        if (g_pending_publish.empty()) {
            g_has_pending_publish.store(false, std::memory_order_release);
            return;
        }
        batch.swap(g_pending_publish);
        g_has_pending_publish.store(false, std::memory_order_release);
    }
    for (const auto& ln : batch) publish_line_now(ln);
}

void push_completed_line_locked(char sev, std::string text, std::vector<ConsoleLine>& immediate_out) {
    if (text.size() > 1024) text.resize(1024);
    ConsoleLine ln{sev, std::move(text)};
    g_lines.push_back(ln);
    while (g_lines.size() > kMaxBufferedLines) g_lines.pop_front();
    if (g_overhaul_enabled.load(std::memory_order_relaxed)) {
        if (g_main_thread && GetCurrentThreadId() == g_main_thread) {
            immediate_out.push_back(std::move(ln));
        } else if (g_pending_publish.size() < kMaxBufferedLines) {
            g_pending_publish.push_back(std::move(ln));
            g_has_pending_publish.store(true, std::memory_order_release);
        }
    }
}

char effective_severity(char base_sev, const char*& text_ptr) {
    if (!text_ptr) return base_sev;
    char sev = base_sev;
    // VTMB CGameConsoleDialog color prefixes: 0x01 normal, 0x02 accent/warning.
    if (static_cast<unsigned char>(*text_ptr) == 1) {
        ++text_ptr;
    } else if (static_cast<unsigned char>(*text_ptr) == 2) {
        sev = '2';
        ++text_ptr;
    }
    if (g_active_spew_type == 1) sev = '2';
    else if (g_active_spew_type == 2 || g_active_spew_type == 3) sev = '3';
    else if (sev == '0') {
        // Heuristic highlight for common Source Engine error/warning lines emitted directly via Con_Printf.
        if (_strnicmp(text_ptr, "Unknown command", 15) == 0 ||
            _strnicmp(text_ptr, "Error", 5) == 0 ||
            _strnicmp(text_ptr, "ERROR", 5) == 0 ||
            _strnicmp(text_ptr, "Traceback", 9) == 0) {
            sev = '3';
        } else if (_strnicmp(text_ptr, "Warning", 7) == 0 ||
                   _strnicmp(text_ptr, "WARNING", 7) == 0) {
            sev = '2';
        }
    }
    return sev;
}

// ------------------------------------------------------------------ Hooks

char __fastcall hook_console_activate(void* self, void* edx) {
    if (g_overhaul_enabled.load(std::memory_order_relaxed) && GetCurrentThreadId() == g_main_thread) {
        console_ui_publish_toggle("open");
        return 1;
    }
    return g_orig_activate ? g_orig_activate(self, edx) : 0;
}

char __fastcall hook_console_hide(void* self, void* edx) {
    if (g_overhaul_enabled.load(std::memory_order_relaxed) && GetCurrentThreadId() == g_main_thread) {
        console_ui_publish_toggle("close");
    }
    return g_orig_hide ? g_orig_hide(self, edx) : 0;
}

char __fastcall hook_console_clear(void* self, void* edx) {
    console_ui_clear_buffer();
    if (g_bus && GetCurrentThreadId() == g_main_thread && g_bus->subscriber_count("blse.console.clear") > 0) {
        try { g_bus->publish("blse.console.clear", nullptr, 0); } catch (...) {}
    }
    return g_orig_clear ? g_orig_clear(self, edx) : 0;
}

int __cdecl hook_console_printf(void* self, const char* msg) {
    if (msg && *msg) {
        const char* p = msg;
        const char sev = effective_severity('0', p);
        console_ui_ingest_text(sev, p);
    }
    return g_orig_printf ? g_orig_printf(self, msg) : 0;
}

int __cdecl hook_console_dprintf(void* self, const char* msg) {
    if (msg && *msg) {
        const char* p = msg;
        const char sev = effective_severity('1', p);
        console_ui_ingest_text(sev, p);
    }
    return g_orig_dprintf ? g_orig_dprintf(self, msg) : 0;
}

int __cdecl hook_spew_output(int spew_type, const char* msg) {
    const int prev = g_active_spew_type;
    g_active_spew_type = spew_type;
    if (!g_game_console && msg && *msg) {
        // Capture early startup spew before GameUI.dll loads GameConsole001.
        const char* p = msg;
        const char sev = effective_severity('0', p);
        console_ui_ingest_text(sev, p);
    }
    int r = g_orig_spew ? g_orig_spew(spew_type, msg) : 1;
    g_active_spew_type = prev;
    return r;
}

bool swap_vtable_entry(void** slot, void* replacement, void** out_orig, const char* label) {
    if (!slot) return false;
    void* cur = *slot;
    if (cur == replacement) return true;
    void* const previous = *out_orig;
    *out_orig = cur; // before the slot changes: the detour may be called at once
    void* next = replacement;
    if (!write_protected(slot, &next, sizeof(void*))) { *out_orig = previous; return false; }
    claim_internal_patch(slot, sizeof(void*), PatchKind::pointer, label, &cur);
    return true;
}

// tier0.dll's SpewOutputFunc: classifies warnings and errors and catches output from before GameUI.dll
// is loaded. Once per engine start (an engine that starts again sets its own function): a function
// set later by someone else may call this one, so hooking over it would go round in circles.
void ensure_spew_hook() {
    if (g_spew_hooked) return;
    HMODULE tier0 = GetModuleHandleW(L"tier0.dll");
    if (!tier0) return;
    auto get_fn = reinterpret_cast<GetSpewOutputFn>(GetProcAddress(tier0, "GetSpewOutputFunc"));
    auto set_fn = reinterpret_cast<SetSpewOutputFn>(GetProcAddress(tier0, "SpewOutputFunc"));
    if (!get_fn || !set_fn) return;
    const SpewOutputFn cur = get_fn();
    if (!cur) return;
    g_spew_hooked = true;
    if (cur == hook_spew_output) return; // still there
    g_orig_spew = cur;
    set_fn(hook_spew_output);
}

// ------------------------------------------------------------------ Engine command exec & CVar walk

bool call_client_cmd_seh(void* ec, const char* line) {
    __try {
        void** vt = *static_cast<void***>(ec);
        if (!vt || !vt[28]) return false;
        reinterpret_cast<ClientCmdFn>(vt[28])(ec, nullptr, line);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void exec_console_line(const char* line) {
    if (!line || !*line) return;
    // Always trim trailing CR/LF so we pass a single clean command string.
    std::string cmd(line);
    while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == '\n')) cmd.pop_back();
    if (cmd.empty()) return;

    // Handle local clear immediately in case GameConsole001 isn't hooked yet.
    if (_stricmp(cmd.c_str(), "clear") == 0 && !g_game_console) {
        console_ui_clear_buffer();
        if (g_bus && g_bus->subscriber_count("blse.console.clear") > 0) {
            try { g_bus->publish("blse.console.clear", nullptr, 0); } catch (...) {}
        }
        return;
    }

    if (g_engine_client && call_client_cmd_seh(g_engine_client, cmd.c_str())) {
        return;
    }
    if (g_registry) {
        g_registry->execute(cmd.c_str());
    }
}

struct RawCvarEntry {
    char name[96];
    bool is_cvar;
    char detail[96];
};

bool collect_cvar_entries_seh(void* icvar, RawCvarEntry* out, int cap, int& count) {
    count = 0;
    __try {
        void** vt = *static_cast<void***>(icvar);
        if (!vt || !vt[3]) return false;
        const auto* node = static_cast<const unsigned char*>(reinterpret_cast<GetCommandsFn>(vt[3])(icvar, nullptr));
        for (int i = 0; node && i < kMaxWalkNodes && count < cap; ++i) {
            const auto* parent = *reinterpret_cast<const unsigned char* const*>(node + kOffParent);
            if (!parent) parent = node;
            const char* name = *reinterpret_cast<const char* const*>(parent + kOffName);
            if (name && name[0]) {
                void** pvt = *reinterpret_cast<void** const*>(parent);
                bool is_cmd = true;
                if (pvt && pvt[1]) {
                    is_cmd = reinterpret_cast<IsCommandFn>(pvt[1])(const_cast<unsigned char*>(parent), nullptr);
                }
                RawCvarEntry& e = out[count++];
                std::size_t ni = 0;
                for (; ni + 1 < sizeof(e.name) && name[ni]; ++ni) e.name[ni] = name[ni];
                e.name[ni] = '\0';
                e.is_cvar = !is_cmd;
                e.detail[0] = '\0';
                const char* src = nullptr;
                if (!is_cmd) {
                    src = *reinterpret_cast<const char* const*>(parent + kOffString);
                } else {
                    src = *reinterpret_cast<const char* const*>(parent + kOffHelp);
                }
                if (src && src[0]) {
                    std::size_t di = 0;
                    for (; di + 1 < sizeof(e.detail) && src[di] && src[di] != '\n' && src[di] != '\r'; ++di) e.detail[di] = src[di];
                    e.detail[di] = '\0';
                }
            }
            node = *reinterpret_cast<const unsigned char* const*>(node + kOffNext);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return count > 0;
    }
}

void handle_complete_req(const char* prefix) {
    if (!g_bus || g_bus->subscriber_count("blse.console.complete_res") == 0) return;
    std::vector<ConsoleCompletion> all;
    if (g_icvar) {
        static std::vector<RawCvarEntry> scratch;
        if (scratch.size() < 4096) scratch.resize(4096);
        int count = 0;
        if (collect_cvar_entries_seh(g_icvar, scratch.data(), static_cast<int>(scratch.size()), count)) {
            all.reserve(static_cast<std::size_t>(count));
            for (int i = 0; i < count; ++i) {
                all.push_back({scratch[static_cast<std::size_t>(i)].name,
                               scratch[static_cast<std::size_t>(i)].is_cvar,
                               scratch[static_cast<std::size_t>(i)].detail});
            }
        }
    }
    if (g_registry) {
        for (const auto& nm : g_registry->names()) {
            bool dup = false;
            for (const auto& existing : all) {
                if (_stricmp(existing.name.c_str(), nm.c_str()) == 0) { dup = true; break; }
            }
            if (!dup) all.push_back({nm, false, ""});
        }
    }
    const auto ranked = console_ui_rank_completions(all, prefix ? prefix : "", 16);
    std::string payload;
    for (const auto& item : ranked) {
        payload.append(item.name);
        payload.push_back('\0');
        payload.push_back(item.is_cvar ? '1' : '0');
        payload.push_back('\0');
        payload.append(item.detail);
        payload.push_back('\0');
    }
    try { g_bus->publish("blse.console.complete_res", payload.data(), payload.size()); } catch (...) {}
}

// ------------------------------------------------------------------ Bus subscribers

void on_bus_overhaul(const char*, const void* payload, std::size_t size, void*) {
    bool on = false;
    if (payload && size >= 1) {
        const unsigned char b = *static_cast<const unsigned char*>(payload);
        on = (b == '1' || b == 1);
    }
    console_ui_set_overhaul(0, on);
}

void on_bus_state(const char*, const void* payload, std::size_t size, void*) {
    bool open = false;
    if (payload && size >= 1) {
        const unsigned char b = *static_cast<const unsigned char*>(payload);
        open = (b == '1' || b == 1);
    }
    g_console_open.store(open && g_overhaul_enabled.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

void on_bus_sync(const char*, const void*, std::size_t, void*) {
    if (!g_bus || !g_overhaul_enabled.load(std::memory_order_relaxed)) return;
    std::vector<ConsoleLine> snap = console_ui_buffered_lines();
    for (const auto& ln : snap) publish_line_now(ln);
}

void on_bus_exec(const char*, const void* payload, std::size_t size, void*) {
    if (!payload || size == 0 || GetCurrentThreadId() != g_main_thread) return;
    std::string line(static_cast<const char*>(payload), strnlen(static_cast<const char*>(payload), size));
    if (line.empty()) return;
    exec_console_line(line.c_str());
}

void on_bus_complete(const char*, const void* payload, std::size_t size, void*) {
    if (GetCurrentThreadId() != g_main_thread) return;
    std::string prefix;
    if (payload && size > 0) {
        prefix.assign(static_cast<const char*>(payload), strnlen(static_cast<const char*>(payload), size));
    }
    handle_complete_req(prefix.c_str());
}

} // namespace

// ------------------------------------------------------------------ Public API

void init_console_ui(MessageBus& bus, DWORD main_thread, ConsoleRegistry* registry, void (*log)(const char*)) {
    g_bus = &bus;
    g_main_thread = main_thread;
    g_registry = registry;
    g_log = log;

    // Plugin -> BLSE control topics must not start with "blse." (reserved by PluginManager::publish).
    if (!g_bus_subscribed) {
        g_bus_subscribed = true;
        bus.subscribe(internal_owner, "console_ui.overhaul", on_bus_overhaul, nullptr);
        bus.subscribe(internal_owner, "console_ui.state", on_bus_state, nullptr);
        bus.subscribe(internal_owner, "console_ui.sync", on_bus_sync, nullptr);
        bus.subscribe(internal_owner, "console_ui.exec", on_bus_exec, nullptr);
        bus.subscribe(internal_owner, "console_ui.complete_req", on_bus_complete, nullptr);
    }

    ensure_spew_hook();
}

void attach_console_ui(HMODULE engine_dll, HMODULE gameui_dll) {
    ensure_spew_hook();
    if (engine_dll) {
        auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(engine_dll, "CreateInterface"));
        if (create) {
            int rc = 0;
            if (!g_engine_client) {
                void* ec = create("VEngineClient006", &rc);
                if (ec && module_contains(engine_dll, ec)) g_engine_client = ec;
            }
            if (!g_icvar) {
                void* cv = create("VEngineCvar001", &rc);
                if (cv && module_contains(engine_dll, cv)) g_icvar = cv;
            }
        }
    }
    if (gameui_dll) {
        auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(gameui_dll, "CreateInterface"));
        if (create) {
            int rc = 0;
            void* gc = create("GameConsole001", &rc);
            if (gc && module_contains(gameui_dll, gc)) {
                void** vt = *static_cast<void***>(gc);
                if (vt && module_contains(gameui_dll, vt) && module_contains(gameui_dll, vt + 5)) {
                    const bool already_ours =
                        g_game_console_module == gameui_dll && g_game_console_vt == vt &&
                        vt[0] == reinterpret_cast<void*>(&hook_console_activate) &&
                        g_orig_activate && g_orig_hide && g_orig_clear && g_orig_printf && g_orig_dprintf;
                    if (already_ours) {
                        g_game_console = gc;
                    } else {
                        const bool ok =
                            swap_vtable_entry(&vt[0], reinterpret_cast<void*>(&hook_console_activate), reinterpret_cast<void**>(&g_orig_activate), "GameConsole::Activate") &&
                            swap_vtable_entry(&vt[1], reinterpret_cast<void*>(&hook_console_hide), reinterpret_cast<void**>(&g_orig_hide), "GameConsole::Hide") &&
                            swap_vtable_entry(&vt[2], reinterpret_cast<void*>(&hook_console_clear), reinterpret_cast<void**>(&g_orig_clear), "GameConsole::Clear") &&
                            swap_vtable_entry(&vt[4], reinterpret_cast<void*>(&hook_console_printf), reinterpret_cast<void**>(&g_orig_printf), "GameConsole::Printf") &&
                            swap_vtable_entry(&vt[5], reinterpret_cast<void*>(&hook_console_dprintf), reinterpret_cast<void**>(&g_orig_dprintf), "GameConsole::DPrintf");
                        if (ok) {
                            g_game_console        = gc;
                            g_game_console_vt     = vt;
                            g_game_console_module = gameui_dll;
                            logf("console UI: GameConsole001 hooked");
                        }
                    }
                }
            }
        }
    }
}

void console_ui_engine_restart() {
    // Keep g_orig_* and g_game_console_vt/module intact if GameUI.dll stays resident across _restart,
    // so attach_console_ui recognizes its existing vtable hooks instead of nulling the originals.
    g_game_console = nullptr;
    g_engine_client = nullptr;
    g_icvar = nullptr;
    g_spew_hooked = false;
    g_console_open.store(false, std::memory_order_relaxed);
}

// While a mod draws the console, the game's own must not be open: with "-console" it is from the start (the
// game makes it after plugins load), and the main menu's buttons do nothing as long as it is.
void hide_game_console() {
    if (!g_game_console || !g_orig_hide || GetCurrentThreadId() != g_main_thread) return;
    __try {
        void** vt = *static_cast<void***>(g_game_console);
        if (vt && vt[3] && reinterpret_cast<ConsoleIsVisibleFn>(vt[3])(g_game_console, nullptr)) {
            g_orig_hide(g_game_console, nullptr);
            static bool told = false;
            if (!told) logf("console UI: the game's own console was open and is hidden (a mod draws the console)");
            told = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool close_game_console() {
    if (!g_game_console || GetCurrentThreadId() != g_main_thread) return false;
    __try {
        void** vt = *static_cast<void***>(g_game_console);
        if (!vt || !vt[3] || !g_orig_hide || !reinterpret_cast<ConsoleIsVisibleFn>(vt[3])(g_game_console, nullptr)) return false;
        g_orig_hide(g_game_console, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void console_ui_set_overhaul(Owner owner, bool enabled) {
    if (split_role() == split_world) return;
    g_overhaul_owners.erase(std::remove(g_overhaul_owners.begin(), g_overhaul_owners.end(), owner), g_overhaul_owners.end());
    if (enabled) g_overhaul_owners.push_back(owner);
    const bool active = !g_overhaul_owners.empty();
    const bool prev = g_overhaul_enabled.exchange(active, std::memory_order_relaxed);
    if (prev != active) logf("console UI: overhaul %s", active ? "ON" : "OFF");
    if (!active) {
        g_console_open.store(false, std::memory_order_relaxed);
    } else {
        hide_game_console();
    }
}

void console_ui_remove_owner(Owner owner) {
    if (owner == 0) return;
    const std::size_t before = g_overhaul_owners.size();
    g_overhaul_owners.erase(std::remove(g_overhaul_owners.begin(), g_overhaul_owners.end(), owner), g_overhaul_owners.end());
    if (g_overhaul_owners.size() != before && g_overhaul_owners.empty()) {
        g_overhaul_enabled.store(false, std::memory_order_relaxed);
        g_console_open.store(false, std::memory_order_relaxed);
        logf("console UI: overhaul OFF (owner removed)");
    }
}

void console_ui_tick() {
    flush_pending_on_main_thread();
    if (g_overhaul_enabled.load(std::memory_order_relaxed)) hide_game_console();
}

bool console_overhaul_active() {
    return g_overhaul_enabled.load(std::memory_order_relaxed);
}

bool console_ui_is_open() {
    return g_overhaul_enabled.load(std::memory_order_relaxed) && g_console_open.load(std::memory_order_relaxed);
}

void console_ui_publish_toggle(const char* action) {
    if (!g_bus || !action) return;
    if (g_bus->subscriber_count("blse.console.toggle") == 0) return;
    try { g_bus->publish("blse.console.toggle", action, std::strlen(action)); } catch (...) {}
}

void console_ui_publish_key(const char* key_name, bool ctrl, bool shift, bool repeat) {
    if (!g_bus || !key_name || !*key_name) return;
    if (g_bus->subscriber_count("blse.console.key") == 0) return;
    std::string payload(key_name);
    payload.push_back('\0');
    if (ctrl) payload.push_back('C');
    if (shift) payload.push_back('S');
    if (repeat) payload.push_back('R');
    try { g_bus->publish("blse.console.key", payload.data(), payload.size()); } catch (...) {}
}

void console_ui_publish_char(const char* utf8, std::size_t len) {
    if (!g_bus || !utf8 || len == 0) return;
    if (g_bus->subscriber_count("blse.console.char") == 0) return;
    try { g_bus->publish("blse.console.char", utf8, len); } catch (...) {}
}

void console_ui_ingest_text(char severity, const char* text) {
    if (!text || !*text) return;
    std::vector<ConsoleLine> immediate;
    {
        std::lock_guard<std::mutex> lock(g_buf_mutex);
        for (const char* p = text; *p; ++p) {
            const char c = *p;
            if (c == '\r') continue;
            if (c == '\n') {
                push_completed_line_locked(g_partial_line.empty() ? severity : g_partial_sev,
                                           std::move(g_partial_line), immediate);
                g_partial_line.clear();
                g_partial_sev = '0';
            } else {
                if (g_partial_line.empty()) g_partial_sev = severity;
                else if (severity > g_partial_sev && severity != '4') g_partial_sev = severity;
                if (g_partial_line.size() < 1024) g_partial_line.push_back(c);
            }
        }
    }
    for (const auto& ln : immediate) publish_line_now(ln);
}

std::vector<ConsoleLine> console_ui_buffered_lines() {
    std::lock_guard<std::mutex> lock(g_buf_mutex);
    std::vector<ConsoleLine> out(g_lines.begin(), g_lines.end());
    if (!g_partial_line.empty()) out.push_back({g_partial_sev, g_partial_line});
    return out;
}

void console_ui_clear_buffer() {
    std::lock_guard<std::mutex> lock(g_buf_mutex);
    g_lines.clear();
    g_partial_line.clear();
    g_partial_sev = '0';
    g_pending_publish.clear();
    g_has_pending_publish.store(false, std::memory_order_release);
}

std::vector<ConsoleCompletion> console_ui_rank_completions(const std::vector<ConsoleCompletion>& all, const char* prefix, std::size_t limit) {
    const std::string pfx = lower_ascii(prefix);
    std::vector<ConsoleCompletion> starts, contains;
    for (const auto& item : all) {
        if (item.name.empty()) continue;
        const std::string low = lower_ascii(item.name.c_str());
        if (pfx.empty()) {
            starts.push_back(item);
        } else if (low.rfind(pfx, 0) == 0) {
            starts.push_back(item);
        } else if (low.find(pfx) != std::string::npos) {
            contains.push_back(item);
        }
    }
    auto by_name = [](const ConsoleCompletion& a, const ConsoleCompletion& b) {
        return _stricmp(a.name.c_str(), b.name.c_str()) < 0;
    };
    std::sort(starts.begin(), starts.end(), by_name);
    std::sort(contains.begin(), contains.end(), by_name);

    std::vector<ConsoleCompletion> out;
    out.reserve((std::min)(limit, starts.size() + contains.size()));
    for (auto& s : starts) {
        if (out.size() >= limit) break;
        out.push_back(std::move(s));
    }
    if (!pfx.empty() && out.size() < 8) {
        for (auto& c : contains) {
            if (out.size() >= limit) break;
            out.push_back(std::move(c));
        }
    }
    return out;
}

void console_ui_reset_for_tests() {
    g_overhaul_owners.clear();
    g_overhaul_enabled.store(false, std::memory_order_relaxed);
    g_console_open.store(false, std::memory_order_relaxed);
    g_bus_subscribed = false;
    g_game_console = nullptr;
    g_game_console_vt = nullptr;
    g_game_console_module = nullptr;
    console_ui_clear_buffer();
}

} // namespace blse
