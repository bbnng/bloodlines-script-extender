#include "cvars.h"
#include "module_check.h"
#include "blse_api.h"
#include <cstdint>
#include <cstring>
namespace blse {
namespace {
typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
typedef void* (__fastcall* FindVarFn)(void*, void*, const char*);
typedef bool (__fastcall* IsCommandFn)(void*, void*);
typedef void (__fastcall* SetStringFn)(void*, void*, const char*);
constexpr int slot_find_var = 2, slot_is_command = 1, slot_set_string = 6;
constexpr std::size_t off_parent = 4, off_help = 0x14, off_flags = 0x18, off_default = 0x1c, off_string = 0x20, off_float = 0x28;

void* icvar = nullptr;
DWORD cvar_thread = 0;
CvarFindFn test_finder = nullptr;

// Cache of resolved ICvar parent pointers (cleared on init_cvars / cvars_engine_restart / set_cvar_finder).
// Stock engine.dll's ICvar::FindVar is an O(N) linked-list _stricmp over ~1,750 cvars; caching the
// resolved ConVar* still reads live memory on every cvar_get/cvar_set while avoiding repeated list walks.
constexpr std::size_t cvar_cache_cap = 32;
struct CachedCvar {
    char name[64];
    void* var;
};
CachedCvar cvar_cache[cvar_cache_cap] = {};
std::size_t cvar_cache_count = 0;
std::size_t cvar_cache_next = 0;

void clear_cvar_cache() {
    cvar_cache_count = 0;
    cvar_cache_next = 0;
}

void* lookup_cached_cvar(const char* name) {
    for (std::size_t i = 0; i < cvar_cache_count; ++i) {
        if (_stricmp(cvar_cache[i].name, name) == 0) return cvar_cache[i].var;
    }
    return nullptr;
}

void store_cached_cvar(const char* name, void* var) {
    if (!var || !name || !*name) return;
    const std::size_t len = std::strlen(name);
    if (len >= sizeof(CachedCvar::name)) return;
    std::size_t slot = cvar_cache_count < cvar_cache_cap ? cvar_cache_count++ : (cvar_cache_next++ % cvar_cache_cap);
    std::memcpy(cvar_cache[slot].name, name, len + 1);
    cvar_cache[slot].var = var;
}

void** vtable_of(void* o) { return *static_cast<void***>(o); }

// The ConVar for `name` (its registered parent object), or null. No C++ objects here (SEH).
void* find_var_raw(const char* name) {
    __try {
        void* var = test_finder ? test_finder(name) : icvar ? reinterpret_cast<FindVarFn>(vtable_of(icvar)[slot_find_var])(icvar, nullptr, name) : nullptr;
        if (!var) return nullptr;
        void* parent = *reinterpret_cast<void**>(static_cast<unsigned char*>(var) + off_parent);
        if (!parent) parent = var;
        if (reinterpret_cast<IsCommandFn>(vtable_of(parent)[slot_is_command])(parent, nullptr)) return nullptr;
        return parent;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void* find_var(const char* name) {
    if (!test_finder && icvar) {
        if (void* cached = lookup_cached_cvar(name)) return cached;
        void* found = find_var_raw(name);
        if (found) store_cached_cvar(name, found);
        return found;
    }
    return find_var_raw(name);
}
bool copy_text(const void* object, std::size_t offset, char* out, std::size_t size) {
    out[0] = 0;
    __try {
        const char* s = *reinterpret_cast<const char* const*>(static_cast<const unsigned char*>(object) + offset);
        if (!s) return true;
        std::size_t i = 0;
        for (; i + 1 < size && s[i]; ++i) out[i] = s[i];
        out[i] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return false;
    }
}
bool read_numbers(const void* object, int& flags, float& number) {
    __try {
        const auto* b = static_cast<const unsigned char*>(object);
        flags = *reinterpret_cast<const int*>(b + off_flags);
        number = *reinterpret_cast<const float*>(b + off_float);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool set_string(void* var, const char* value) {
    __try {
        reinterpret_cast<SetStringFn>(vtable_of(var)[slot_set_string])(var, nullptr, value);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool allowed() { return GetCurrentThreadId() == cvar_thread && (icvar || test_finder); }

// ---------------------------------------------------------------- the list of all of them (b0.5.35)
// ICvar slot 3 GetCommands (engine.dll 0x200452f0: jmp to mov eax,[0x20a3f45c]; ret) returns the head
// of the engine's list. Each node: +4 the registered object (as FindVar reads it), +8 the next node.
constexpr int slot_get_commands = 3;
constexpr std::size_t off_next = 8, off_name = 0x10;
constexpr int max_list = 16384;
const void* const* list_head = nullptr; // the address holding the first node
const void* const* test_head = nullptr;

// The absolute address the code at `code` loads and returns (following one jmp), or null.
const void* const* head_from_code(const unsigned char* code) {
    __try {
        if (code[0] == 0xE9) {
            std::int32_t rel = 0;
            std::memcpy(&rel, code + 1, 4);
            code = code + 5 + rel;
        }
        if (code[0] != 0xA1 || code[5] != 0xC3) return nullptr;
        const void* const* p = nullptr;
        std::memcpy(&p, code + 1, 4);
        return p;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
const void* read_pointer(const void* p, std::size_t offset) {
    __try { return *reinterpret_cast<const void* const*>(static_cast<const unsigned char*>(p) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool is_command(void* parent) {
    __try { return reinterpret_cast<IsCommandFn>(vtable_of(parent)[slot_is_command])(parent, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
}
const void* first_node() {
    const void* const* head = test_head ? test_head : list_head;
    return head ? read_pointer(head, 0) : nullptr;
}
// Every variable: (object, name); commands too if asked.
template <class F> void each_var(bool commands, F&& f) {
    int n = 0;
    for (const void* node = first_node(); node && n < max_list; node = read_pointer(node, off_next), ++n) {
        void* var = const_cast<void*>(read_pointer(node, off_parent));
        if (!var) var = const_cast<void*>(node);
        if (!commands && is_command(var)) continue;
        char name[128];
        if (!copy_text(var, off_name, name, sizeof(name)) || !name[0]) continue;
        f(var, name);
    }
}

// Change events: the values as last seen.
struct Seen { void* var; std::string name, value; };
std::vector<Seen> seen;
DWORD last_scan = 0;
}

bool init_cvars(HMODULE engine) {
    icvar = nullptr;
    clear_cvar_cache();
    cvar_thread = GetCurrentThreadId();
    auto create = engine ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(engine, "CreateInterface")) : nullptr;
    if (!create) return false;
    int code = 0;
    void* cvar = create("VEngineCvar001", &code);
    if (!cvar || !module_contains(engine, cvar)) return false;
    void** vt = vtable_of(cvar);
    if (!module_contains(engine, vt) || !is_module_code(engine, vt[slot_find_var])) return false;
    icvar = cvar;
    seen.clear();
    list_head = nullptr;
    if (is_module_code(engine, vt[slot_get_commands])) {
        const void* const* head = head_from_code(static_cast<const unsigned char*>(vt[slot_get_commands]));
        if (head && module_contains(engine, head)) list_head = head;
    }
    return true;
}

void cvars_engine_restart() { clear_cvar_cache(); }

bool cvar_list_available() { return (list_head || test_head) && allowed(); }

std::vector<std::string> cvar_names(bool commands) {
    std::vector<std::string> out;
    if (!cvar_list_available()) return out;
    each_var(commands, [&](void*, const char* name) { out.push_back(name); });
    return out;
}

void cvar_tick(MessageBus* bus) {
    if (!bus || !cvar_list_available()) return;
    if (!bus->subscriber_count(BLSE_MSG_CVAR_CHANGED)) { seen.clear(); return; } // nobody listens: no work
    const DWORD now = GetTickCount();
    if (!seen.empty() && now - last_scan < 500) return; // twice a second
    last_scan = now;
    const bool first = seen.empty();
    struct Change { std::string name, old_value, new_value; };
    std::vector<Change> changes;
    std::size_t at = 0;
    try {
        each_var(false, [&](void* var, const char* name) {
            char value[512];
            copy_text(var, off_string, value, sizeof(value));
            // The list rarely changes (new DLLs register theirs): usually the same order.
            Seen* s = nullptr;
            // The same object and name: a DLL loaded again may put another variable where one was.
            if (at < seen.size() && seen[at].var == var && seen[at].name == name) s = &seen[at];
            else for (auto& e : seen) if (e.var == var && e.name == name) { s = &e; break; }
            if (!s) {
                seen.push_back({var, name, value}); // a new variable: no event
                at = seen.size();
                return;
            }
            at = static_cast<std::size_t>(s - seen.data()) + 1; // after the match, also one found by the search
            if (s->value == value) return;
            if (!first) changes.push_back({s->name, s->value, value});
            s->value = value;
        });
    } catch (...) { return; }
    for (const auto& c : changes) {
        std::string payload = c.name;
        payload.push_back('\0');
        payload += c.old_value;
        payload.push_back('\0');
        payload += c.new_value;
        try { bus->publish(BLSE_MSG_CVAR_CHANGED, payload.data(), payload.size()); } catch (...) {}
    }
}

void set_cvar_list(const void* const* head) { test_head = head; seen.clear(); }

bool cvars_available() { return icvar != nullptr || test_finder != nullptr; }

bool cvar_get(const char* name, CvarInfo& out) {
    if (!name || !*name || !allowed()) return false;
    void* var = find_var(name);
    if (!var) return false;
    char text[512];
    if (!copy_text(var, off_string, text, sizeof(text))) return false;
    out.value = text;
    copy_text(var, off_default, text, sizeof(text));
    out.default_value = text;
    copy_text(var, off_help, text, sizeof(text));
    out.help = text;
    read_numbers(var, out.flags, out.number);
    return true;
}

bool cvar_get_float(const char* name, float& out) {
    out = 0.0f;
    if (!name || !*name || !allowed()) return false;
    void* var = find_var(name);
    if (!var) return false;
    int flags = 0;
    return read_numbers(var, flags, out);
}

bool cvar_set(const char* name, const char* value) {
    if (!name || !*name || !value || !allowed()) return false;
    void* var = find_var(name);
    return var && set_string(var, value);
}

void set_cvar_finder(CvarFindFn find, unsigned long thread) {
    clear_cvar_cache();
    test_finder = find;
    cvar_thread = thread;
}
}
