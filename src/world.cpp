#include "world.h"
#include "game_entities.h"
#include "game_events.h"
#include "menus.h"
#include "models.h"
#include "log.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
namespace blse {
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t no_entity = 0xFFFFFFFFu;
constexpr std::uint32_t rva_create = 0x0a9ab0, rva_spawn = 0x1d1280, rva_key_value = 0x09e430, rva_teleport = 0x0ada20,
                        rva_give_named = 0x171f50, rva_give_into = 0x21fe50, rva_find = 0x335950, rva_inventory_remove = 0x335470,
                        rva_remove_item = 0x24f7b0, rva_drop = 0x32d0c0, rva_switch = 0x32dde0, rva_equip = 0x32d380;
// The vtables the slots are checked in: CBaseEntity, CBasePlayer, CBaseCombatCharacter.
constexpr std::uint32_t rva_entity_vtable = 0x450584, rva_player_vtable = 0x46fbb4, rva_character_vtable = 0x49e0dc;
constexpr int slot_key_value = 110, slot_teleport = 181, slot_give_named = 459, slot_equip = 383, slot_switch = 388, slot_stackable = 371;
constexpr std::size_t item_stack_count = 0x8d0;
// The character's active weapon (the item in its hands): GetActiveWeapon (0x1032e7b0) reads this handle.
constexpr std::size_t active_weapon = 0x19a4;
constexpr int max_remove = 100000;
// (mov eax,[abs]; mov edx,[abs]) push esi; push edi; mov eax,[eax]; mov edi,[esp+0Ch]; push edi
const unsigned char create_tail[9] = {0x56, 0x57, 0x8B, 0x00, 0x8B, 0x7C, 0x24, 0x0C, 0x57};
const unsigned char spawn_code[10] = {0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x85, 0xFF, 0x0F, 0x84};
const unsigned char key_value_code[12] = {0x83, 0xEC, 0x10, 0x53, 0x55, 0x56, 0x57, 0x8B, 0xF9, 0x85, 0xFF, 0x74};
const unsigned char teleport_code[12] = {0x53, 0x8B, 0xD9, 0x85, 0xDB, 0x56, 0x74, 0x11, 0x8B, 0x8B, 0x6C, 0x02};
const unsigned char give_named_code[14] = {0x83, 0xEC, 0x10, 0x8B, 0x44, 0x24, 0x18, 0x53, 0x55, 0x56, 0x8B, 0x74, 0x24, 0x20};
const unsigned char give_into_code[13] = {0x8B, 0x44, 0x24, 0x08, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x50, 0x8B, 0xCF};
const unsigned char find_code[14] = {0x53, 0x56, 0x57, 0x8B, 0xF9, 0x85, 0xFF, 0x74, 0x11, 0x8B, 0x8F, 0x6C, 0x02, 0x00};
const unsigned char inventory_remove_code[14] = {0x83, 0xEC, 0x08, 0x53, 0x55, 0x56, 0x8B, 0xF1, 0x33, 0xED, 0x3B, 0xF5, 0x74, 0x11};
const unsigned char remove_item_code[4] = {0x56, 0x8B, 0xF1, 0xE8};
const unsigned char drop_code[14] = {0x56, 0x57, 0x8B, 0xF9, 0x85, 0xFF, 0x74, 0x11, 0x8B, 0x8F, 0x6C, 0x02, 0x00, 0x00};
const unsigned char switch_code[14] = {0x55, 0x56, 0x8B, 0xF1, 0x57, 0x85, 0xF6, 0x74, 0x11, 0x8B, 0x8E, 0x6C, 0x02, 0x00};
const unsigned char equip_code[14] = {0x53, 0x56, 0x8B, 0xF1, 0x57, 0x85, 0xF6, 0x74, 0x11, 0x8B, 0x8E, 0x6C, 0x02, 0x00};
// The game's "precache every sound of a folder" (dir, ".wav", stream, preload): lists dir/*.wav through
// the file system (mod folders included) and precaches each as "*<dir after sound/>/<file>". An NPC's
// Precache (0x10298ad0) calls it for sound/character/<its dialogname without .dlg> at spawn.
constexpr std::uint32_t rva_precache_folder = 0x1d0f10;
const unsigned char precache_folder_code[12] = {0x51, 0x55, 0x8B, 0x6C, 0x24, 0x0C, 0x33, 0xC0, 0x56, 0x85, 0xED, 0x57};

unsigned char* base = nullptr;
unsigned long main_thread = 0;
bool available = false;
bool precache_folder_ok = false;

typedef void*(__cdecl* CreateFn)(const char*, const float*, const float*, void*);
typedef int(__cdecl* SpawnFn)(void*);
typedef char(__fastcall* KeyValueFn)(void*, void*, const char*, const char*);
typedef void(__fastcall* TeleportFn)(void*, void*, const float*, const float*, const float*);
typedef void*(__fastcall* GiveNamedFn)(void*, void*, const char*, int);
typedef void*(__cdecl* GiveIntoFn)(void*, const char*, int);
typedef void*(__fastcall* FindFn)(void*, void*, const char*);
typedef int(__fastcall* ItemFn)(void*, void*, void*);
typedef void(__fastcall* VoidFn)(void*, void*);
typedef char(__fastcall* BoolFn)(void*, void*);
typedef int(__fastcall* DropFn)(void*, void*, void*, int, char);
typedef int(__fastcall* ItemIntFn)(void*, void*, void*, int);
typedef int(__cdecl* PrecacheFolderFn)(const char*, const char*, char, int);

bool code_is(const void* code, const unsigned char* expected, std::size_t n) {
    __try { return std::memcmp(code, expected, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Follows jump stubs (jmp rel32), as the vtables point at them.
const unsigned char* resolve(const void* p) {
    const unsigned char* at = static_cast<const unsigned char*>(p);
    __try {
        for (int i = 0; i < 4 && at && at[0] == 0xE9; ++i) {
            std::int32_t rel = 0;
            std::memcpy(&rel, at + 1, 4);
            at = at + 5 + rel;
        }
        return at;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
// The vtable slot holds the game's jump stub for the function (checked by its address: another mod
// may have pointed the stub at its own hook, as one does for Weapon_Equip; calls through the slot
// still reach the game's code through it), or the function itself.
bool slot_is(std::uint32_t vtable_rva, int slot, std::uint32_t stub_rva, std::uint32_t target_rva) {
    __try {
        const void* entry = reinterpret_cast<void* const*>(base + vtable_rva)[slot];
        return entry == base + stub_rva || resolve(entry) == base + target_rva;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* vfunc(const void* e, int slot) {
    __try { return (*static_cast<void* const* const*>(e))[slot]; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
template <class T> T at(std::uint32_t rva) { return reinterpret_cast<T>(base + rva); }

bool ready() { return available && GetCurrentThreadId() == main_thread && world_level_running(); }
bool word_ok(const char* s, std::size_t max) {
    if (!s || !*s || std::strlen(s) > max) return false;
    for (const char* c = s; *c; ++c)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_')) return false;
    return true;
}

// --- calls (faults contained) ---
void* call_create(const char* cls, const float* origin, const float* angles) {
    __try { return at<CreateFn>(rva_create)(cls, origin, angles, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool call_key_value(void* e, const char* key, const char* value) {
    __try { return reinterpret_cast<KeyValueFn>(vfunc(e, slot_key_value))(e, nullptr, key, value) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int call_spawn(void* e) {
    __try { return at<SpawnFn>(rva_spawn)(e); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -2; }
}
bool call_teleport(void* e, const float* origin, const float* angles) {
    __try { reinterpret_cast<TeleportFn>(vfunc(e, slot_teleport))(e, nullptr, origin, angles, nullptr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* call_give_named(void* player, const char* cls) {
    __try { return reinterpret_cast<GiveNamedFn>(vfunc(player, slot_give_named))(player, nullptr, cls, 0); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void* call_give_into(void* owner, const char* cls) {
    __try { return at<GiveIntoFn>(rva_give_into)(owner, cls, 1); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void* call_find(void* owner, const char* cls) {
    __try { return at<FindFn>(rva_find)(owner, nullptr, cls); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool call_stackable(void* item) {
    __try { return reinterpret_cast<BoolFn>(vfunc(item, slot_stackable))(item, nullptr) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int read_count(const void* item) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(item) + item_stack_count); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool write_count(void* item, int n) {
    __try { *reinterpret_cast<int*>(static_cast<unsigned char*>(item) + item_stack_count) = n; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_inventory_remove(void* owner, void* item) {
    __try { at<ItemFn>(rva_inventory_remove)(owner, nullptr, item); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_remove_item(void* item) {
    __try { at<VoidFn>(rva_remove_item)(item, nullptr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_drop(void* owner, void* item) {
    __try { at<DropFn>(rva_drop)(owner, nullptr, item, 0, 0); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_item_slot(void* owner, int slot, void* item, int flag) {
    __try { reinterpret_cast<ItemIntFn>(vfunc(owner, slot))(owner, nullptr, item, flag); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

int call_precache_folder(const char* dir, const char* ext) {
    __try { return at<PrecacheFolderFn>(rva_precache_folder)(dir, ext, 1, 0); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
// A conversation given after the NPC spawned: its voice lines were never precached (the NPC does it
// for the dialogname it has at spawn), and the server drops a sound that is not, so the lines stayed
// silent (found 2026-11-17). Precached here as the NPC would; the game skips names it already has.
void precache_voices(const char* dialogname) {
    const std::size_t n = std::strlen(dialogname);
    if (!precache_folder_ok || n < 5 || _stricmp(dialogname + n - 4, ".dlg") != 0) return;
    char dir[300];
    if (sprintf_s(dir, "sound/character/%s", dialogname) < 0) return;
    dir[std::strlen(dir) - 4] = 0;
    _strlwr_s(dir);
    const int wav = call_precache_folder(dir, ".wav"), mp3 = call_precache_folder(dir, ".mp3");
    log::writef("world: dialogname %s: %d voice file(s) precached from %s (.wav %d, .mp3 %d)", dialogname,
                (wav > 0 ? wav : 0) + (mp3 > 0 ? mp3 : 0), dir, wav, mp3);
}

// An inventory owner: a character (the player, an NPC) or a container.
void* owner_of(std::uint32_t ref) {
    const void* e = entity_from_ref(ref);
    if (!e) return nullptr;
    return rtti_derives_from(e, ".?AVCBaseCombatCharacter@@") ? const_cast<void*>(e) : nullptr;
}
bool is_player(const void* e) { return e && e == entity_by_index(1); }
std::uint32_t read_handle(const void* e, std::size_t offset) {
    __try { return *reinterpret_cast<const std::uint32_t*>(static_cast<const unsigned char*>(e) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return no_entity; }
}
bool in_hands(const void* owner, const void* item) {
    const std::uint32_t h = read_handle(owner, active_weapon);
    return h != no_entity && entity_from_handle(h) == item;
}
// The items of `cls` in the owner's inventory (BLSE's own read of its 224 slots).
std::uint32_t slot_handle(const void* owner, int i) {
    __try { return reinterpret_cast<const std::uint32_t*>(static_cast<const unsigned char*>(owner) + inventory_offset)[i]; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return no_entity; }
}
std::vector<const void*> items_of(const void* owner, const char* cls) {
    std::vector<const void*> out;
    for (int i = 0; i < inventory_slots; ++i) {
        const std::uint32_t h = slot_handle(owner, i);
        const void* item = h == no_entity ? nullptr : entity_from_handle(h);
        if (item && _stricmp(entity_classname(item).c_str(), cls) == 0) out.push_back(item);
    }
    return out;
}
}

bool valid_entity_class(const char* name) { return word_ok(name, 63); }

const char* init_world(void* vampire, const char* profile, unsigned long thread) {
    available = false;
    if (!vampire || !profile || std::strcmp(profile, supported_profile)) return "not available for this game build";
    base = static_cast<unsigned char*>(vampire);
    main_thread = thread;
    const HMODULE module = static_cast<HMODULE>(vampire);
    struct Check { const char* what; bool ok; };
    // Inventory_Remove: from its 7th byte (BLSE's inventory events hook its first six; b0.5.12).
    const Check checks[] = {
        {"CreateNoSpawn", code_is(base + rva_create + 11, create_tail, sizeof(create_tail)) && mentions_string(base + rva_create, 0x40, "CBaseEntity::CreateNoSpawn", module)},
        {"DispatchSpawn", code_is(base + rva_spawn, spawn_code, sizeof(spawn_code))},
        {"KeyValue", code_is(base + rva_key_value, key_value_code, sizeof(key_value_code)) && mentions_string(base + rva_key_value, 0x40, "CBaseEntity::KeyValue", module) &&
                     slot_is(rva_entity_vtable, slot_key_value, 0xfc86, rva_key_value)},
        {"Teleport", code_is(base + rva_teleport, teleport_code, sizeof(teleport_code)) && mentions_string(base + rva_teleport, 0x40, "CBaseEntity::Teleport", module) &&
                     slot_is(rva_entity_vtable, slot_teleport, 0x12cf1, rva_teleport)},
        {"GiveNamedItem", code_is(base + rva_give_named, give_named_code, sizeof(give_named_code)) && slot_is(rva_player_vtable, slot_give_named, 0x7c3e, rva_give_named)},
        {"giving into inventories", code_is(base + rva_give_into, give_into_code, sizeof(give_into_code))},
        {"Inventory_Find", code_is(base + rva_find, find_code, sizeof(find_code)) && mentions_string(base + rva_find, 0x40, "CBaseCombatCharacter::Inventory_Find", module)},
        {"Inventory_Remove", code_is(base + rva_inventory_remove + 6, inventory_remove_code + 6, sizeof(inventory_remove_code) - 6) &&
                             mentions_string(base + rva_inventory_remove, 0x60, "CBaseCombatCharacter::Inventory_Remove", module)},
        {"removing items", code_is(base + rva_remove_item, remove_item_code, sizeof(remove_item_code))},
        {"dropping items", code_is(base + rva_drop, drop_code, sizeof(drop_code))},
        {"Weapon_Switch", code_is(base + rva_switch, switch_code, sizeof(switch_code)) && slot_is(rva_character_vtable, slot_switch, 0xba0f, rva_switch)},
        {"Weapon_Equip", code_is(base + rva_equip, equip_code, sizeof(equip_code)) && slot_is(rva_character_vtable, slot_equip, 0x32b0, rva_equip)},
    };
    for (const auto& c : checks) {
        if (c.ok) continue;
        static char reason[96];
        sprintf_s(reason, "the game's %s differs from the analyzed build", c.what);
        return reason;
    }
    precache_folder_ok = code_is(base + rva_precache_folder, precache_folder_code, sizeof(precache_folder_code));
    if (!precache_folder_ok) log::write("world: the game's folder sound precache differs from the analyzed build; a conversation given with set_keyvalue may be silent");
    available = true;
    return nullptr;
}

bool world_available() { return available; }

std::uint32_t spawn_entity(const char* cls, const float (&origin)[3], float yaw, const KeyValuePairs& keyvalues, std::string& error) {
    if (!ready()) { error = "not now (no level, not the main thread, or not available for this build)"; return no_entity; }
    if (!word_ok(cls, 63)) { error = "classname: 1-63 of A-Z a-z 0-9 _"; return no_entity; }
    if (!_stricmp(cls, "player") || !_stricmp(cls, "worldspawn")) { error = "that class cannot be spawned"; return no_entity; }
    for (float f : origin)
        if (!std::isfinite(f) || std::fabs(f) > 65536.0f) { error = "position out of the world"; return no_entity; }
    if (!std::isfinite(yaw)) { error = "bad angle"; return no_entity; }
    for (const auto& kv : keyvalues) {
        if (!word_ok(kv.first.c_str(), 63) || kv.second.size() > 255) { error = "keyvalues: keys 1-63 of A-Z a-z 0-9 _, values up to 255 characters"; return no_entity; }
        if (!_stricmp(kv.first.c_str(), "classname") || !_stricmp(kv.first.c_str(), "origin")) { error = "classname and origin are given separately"; return no_entity; }
    }
    const float angles[3] = {0, yaw, 0};
    void* e = call_create(cls, origin, angles);
    if (!e) { error = "the game does not know that class"; return no_entity; }
    for (const auto& kv : keyvalues) call_key_value(e, kv.first.c_str(), kv.second.c_str()); // unknown keys are ignored, as in maps
    if (call_spawn(e) < 0) { error = "the entity did not spawn"; return no_entity; }
    const std::uint32_t h = entity_handle(e);
    if (h == no_entity || entity_from_handle(h) != e) { error = "the entity removed itself while spawning"; return no_entity; }
    return h;
}

bool teleport_entity(std::uint32_t ref, const float* origin, const float* angles) {
    if (!ready() || (!origin && !angles)) return false;
    for (int i = 0; i < 3; ++i) {
        if (origin && (!std::isfinite(origin[i]) || std::fabs(origin[i]) > 65536.0f)) return false;
        if (angles && !std::isfinite(angles[i])) return false;
    }
    void* e = const_cast<void*>(entity_from_ref(ref));
    return e && e != entity_by_index(0) && call_teleport(e, origin, angles); // not the world itself
}

bool set_keyvalue(std::uint32_t ref, const char* key, const char* value) {
    if (!ready() || !valid_entity_class(key) || !value || std::strlen(value) > 255) return false;
    void* e = const_cast<void*>(entity_from_ref(ref));
    if (!e || e == entity_by_index(0) || !call_key_value(e, key, value)) return false; // not the world itself
    if (_stricmp(key, "dialogname") == 0) precache_voices(value);
    return true;
}

bool give_item(std::uint32_t ref, const char* cls) {
    if (!ready() || !word_ok(cls, 63)) return false;
    void* owner = owner_of(ref);
    if (!owner) return false;
    // A stack the owner has already grows by one (the player's GiveNamedItem refuses a
    // class the player owns); the game keeps the count at +0x8d0.
    if (void* item = call_find(owner, cls)) {
        if (!call_stackable(item)) return false; // one of each, as the game allows
        const int n = read_count(item);
        if (n >= 1000000000) return false;
        return write_count(item, (n > 0 ? n : 1) + 1);
    }
    return (is_player(owner) ? call_give_named(owner, cls) : call_give_into(owner, cls)) != nullptr;
}

int remove_item(std::uint32_t ref, const char* cls, int count) {
    if (!ready() || !word_ok(cls, 63) || count < 1) return 0;
    if (count > max_remove) count = max_remove;
    void* owner = owner_of(ref);
    if (!owner) return 0;
    int removed = 0;
    void* last = nullptr;
    while (removed < count) {
        void* item = call_find(owner, cls);
        if (!item) break;
        // As the game's RemoveItem: one of a stack, else the item itself.
        const int n = read_count(item);
        if (call_stackable(item) && n > 1) {
            const int take = count - removed < n - 1 ? count - removed : n - 1;
            if (!write_count(item, n - take)) break;
            removed += take;
            continue;
        }
        // The same item found again after it was removed as a whole: the game kept it.
        if (item == last) break;
        last = item;
        if (!call_inventory_remove(owner, item) || !call_remove_item(item)) break;
        ++removed;
    }
    return removed;
}

int item_count(std::uint32_t ref, const char* cls) {
    if (!ready() || !word_ok(cls, 63)) return -1;
    const void* owner = owner_of(ref);
    if (!owner) return -1;
    int total = 0;
    for (const void* item : items_of(owner, cls)) {
        const int n = call_stackable(const_cast<void*>(item)) ? read_count(item) : 1;
        total += n > 0 ? n : 1;
    }
    return total;
}

bool equip_item(std::uint32_t ref, const char* cls) {
    if (!ready() || !word_ok(cls, 63)) return false;
    void* owner = owner_of(ref);
    void* item = owner ? call_find(owner, cls) : nullptr;
    return item && call_item_slot(owner, slot_switch, item, 0);
}

bool drop_item(std::uint32_t ref, const char* cls) {
    if (!ready() || !word_ok(cls, 63)) return false;
    void* owner = owner_of(ref);
    void* item = owner ? call_find(owner, cls) : nullptr;
    if (!item) return false;
    const int before = item_count(ref, cls);
    return call_drop(owner, item) && item_count(ref, cls) < before; // items that may not be dropped stay
}

bool move_item(std::uint32_t from_ref, std::uint32_t to_ref, const char* cls) {
    if (!ready() || !word_ok(cls, 63)) return false;
    void* from = owner_of(from_ref);
    void* to = owner_of(to_ref);
    if (!from || !to || from == to) return false;
    void* item = call_find(from, cls);
    if (!item) return false;
    if (in_hands(from, item)) return false; // the game switches away from a held item before it lets it go
    // The same item entity moves (its ammunition and state go with it), as AddEntityToContainer does.
    if (!call_inventory_remove(from, item)) return false;
    // Weapon_Equip's result says nothing: the item is checked in the new inventory (a full one refuses it).
    if (call_item_slot(to, slot_equip, item, 1) && inventory_slot(to, item) >= 0) return true;
    if (inventory_slot(from, item) < 0) call_item_slot(from, slot_equip, item, 1); // put it back
    return false;
}
}
