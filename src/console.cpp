#include "console.h"
#include "module_check.h"
#include "split_bridge.h"
#include "split_link.h"
#include <cstdio>
#include <cstring>
namespace blse {
// ------------------------------------------------------------------ EngineCommand
void* EngineCommand::slot0_destroy(unsigned) { return this; } // static lifetime: never freed by the engine
bool EngineCommand::is_command() const { return true; }
void EngineCommand::slot2_create(const char*, const char*, int) {}
void EngineCommand::slot3_init() {}
int EngineCommand::autocomplete(const char*, char (*)[64]) { return 0; }
bool EngineCommand::can_autocomplete() { return false; }
void EngineCommand::dispatch() {
    try { if (registry_) registry_->dispatch(*this); } catch (...) {} // never unwind into the engine
}
void EngineCommand::slot7_create(const char*, void*, const char*, int, void*) {}

// ------------------------------------------------------------------ ConsoleRegistry
const char* describe(AddCommand result) {
    switch (result) {
    case AddCommand::ok: return "ok";
    case AddCommand::invalid_name: return "invalid name (use 1-63 letters, digits or '_'; 'blse_' is reserved)";
    case AddCommand::name_taken: return "the game already has a command or variable with this name";
    case AddCommand::owned_by_other: return "another mod already registered this command";
    }
    return "unknown result";
}

bool valid_command_name(const char* name, Owner owner) {
    if (!name || !*name) return false;
    std::size_t n = 0;
    for (const char* p = name; *p; ++p, ++n) {
        const char c = *p;
        if (n >= 63 || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return owner == 0 || _strnicmp(name, "blse_", 5) != 0;
}

bool ConsoleRegistry::register_entry(Entry& e) {
    EngineCommand& c = *e.object;
    c.parent = &c;
    c.next = nullptr;
    c.registered = false;
    c.name = e.name.c_str();
    c.help = e.help.c_str();
    if (!engine_->add(&c)) return false;
    c.registered = true;
    return true;
}

void ConsoleRegistry::attach(ConsoleEngine* engine) {
    engine_ = engine;
    if (!engine_) return;
    for (auto& e : entries_) {
        if (engine_->contains(e->object.get())) continue; // the engine kept its list
        char line[200];
        if (engine_->name_taken(e->name.c_str())) {
            sprintf_s(line, "console: '%.63s' is now taken by the game; not registered", e->name.c_str());
            log_(line);
        } else if (!register_entry(*e)) {
            sprintf_s(line, "console: the engine did not accept '%.63s'", e->name.c_str());
            log_(line);
        }
    }
}

AddCommand ConsoleRegistry::add(Owner owner, const char* name, const char* help, CommandHandler handler, void* user) {
    if (!valid_command_name(name, owner) || !handler) return AddCommand::invalid_name;
    for (auto& e : entries_) {
        if (_stricmp(e->name.c_str(), name)) continue;
        if (e->owner != owner) return AddCommand::owned_by_other;
        e->handler = handler;
        e->user = user;
        e->help = help ? help : "";
        e->object->help = e->help.c_str();
        return AddCommand::ok;
    }
    if (engine_ && engine_->name_taken(name)) return AddCommand::name_taken;
    entries_.reserve(entries_.size() + 1);
    auto e = std::make_unique<Entry>(Entry{owner, name, help ? help : "", handler, user, std::make_unique<EngineCommand>(this)});
    e->object->index = entries_.size();
    e->object->name = e->name.c_str();
    e->object->help = e->help.c_str();
    if (engine_ && !register_entry(*e)) { e.release(); return AddCommand::name_taken; } // the engine may still link it: kept
    entries_.push_back(std::move(e));
    return AddCommand::ok;
}

void ConsoleRegistry::clear_handlers(Owner owner) {
    for (auto& e : entries_) if (e->owner == owner) { e->handler = nullptr; e->user = nullptr; }
}

void ConsoleRegistry::print(const char* text) {
    if (!text) return;
    if (capture_) *capture_ += text;
    if (engine_) engine_->print(text);
}

void ConsoleRegistry::dispatch(const EngineCommand& command) {
    if (GetCurrentThreadId() != thread_ || !engine_ || command.index >= entries_.size()) return;
    Entry& e = *entries_[command.index];
    if (e.object.get() != &command) return;
    if (!e.handler) {
        char line[200];
        sprintf_s(line, "%.63s: not available (its mod has not registered it again since the engine restarted, or was disabled after a crash)\n",
                  e.name.c_str());
        engine_->print(line);
        return;
    }
    std::vector<const char*> argv;
    const char* args = "";
    engine_->arguments(argv, args);
    if (argv.empty()) argv.push_back(e.name.c_str());
    const std::string arg_copy = args ? args : "";
    const CommandArgs a = {static_cast<int>(argv.size()), argv.data(), arg_copy.c_str()};
    try {
        OwnerScope scope(e.owner);
        e.handler(e.user, a);
    } catch (...) {
        char line[160];
        sprintf_s(line, "%.63s: the command failed with a C++ exception\n", e.name.c_str());
        engine_->print(line);
        log_(line);
    }
    // 0.7.2: forward typed commands from the game window to the world process.
    if (split_role() == split_screen && split_linked() && !split_mirrored()) {
        LinkWriter w;
        w.str(e.name);
        w.str(arg_copy);
        split_bridge_send("cmd", w);
    }
}

namespace {
void tokenize_args(const char* name, const char* args, std::vector<std::string>& storage, std::vector<const char*>& argv) {
    storage.clear();
    argv.clear();
    storage.push_back(name ? name : "");
    const char* p = args ? args : "";
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        std::string tok;
        if (*p == '"') {
            ++p;
            while (*p && *p != '"') tok.push_back(*p++);
            if (*p == '"') ++p;
        } else {
            while (*p && *p != ' ' && *p != '\t') tok.push_back(*p++);
        }
        storage.push_back(std::move(tok));
    }
    argv.reserve(storage.size());
    for (const auto& s : storage) argv.push_back(s.c_str());
}
}

bool ConsoleRegistry::run(const char* name, const char* args, std::string* captured) {
    if (GetCurrentThreadId() != thread_ || !name || !*name) return false;
    Entry* found = nullptr;
    for (auto& e : entries_) {
        if (_stricmp(e->name.c_str(), name) == 0) { found = e.get(); break; }
    }
    if (!found || !found->handler) return false;
    std::vector<std::string> storage;
    std::vector<const char*> argv;
    tokenize_args(found->name.c_str(), args, storage, argv);
    const CommandArgs a = {static_cast<int>(argv.size()), argv.data(), args ? args : ""};
    struct CaptureGuard {
        std::string*& slot;
        std::string* prev;
        CaptureGuard(std::string*& s, std::string* next) : slot(s), prev(s) { slot = next; }
        ~CaptureGuard() { slot = prev; }
    } capture_guard(capture_, captured);
    try {
        MirroredScope mirrored;
        OwnerScope scope(found->owner);
        found->handler(found->user, a);
    } catch (...) {
        char line[160];
        sprintf_s(line, "%.63s: the command failed with a C++ exception\n", found->name.c_str());
        print(line);
        if (log_) log_(line);
    }
    return true;
}

bool ConsoleRegistry::execute(const char* line) {
    if (!engine_ || !line || GetCurrentThreadId() != thread_) return false;
    const std::size_t n = std::strlen(line);
    if (n == 0 || n > 1023 || std::strpbrk(line, "\r\n")) return false;
    return engine_->execute(line);
}

std::vector<std::string> ConsoleRegistry::names() const {
    std::vector<std::string> out;
    for (auto& e : entries_) out.push_back(e->name);
    return out;
}

// ------------------------------------------------------------------ EngineConsole
namespace {
typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
// thiscall methods called as fastcall with an unused EDX (same stack layout and cleanup).
typedef void (__fastcall* RegisterFn)(void*, void*, void*);  // ICvar slot 0: RegisterConCommandBase
typedef void* (__fastcall* GetCommandsFn)(void*, void*);     // ICvar slot 3: GetCommands
typedef const char* (__fastcall* ArgsFn)(void*, void*);      // IVEngineServer: Cmd_Args
typedef const char* (__fastcall* ArgvFn)(void*, void*, int); // IVEngineServer: Cmd_Argv
typedef int (__fastcall* ArgcFn)(void*, void*);              // IVEngineServer: Cmd_Argc
constexpr int cvar_register = 0, cvar_get_commands = 3, cvar_slots = 4;
constexpr int server_args = 83, server_argv = 84, server_argc = 85, server_slots = 86; // +0x14c/+0x150/+0x154
// IVEngineServer slot 59: ServerCommand(const char*) (engine rva 0x1095c0, "Error, bad server command"):
// adds the line to the command buffer if it ends with a line break or ';'.
constexpr int server_command = 59;
const unsigned char server_command_code[8] = {0x8B, 0x54, 0x24, 0x04, 0x57, 0x83, 0xC9, 0xFF}; // mov edx,[esp+4]; push edi; or ecx,-1
typedef void (__fastcall* ServerCommandFn)(void*, void*, const char*);
constexpr int max_list = 100000, max_args = 64;

void** vtable_of(void* object) { return *static_cast<void***>(object); }

bool valid_interface(HMODULE module, void* object, int slots) {
    if (!module_contains(module, object)) return false;
    void** vt = vtable_of(object);
    if (!module_contains(module, vt) || !module_contains(module, vt + slots - 1)) return false;
    // Each slot must be code, in this module or another loaded one: a slot may be hooked (b0.5.48:
    // BLSE's own level change event hooks VEngineServer014 slot 9; another mod may hook others).
    for (int i = 0; i < slots; ++i) if (!is_module_code(module, vt[i]) && !is_code(vt[i])) return false;
    return true;
}
}

// The engine's view of a list entry: ConCommandBase fields.
struct EngineConsole::Base {
    void* vtable;
    Base* parent;
    Base* next;
    bool registered;
    const char* name;
};

EngineConsole* EngineConsole::bind(HMODULE engine, const char** reason) {
    auto create = engine ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(engine, "CreateInterface")) : nullptr;
    if (!create) { *reason = "engine.dll has no CreateInterface export"; return nullptr; }
    int code = 0;
    void* cvar = create("VEngineCvar001", &code);
    if (!cvar || !valid_interface(engine, cvar, cvar_slots)) { *reason = "VEngineCvar001 unavailable or failed validation"; return nullptr; }
    void* server = create("VEngineServer014", &code);
    if (!server || !valid_interface(engine, server, server_slots)) { *reason = "VEngineServer014 unavailable or failed validation"; return nullptr; }
    auto* c = new EngineConsole();
    c->cvar_ = cvar;
    c->server_ = server;
    if (HMODULE tier0 = GetModuleHandleW(L"tier0.dll"))
        c->msg_ = reinterpret_cast<void (__cdecl*)(const char*, ...)>(GetProcAddress(tier0, "Msg"));
    *reason = "ready";
    return c;
}

namespace {
bool same_bytes(const void* code, const unsigned char* expected, std::size_t n) {
    __try { return std::memcmp(code, expected, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_server_command(void* fn, void* server, const char* line) {
    __try { reinterpret_cast<ServerCommandFn>(fn)(server, nullptr, line); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}

bool EngineConsole::execute(const char* line) {
    void* fn = vtable_of(server_)[server_command];
    if (!same_bytes(fn, server_command_code, sizeof(server_command_code))) return false;
    std::string text = line;
    text += '\n';
    return call_server_command(fn, server_, text.c_str());
}

const EngineConsole::Base* EngineConsole::first() {
    return static_cast<const Base*>(reinterpret_cast<GetCommandsFn>(vtable_of(cvar_)[cvar_get_commands])(cvar_, nullptr));
}

namespace {
// Walks the engine's list under SEH so a corrupt entry (e.g. from another mod) cannot crash the game.
// Returns 1 if `visit` matched, 0 if not, -1 on a fault. No C++ objects may live in this function.
template <class Visit> int walk(const void* head, Visit visit) {
    __try {
        auto* node = static_cast<const unsigned char*>(head);
        for (int i = 0; node && i < max_list; ++i) {
            auto* parent = *reinterpret_cast<const unsigned char* const*>(node + 4);
            const char* name = parent ? *reinterpret_cast<const char* const*>(parent + 0x10) : nullptr;
            if (visit(node, name)) return 1;
            node = *reinterpret_cast<const unsigned char* const*>(node + 8);
        }
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
}

bool EngineConsole::contains(const EngineCommand* command) {
    const void* target = command;
    return walk(first(), [target](const void* node, const char*) { return node == target; }) == 1;
}

bool EngineConsole::name_taken(const char* name) {
    // A fault while walking counts as taken: never register into a list we cannot read.
    return walk(first(), [name](const void*, const char* n) { return n && _stricmp(n, name) == 0; }) != 0;
}

bool EngineConsole::add(EngineCommand* command) {
    reinterpret_cast<RegisterFn>(vtable_of(cvar_)[cvar_register])(cvar_, nullptr, command);
    return contains(command);
}

void EngineConsole::arguments(std::vector<const char*>& argv, const char*& args) {
    void** vt = vtable_of(server_);
    int argc = reinterpret_cast<ArgcFn>(vt[server_argc])(server_, nullptr);
    if (argc < 0) argc = 0;
    if (argc > max_args) argc = max_args;
    for (int i = 0; i < argc; ++i) {
        const char* a = reinterpret_cast<ArgvFn>(vt[server_argv])(server_, nullptr, i);
        argv.push_back(a ? a : "");
    }
    args = reinterpret_cast<ArgsFn>(vt[server_args])(server_, nullptr);
}

void EngineConsole::print(const char* text) {
    if (msg_) msg_("%s", text);
    else OutputDebugStringA(text);
}
}
