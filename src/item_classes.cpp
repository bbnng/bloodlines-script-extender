// New item classes from mods: see item_classes.h.
#include "item_classes.h"
#include "game_entities.h"
#include "game_events.h"
#include "game_files.h"
#include "inline_hook.h"
#include "mod_files.h"
#include "module_check.h"
#include "split_bridge.h"
#include "split_link.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
namespace blse {
namespace {
std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
std::uint32_t u32(const unsigned char* p) { std::uint32_t v; std::memcpy(&v, p, 4); return v; }
}

// ---------------------------------------------------------------- pure parts
bool valid_item_class_name(const char* name, std::string& lowered) {
    lowered.clear();
    if (!name) return false;
    const std::size_t n = std::strlen(name);
    if (n < 6 || n > 63) return false;
    std::string s = lower(name);
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    if (s.compare(0, 5, "item_") != 0) return false;
    lowered = s;
    return true;
}

bool parse_create_function(const unsigned char* code, std::size_t n, std::uintptr_t at, CreateShape& out) {
    out = CreateShape();
    if (!code || n < create_code_size) return false;
    // The fixed bytes; 0 in the mask = an operand read below.
    static const unsigned char expected[create_code_size] = {
        0x56, 0x68, 0, 0, 0, 0, 0xE8, 0, 0, 0, 0, 0x8B, 0xF0, 0x83, 0xC4, 0x04, 0x85, 0xF6, 0x74, 0, 0x8B, 0xCE, 0xE8, 0, 0, 0,
        0, 0xC7, 0x06, 0, 0, 0, 0, 0x8B, 0x06, 0x68, 0, 0, 0, 0, 0x8B, 0xCE, 0xFF, 0x90, 0xA8, 0x01, 0x00, 0x00, 0x8B, 0xC6, 0x5E, 0xC3};
    static const unsigned char mask[create_code_size] = {
        1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 0, 0, 0,
        0, 1, 1, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    for (std::size_t i = 0; i < create_code_size; ++i)
        if (mask[i] && code[i] != expected[i]) return false;
    const std::uint32_t size = u32(code + 2);
    if (size < 0x100 || size > 0x10000) return false; // an entity, not something else
    out.size = size;
    out.allocator = at + 11 + static_cast<std::int32_t>(u32(code + 7));
    out.constructor = at + 27 + static_cast<std::int32_t>(u32(code + 23));
    out.vtable = u32(code + 29);
    out.name = u32(code + 36);
    return true;
}

std::vector<ItemClassLine> parse_item_class_list(const std::string& text, std::vector<std::string>& errors) {
    std::vector<ItemClassLine> out;
    std::size_t at = 0;
    int number = 0;
    while (at <= text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        ++number;
        if (number == 1 && line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3); // a UTF-8 byte order mark
        std::vector<std::string> words;
        std::size_t i = 0;
        while (i < line.size()) {
            const char c = line[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == ',') { ++i; continue; }
            if (c == '#' || (c == '/' && i + 1 < line.size() && line[i + 1] == '/')) break;
            std::size_t j = i;
            while (j < line.size() && line[j] != ' ' && line[j] != '\t' && line[j] != '\r' && line[j] != ',') ++j;
            words.push_back(line.substr(i, j - i));
            i = j;
        }
        if (words.empty()) continue;
        char why[160] = "";
        std::string a, b;
        if (words.size() != 2) sprintf_s(why, "line %d: expected <new item class> <template item class>", number);
        else if (!valid_item_class_name(words[0].c_str(), a)) sprintf_s(why, "line %d: '%.63s' is not an item class name (item_..., a-z 0-9 _)", number, words[0].c_str());
        else if (!valid_item_class_name(words[1].c_str(), b)) sprintf_s(why, "line %d: '%.63s' is not an item class name", number, words[1].c_str());
        else if (a == b) sprintf_s(why, "line %d: a class cannot be its own template", number);
        if (*why) { errors.push_back(why); continue; }
        out.push_back({a, b});
    }
    return out;
}

std::string final_item_template(const std::vector<ItemClassRegistration>& registered, std::string template_class) {
    for (int step = 0; step < 8; ++step) {
        const ItemClassRegistration* next = nullptr;
        for (const auto& r : registered)
            if (r.classname == template_class) { next = &r; break; }
        if (!next) break;
        template_class = next->template_class;
    }
    return template_class;
}

const char* RemoteItemClasses::intern_locked(const std::string& name) {
    for (const char* p : pool_)
        if (_stricmp(p, name.c_str()) == 0) return p;
    char* copy = _strdup(name.c_str());
    if (!copy) return nullptr;
    pool_.push_back(copy);
    return copy;
}

void RemoteItemClasses::set(int index, const std::string& classname) {
    if (index <= 0 || index >= max_entities) return;
    if (classname.empty()) { remove(index); return; }
    const char* lasting = intern_locked(classname);
    if (!lasting) return;
    for (auto& e : entries_) {
        if (e.first == index) { e.second = lasting; return; }
    }
    entries_.push_back({index, lasting});
}

void RemoteItemClasses::remove(int index) {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].first == index) {
            entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

void RemoteItemClasses::clear() { entries_.clear(); }

const char* RemoteItemClasses::get(int index) const {
    for (const auto& e : entries_)
        if (e.first == index) return e.second;
    return nullptr;
}

std::size_t RemoteItemClasses::size() const { return entries_.size(); }

const char* resolve_client_item_classname(int role, bool linked, const char* remote_name, const char* local_server_name) {
    if (role == split_screen && linked) return remote_name ? remote_name : local_server_name;
    return local_server_name;
}

// ---------------------------------------------------------------- runtime
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uintptr_t image_base = 0x10000000; // both DLLs' preferred base; absolute operands are relocated by the difference
// vampire.dll CreateEntityByName: mov eax,[g_hModule]; push edi; mov edi,[esp+8]; push edi; push eax;
// call [GetProcAddress]; test eax,eax; je +3; pop edi; jmp eax. The first 5 bytes are taken by the hook.
constexpr std::uint32_t rva_create_entity = 0x136580;
const unsigned char create_entity_code[25] = {0xA1, 0x58, 0xBA, 0x70, 0x10, 0x57, 0x8B, 0x7C, 0x24, 0x08, 0x57, 0x50, 0xFF,
                                              0x15, 0xAC, 0x34, 0x9F, 0x10, 0x85, 0xC0, 0x74, 0x03, 0x5F, 0xFF, 0xE0};
// client.dll C_BaseEntity::GetClassname: mov byte [buffer],0; mov eax,[ecx]; push esi; call [eax+44h]
// (GetPredDescMap). The first 7 bytes (one instruction) are taken by the hook.
constexpr std::uint32_t rva_client_classname = 0xa28b0;
const unsigned char client_classname_code[13] = {0xC6, 0x05, 0xF0, 0xE1, 0x49, 0x10, 0x00, 0x8B, 0x01, 0x56, 0xFF, 0x50, 0x44};
constexpr std::size_t client_index = 0x44;   // C_BaseEntity::index (IClientNetworkable::entindex at this+8: [this+8+3Ch])
constexpr std::size_t server_classname = 0x11c; // CBaseEntity::m_iClassname (a pooled string)
constexpr std::size_t slot_post_constructor = 0x1a8 / 4;

typedef void*(__cdecl* CreateFn)(const char* name);
typedef const char*(__fastcall* ClassnameFn)(void* self, void* edx);
typedef void*(__cdecl* AllocFn)(std::size_t size);
typedef void(__fastcall* CtorFn)(void* self, void* edx);
typedef void(__fastcall* PostCtorFn)(void* self, void* edx, const char* name);

struct Entry {
    ItemClassRegistration reg;
    const char* name = nullptr; // a lasting copy of reg.classname (never freed: the game may keep it)
    CreateShape shape;          // resolved from the template's export
    bool resolved = false;
    unsigned created = 0;
};
struct State {
    std::recursive_mutex lock;
    std::vector<Entry> entries;
    std::vector<std::string> missing_logged; // classes whose file was missing (logged once)
};
State& st() { static State s; return s; }

HMODULE vampire = nullptr;
HMODULE client = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
bool checked = false, available = false, mods_read = false;
bool hooked = false, hook_failed = false, client_hooked = false, client_failed = false;
InlineHook* create_hook = nullptr; // never freed: the game may be inside the trampolines
InlineHook* client_hook = nullptr;
// The hooks before a reload dropped them (as model_anims.cpp): if another tool hooked the same
// function after BLSE, its trampoline still jumps to BLSE's detour, which then needs this trampoline
// (a new hook that could not be installed has none). Without it every entity creation would fail.
InlineHook* retired_create = nullptr;
InlineHook* retired_client = nullptr;
volatile LONG entry_count = 0; // read by the client hook without the lock
std::mutex remote_iclass_lock;
RemoteItemClasses remote_iclass;
bool iclass_split_wired = false;

void send_iclass(std::uint16_t index, const char* classname) {
    if (split_role() != split_world || !split_linked()) return;
    LinkWriter w;
    w.u16(index);
    w.str(classname ? classname : "");
    split_bridge_send("iclass", w);
}

// Runs on the pipe reader thread (role 2) so client.dll's GetClassname sees the new item's
// classname immediately, before the main-thread queue is drained. Index 0 is the snapshot reset
// sentinel (entity 0 is the world, never an item): resetting here keeps reset + replay ordered on
// the reader thread instead of racing with main-thread snapshot_begin drop hooks.
void on_iclass_reader(const void* payload, std::size_t size) {
    if (split_role() != split_screen) return;
    LinkReader r(payload, size);
    const std::uint16_t index = r.u16();
    const std::string name = r.str();
    if (!r.at_end() || name.size() >= 128) return;
    std::lock_guard<std::mutex> guard(remote_iclass_lock);
    if (index == 0) {
        remote_iclass.clear();
        return;
    }
    if (index >= max_entities) return;
    remote_iclass.set(index, name);
}

void on_iclass_drop() {
    if (split_role() != split_screen) return;
    std::lock_guard<std::mutex> guard(remote_iclass_lock);
    remote_iclass.clear();
}

const char* read_server_classname(const void* entity);
bool same_text(const char* game, const char* ours);

void on_iclass_snapshot() {
    if (split_role() != split_world || !world_level_running() || entry_count <= 0) return;
    std::vector<std::pair<std::uint16_t, const char*>> live;
    {
        State& s = st();
        std::lock_guard<std::recursive_mutex> guard(s.lock);
        for (int i = 1; i < max_entities; ++i) {
            const void* e = entity_by_index(i);
            if (!e) continue;
            const char* cls = read_server_classname(e);
            if (!cls) continue;
            for (const auto& entry : s.entries) {
                if (entry.resolved && same_text(cls, entry.name)) {
                    live.push_back({static_cast<std::uint16_t>(i), entry.name});
                    break;
                }
            }
        }
    }
    // Clear stale client entries in pipe order before replaying live custom items.
    send_iclass(0, "");
    for (const auto& item : live) send_iclass(item.first, item.second);
}

void ensure_iclass_split() {
    if (iclass_split_wired) return;
    iclass_split_wired = true;
    split_link_set_reader_hook("blse.link.iclass", on_iclass_reader);
    split_bridge_snapshot(on_iclass_snapshot);
    // Clear on link loss only (not snapshot_begin: iclass runs on the reader thread and resets via
    // index 0 in on_iclass_snapshot, so main-thread snapshot_begin must not wipe freshly received
    // snapshot entries).
    split_bridge_on_link(nullptr, on_iclass_drop);
}

void logf(const char* format, ...) {
    if (!log_fn) return;
    char line[600];
    va_list a;
    va_start(a, format);
    vsnprintf_s(line, _TRUNCATE, format, a);
    va_end(a);
    log_fn(line);
}
bool copy_bytes(void* to, const void* from, std::size_t n) {
    __try { std::memcpy(to, from, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The code with its absolute operands relocated to where the module is.
void relocated(const unsigned char* code, std::size_t n, const std::size_t* at, std::size_t count, std::uintptr_t base, unsigned char* out) {
    std::memcpy(out, code, n);
    for (std::size_t i = 0; i < count; ++i) {
        std::uint32_t v = u32(out + at[i]);
        v += static_cast<std::uint32_t>(base - image_base);
        std::memcpy(out + at[i], &v, 4);
    }
}
bool code_matches(const void* code, const unsigned char* expected, std::size_t n) {
    unsigned char have[32];
    return n <= sizeof(have) && copy_bytes(have, code, n) && std::memcmp(have, expected, n) == 0;
}

// The template's create function (following the incremental linker's jumps), parsed.
bool resolve_template(const std::string& name, CreateShape& out) {
    if (!vampire) return false;
    FARPROC p = GetProcAddress(vampire, name.c_str());
    if (!p) return false;
    auto at = reinterpret_cast<std::uintptr_t>(p);
    unsigned char code[create_code_size];
    for (int hops = 0; hops < 4; ++hops) {
        if (!copy_bytes(code, reinterpret_cast<const void*>(at), 5)) return false;
        if (code[0] != 0xE9) break;
        at = at + 5 + static_cast<std::int32_t>(u32(code + 1));
    }
    if (!is_module_code(vampire, reinterpret_cast<const void*>(at)) || !copy_bytes(code, reinterpret_cast<const void*>(at), sizeof(code))) return false;
    if (!parse_create_function(code, sizeof(code), at, out)) return false;
    // The name it gives must be the template's own (the shape is the export's).
    char given[64] = "";
    if (!copy_bytes(given, reinterpret_cast<const void*>(out.name), sizeof(given) - 1)) return false;
    given[63] = 0;
    return !_stricmp(given, name.c_str()) && is_module_code(vampire, reinterpret_cast<const void*>(out.allocator)) &&
           is_module_code(vampire, reinterpret_cast<const void*>(out.constructor));
}

// The entity as the template's export makes it, named `name`. Null if the allocation fails.
void* create_as(const CreateShape& s, const char* name) {
    void* e = reinterpret_cast<AllocFn>(s.allocator)(s.size);
    if (!e) return nullptr;
    reinterpret_cast<CtorFn>(s.constructor)(e, nullptr);
    *static_cast<std::uintptr_t*>(e) = s.vtable;
    const auto post = reinterpret_cast<PostCtorFn>((*static_cast<void***>(e))[slot_post_constructor]);
    post(e, nullptr, name); // SetClassname (a pooled copy) and the edict
    return e;
}

bool item_file_exists(const char* classname) {
    if (!game_files_available()) return true; // cannot tell: the game reports a missing file itself
    char path[128];
    sprintf_s(path, "vdata/items/%s.txt", classname);
    unsigned char b[4];
    unsigned total = 0;
    return read_game_file_start(path, b, sizeof(b), total) >= 0;
}

CreateFn create_original() {
    if (create_hook && create_hook->original()) return reinterpret_cast<CreateFn>(create_hook->original());
    return retired_create ? reinterpret_cast<CreateFn>(retired_create->original()) : nullptr;
}
// vampire.dll as BLSE knows it, if it is still the loaded one. After an engine restart the scripts
// register their classes before init_item_classes sees the new vampire.dll; the old handle would
// fail every template lookup there, so the classes wait unresolved until init.
HMODULE current_vampire() { return vampire && GetModuleHandleW(L"vampire.dll") == vampire ? vampire : nullptr; }
void* __cdecl hook_create_entity(const char* name) {
    const CreateFn original = create_original();
    if (name && entry_count > 0) {
        CreateShape shape;
        const char* lasting = nullptr;
        bool missing = false;
        {
            State& s = st();
            std::lock_guard<std::recursive_mutex> guard(s.lock);
            for (auto& e : s.entries) {
                if (!e.resolved || _stricmp(e.reg.classname.c_str(), name) != 0) continue;
                shape = e.shape;
                lasting = e.name;
                break;
            }
        }
        if (lasting) {
            if (!item_file_exists(lasting)) missing = true;
            else {
                void* e = create_as(shape, lasting);
                if (e) {
                    {
                        State& s = st();
                        std::lock_guard<std::recursive_mutex> guard(s.lock);
                        for (auto& x : s.entries) if (x.name == lasting) ++x.created;
                    }
                    if (split_role() == split_world && split_linked()) {
                        const std::uint32_t h = entity_handle(e);
                        const std::uint16_t idx = h != 0xFFFFFFFFu ? static_cast<std::uint16_t>(h & 0x1FFFu) : 0;
                        if (idx > 0 && idx < max_entities) send_iclass(idx, lasting);
                    }
                }
                return e;
            }
        }
        if (missing) {
            State& s = st();
            std::lock_guard<std::recursive_mutex> guard(s.lock);
            bool logged = false;
            for (const auto& m : s.missing_logged) logged = logged || m == lasting;
            if (!logged) {
                s.missing_logged.push_back(lasting);
                logf("item classes: %s is not created: vdata/items/%s.txt is missing (the mod must ship it)", lasting, lasting);
            }
            return nullptr;
        }
    }
    return original ? original(name) : nullptr;
}

// The server entity's classname if it is a registered class (the entry's lasting copy), else null.
// Faults contained; no C++ objects in the __try function.
const char* read_server_classname(const void* entity) {
    __try { return *reinterpret_cast<const char* const*>(static_cast<const unsigned char*>(entity) + server_classname); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
int read_client_index(const void* self) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(self) + client_index); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool same_text(const char* game, const char* ours) {
    __try { return _stricmp(game, ours) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
const char* registered_name_of(void* client_entity) {
    const int index = read_client_index(client_entity);
    if (index <= 0 || index >= max_entities) return nullptr;
    const void* server = entity_by_index(index);
    if (!server) return nullptr;
    const char* cls = read_server_classname(server);
    char head[6] = ""; // quick reject: every registered class starts with "item_"
    if (!cls || !copy_bytes(head, cls, 5)) return nullptr;
    head[5] = 0;
    if (_stricmp(head, "item_") != 0) return nullptr;
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    for (const auto& e : s.entries)
        if (e.resolved && same_text(cls, e.name)) return e.name;
    return nullptr;
}
ClassnameFn client_original() {
    if (client_hook && client_hook->original()) return reinterpret_cast<ClassnameFn>(client_hook->original());
    return retired_client ? reinterpret_cast<ClassnameFn>(retired_client->original()) : nullptr;
}
const char* __fastcall hook_client_classname(void* self, void* edx) {
    if (entry_count > 0 && self) {
        const char* remote = nullptr;
        const int role = split_role();
        const bool linked = split_linked();
        if (role == split_screen && linked) {
            const int idx = read_client_index(self);
            if (idx > 0 && idx < max_entities) {
                std::lock_guard<std::mutex> guard(remote_iclass_lock);
                remote = remote_iclass.get(idx);
            }
        }
        const char* local = nullptr;
        if (!remote) {
            try { local = registered_name_of(self); } catch (...) { local = nullptr; }
        }
        if (const char* chosen = resolve_client_item_classname(role, linked, remote, local)) return chosen;
    }
    const ClassnameFn original = client_original();
    return original ? original(self, edx) : "";
}

void ensure_hooks() {
    if (!available || GetCurrentThreadId() != main_thread) return; // installed at the next registration or start on the main thread
    {
        State& s = st();
        std::lock_guard<std::recursive_mutex> guard(s.lock);
        if (s.entries.empty()) return;
    }
    if (!hooked && !hook_failed) {
        unsigned char expected[sizeof(create_entity_code)];
        const std::size_t at[] = {1, 14};
        relocated(create_entity_code, sizeof(expected), at, 2, reinterpret_cast<std::uintptr_t>(vampire), expected);
        if (!create_hook) create_hook = new InlineHook();
        const HookResult r = create_hook->install(reinterpret_cast<unsigned char*>(vampire) + rva_create_entity, expected, 5,
                                                  reinterpret_cast<void*>(&hook_create_entity), internal_owner, "BLSE: new item classes");
        if (r == HookResult::installed || r == HookResult::already_installed) {
            hooked = true;
            logf("item classes: hook installed (vampire CreateEntityByName)");
        } else {
            hook_failed = true;
            logf("item classes: not available (%s)", describe(r));
        }
    }
    if (hooked && client && !client_hooked && !client_failed) {
        unsigned char expected[sizeof(client_classname_code)];
        const std::size_t at[] = {2};
        relocated(client_classname_code, sizeof(expected), at, 1, reinterpret_cast<std::uintptr_t>(client), expected);
        if (!client_hook) client_hook = new InlineHook();
        const HookResult r = client_hook->install(reinterpret_cast<unsigned char*>(client) + rva_client_classname, expected, 7,
                                                  reinterpret_cast<void*>(&hook_client_classname), internal_owner, "BLSE: new item classes (client)");
        if (r == HookResult::installed || r == HookResult::already_installed) {
            client_hooked = true;
            logf("item classes: client hook installed (client GetClassname)");
        } else {
            client_failed = true;
            logf("item classes: the client hook failed (%s): the client reads the templates' item files", describe(r));
        }
    }
}

// Resolves every registration's template once vampire.dll is known; drops the unusable ones.
void resolve_all() {
    if (!vampire) return;
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    std::vector<ItemClassRegistration> registered;
    for (const auto& e : s.entries) registered.push_back(e.reg);
    for (auto it = s.entries.begin(); it != s.entries.end();) {
        if (!it->resolved) {
            // A template registered after this class (a later line or mod): its own template (
            // add_item_class can only do this for templates registered before). A loop stays
            // unresolvable and is dropped below.
            if (!GetProcAddress(vampire, it->reg.template_class.c_str()))
                it->reg.template_class = final_item_template(registered, it->reg.template_class);
            const bool own = GetProcAddress(vampire, it->reg.classname.c_str()) != nullptr;
            if (!own && resolve_template(it->reg.template_class, it->shape)) it->resolved = true;
            else {
                logf("item classes: %s (%s) dropped: %s", it->reg.classname.c_str(), it->reg.who.c_str(),
                     own ? "the game has that class" : "its template is not an item class BLSE can copy");
                it = s.entries.erase(it);
                continue;
            }
        }
        ++it;
    }
    entry_count = static_cast<LONG>(s.entries.size());
}
std::string who_text(Owner owner, const char* who) { return who && *who ? who : owner == internal_owner ? "BLSE" : "a plugin"; }
}

bool init_item_classes(HMODULE vampire_dll, const char* profile, DWORD thread, void (*log)(const char*)) {
    ensure_iclass_split();
    if (log) log_fn = log;
    main_thread = thread;
    if (checked && (vampire_dll != vampire ||
                    (hooked && !jumps_to(reinterpret_cast<const unsigned char*>(vampire) + rva_create_entity, reinterpret_cast<const void*>(&hook_create_entity))))) {
        // loaded again: everything is checked and installed again
        checked = hooked = hook_failed = client_hooked = client_failed = false;
        if (create_hook && create_hook->original()) retired_create = create_hook; // may still be reached (see retired_create)
        if (client_hook && client_hook->original()) retired_client = client_hook;
        create_hook = client_hook = nullptr;
        client = nullptr;
        std::lock_guard<std::recursive_mutex> guard(st().lock);
        for (auto& e : st().entries) e.resolved = false; // the templates' code moved
    }
    if (!checked) {
        checked = true;
        vampire = vampire_dll;
        unsigned char expected[sizeof(create_entity_code)];
        const std::size_t at[] = {1, 14};
        relocated(create_entity_code, sizeof(expected), at, 2, reinterpret_cast<std::uintptr_t>(vampire_dll), expected);
        const unsigned char* code = reinterpret_cast<const unsigned char*>(vampire_dll) + rva_create_entity;
        available = profile && !std::strcmp(profile, supported_profile) && vampire_dll && is_module_code(vampire_dll, code) &&
                    (code_matches(code, expected, sizeof(expected)) || code_matches(code + 5, expected + 5, sizeof(expected) - 5));
        if (!available) {
            std::lock_guard<std::recursive_mutex> guard(st().lock);
            if (!st().entries.empty()) logf("item classes: %u registration(s) ignored: not available for this game build", static_cast<unsigned>(st().entries.size()));
            st().entries.clear();
            entry_count = 0;
            return false;
        }
    }
    item_classes_read_mod_files(log);
    resolve_all();
    ensure_hooks();
    return available;
}

void init_item_classes_client(HMODULE client_dll) {
    if (!available || !client_dll) return;
    if (client_dll != client ||
        (client_hooked && !jumps_to(reinterpret_cast<const unsigned char*>(client) + rva_client_classname, reinterpret_cast<const void*>(&hook_client_classname)))) {
        client = client_dll;
        client_hooked = client_failed = false;
        if (client_hook && client_hook->original()) retired_client = client_hook;
        client_hook = nullptr;
        unsigned char expected[sizeof(client_classname_code)];
        const std::size_t at[] = {2};
        relocated(client_classname_code, sizeof(expected), at, 1, reinterpret_cast<std::uintptr_t>(client_dll), expected);
        const unsigned char* code = reinterpret_cast<const unsigned char*>(client_dll) + rva_client_classname;
        if (!is_module_code(client_dll, code) ||
            !(code_matches(code, expected, sizeof(expected)) || code_matches(code + 7, expected + 7, sizeof(expected) - 7))) {
            client_failed = true;
            logf("item classes: client.dll's GetClassname differs: the client would read the templates' item files");
        }
    }
    ensure_hooks();
}

bool item_classes_available() { return available; }

void item_classes_read_mod_files(void (*log)(const char*)) {
    if (log) log_fn = log;
    if (mods_read) return;
    mods_read = true;
    for (const auto& m : mod_list()) {
        const std::wstring path = m.dir + L"\\blse\\items.txt";
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        std::string text;
        LARGE_INTEGER size = {};
        bool read = false;
        if (GetFileSizeEx(h, &size) && size.QuadPart < (1 << 20)) {
            text.resize(static_cast<std::size_t>(size.QuadPart));
            DWORD got = 0;
            read = text.empty() || ReadFile(h, &text[0], static_cast<DWORD>(text.size()), &got, nullptr);
            text.resize(read ? got : 0);
        }
        CloseHandle(h);
        if (!read) {
            logf("item classes: %s: blse/items.txt could not be read (1 MB at most)", m.name.c_str());
            continue;
        }
        std::vector<std::string> errors;
        const auto lines = parse_item_class_list(text, errors);
        for (const auto& e : errors) logf("item classes: %s: blse/items.txt: %s", m.name.c_str(), e.c_str());
        const std::string who = "mod " + m.name;
        unsigned ok = 0;
        for (const auto& l : lines) {
            std::string why;
            if (add_item_class(internal_owner, l.classname.c_str(), l.template_class.c_str(), who.c_str(), &why) > 0) ++ok;
            else logf("item classes: %s: blse/items.txt: %s -> %s: %s", m.name.c_str(), l.classname.c_str(), l.template_class.c_str(), why.c_str());
        }
        logf("item classes: %s: %u class(es) from blse/items.txt", m.name.c_str(), ok);
    }
}

int add_item_class(Owner owner, const char* classname, const char* template_class, const char* who, std::string* error) {
    auto fail = [error](const char* why) { if (error) *error = why; return 0; };
    if (checked && !available) { if (error) *error = "not available for this game build"; return -1; }
    Entry e;
    std::string tmpl;
    if (!valid_item_class_name(classname, e.reg.classname)) return fail("the class name must be item_<name>: 6-63 characters of a-z 0-9 _");
    if (!valid_item_class_name(template_class, tmpl)) return fail("the template must be one of the game's item classes");
    if (e.reg.classname == tmpl) return fail("a class cannot be its own template");
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    // A registered class as the template: its own template (one level).
    for (const auto& x : s.entries)
        if (x.reg.classname == tmpl) { tmpl = x.reg.template_class; break; }
    if (e.reg.classname == tmpl) return fail("a class cannot be its own template");
    if (current_vampire()) {
        if (GetProcAddress(vampire, e.reg.classname.c_str())) return fail("the game has that class already (new classes only)");
        if (!resolve_template(tmpl, e.shape)) return fail("the template is not an item class BLSE can copy (see docs/python/items.md)");
        e.resolved = true;
    }
    e.reg.owner = owner;
    e.reg.template_class = tmpl;
    e.reg.who = who_text(owner, who);
    for (auto& x : s.entries) {
        if (x.reg.classname != e.reg.classname) continue;
        // Again: the later registration wins (one conflict rule); the lasting name stays.
        if (x.reg.template_class != e.reg.template_class)
            logf("item classes: %s: template %s (%s) replaces %s (%s)", x.reg.classname.c_str(), e.reg.template_class.c_str(), e.reg.who.c_str(),
                 x.reg.template_class.c_str(), x.reg.who.c_str());
        // A class a mod folder's blse/items.txt registered stays the mod's (BLSE's own owner): a script or
        // plugin registering it again changes its template but cannot take it away when it stops or
        // fails (a save holding the item would no longer load).
        const Owner keep = x.reg.owner == internal_owner ? internal_owner : e.reg.owner;
        x.reg = e.reg;
        x.reg.owner = keep;
        x.shape = e.shape;
        x.resolved = e.resolved;
        return 1;
    }
    e.name = _strdup(e.reg.classname.c_str());
    if (!e.name) return fail("out of memory");
    s.entries.push_back(e);
    entry_count = static_cast<LONG>(s.entries.size());
    logf("item classes: %s as %s (%s)", e.reg.classname.c_str(), e.reg.template_class.c_str(), e.reg.who.c_str());
    ensure_hooks();
    return 1;
}

void item_classes_remove_owner(Owner owner) {
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    for (auto it = s.entries.begin(); it != s.entries.end();) {
        if (it->reg.owner == owner) it = s.entries.erase(it); // its lasting name is kept (entities may hold it)
        else ++it;
    }
    entry_count = static_cast<LONG>(s.entries.size());
}

std::vector<ItemClassRegistration> item_class_registrations() {
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    std::vector<ItemClassRegistration> out;
    for (const auto& e : s.entries) out.push_back(e.reg);
    return out;
}

std::string item_class_template(const char* classname) {
    std::string key;
    if (!valid_item_class_name(classname, key)) return std::string();
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    for (const auto& e : s.entries)
        if (e.reg.classname == key) return e.reg.template_class;
    return std::string();
}

std::string item_classes_report() {
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    std::string out;
    for (const auto& e : s.entries) {
        char n[16];
        sprintf_s(n, "%u", e.created);
        out += e.reg.classname + "\t" + e.reg.template_class + "\t" + e.reg.who + "\t" + n + "\n";
    }
    return out;
}

void item_classes_console(void (*print)(const char*)) {
    if (!print) return;
    std::size_t count = 0;
    {
        State& s = st();
        std::lock_guard<std::recursive_mutex> guard(s.lock);
        for (const auto& e : s.entries) {
            char line[300];
            sprintf_s(line, "  %s as %s (%s), %u created\n", e.reg.classname.c_str(), e.reg.template_class.c_str(), e.reg.who.c_str(), e.created);
            print(line);
            ++count;
        }
    }
    char summary[200];
    sprintf_s(summary, "%u new item class(es)%s\n", static_cast<unsigned>(count),
              !available ? (checked ? " (not available for this game build)" : "") : !hooked ? " (hook not installed)" : !client_hooked ? " (client hook not installed)" : "");
    print(summary);
}

void item_classes_entity_removed(std::uint32_t handle, const char* classname) {
    if (split_role() != split_world || !split_linked() || !classname || entry_count <= 0) return;
    if (_strnicmp(classname, "item_", 5) != 0) return;
    bool registered = false;
    {
        State& s = st();
        std::lock_guard<std::recursive_mutex> guard(s.lock);
        for (const auto& e : s.entries)
            if (e.resolved && _stricmp(e.reg.classname.c_str(), classname) == 0) { registered = true; break; }
    }
    if (!registered) return;
    const std::uint16_t idx = static_cast<std::uint16_t>(handle & 0x1FFFu);
    if (idx > 0 && idx < max_entities) send_iclass(idx, "");
}

void item_classes_level_shutdown() {
    if (split_role() != split_screen) return;
    std::lock_guard<std::mutex> guard(remote_iclass_lock);
    remote_iclass.clear();
}

#ifdef BLSE_OFFLINE_TESTS
void item_classes_ensure_split_for_tests() { ensure_iclass_split(); }
void item_classes_reader_for_tests(const void* payload, std::size_t size) { on_iclass_reader(payload, size); }
const char* item_classes_remote_get_for_tests(int index) {
    std::lock_guard<std::mutex> guard(remote_iclass_lock);
    return remote_iclass.get(index);
}
#endif
}
