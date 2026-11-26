#include "companions.h"
#include "appearance.h"
#include "blse_api.h"
#include "entity_data.h"
#include "entity_outputs.h"
#include "game_entities.h"
#include "game_events.h"
#include "inline_hook.h"
#include "log.h"
#include "menus.h"
#include "models.h"
#include "module_check.h"
#include "npc_ai.h"
#include "save_store.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace blse {
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
// Hook A, in BuildChangeList (0x101c7ff0). Checked: the MOVEABLE store before it, the instruction,
// and the globalname test after it.
constexpr std::uint32_t rva_mark = 0x1c83fb, rva_mark_check = 0x1c83eb, rva_build_change_list = 0x1c7ff0;
// mov [esp+20h],0; mov [esp+24h],20000000h; | mov eax,[edi+120h] | xor ebp,ebp; cmp eax,ebp; jz
const unsigned char mark_window[] = {0xC7, 0x44, 0x24, 0x20, 0x00, 0x00, 0x00, 0x00, 0xC7, 0x44, 0x24, 0x24, 0x00, 0x00, 0x00, 0x20,
                                     0x8B, 0x87, 0x20, 0x01, 0x00, 0x00, 0x33, 0xED, 0x3B, 0xC5, 0x74};
const unsigned char mark_code[6] = {0x8B, 0x87, 0x20, 0x01, 0x00, 0x00};
// Hook B, in CreateEntitiesInTransitionList (0x101a3c40). Checked: the "found in the player's list"
// store, the instruction pair and the jnz to "keep" and the "Suppressing" path after it.
constexpr std::uint32_t rva_keep = 0x1a4386, rva_keep_found = 0x1a436c;
// mov byte [esp+13h],1 (0x101a436c)
const unsigned char keep_found[5] = {0xC6, 0x44, 0x24, 0x13, 0x01};
// mov al,[esp+13h]; test al,al | jnz +2Ah; mov esi,[esp+1Ch]; mov eax,[esi+28h]
const unsigned char keep_window[] = {0x8A, 0x44, 0x24, 0x13, 0x84, 0xC0, 0x75, 0x2A, 0x8B, 0x74, 0x24, 0x1C, 0x8B, 0x46, 0x28};
const unsigned char keep_code[6] = {0x8A, 0x44, 0x24, 0x13, 0x84, 0xC0};

constexpr std::size_t classname_offset = 0x11c, name_offset = 0x26c, npc_state_offset = 0x5cc0;
constexpr int state_dead = 7;
constexpr std::uint32_t moveable = 0x20000000u;
constexpr DWORD check_ms = 500; // dead or removed companions
constexpr char store_key[] = "blse.companions";

MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
SaveStore* store = nullptr;
unsigned char* base = nullptr;
bool available = false;
bool hooks_tried = false, hooks_ready = false;
InlineHook mark_hook, keep_hook;
extern "C" {
void* companions_mark_trampoline = nullptr;
void* companions_keep_trampoline = nullptr;
}

// --- the registry: the store's text, parsed when needed, and this level's companions ---
std::uint64_t next_registration = 0, level_epoch = 0;
bool binding = false;
struct Active { std::uint64_t registration = 0; std::uint32_t handle; int index; std::string classname, name, options; bool follow, stay; float range; };
std::vector<Active> active;     // this level's companions, found again (handles)
bool level_bound = false;       // this level's entries were matched to entities
bool level_seen = false;        // level_init was delivered (frame work also runs inside LevelInit, before it)
std::string came_from;          // the map a level change came from ("" after a load)
bool any_entries = false;       // the store has entries (anywhere): hooks and ticks are needed
std::vector<std::string> blocked_maps;

// What hook A marked (an entity of a companion going along) and what hook B kept.
struct Traveller {
    const void* entity; std::uint32_t handle; int index; std::string map, classname, name, options;
    bool companion; bool kept;
};
std::vector<Traveller> travellers;
struct Arrival { const void* entity; std::size_t traveller; };
std::vector<Arrival> arrivals;

// Hook A's look-up for one save: pointers of companions and their items, rebuilt when the registry
// changed or time passed (it was kept until the registry changed, so an item a companion
// picked up later did not go along, and a freed item's address taken by another entity did).
unsigned serial = 1, cache_serial = 0;
DWORD cache_tick = 0;
struct Candidate { const void* entity; std::size_t owner; bool companion; };
std::vector<Candidate> candidates;

std::string lower(const std::string& s) {
    std::string out = s;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}
int read_int(const void* e, std::size_t offset) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(e) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool read_text(const void* p, char (&out)[64]) {
    __try {
        std::size_t i = 0;
        const char* s = static_cast<const char*>(p);
        for (; i < sizeof(out) - 1 && s[i]; ++i) out[i] = s[i];
        out[i] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; return false; }
}
bool read_handles(const void* character, std::uint32_t (&handles)[inventory_slots]) {
    __try { std::memcpy(handles, static_cast<const unsigned char*>(character) + inventory_offset, sizeof(handles)); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool code_is(const void* code, const unsigned char* expected, std::size_t n) {
    __try { return std::memcmp(code, expected, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool is_npc(const void* e) { return e && rtti_derives_from(e, ".?AVCAI_BaseNPC@@"); }
bool alive(const void* npc) { return read_int(npc, npc_state_offset) != state_dead; }
bool on_main() { return GetCurrentThreadId() == main_thread; }
bool ready() { return available && store && on_main() && world_level_running(); }

std::vector<CompanionEntry> read_entries() {
    std::string text;
    if (!store || !store->get_reserved(store_key, text)) return {};
    return parse_companions(text);
}
bool write_entries(const std::vector<CompanionEntry>& entries) {
    if (!store) return false;
    const std::string text = format_companions(entries);
    any_entries = !entries.empty();
    ++serial;
    return store->set_reserved(store_key, text.empty() ? nullptr : text.data(), text.size());
}
Active* active_of(const void* e) {
    const std::uint32_t h = entity_handle(e);
    for (auto& a : active)
        if (a.handle == h) return &a;
    return nullptr;
}

void publish(const char* what, const std::string& handle, const std::string& classname, const std::string& name, const std::string& map) {
    if (!bus || !bus->subscriber_count(BLSE_MSG_COMPANION)) return;
    try {
        std::string p;
        p.append(what).push_back('\0');
        p.append(handle).push_back('\0');
        p.append(classname).push_back('\0');
        p.append(name).push_back('\0');
        p.append(map);
        InternalsScope internals; // Python gets it at the next safe point
        bus->publish(BLSE_MSG_COMPANION, p.data(), p.size());
    } catch (...) {}
}
std::string number(std::uint32_t h) { return h == no_entity ? std::string() : std::to_string(h); }

// --- hook A: may this entity go along to the level in `entry`? ---
void rebuild_candidates() {
    candidates.clear();
    for (std::size_t k = 0; k < active.size(); ++k) {
        const void* npc = entity_from_handle(active[k].handle);
        if (!npc) continue;
        candidates.push_back({npc, k, true});
        std::uint32_t handles[inventory_slots];
        if (!read_handles(npc, handles)) continue;
        for (std::uint32_t h : handles)
            if (h != no_entity)
                if (const void* item = entity_from_handle(h)) candidates.push_back({item, k, false});
    }
    cache_serial = serial;
    cache_tick = GetTickCount();
}
// Whether the companion `a` goes now to `map`: not 'stay', alive, the map not blocked, near enough.
bool goes_along(const Active& a, const void* npc, const char* map) {
    if (a.stay || !alive(npc) || companion_map_blocked(map)) return false;
    if (a.range > 0) {
        float p[3], q[3];
        if (!entity_position(a.handle, p) || !entity_position(1, q)) return false;
        const float dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
        if (std::sqrt(dx * dx + dy * dy + dz * dz) > a.range) return false;
    }
    return true;
}
void note_traveller(const void* e, const Active& owner, bool companion) {
    const std::uint32_t h = entity_handle(e);
    for (const auto& t : travellers)
        if (t.handle == h && t.entity == e) return;
    Traveller t;
    t.entity = e;
    t.handle = h;
    t.index = static_cast<int>(h & 0x1fff);
    t.map = current_map();
    t.classname = entity_classname(e);
    t.name = entity_name(e);
    t.options = companion ? owner.options : std::string();
    t.companion = companion;
    t.kept = false;
    travellers.push_back(t);
}
int mark(const void* e, const void* entry) {
    if (!e || active.empty() || !on_main()) return 0;
    if (cache_serial != serial || cache_tick != GetTickCount()) rebuild_candidates(); // cheap: a few times per pass at most
    for (const auto& c : candidates) {
        if (c.entity != e) continue;
        const Active& a = active[c.owner];
        const void* npc = entity_from_handle(a.handle);
        char map[64];
        if (!npc || !read_text(entry, map) || !goes_along(a, npc, map)) return 0;
        note_traveller(e, a, c.companion);
        return 1;
    }
    return 0;
}

// --- hook B: is this restored entity one BLSE sent? ---
int keep(const void* e) {
    if (!e || travellers.empty() || !on_main()) return 0;
    char cls[128], name[128];
    read_entity_string(e, classname_offset, cls);
    read_entity_string(e, name_offset, name);
    for (std::size_t k = 0; k < travellers.size(); ++k) {
        Traveller& t = travellers[k];
        if (t.kept || t.classname != cls || t.name != name) continue;
        t.kept = true;
        arrivals.push_back({e, k});
        return 1;
    }
    return 0;
}

extern "C" int __cdecl companions_mark(const void* e, const void* entry) {
    try { return mark(e, entry); } catch (...) { return 0; }
}
extern "C" int __cdecl companions_keep(const void* e) {
    try { return keep(e); } catch (...) { return 0; }
}

// Runs before the game's mov eax,[edi+120h] (then the trampoline does it and jumps back).
// After pushfd + pushad the function's [esp+X] is [esp+X+24h].
__declspec(naked) void mark_stub() {
    __asm {
        pushfd
        pushad
        mov eax, [esp + 24h + 18h]
        push eax
        push edi
        call companions_mark
        add esp, 8
        test eax, eax
        jz done
        or dword ptr [esp + 24h + 24h], 20000000h
    done:
        popad
        popfd
        jmp dword ptr [companions_mark_trampoline]
    }
}
// Runs before the game's mov al,[esp+13h]; test al,al (then jnz keeps the entity).
__declspec(naked) void keep_stub() {
    __asm {
        pushfd
        pushad
        mov eax, [esp + 24h + 28h]
        push eax
        call companions_keep
        add esp, 4
        test eax, eax
        jz done
        mov byte ptr [esp + 24h + 13h], 1
    done:
        popad
        popfd
        jmp dword ptr [companions_keep_trampoline]
    }
}

bool install_hooks() {
    if (hooks_tried) return hooks_ready;
    hooks_tried = true;
    const HookResult a = mark_hook.install(base + rva_mark, mark_code, sizeof(mark_code), reinterpret_cast<void*>(&mark_stub), internal_owner,
                                           "BLSE: companions (who crosses a level change)");
    if (a != HookResult::installed && a != HookResult::already_installed) {
        log::writef("companions: level changes unavailable (%s)", describe(a));
        return false;
    }
    companions_mark_trampoline = mark_hook.original();
    const HookResult b = keep_hook.install(base + rva_keep, keep_code, sizeof(keep_code), reinterpret_cast<void*>(&keep_stub), internal_owner,
                                           "BLSE: companions (arrivals kept)");
    if (b != HookResult::installed && b != HookResult::already_installed) {
        mark_hook.uninstall();
        log::writef("companions: level changes unavailable (%s)", describe(b));
        return false;
    }
    companions_keep_trampoline = keep_hook.original();
    hooks_ready = true;
    log::write("companions: level change hooks installed");
    return true;
}

// --- moving BLSE's own data with an arrived companion ---
void move_entity_values(const Traveller& t, const std::string& map, int index, const float (&position)[3]) {
    std::string text;
    const std::string from = "blse.ent/" + t.map, to = "blse.ent/" + map;
    if (!store->get_reserved(from.c_str(), text)) return;
    std::vector<EntityRecord> old_records = parse_entity_records(text);
    auto it = std::find_if(old_records.begin(), old_records.end(),
                           [&](const EntityRecord& r) { return r.index == t.index && r.classname == t.classname && r.name == t.name; });
    if (it == old_records.end()) return;
    EntityRecord moved = *it;
    old_records.erase(it);
    const std::string old_text = format_entity_records(old_records);
    store->set_reserved(from.c_str(), old_text.empty() ? nullptr : old_text.data(), old_text.size());
    std::string now;
    store->get_reserved(to.c_str(), now);
    std::vector<EntityRecord> records = parse_entity_records(now);
    records.erase(std::remove_if(records.begin(), records.end(), [&](const EntityRecord& r) { return r.index == index; }), records.end());
    moved.index = index;
    std::memcpy(moved.position, position, sizeof(position));
    records.push_back(moved);
    const std::string new_text = format_entity_records(records);
    store->set_reserved(to.c_str(), new_text.data(), new_text.size());
    entity_data_level_changed(); // looked up again from the store
}
void move_kept(const char* key, const Traveller& t, const std::string& map, int index, const float (&position)[3]) {
    std::string text;
    if (!store->get_reserved(key, text) || text.empty()) return;
    int changed = 0;
    const std::string out = rekey_entity_lines(text, t.map, t.index, t.classname, t.name, map, index, position, changed);
    if (changed) store->set_reserved(key, out.data(), out.size());
}

void process_arrivals() {
    if (arrivals.empty()) { travellers.clear(); return; }
    std::vector<CompanionEntry> entries = read_entries();
    const std::string map = current_map();
    for (const Arrival& a : arrivals) {
        if (a.traveller >= travellers.size()) continue;
        const Traveller& t = travellers[a.traveller];
        if (!t.companion) continue;
        const std::uint32_t h = entity_handle(a.entity);
        const void* e = entity_from_handle(h);
        if (!e || e != a.entity) continue; // removed meanwhile
        const int index = static_cast<int>(h & 0x1fff);
        float where[3] = {0, 0, 0};
        entity_position(h, where);
        bool found = false;
        for (auto& c : entries) {
            if (c.map != t.map || c.index != t.index || c.classname != t.classname || c.name != t.name) continue;
            c.map = map;
            c.index = index;
            std::memcpy(c.position, where, sizeof(where));
            found = true;
            break;
        }
        if (!found) { // set during this very save: an entry from the traveller
            CompanionEntry c;
            c.map = map; c.index = index; c.classname = t.classname; c.name = t.name; c.options = t.options;
            std::memcpy(c.position, where, sizeof(where));
            entries.push_back(c);
        }
        try {
            move_entity_values(t, map, index, where);
            move_kept("blse.appearance", t, map, index, where);
            move_kept("blse.scaled", t, map, index, where);
        } catch (...) {}
        log::writef("companions: %s %s came along from %s (index %d -> %d)", t.classname.c_str(), t.name.c_str(), t.map.c_str(), t.index, index);
    }
    write_entries(entries);
    // Published after the registry is bound (bind_level), so handlers see the companion as one.
}

// This level's entries matched to its entities (after a load, a level entered again, an arrival).
void bind_level() {
    if (binding) return;
    struct BindingScope { BindingScope() { binding = true; } ~BindingScope() { binding = false; } } scope;
    const auto epoch = level_epoch;
    struct Came { std::uint32_t handle; std::string map; };
    std::vector<Came> came;
    for (const Arrival& a : arrivals) {
        if (a.traveller >= travellers.size() || !travellers[a.traveller].companion) continue;
        // As process_arrivals checks: an arrival removed meanwhile leaves no handle behind.
        const std::uint32_t h = entity_handle(a.entity);
        if (entity_from_handle(h) == a.entity) came.push_back({h, travellers[a.traveller].map});
    }
    process_arrivals();
    active.clear();
    std::vector<CompanionEntry> entries = read_entries();
    any_entries = !entries.empty();
    const std::string map = current_map();
    std::vector<int> taken;
    bool changed = false;
    std::vector<std::pair<std::string, std::string>> lost;
    for (auto it = entries.begin(); it != entries.end();) {
        if (it->map != map) { ++it; continue; }
        int index = -1;
        const void* e = entity_by_index(it->index);
        if (e && entity_classname(e) == it->classname && entity_name(e) == it->name && is_npc(e)) {
            float p[3];
            if (entity_position(entity_handle(e), p)) {
                const float dx = p[0] - it->position[0], dy = p[1] - it->position[1], dz = p[2] - it->position[2];
                if (std::sqrt(dx * dx + dy * dy + dz * dz) <= 32.0f) index = it->index; // an arrival, or the same index
            }
        }
        if (index < 0) index = find_restored_entity(it->classname, it->name, it->position, taken);
        const void* npc = index > 0 ? entity_by_index(index) : nullptr;
        if (!npc || !is_npc(npc) || !alive(npc)) {
            lost.emplace_back(it->classname, it->name);
            it = entries.erase(it);
            changed = true;
            continue;
        }
        taken.push_back(index);
        if (index != it->index) { it->index = index; changed = true; }
        Active a;
        a.registration = ++next_registration;
        a.handle = entity_handle(npc);
        a.index = index;
        a.classname = it->classname;
        a.name = it->name;
        a.options = it->options;
        std::string normalized;
        parse_companion_options(it->options.c_str(), normalized, a.follow, a.stay, a.range);
        active.push_back(a);
        ++it;
    }
    if (changed) write_entries(entries);
    ++serial;
    level_bound = true;
    if (!active.empty() || any_entries) install_hooks();
    // An arrival still has the old map's AI state: the schedule it ran there (following, a
    // route to a goal on the old map). A companion that just arrived
    // stood still until a save was loaded. Calm it as set_enemy(-1) does (idle, its schedule
    // ended through the game's ChangeSchedule) before it follows again.
    // Own strings and serial-bearing handles, never engine pointers. Replacements get a
    // new registration even when their handle/options match. Additions have no batch work.
    const auto batch = active;
    const std::string from = came_from;
    came_from.clear();
    arrivals.clear();
    travellers.clear(); // consume before callbacks can start another transition
    const auto context_valid = [&]() { return epoch == level_epoch && level_bound && ready() && level_seen; };
    const auto still_active = [&](const Active& a) {
        if (!context_valid()) return false;
        const auto it = std::find_if(active.begin(), active.end(), [&](const Active& now) {
            return now.registration == a.registration && now.handle == a.handle;
        });
        if (it == active.end()) return false;
        const void* npc = entity_from_handle(a.handle);
        return npc && is_npc(npc) && alive(npc) && entity_classname(npc) == a.classname && entity_name(npc) == a.name;
    };
    const auto arrived = [&](const Active& a) {
        return std::find_if(came.begin(), came.end(), [&](const Came& t) { return t.handle == a.handle; });
    };
    for (const auto& a : batch)
        if (arrived(a) != came.end() && still_active(a)) set_enemy(a.handle, no_entity);
    for (const auto& a : batch)
        if (a.follow && still_active(a)) follow_npc(a.handle, 1);
    for (const auto& a : batch) {
        const auto t = arrived(a);
        if (t != came.end() && still_active(a)) publish("arrived", number(a.handle), a.classname, a.name, t->map);
    }
    // Historical stayed/lost records belong to this level; a new context cancels them.
    if (!from.empty())
        for (const auto& c : entries)
            if (context_valid() && _stricmp(c.map.c_str(), from.c_str()) == 0) publish("stayed", std::string(), c.classname, c.name, c.map);
    for (const auto& l : lost)
        if (context_valid()) publish("lost", std::string(), l.first, l.second, map);
}

void check_alive() {
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    if (now - last < check_ms) return;
    last = now;
    for (std::size_t k = 0; k < active.size();) {
        const void* npc = entity_from_handle(active[k].handle);
        if (npc && alive(npc)) { ++k; continue; }
        const Active gone = active[k];
        active.erase(active.begin() + static_cast<std::ptrdiff_t>(k));
        std::vector<CompanionEntry> entries = read_entries();
        const std::string map = current_map();
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                     [&](const CompanionEntry& c) { return c.map == map && c.index == gone.index && c.classname == gone.classname && c.name == gone.name; }),
                      entries.end());
        write_entries(entries);
        log::writef("companions: %s %s is dead or gone", gone.classname.c_str(), gone.name.c_str());
        publish("lost", number(gone.handle), gone.classname, gone.name, map);
    }
}

// Positions are noted whenever the game saves (a save, or the level's state at a level change), so
// the companions are found again after a load or when this level is entered again.
void on_before_save(const char*, const void*, std::size_t, void*) {
    if (!ready() || active.empty()) return;
    try {
        std::vector<CompanionEntry> entries = read_entries();
        const std::string map = current_map();
        bool changed = false;
        for (auto& c : entries) {
            if (c.map != map) continue;
            for (const auto& a : active) {
                if (a.index != c.index || a.classname != c.classname || a.name != c.name) continue;
                float p[3];
                if (entity_position(a.handle, p)) { std::memcpy(c.position, p, sizeof(p)); changed = true; }
            }
        }
        if (changed) write_entries(entries);
    } catch (...) {}
}
void on_level_init(const char*, const void* payload, std::size_t size, void*) {
    ++level_epoch;
    active.clear();
    level_bound = false;
    level_seen = true;
    ++serial;
    // Payload: map, old map, landmark, loaded ("1": restored from a save).
    const std::string data(static_cast<const char*>(payload), size);
    const std::size_t a = data.find('\0'), b = a == std::string::npos ? a : data.find('\0', a + 1);
    try { came_from = a == std::string::npos ? std::string() : data.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1); } catch (...) {}
    // A level restored from a save: nothing arrives (an old level change's records are stale).
    if (size && static_cast<const char*>(payload)[size - 1] == '1') { travellers.clear(); arrivals.clear(); came_from.clear(); }
}
void on_level_shutdown(const char*, const void*, std::size_t, void*) { ++level_epoch; level_seen = false; }
}

CompanionsResult init_companions(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    ++level_epoch;
    log_fn = log;
    available = false;
    // An engine restart loads vampire.dll again: its level-change code is not patched, so the hooks
    // are installed again when a companion needs them (an unchanged DLL answers "already installed").
    hooks_tried = hooks_ready = false;
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    base = reinterpret_cast<unsigned char*>(vampire);
    if (!is_module_code(vampire, base + rva_mark_check) || !code_is(base + rva_mark_check, mark_window, sizeof(mark_window)) ||
        !is_module_code(vampire, base + rva_keep) || !code_is(base + rva_keep, keep_window, sizeof(keep_window)) ||
        !code_is(base + rva_keep_found, keep_found, sizeof(keep_found)) ||
        !mentions_string(base + rva_build_change_list, 0x40, "trigger_changelevel", vampire))
        return {false, "the game's level change code differs from the analyzed build"};
    bus = &message_bus;
    main_thread = thread;
    static bool subscribed = false;
    if (!subscribed) {
        subscribed = true;
        message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_INIT, on_level_init, nullptr);
        message_bus.subscribe(internal_owner, BLSE_MSG_BEFORE_SAVE, on_before_save, nullptr);
        message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, on_level_shutdown, nullptr);
    }
    available = true;
    return {true, "companions across level changes (hooks installed when the first companion is set)"};
}

bool companions_available() { return available && store; }
void set_companions_store(SaveStore* s) { ++level_epoch; store = s; level_bound = false; }

void companions_tick() {
    if (binding || !ready() || !level_seen) return;
    try {
        if (!level_bound) {
            if (!arrivals.empty() || !travellers.empty()) bind_level();
            else {
                // Cheap: one look at the store per level; nothing more while no companion exists.
                std::string text;
                any_entries = store->get_reserved(store_key, text) && !text.empty();
                if (any_entries) bind_level();
                else level_bound = true;
            }
        }
        if (ready() && level_seen && level_bound && !active.empty()) check_alive();
    } catch (...) {}
}

bool set_companion(std::uint32_t npc_ref, bool on, const char* options) {
    if (!ready()) return false;
    std::string normalized;
    bool follow = false, stay = false;
    float range = 0;
    if (on && !parse_companion_options(options ? options : "", normalized, follow, stay, range)) return false;
    const auto epoch = level_epoch;
    if (!level_bound) bind_level();
    if (!ready() || !level_bound || epoch != level_epoch) return false;
    const void* npc = entity_from_ref(npc_ref);
    if (!npc || !is_npc(npc) || (on && !alive(npc))) return false;
    const std::uint32_t h = entity_handle(npc);
    const int index = static_cast<int>(h & 0x1fff);
    const std::string map = current_map(), cls = entity_classname(npc), name = entity_name(npc);
    if (map.empty() || index <= 1) return false;
    std::vector<CompanionEntry> entries = read_entries();
    const Active* before = active_of(npc);
    const bool was_following = before && before->follow;
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const CompanionEntry& c) { return c.map == map && c.index == index; }),
                  entries.end());
    active.erase(std::remove_if(active.begin(), active.end(), [&](const Active& a) { return a.handle == h; }), active.end());
    if (on) {
        if (!install_hooks()) return false;
        CompanionEntry c;
        c.map = map; c.index = index; c.classname = cls; c.name = name; c.options = normalized;
        entity_position(h, c.position);
        entries.push_back(c);
        Active a;
        a.registration = ++next_registration;
        a.handle = h; a.index = index; a.classname = cls; a.name = name; a.options = normalized;
        a.follow = follow; a.stay = stay; a.range = range;
        active.push_back(a);
    }
    if (!write_entries(entries)) return false;
    if (on && follow) follow_npc(h, 1);
    else if (was_following) follow_npc(h, no_entity);
    return true;
}

bool companion_options(std::uint32_t npc_ref, std::string& options) {
    if (!ready()) return false;
    if (!level_bound) bind_level();
    if (!ready() || !level_bound) return false;
    const void* npc = entity_from_ref(npc_ref);
    const Active* a = npc ? active_of(npc) : nullptr;
    if (!a) return false;
    options = a->options;
    return true;
}

bool list_companions(bool all_maps, std::vector<CompanionInfo>& out) {
    out.clear();
    if (!ready()) return false;
    if (!level_bound) bind_level();
    if (!ready() || !level_bound) return false;
    for (const auto& a : active) out.push_back({a.handle, current_map(), a.classname, a.name, a.options});
    if (all_maps) {
        const std::string map = current_map();
        for (const auto& c : read_entries())
            if (c.map != map) out.push_back({no_entity, c.map, c.classname, c.name, c.options});
    }
    return true;
}

bool block_companion_map(const char* map, bool block) {
    if (!map || !*map || std::strlen(map) > 63) return false;
    std::string m = lower(map);
    if (m.size() > 4 && m.compare(m.size() - 4, 4, ".bsp") == 0) m.resize(m.size() - 4);
    try {
        blocked_maps.erase(std::remove(blocked_maps.begin(), blocked_maps.end(), m), blocked_maps.end());
        if (block) blocked_maps.push_back(m);
    } catch (...) { return false; }
    return true;
}
bool companion_map_blocked(const char* map) {
    if (!map) return false;
    const std::string m = lower(map);
    return std::find(blocked_maps.begin(), blocked_maps.end(), m) != blocked_maps.end();
}

// --- text formats (tests) ---
namespace {
std::vector<std::string> split(const std::string& line, char sep) {
    std::vector<std::string> f;
    std::size_t from = 0;
    for (;;) {
        const std::size_t at = line.find(sep, from);
        f.push_back(line.substr(from, at == std::string::npos ? std::string::npos : at - from));
        if (at == std::string::npos) break;
        from = at + 1;
    }
    return f;
}
std::string where_text(const float (&p)[3]) {
    char where[96];
    sprintf_s(where, "%.2f %.2f %.2f", static_cast<double>(p[0]), static_cast<double>(p[1]), static_cast<double>(p[2]));
    return where;
}
bool clean(const std::string& s) { return s.find('\t') == std::string::npos && s.find('\n') == std::string::npos && s.find('\r') == std::string::npos; }
}

std::string format_companions(const std::vector<CompanionEntry>& entries) {
    std::string out;
    for (const auto& c : entries) {
        if (c.map.empty() || !clean(c.map) || !clean(c.classname) || !clean(c.name) || !clean(c.options)) continue;
        out += c.map + '\t' + std::to_string(c.index) + '\t' + c.classname + '\t' + c.name + '\t' + where_text(c.position) + '\t' + c.options + '\n';
    }
    return out;
}

std::vector<CompanionEntry> parse_companions(const std::string& text) {
    std::vector<CompanionEntry> out;
    for (const std::string& raw : split(text, '\n')) {
        std::string line = raw;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const std::vector<std::string> f = split(line, '\t');
        if (f.size() != 6 || f[0].empty()) continue;
        CompanionEntry c;
        c.map = f[0];
        c.index = std::atoi(f[1].c_str());
        if (c.index <= 1 || c.index >= max_entities) continue;
        c.classname = f[2];
        c.name = f[3];
        if (sscanf_s(f[4].c_str(), "%f %f %f", &c.position[0], &c.position[1], &c.position[2]) != 3) continue;
        c.options = f[5];
        out.push_back(c);
    }
    return out;
}

bool parse_companion_options(const char* text, std::string& normalized, bool& follow, bool& stay, float& range) {
    follow = stay = false;
    range = 0;
    normalized.clear();
    if (!text) return true;
    if (std::strlen(text) > 200) return false;
    std::string s = lower(text);
    for (char& c : s) if (c == ',' || c == '\t') c = ' ';
    for (const std::string& w : split(s, ' ')) {
        if (w.empty()) continue;
        if (w == "follow") follow = true;
        else if (w == "stay") stay = true;
        else if (w.compare(0, 6, "range=") == 0) {
            char* end = nullptr;
            const double v = std::strtod(w.c_str() + 6, &end);
            if (!end || *end || !(v >= 0) || v > 65536) return false;
            range = static_cast<float>(v);
        } else return false;
    }
    if (follow) normalized += "follow";
    if (stay) normalized += normalized.empty() ? "stay" : " stay";
    if (range > 0) {
        char r[32];
        sprintf_s(r, "range=%g", static_cast<double>(range));
        normalized += normalized.empty() ? "" : " ";
        normalized += r;
    }
    return true;
}

std::string rekey_entity_lines(const std::string& text, const std::string& old_map, int old_index, const std::string& classname,
                               const std::string& name, const std::string& new_map, int new_index, const float (&position)[3], int& changed) {
    changed = 0;
    std::string out;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        const bool last = end == std::string::npos;
        if (last) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        std::vector<std::string> f = split(line, '\t');
        if (f.size() >= 5 && f[0] == old_map && std::atoi(f[1].c_str()) == old_index && f[2] == classname && f[3] == name) {
            f[0] = new_map;
            f[1] = std::to_string(new_index);
            f[4] = where_text(position);
            std::string joined;
            for (std::size_t k = 0; k < f.size(); ++k) joined += (k ? "\t" : "") + f[k];
            out += joined;
            ++changed;
        } else {
            out += line;
        }
        if (!last) out += '\n';
    }
    return out;
}
}
