#include "inventory.h"
#include "blse_api.h"
#include "game_entities.h"
#include "game_events.h"
#include "inline_hook.h"
#include "log.h"
#include "module_check.h"
#include "patch_registry.h"
#include "split_bridge.h"
#include "split_link.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>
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
HMODULE g_vampire = nullptr;

// ---- 0.8: Expanded inventory capacity (256 slots/section * 7 sections = 1,792 total slots) ----
// vampire.dll (profile vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd, base 0x10000000):
//   CBaseCombatCharacter::GetMaxInvenSlotsPerSection : +0x323C20 (mov eax, 0x20 at +0x323C91: B8 20 00 00 00 C2 04 00)
//   CBasePlayer::GetMaxInvenSlotsPerSection          : +0x1821E0 (returns 7/24 -> patched to mov eax, 256; ret 4)
//   CacheInventorySections     : +0x340180 (shl eax, 5 at +0x3402C0: C1 E0 05 89 83)
//   Section indices [8]        : +0x619D28, section bases [8] : +0x937CD0
//   Sections cached flag       : +0x937CF0
//   GetInvenSlot               : +0x32E8B0 (hooked at +0x32E8CA, see kRvaGetInvenSlotBody)
//   SetInvenSlot               : +0x32E9F0 (6 bytes:  56 8B F1 85 F6 57)
//   DT_BaseCombatWeapon m_iInvenPos SendPropInt push 8 : +0x256F28 (6A 08 -> 6A 0C = 12 bits, 0..4095)
//   DT_BaseCombatWeapon m_iInvenPos SendProp object    : +0x899FFC (+12 m_nBits, +48 m_pVarName, +60 m_Flags, +76 m_Offset)
//   CBaseCombatWeapon::GetInventorySection : +0x255CF0 (__thiscall int(weapon))
//   CBaseCombatWeapon::m_hOwner            : +0x88C (EHANDLE)
//   CBaseCombatWeapon::m_iInventorySlot    : +0x73C (int32_t; 255 = removed sentinel in vanilla)
constexpr int kVanillaPerSection  = 32;
constexpr int kExpandedPerSection = 256;
constexpr int kExpandedTotalSlots = 7 * kExpandedPerSection; // 1792 (0x700)
constexpr int kOverflowPerSection = kExpandedPerSection - kVanillaPerSection; // 224
constexpr int kOverflowCount      = 7 * kOverflowPerSection; // 1568
constexpr int kExpandedInvenPosBits = 12; // 0..4095 covers all 1,792 slots without 8-bit modulo-256 truncation

// Interleaved physical slot mapping:
//   Logical slot s = sec * 256 + idx  (sec in 0..6, idx in 0..255)
//   - idx < 32  -> inline m_hMyWeapons[sec * 32 + idx] (0..223, as in the original game)
//   - idx >= 32 -> g_overflow[character][sec * 224 + (idx - 32)]
// Keeping the first 32 slots of every section inside VTMB's native m_hMyWeapons[224] guarantees
// zero item loss on changelevel transitions, loads vanilla saves, and needs no repacking for normal
// inventories while still supporting up to 256 items/section (1,792 total).
// Without the expansion the game finds the player's section starts by adding up
// GetMaxInvenSlotsPerSection (7/7/7/7/24/24/7, vampire.dll 0x10335470) and numbers everyone's slots
// 0..223. So while the game writes a save the items are in that layout (inventory_save_begin / _end):
// a save made with the expansion also loads without it.
inline bool logical_to_inline(int slot, int& inline_idx) {
    const int sec = slot / kExpandedPerSection;
    const int idx = slot % kExpandedPerSection;
    if (idx < kVanillaPerSection) {
        inline_idx = sec * kVanillaPerSection + idx;
        return true;
    }
    return false;
}

inline std::size_t logical_to_overflow(int slot) {
    const int sec = slot / kExpandedPerSection;
    const int idx = slot % kExpandedPerSection;
    return static_cast<std::size_t>(sec * kOverflowPerSection + (idx - kVanillaPerSection));
}
constexpr std::uint32_t kRvaGetMaxSlotsMov    = 0x323C91;
constexpr std::uint32_t kRvaPlayerGetMaxSlots = 0x1821E0;
constexpr std::uint32_t kRvaCacheShl          = 0x3402C0;
constexpr std::uint32_t kRvaSectionIndices    = 0x619D28;
constexpr std::uint32_t kRvaSectionBases      = 0x937CD0;
constexpr std::uint32_t kRvaSectionsCached    = 0x937CF0;
constexpr std::uint32_t kRvaGetInvenSlot      = 0x32E8B0;
// Every path through GetInvenSlot's first instructions meets here, with the stack and ecx still as at the
// entry (mov eax, ds:[0x9F3680], 5 bytes). Hooked here, not at the entry: other mods recognize the game's
// DLL by the entry's bytes and read the inventory only then (Weapon Wheel checks the first 14).
constexpr std::uint32_t kRvaGetInvenSlotBody  = 0x32E8CA;
constexpr std::uint32_t kRvaScopeDepth        = 0x9F3680;
constexpr std::uint32_t kRvaSetInvenSlot      = 0x32E9F0;
// The console command `inven_wield <slot>` (+0xD5BE0) asks GetInvenSlot twice: `call` at these places.
constexpr std::uint32_t kRvaWieldCalls[2]     = {0x0D5C26, 0x0D5C32};
constexpr std::uint32_t kRvaGetInvenSection   = 0x255CF0;
constexpr std::uint32_t kRvaInvenPosSendInit  = 0x256F22;
constexpr std::uint32_t kRvaInvenPosSendProp  = 0x899FFC;
constexpr std::uint32_t kRvaClientGetMaxSlots = 0x0A8BA0; // client.dll GetMaxInvenSlotsPerSection (7/24 -> 256)
constexpr std::size_t   kOffWeaponOwner       = 0x88C;
constexpr std::size_t   kOffWeaponSlot        = 0x73C;

struct CmpPatchSite { std::uint32_t rva; unsigned char modrm; };
// Every verified `cmp reg, 0xE0` inventory slot loop in vampire.dll (excluding 0x1636bf which
// writes into a fixed 33-dword stack array in CBasePlayer::PackDeadPlayerItems).
const CmpPatchSite kCmpSites[] = {
    {0x0B8070, 0xFB}, {0x0D8340, 0xFD}, {0x1414DA, 0xFB}, {0x1421B9, 0xFE},
    {0x170FF3, 0xFE}, {0x17612A, 0xFE}, {0x1837BB, 0xFD}, {0x1837FE, 0xFE},
    {0x1ABDC4, 0xFF}, {0x32788E, 0xFF}, {0x32CC64, 0xFD}, {0x32D7A8, 0xFE},
    {0x32D935, 0xFE}, {0x32EB70, 0xFE}, {0x334BB7, 0xFE}, {0x3356AC, 0xFF},
    {0x3356B6, 0xFF}, {0x3359F5, 0xFE}, {0x336251, 0xFF}, {0x3366B6, 0xFE},
    {0x33DAA9, 0xFF}, {0x33DD11, 0xFD},
};

InlineHook g_hook_get_slot;
InlineHook g_hook_set_slot;
bool g_cap_expanded = false;
int g_pending_cap = 0;
bool g_client_cap_wanted = false;
bool g_inv_split_wired = false;
std::unordered_map<const void*, std::vector<std::uint32_t>> g_overflow;

std::uint32_t read_slot_handle_raw(const void* character, int slot) {
    if (!character || slot < 0 || slot >= kExpandedTotalSlots) return 0xFFFFFFFFu;
    int inline_idx = 0;
    if (logical_to_inline(slot, inline_idx)) {
        __try {
            return reinterpret_cast<const std::uint32_t*>(static_cast<const unsigned char*>(character) + inventory_offset)[inline_idx];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0xFFFFFFFFu;
        }
    }
    auto it = g_overflow.find(character);
    if (it == g_overflow.end()) return 0xFFFFFFFFu;
    const std::size_t idx = logical_to_overflow(slot);
    return idx < it->second.size() ? it->second[idx] : 0xFFFFFFFFu;
}

void write_slot_handle_raw(void* character, int slot, std::uint32_t h) {
    if (!character || slot < 0 || slot >= kExpandedTotalSlots) return;
    int inline_idx = 0;
    if (logical_to_inline(slot, inline_idx)) {
        __try {
            reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(character) + inventory_offset)[inline_idx] = h;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return;
    }
    const std::size_t idx = logical_to_overflow(slot);
    auto it = g_overflow.find(character);
    if (it == g_overflow.end()) {
        if (h == 0xFFFFFFFFu) return;
        auto& vec = g_overflow[character];
        vec.assign(kOverflowCount, 0xFFFFFFFFu);
        vec[idx] = h;
        return;
    }
    if (idx < it->second.size()) it->second[idx] = h;
}

void* __fastcall hook_get_inven_slot(void* self, void*, int slot) {
    if (!self || slot < 0 || slot >= kExpandedTotalSlots) return nullptr;
    const std::uint32_t h = read_slot_handle_raw(self, slot);
    if (h == 0xFFFFFFFFu) return nullptr;
    void* ent = const_cast<void*>(entity_from_handle(h));
    if (!ent) return nullptr;
    __try {
        // Vanilla treats slot==255 as the removed sentinel; guard slot 255 itself so all 1,792 slots work cleanly.
        const int islot = *reinterpret_cast<const int*>(static_cast<const unsigned char*>(ent) + kOffWeaponSlot);
        if (islot == 255 && slot != 255) return nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    return ent;
}

// GetInvenSlot as `inven_wield` calls it: the game's own slot numbers work too.
void* __fastcall wield_inven_slot(void* self, void*, int slot) {
    if (void* item = hook_get_inven_slot(self, nullptr, slot)) return item;
    const int real = expanded_wield_slot(slot);
    return real == slot ? nullptr : hook_get_inven_slot(self, nullptr, real);
}

int __fastcall hook_set_inven_slot(void* self, void*, int slot, void* item) {
    if (!self || slot < 0 || slot >= kExpandedTotalSlots) return 0;
    const std::uint32_t h = item ? entity_handle(item) : 0xFFFFFFFFu;
    write_slot_handle_raw(self, slot, h);
    return 0;
}

bool read_expanded_handles(const void* character, std::vector<std::uint32_t>& out) {
    out.assign(kExpandedTotalSlots, 0xFFFFFFFFu);
    if (!character) return false;
    std::uint32_t inline_raw[inventory_slots];
    __try {
        std::memcpy(inline_raw, static_cast<const unsigned char*>(character) + inventory_offset,
                    static_cast<std::size_t>(inventory_slots) * sizeof(std::uint32_t));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.clear();
        return false;
    }
    for (int sec = 0; sec < 7; ++sec) {
        std::memcpy(out.data() + sec * kExpandedPerSection,
                    inline_raw + sec * kVanillaPerSection,
                    static_cast<std::size_t>(kVanillaPerSection) * sizeof(std::uint32_t));
    }
    auto it = g_overflow.find(character);
    if (it != g_overflow.end()) {
        for (int sec = 0; sec < 7; ++sec) {
            const std::size_t src_off = static_cast<std::size_t>(sec * kOverflowPerSection);
            if (src_off + kOverflowPerSection <= it->second.size()) {
                std::memcpy(out.data() + sec * kExpandedPerSection + kVanillaPerSection,
                            it->second.data() + src_off,
                            static_cast<std::size_t>(kOverflowPerSection) * sizeof(std::uint32_t));
            }
        }
    }
    return true;
}

int weapon_section_safe(void* weapon) {
    if (!g_vampire || !weapon) return 0;
    typedef int (__fastcall* GetSecFn)(void*, void*);
    __try {
        int sec = reinterpret_cast<GetSecFn>(reinterpret_cast<unsigned char*>(g_vampire) + kRvaGetInvenSection)(weapon, nullptr);
        if (sec < 0) sec = 0;
        if (sec > 6) sec = 6;
        return sec;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool read_weapon_owner_slot(const void* item, std::uint32_t& owner_h, int& wslot) {
    owner_h = 0xFFFFFFFFu;
    wslot = 255;
    __try {
        owner_h = *reinterpret_cast<const std::uint32_t*>(static_cast<const unsigned char*>(item) + kOffWeaponOwner);
        wslot = *reinterpret_cast<const int*>(static_cast<const unsigned char*>(item) + kOffWeaponSlot);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int read_weapon_slot_safe(const void* item) {
    __try {
        return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(item) + kOffWeaponSlot);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

void write_weapon_slot_safe(void* item, int slot) {
    __try {
        *reinterpret_cast<int*>(static_cast<unsigned char*>(item) + kOffWeaponSlot) = slot;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool clear_inline_inventory_safe(void* owner) {
    __try {
        auto* raw = reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(owner) + inventory_offset);
        for (int k = 0; k < inventory_slots; ++k) raw[k] = 0xFFFFFFFFu;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void repack_all_inventories() {
    if (!g_cap_expanded || !g_vampire || !world_level_running()) return;
    // Two-pass migration per character so vanilla saves (where CBasePlayer used 7/7/7/7/24/24/7
    // slots 0..82) and overflow items (>32/section) are cleanly placed into sec * 256 + idx
    // (inline m_hMyWeapons[sec * 32 + idx] for idx < 32) without ever overwriting an unvisited slot.
    std::unordered_map<void*, std::vector<void*>> items_by_owner;
    std::unordered_map<void*, std::unordered_set<void*>> seen_by_owner;
    std::unordered_set<void*> needs_repack;

    for (int i = 1; i < max_entities; ++i) {
        void* e = const_cast<void*>(entity_by_index(i));
        if (!e || !is_character(e)) continue;
        auto& items = items_by_owner[e];
        auto& seen = seen_by_owner[e];
        for (int s = 0; s < kExpandedTotalSlots; ++s) {
            void* w = hook_get_inven_slot(e, nullptr, s);
            if (!w) continue;
            if (!seen.insert(w).second) {
                needs_repack.insert(e);
                continue;
            }
            items.push_back(w);
            const int sec = weapon_section_safe(w);
            const int wslot = read_weapon_slot_safe(w);
            if (s == 255 || (s / kExpandedPerSection) != sec) {
                needs_repack.insert(e);
            } else if (wslot != s) {
                write_weapon_slot_safe(w, s);
            }
        }
    }

    for (int i = 1; i < max_entities; ++i) {
        void* e = const_cast<void*>(entity_by_index(i));
        if (!e || is_character(e)) continue;
        const std::string cls = entity_classname(e);
        if (cls.rfind("item_", 0) != 0 && cls.rfind("weapon_", 0) != 0) continue;
        std::uint32_t owner_h = 0xFFFFFFFFu;
        int wslot = 255;
        if (!read_weapon_owner_slot(e, owner_h, wslot) || owner_h == 0xFFFFFFFFu || wslot == 255) continue;
        void* owner = const_cast<void*>(entity_from_handle(owner_h));
        if (!owner || !is_character(owner)) continue;
        if (seen_by_owner[owner].insert(e).second) {
            items_by_owner[owner].push_back(e);
            needs_repack.insert(owner);
        }
    }

    for (void* owner : needs_repack) {
        const auto it = items_by_owner.find(owner);
        if (it == items_by_owner.end()) continue;
        // Clear all inline + overflow slots for this character first, then re-insert losslessly.
        if (!clear_inline_inventory_safe(owner)) continue;
        g_overflow.erase(owner);

        int next_idx[7] = {0, 0, 0, 0, 0, 0, 0};
        for (void* item : it->second) {
            const std::uint32_t ih = entity_handle(item);
            if (ih == 0xFFFFFFFFu) continue;
            const int sec = weapon_section_safe(item);
            int idx = next_idx[sec];
            int slot = sec * kExpandedPerSection + idx;
            // Skip logical slot 255 (vanilla's removed-weapon sentinel 0xFF in client.dll & vampire.dll).
            if (slot == 255) {
                ++idx;
                slot = sec * kExpandedPerSection + idx;
            }
            if (idx >= kExpandedPerSection) continue;
            next_idx[sec] = idx + 1;
            write_slot_handle_raw(owner, slot, ih);
            write_weapon_slot_safe(item, slot);
        }
    }
}

// Writes code bytes and records them in the patch registry (at most 32 bytes).
bool patch_bytes(unsigned char* dst, const void* src, std::size_t n) {
    unsigned char before[32];
    if (n > sizeof(before)) return false;
    std::memcpy(before, dst, n);
    if (!write_protected(dst, src, n)) return false;
    claim_internal_patch(dst, n, PatchKind::call, "inventory capacity", before);
    return true;
}

bool patch_client_inventory_cap() {
    // The bytes are looked at every time: client.dll may have been loaded again at the same address.
    HMODULE c = GetModuleHandleW(L"client.dll");
    if (!c) return false;
    auto* site = reinterpret_cast<unsigned char*>(c) + kRvaClientGetMaxSlots;
    static const unsigned char exp_client_max[27] = {
        0x8B, 0x44, 0x24, 0x04, 0x83, 0xF8, 0x04, 0x74, 0x0A, 0x83, 0xF8, 0x05,
        0xB8, 0x07, 0x00, 0x00, 0x00, 0x75, 0x05, 0xB8, 0x18, 0x00, 0x00, 0x00,
        0xC2, 0x04, 0x00
    };
    static const unsigned char patched_max[8] = {0xB8, 0x00, 0x01, 0x00, 0x00, 0xC2, 0x04, 0x00}; // mov eax, 256; ret 4
    bool ok = false;
    bool already = false;
    __try {
        if (std::memcmp(site, patched_max, sizeof(patched_max)) == 0) {
            already = true;
            ok = true;
        } else if (std::memcmp(site, exp_client_max, sizeof(exp_client_max)) == 0) {
            ok = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (!ok) {
        log::write("inventory cap: client.dll GetMaxInvenSlotsPerSection byte check failed");
        return false;
    }
    if (!already) {
        if (!patch_bytes(site, patched_max, sizeof(patched_max))) return false;
        log::writef("inventory cap: patched client.dll GetMaxInvenSlotsPerSection (%d slots/section)", kExpandedPerSection);
    }
    return true;
}

void send_inv_cap_to_screen() {
    if (split_role() != split_world || !split_linked() || !g_cap_expanded) return;
    LinkWriter w;
    w.u32(static_cast<std::uint32_t>(kExpandedPerSection));
    split_bridge_send("inv_cap", w);
}

void on_inv_cap_msg(LinkReader& r) {
    const std::uint32_t slots = r.u32();
    if (!r.ok() || !r.at_end()) return;
    if (split_role() == split_screen && slots > static_cast<std::uint32_t>(kVanillaPerSection)) {
        g_client_cap_wanted = true;
        patch_client_inventory_cap();
    }
}

void on_inv_cap_link_up() {
    send_inv_cap_to_screen();
}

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
// ---- saves: the game's own layout while it writes the entities
struct SaveUndo {
    void* character = nullptr;
    std::uint32_t handles[inventory_slots] = {};
    std::vector<std::pair<void*, int>> items; // item, its slot number before
};
std::vector<SaveUndo> g_save_undo;

bool copy_inline_inventory_safe(void* character, std::uint32_t* handles, bool write) {
    __try {
        void* raw = static_cast<unsigned char*>(character) + inventory_offset;
        if (write) std::memcpy(raw, handles, inventory_slots * sizeof(std::uint32_t));
        else std::memcpy(handles, raw, inventory_slots * sizeof(std::uint32_t));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void* const detours[method_count] = {reinterpret_cast<void*>(hook_carry<added>), reinterpret_cast<void*>(hook_carry<removed>),
                                     reinterpret_cast<void*>(hook_equip<equipped>), reinterpret_cast<void*>(hook_equip<unequipped>)};
}

int expanded_wield_slot(int slot) {
    if (slot < kVanillaPerSection || slot >= inventory_slots) return slot; // the same in both, or no slot of the game's own
    return slot / kVanillaPerSection * kExpandedPerSection + slot % kVanillaPerSection;
}

std::vector<int> game_inventory_layout(const std::vector<int>& expanded, bool player) {
    static const int player_sizes[7] = {7, 7, 7, 7, 24, 24, 7};
    std::vector<int> out(expanded.size(), -1);
    bool taken[inventory_slots] = {};
    int used[7] = {};
    for (std::size_t i = 0; i < expanded.size(); ++i) {
        const int slot = expanded[i];
        if (slot < 0 || slot >= kExpandedTotalSlots) continue;
        const int sec = slot / kExpandedPerSection;
        int to = -1;
        if (!player) {
            if (!logical_to_inline(slot, to)) to = -1; // the first 32 of a section are there already
        } else if (used[sec] < player_sizes[sec]) {
            to = used[sec]++; // together and in order: the game moves items up when one leaves
            for (int s = 0; s < sec; ++s) to += player_sizes[s];
        }
        if (to < 0 || taken[to]) continue;
        taken[to] = true;
        out[i] = to;
    }
    // More items than the game's section holds: from the last slot down, away from the sections it
    // uses for the player. The game still finds them by class there; the expansion sorts them in again.
    const int lowest = player ? 83 : 0;
    int free_slot = inventory_slots - 1;
    for (std::size_t i = 0; i < expanded.size(); ++i) {
        if (out[i] >= 0 || expanded[i] < 0 || expanded[i] >= kExpandedTotalSlots) continue;
        while (free_slot >= lowest && taken[free_slot]) --free_slot;
        if (free_slot < lowest) break;
        taken[free_slot] = true;
        out[i] = free_slot;
    }
    return out;
}

void inventory_save_begin() {
    if (!g_cap_expanded || !g_save_undo.empty() || GetCurrentThreadId() != main_thread || !world_level_running()) return;
    int unplaced = 0;
    try {
        const void* player = entity_by_index(1);
        for (int n = 1; n < max_entities; ++n) {
            void* e = const_cast<void*>(entity_by_index(n));
            if (!e || !is_character(e)) continue;
            std::vector<int> slots;
            std::vector<void*> items;
            for (int s = 0; s < kExpandedTotalSlots; ++s) {
                void* item = hook_get_inven_slot(e, nullptr, s);
                if (!item || std::find(items.begin(), items.end(), item) != items.end()) continue;
                slots.push_back(s);
                items.push_back(item);
            }
            if (items.empty()) continue;
            const std::vector<int> layout = game_inventory_layout(slots, e == player);
            // All that can fail for want of memory comes before the first change.
            SaveUndo undo;
            undo.character = e;
            if (!copy_inline_inventory_safe(e, undo.handles, false)) continue;
            std::uint32_t handles[inventory_slots];
            std::memset(handles, 0xFF, sizeof(handles));
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (layout[i] < 0) { ++unplaced; continue; }
                handles[layout[i]] = entity_handle(items[i]);
                undo.items.push_back({items[i], read_weapon_slot_safe(items[i])});
            }
            g_save_undo.push_back(std::move(undo));
            if (!copy_inline_inventory_safe(e, handles, true)) continue;
            for (std::size_t i = 0; i < items.size(); ++i)
                if (layout[i] >= 0) write_weapon_slot_safe(items[i], layout[i]);
        }
    } catch (...) {} // what was changed is put back by inventory_save_end
    if (unplaced && log_fn) {
        // Still the character's (m_hOwner): repack_all_inventories finds them again.
        log::writef("inventory cap: %d item(s) are saved without a slot of the game's own; they need the larger inventory", unplaced);
    }
}

void inventory_save_end() {
    for (SaveUndo& u : g_save_undo) {
        copy_inline_inventory_safe(u.character, u.handles, true);
        for (const auto& item : u.items) write_weapon_slot_safe(item.first, item.second);
    }
    g_save_undo.clear();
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
    g_vampire = vampire;
    available = true;
    // Apply any inventory cap requested during blse_plugin_load() BEFORE the first map spawns
    // so DT_BaseCombatWeapon::m_iInvenPos (12-bit SendProp) is serialized in SV_WriteSendTables.
    if (g_pending_cap > kVanillaPerSection) {
        set_inventory_cap(g_pending_cap);
    }
    return {true, "installed"};
}

int set_inventory_cap(int slots_per_section) {
    if (slots_per_section <= kVanillaPerSection) return g_cap_expanded ? kExpandedTotalSlots : inventory_slots;
    if (!available || !g_vampire) {
        // Plugin loaded before vampire.dll initialized: defer and apply inside install_inventory()
        // right before SV_WriteSendTables runs on the first level load.
        if (slots_per_section > g_pending_cap) g_pending_cap = slots_per_section;
        return 0;
    }
    if (GetCurrentThreadId() != main_thread) return 0;
    if (g_cap_expanded) return kExpandedTotalSlots;

    auto* base = reinterpret_cast<unsigned char*>(g_vampire);
    // Byte-verify every patch & hook site before modifying anything.
    const unsigned char exp_max_mov[8] = {0xB8, 0x20, 0x00, 0x00, 0x00, 0xC2, 0x04, 0x00};
    const unsigned char exp_player_max[27] = {
        0x8B, 0x44, 0x24, 0x04, 0x83, 0xF8, 0x04, 0x74, 0x0A, 0x83, 0xF8, 0x05,
        0xB8, 0x07, 0x00, 0x00, 0x00, 0x75, 0x05, 0xB8, 0x18, 0x00, 0x00, 0x00,
        0xC2, 0x04, 0x00
    };
    const unsigned char exp_shl[5]     = {0xC1, 0xE0, 0x05, 0x89, 0x83};
    const unsigned char exp_get[10]    = {0x85, 0xC9, 0x74, 0x11, 0x8B, 0x91, 0x6C, 0x02, 0x00, 0x00};
    const unsigned char exp_set[6]     = {0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x57};
    const unsigned char exp_send_init[15] = {
        0x6A, 0x00, 0x6A, 0x00, 0x6A, 0x01, 0x6A, 0x08, 0x6A, 0x04, 0x68, 0x3C, 0x07, 0x00, 0x00
    };
    bool send_prop_ok = false;
    bool send_prop_live = false;
    __try {
        if (std::memcmp(base + kRvaGetMaxSlotsMov, exp_max_mov, sizeof(exp_max_mov)) != 0 ||
            std::memcmp(base + kRvaPlayerGetMaxSlots, exp_player_max, sizeof(exp_player_max)) != 0 ||
            std::memcmp(base + kRvaCacheShl, exp_shl, sizeof(exp_shl)) != 0 ||
            std::memcmp(base + kRvaGetInvenSlot, exp_get, sizeof(exp_get)) != 0 ||
            std::memcmp(base + kRvaSetInvenSlot, exp_set, sizeof(exp_set)) != 0 ||
            std::memcmp(base + kRvaInvenPosSendInit, exp_send_init, sizeof(exp_send_init)) != 0) {
            if (log_fn) log_fn("inventory cap: byte check failed on core functions; keeping vanilla 224 slots");
            return inventory_slots;
        }
        for (const auto& site : kCmpSites) {
            const unsigned char* p = base + site.rva;
            if (p[0] != 0x81 || p[1] != site.modrm || p[2] != 0xE0 || p[3] != 0x00 || p[4] != 0x00 || p[5] != 0x00) {
                if (log_fn) log_fn("inventory cap: byte check failed on loop compare; keeping vanilla 224 slots");
                return inventory_slots;
            }
        }
        // Verify live SendProp("m_iInvenPos") if DT_BaseCombatWeapon has already initialized.
        unsigned char* prop = base + kRvaInvenPosSendProp;
        const char* var_name = *reinterpret_cast<const char* const*>(prop + 48);
        const int nbits      = *reinterpret_cast<const int*>(prop + 12);
        const int flags      = *reinterpret_cast<const int*>(prop + 60);
        const int offset     = *reinterpret_cast<const int*>(prop + 76);
        if (var_name && std::strcmp(var_name, "m_iInvenPos") == 0 &&
            offset == static_cast<int>(kOffWeaponSlot) && flags == 1 &&
            (nbits == 8 || nbits == kExpandedInvenPosBits)) {
            send_prop_live = true;
            send_prop_ok = true;
        } else if (!var_name && nbits == 0) {
            // DT_BaseCombatWeapon hasn't initialized yet: patching push 8 -> push 12 covers it.
            send_prop_ok = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return inventory_slots;
    }
    if (!send_prop_ok) {
        if (log_fn) log_fn("inventory cap: SendProp m_iInvenPos verification failed; keeping vanilla 224 slots");
        return inventory_slots;
    }
    // Never widen a networked SendProp mid-map after SV_WriteSendTables already sent 8 bits to the client.
    if (world_level_running()) {
        if (log_fn) log_fn("inventory cap: requested while level is already running (too late to widen m_iInvenPos SendProp); keeping vanilla 224 slots");
        return inventory_slots;
    }

    // Install GetInvenSlot and SetInvenSlot detours first so overflow slots work immediately.
    unsigned char exp_body[5] = {0xA1};
    const std::uint32_t scope_depth = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(base)) + kRvaScopeDepth;
    std::memcpy(exp_body + 1, &scope_depth, sizeof(scope_depth));
    HookResult rg = g_hook_get_slot.install(base + kRvaGetInvenSlotBody, exp_body, sizeof(exp_body),
                                            reinterpret_cast<void*>(&hook_get_inven_slot));
    if (rg != HookResult::installed && rg != HookResult::already_installed) {
        log::writef("inventory cap: hooked at the function's entry (%s)", describe(rg));
        rg = g_hook_get_slot.install(base + kRvaGetInvenSlot, exp_get, sizeof(exp_get), reinterpret_cast<void*>(&hook_get_inven_slot));
    }
    if (rg != HookResult::installed && rg != HookResult::already_installed) return inventory_slots;
    const HookResult rs = g_hook_set_slot.install(base + kRvaSetInvenSlot, exp_set, sizeof(exp_set),
                                                  reinterpret_cast<void*>(&hook_set_inven_slot));
    if (rs != HookResult::installed && rs != HookResult::already_installed) {
        g_hook_get_slot.uninstall();
        return inventory_slots;
    }

    // Widen DT_BaseCombatWeapon::m_iInvenPos SendProp from 8 bits (0..255) to 12 bits (0..4095)
    // so container & player inventory slots >= 256 replicate intact to client.dll instead of wrapping mod 256.
    const unsigned char new_bits_byte = static_cast<unsigned char>(kExpandedInvenPosBits);
    patch_bytes(base + kRvaInvenPosSendInit + 7, &new_bits_byte, 1);
    if (send_prop_live) {
        __try {
            *reinterpret_cast<int*>(base + kRvaInvenPosSendProp + 12) = kExpandedInvenPosBits;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    // Patch CBaseCombatCharacter::GetMaxInvenSlotsPerSection (32 -> 256),
    // CBasePlayer::GetMaxInvenSlotsPerSection (7/24 -> 256),
    // CacheInventorySections (shl 5 -> shl 8), and the 22 safe slot-loop upper bounds (0xE0 -> 0x700 = 1792).
    const std::uint32_t new_per_sec = static_cast<std::uint32_t>(kExpandedPerSection);
    const unsigned char player_patch[8] = {0xB8, 0x00, 0x01, 0x00, 0x00, 0xC2, 0x04, 0x00}; // mov eax, 256; ret 4
    const unsigned char new_shift = 8u;
    const std::uint32_t new_total = static_cast<std::uint32_t>(kExpandedTotalSlots);
    patch_bytes(base + kRvaGetMaxSlotsMov + 1, &new_per_sec, 4);
    patch_bytes(base + kRvaPlayerGetMaxSlots, player_patch, sizeof(player_patch));
    patch_bytes(base + kRvaCacheShl + 2, &new_shift, 1);
    for (const auto& site : kCmpSites) {
        patch_bytes(base + site.rva + 2, &new_total, 4);
    }

    // `inven_wield` with one of the game's own slot numbers (other mods send those).
    const unsigned char exp_calls[2][5] = {{0xE8, 0x89, 0xA4, 0xF3, 0xFF}, {0xE8, 0x7D, 0xA4, 0xF3, 0xFF}};
    if (std::memcmp(base + kRvaWieldCalls[0], exp_calls[0], 5) == 0 && std::memcmp(base + kRvaWieldCalls[1], exp_calls[1], 5) == 0) {
        for (const std::uint32_t rva : kRvaWieldCalls) {
            unsigned char call[5] = {0xE8};
            const std::int32_t rel = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(&wield_inven_slot) -
                                                               reinterpret_cast<std::intptr_t>(base + rva + 5));
            std::memcpy(call + 1, &rel, sizeof(rel));
            patch_bytes(base + rva, call, sizeof(call));
        }
    } else {
        log::write("inventory cap: inven_wield is changed by another mod; it only knows the larger inventory's slot numbers");
    }

    // If CacheInventorySections already ran, refresh its cached section base offsets in place.
    __try {
        if (*(base + kRvaSectionsCached) != 0) {
            const auto* sec_idx = reinterpret_cast<const int*>(base + kRvaSectionIndices);
            auto* sec_base = reinterpret_cast<int*>(base + kRvaSectionBases);
            for (int i = 0; i < 8; ++i) {
                sec_base[i] = (sec_idx[i] > 0) ? (sec_idx[i] * kExpandedPerSection) : 0;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}

    g_cap_expanded = true;
    g_pending_cap = 0;
    set_inventory_overflow_reader(&read_expanded_handles, kExpandedTotalSlots);
    if (split_role() == split_world) {
        send_inv_cap_to_screen();
    } else {
        g_client_cap_wanted = true;
        patch_client_inventory_cap();
    }
    log::writef("inventory cap: expanded to %d slots/section (%d total across 7 sections, m_iInvenPos=%d-bit)",
                kExpandedPerSection, kExpandedTotalSlots, kExpandedInvenPosBits);
    return kExpandedTotalSlots;
}

void init_inventory_split() {
    if (g_inv_split_wired) return;
    g_inv_split_wired = true;
    split_bridge_on("inv_cap", on_inv_cap_msg);
    split_bridge_on_link(on_inv_cap_link_up, nullptr);
}

void inventory_level_init() {
    if (g_client_cap_wanted) patch_client_inventory_cap();
    if (!g_cap_expanded) return;
    send_inv_cap_to_screen();
    // Do NOT clear g_overflow here: LevelShutdown already cleared the previous map's pointers,
    // and entities spawned during LevelInit may have already populated overflow slots before this event.
    repack_all_inventories();
}

void inventory_level_shutdown() {
    g_overflow.clear();
}

void inventory_engine_restart() {
    // vampire.dll is loaded again (often at the same address) without the patches: the slot numbers are
    // the game's own again until install_inventory expands the new copy, before its first level.
    available = false;
    g_vampire = nullptr;
    g_overflow.clear();
    g_client_cap_wanted = false;
    if (!g_cap_expanded) return;
    g_cap_expanded = false;
    g_pending_cap = kExpandedPerSection;
    set_inventory_overflow_reader(nullptr, inventory_slots);
}

void inventory_entity_removed(std::uint32_t handle) {
    if (!g_cap_expanded || g_overflow.empty()) return;
    const void* e = entity_from_handle(handle);
    if (e) g_overflow.erase(e);
}
}
