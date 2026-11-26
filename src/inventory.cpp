#include "inventory.h"
#include "blse_api.h"
#include "game_entities.h"
#include "game_events.h"
#include "inline_hook.h"
#include "module_check.h"
#include <cstdint>
#include <cstring>
namespace blse {
namespace {
constexpr std::uintptr_t preferred_base = 0x10000000;
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";

// Profile vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd: thiscall, one argument (the item), ret 4.
struct Method { const char* topic; std::size_t rva; std::size_t size; unsigned char bytes[8]; };
const Method methods[] = {
    {BLSE_MSG_ITEM_ADDED, 0x334e70, 6, {0x51, 0x53, 0x55, 0x56, 0x8B, 0xF1}},      // push ecx/ebx/ebp/esi; mov esi,ecx
    {BLSE_MSG_ITEM_REMOVED, 0x335470, 6, {0x83, 0xEC, 0x08, 0x53, 0x55, 0x56}},    // sub esp,8; push ebx/ebp/esi
    {BLSE_MSG_ITEM_EQUIPPED, 0x335de0, 5, {0x56, 0x8B, 0xF1, 0x85, 0xF6}},          // push esi; mov esi,ecx; test esi,esi
    {BLSE_MSG_ITEM_UNEQUIPPED, 0x335ea0, 5, {0x56, 0x8B, 0xF1, 0x85, 0xF6}},
};
constexpr int method_count = sizeof(methods) / sizeof(methods[0]);

InlineHook hooks[method_count];
MessageBus* bus = nullptr;
DWORD main_thread = 0;
bool available = false;
bool reported_failure = false;
void (*log_fn)(const char*) = nullptr;

// The methods return nothing useful (eax holds the scope-trace counter on every path), so adding and
// removing are judged from the character's inventory.
typedef std::uint32_t (__fastcall* MethodFn)(void*, void*, void*);
constexpr int added = 0, removed = 1, equipped = 2, unequipped = 3;

void append(std::string& p, const std::string& field) { p.append(field).push_back('\0'); }

bool carries(const void* character, const void* item) { return item && inventory_slot(character, item) >= 0; }

// Not while a level loads or shuts down: the game then restores or hands out items (the player's
// after a load or a level transition, NPCs' gear), which are not changes a mod should see.
bool wanted(int m) {
    return bus && GetCurrentThreadId() == main_thread && world_level_running() && bus->subscriber_count(methods[m].topic);
}

// Payload: owner classname, owner targetname, item classname, item targetname.
void publish(int m, const std::string& owner_class, const std::string& owner_name, const void* item) {
    try {
        std::string p;
        append(p, owner_class);
        append(p, owner_name);
        append(p, entity_classname(item));
        p.append(entity_name(item));
        InternalsScope internals; // Python subscribers get this at the next safe point
        bus->publish(methods[m].topic, p.data(), p.size());
    } catch (...) {
        if (!reported_failure && log_fn) log_fn("inventory: a subscriber threw a C++ exception (further reports suppressed)");
        reported_failure = true;
    }
}

template <int M> std::uint32_t __fastcall hook_carry(void* self, void* edx, void* item) {
    const bool watch = wanted(M);
    std::string owner_class, owner_name, item_class, item_name;
    bool had = false;
    if (watch) {
        try {
            // Read before the call: a removed item may be destroyed by it.
            owner_class = entity_classname(self);
            owner_name = entity_name(self);
            item_class = entity_classname(item);
            item_name = entity_name(item);
        } catch (...) {}
        had = carries(self, item);
    }
    const std::uint32_t r = reinterpret_cast<MethodFn>(hooks[M].original())(self, edx, item);
    if (watch && (M == added ? !had && carries(self, item) : had && !carries(self, item))) {
        try {
            std::string p;
            append(p, owner_class);
            append(p, owner_name);
            append(p, item_class);
            p.append(item_name);
            InternalsScope internals;
            bus->publish(methods[M].topic, p.data(), p.size());
        } catch (...) {
            if (!reported_failure && log_fn) log_fn("inventory: a subscriber threw a C++ exception (further reports suppressed)");
            reported_failure = true;
        }
    }
    return r;
}

// Wield/Unwield name the right item, but switching weapons calls Unwield several times for the same
// item, and the active-weapon field changes only later (after the holster animation). So each call
// is reported, except an exact repeat of the character's last equip event.
struct LastEquip { const void* owner; int method; const void* item; };
LastEquip last_equip[32];
int last_equip_next = 0;

bool repeat_of_last(const void* owner, int method, const void* item) {
    for (auto& e : last_equip) {
        if (e.owner != owner) continue;
        const bool same = e.method == method && e.item == item;
        e.method = method;
        e.item = item;
        return same;
    }
    last_equip[last_equip_next] = {owner, method, item};
    last_equip_next = (last_equip_next + 1) % 32;
    return false;
}

template <int M> std::uint32_t __fastcall hook_equip(void* self, void* edx, void* item) {
    const std::uint32_t r = reinterpret_cast<MethodFn>(hooks[M].original())(self, edx, item);
    if (!world_level_running()) { std::memset(last_equip, 0, sizeof(last_equip)); return r; } // entity addresses get reused
    if (!item || !wanted(M) || repeat_of_last(self, M, item)) return r;
    std::string owner_class, owner_name;
    try { owner_class = entity_classname(self); owner_name = entity_name(self); } catch (...) {}
    publish(M, owner_class, owner_name, item);
    return r;
}
void* const detours[method_count] = {reinterpret_cast<void*>(hook_carry<added>), reinterpret_cast<void*>(hook_carry<removed>),
                                     reinterpret_cast<void*>(hook_equip<equipped>), reinterpret_cast<void*>(hook_equip<unequipped>)};
}
bool inventory_of(const char* name, std::vector<std::string>& classnames) {
    classnames.clear();
    if (!available || GetCurrentThreadId() != main_thread || !world_level_running()) return false;
    const void* character = (name && *name) ? find_entity_by_name(name, true) : entity_by_index(1);
    std::vector<InventoryItem> items;
    if (!character || !read_inventory(character, items)) return false;
    for (auto& i : items) classnames.push_back(i.classname);
    return true;
}

InventoryResult install_inventory(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    auto* base = reinterpret_cast<unsigned char*>(vampire);
    for (const auto& m : methods)
        if (!is_module_code(vampire, base + m.rva)) return {false, "inventory method address is not code"};
    for (int i = 0; i < method_count; ++i) {
        const HookResult r = hooks[i].install(base + methods[i].rva, methods[i].bytes, methods[i].size, detours[i]);
        if (r != HookResult::installed && r != HookResult::already_installed) {
            for (int j = 0; j < i; ++j) hooks[j].uninstall(); // all or nothing
            available = false;
            return {false, describe(r)};
        }
    }
    bus = &message_bus;
    main_thread = thread;
    log_fn = log;
    available = true;
    return {true, "installed"};
}
}
