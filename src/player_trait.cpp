// The player's traits: value, limits, experience cost. See player_trait.h.
#include "player_trait.h"
#include "game_entities.h"
#include "split_link.h"
#include "stats.h"
#include <windows.h>
#include <cstdio>
#include <cstring>
namespace blse {
namespace {
// Both DLLs have the same stat code. The character sheet is client.dll's; what is really paid and how much a
// trait can hold is vampire.dll's. The client's copy of the player gets each trait as a 4-bit number (a blood pool
// of 50 arrives as 2, a missing Discipline as 15), so values and maximums come from the server where it runs.
struct Fragment { std::uint32_t rva; const char* bytes; };
struct Side {
    const wchar_t* dll;
    std::size_t effects, lists_count, lists; // in the player
    // Functions, or call instructions: then what that instruction calls now.
    std::uint32_t max;       // CVStatInfo_t::Max(player)               ecx = the definition
    std::uint32_t buy_max;   // CVStatInfo_t::MaxBuy(player)            ecx = the definition
    std::uint32_t value;     // CVStatList_t: the value with effects (index)
    std::uint32_t cost;      // CVStatRef::CostToRaise(player)          ecx = {kind, index, -, 1}; for the rank the player has
    std::uint32_t ref_max;   // CVStatRef::Max(player)                  (these three: the calls inside CostToRaise)
    std::uint32_t ref_cost;  // CVTraitEffectList::Cost(kind, index)    ecx = player + effects
    std::uint32_t rank_cost; // CVStatRef::Cost(cost, max, rank)
    Fragment known[6];
};
const Side sheet_side = {
    L"client.dll", 0x10E0, 0x1178, 0x117C,
    0x15C0E0, 0x181FF1, 0x15DBD0, 0x182020, 0x1611F1, 0x161229, 0x161233, // 0x181FF1, 0x182020: CharEditStatsPanel's cost line
    {{0x181FE5, "57 51 8B 48 08 E8 ?? ?? ?? ?? 8B C8 E8 ?? ?? ?? ?? 3B D8 0F 8D"},
     {0x18201B, "57 8D 4C 24 14 E8 ?? ?? ?? ?? 8B E8"},
     {0x1611EC, "55 8B CE 8B F8 E8 ?? ?? ?? ?? 8B D8"},
     {0x161221, "50 51 8D 8D E0 10 00 00 E8 ?? ?? ?? ?? 57 53 50 8B CE E8 ?? ?? ?? ?? 5F 5E 5D 5B 59 C2 04 00"},
     {0x15C0E0, "56 57 8B 7C 24 0C 8B F1 85 FF 8D 4E 60 74 1F 57 E8"},
     {0x15DBD0, "53 8B 5C 24 08 56 53 8B F1 E8"}}};
const Side world_side = {
    L"vampire.dll", 0x13DC, 0x13BC, 0x13C0,
    0x1FF060, 0x1FF190, 0x2012D0, 0x33821C, 0x205181, 0x2051B9, 0x2051C3, // 0x33821C: CBaseCombatCharacter::VStatBuy
    {{0x20517C, "55 8B CE 8B F8 E8 ?? ?? ?? ?? 8B D8"},
     {0x2051B1, "50 51 8D 8D DC 13 00 00 E8 ?? ?? ?? ?? 57 53 50 8B CE E8 ?? ?? ?? ?? 5F 5E 5D 5B 59 C2 04 00"},
     {0x33821C, "E8"},
     {0x1FF060, "56 57 8B 7C 24 0C 8B F1 85 FF 8D 4E 60 74 1F 57 E8"},
     {0x1FF190, "A1 ?? ?? ?? ?? 8B 15 ?? ?? ?? ?? 53 55 8B 00 56 8B F1 57"},
     {0x2012D0, "56 57 8B 7C 24 0C 8B F1 57 E8"}}};
constexpr std::uint32_t rva_local_player = 0x4A0D50; // client.dll
constexpr std::size_t list_count = 4, list_definitions = 0xC, list_kind = 0x10;
constexpr std::size_t definition_size = 0x13C, definition_name = 0x14;
constexpr int not_for_sale = 10000; // "Raise" "10000" in stats.txt; the game answers 30000 at the limit

void (*log_fn)(const char*) = nullptr;
struct Checked { HMODULE dll = nullptr; bool ok = false; } checked_sheet, checked_world;

int nibble(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
bool matches(const unsigned char* at, const char* pattern) {
    __try {
        for (const char* p = pattern; *p; ++at) {
            if (*p == ' ') ++p;
            if (*p == '?') { p += 2; continue; }
            if (*at != nibble(p[0]) * 16 + nibble(p[1])) return false;
            p += 2;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The DLL's base if its code is the one these addresses are for. A function that starts with a jump (another
// mod's hook) is taken as it is: that jump is what we want to go through.
const unsigned char* base_of(const Side& side, Checked& c) {
    HMODULE m = GetModuleHandleW(side.dll);
    if (!m) return nullptr;
    if (m != c.dll) {
        const auto* base = reinterpret_cast<const unsigned char*>(m);
        c.ok = true;
        for (const Fragment& f : side.known) {
            const bool hooked = (f.rva == side.max || f.rva == side.value || f.rva == side.buy_max) && matches(base + f.rva, "E9");
            c.ok = c.ok && (hooked || matches(base + f.rva, f.bytes));
        }
        c.dll = m;
        if (!c.ok && log_fn) {
            char line[128];
            sprintf_s(line, "player_trait: this %ls is not known, its traits' limits and costs are unavailable", side.dll);
            log_fn(line);
        }
    }
    return c.ok ? reinterpret_cast<const unsigned char*>(c.dll) : nullptr;
}

struct StatRef { int kind, index, unused, one; };
typedef int(__fastcall* InfoLimitFn)(const void* info, void*, void* player);
typedef int(__fastcall* RefFn)(StatRef*, void*, void* player);
typedef void*(__fastcall* EffectCostFn)(void* effects, void*, int kind, int index);
typedef int(__fastcall* RankCostFn)(StatRef*, void*, void* cost, int max, int rank);
typedef int(__fastcall* ValueFn)(void* list, void*, int index);
template <class Fn> Fn code(const unsigned char* base, std::uint32_t rva) {
    const unsigned char* target = call_target(base + rva);
    return reinterpret_cast<Fn>(const_cast<unsigned char*>(target ? target : base + rva));
}

bool find_trait(const Side& side, unsigned char* player, const char* trait, unsigned char*& list, int& index) {
    const int lists = *reinterpret_cast<int*>(player + side.lists_count);
    auto** all = *reinterpret_cast<unsigned char***>(player + side.lists);
    if (!all || lists <= 0 || lists > 64) return false;
    for (int l = 0; l < lists; ++l) {
        list = all[l];
        const int kind = list ? *reinterpret_cast<int*>(list + list_kind) : -1;
        if (kind < 0 || kind > 2) continue; // Attributes, Abilities, Disciplines: what the sheet shows and sells
        const int count = *reinterpret_cast<int*>(list + list_count);
        for (index = 0; index < count && index < 256; ++index) {
            char name[64];
            if (read_stat_name(list, index, name) && _stricmp(name, trait) == 0) return true;
        }
    }
    return false;
}

// values: base, value and max; prices: buy_max and cost (for the step from `rank`, or from out.base).
bool read_side(const Side& side, const unsigned char* base, void* player_object, const char* trait, int rank, bool values, bool prices,
               BLSE_PlayerTrait& out) {
    __try {
        auto* player = static_cast<unsigned char*>(player_object);
        unsigned char* list = nullptr;
        int index = 0, held = 0;
        if (!player || !find_trait(side, player, trait, list, index) || !read_stat(list, index, held)) return false;
        const auto* definitions = *reinterpret_cast<unsigned char* const*>(list + list_definitions);
        const auto* info = *reinterpret_cast<unsigned char* const*>(definitions + 8) + definition_size * static_cast<std::size_t>(index);
        StatRef ref{*reinterpret_cast<int*>(list + list_kind), index, 0, 1};
        const int most = code<InfoLimitFn>(base, side.max)(info, nullptr, player);
        if (values) {
            out.kind = ref.kind;
            // A Discipline the player lacks is -1, which arrives at the client as 15.
            out.base = &side == &sheet_side && ref.kind == 2 && held == 15 && most < 15 ? -1 : held;
            out.value = code<ValueFn>(base, side.value)(list, nullptr, index);
            out.max = most;
            const char* shown = *reinterpret_cast<const char* const*>(info + definition_name);
            for (std::size_t i = 0; shown && shown[i] && i + 1 < sizeof(out.name); ++i) out.name[i] = shown[i];
        }
        if (!prices) return true;
        out.buy_max = code<InfoLimitFn>(base, side.buy_max)(info, nullptr, player);
        out.cost = -1;
        const int from = rank < 0 ? out.base : rank;
        if (from < 0 || from >= out.buy_max) return true; // the game's price tables have no place for -1
        const bool lacks = out.base < 0; // then the game must not be asked for the next step: there is none
        const int now = lacks ? 0 : code<RefFn>(base, side.cost)(&ref, nullptr, player);
        if (from == held) { out.cost = step_cost(now, now, now); return true; }
        void* price = code<EffectCostFn>(base, side.ref_cost)(player + side.effects, nullptr, ref.kind, index);
        if (!price) return true;
        const int max = code<RefFn>(base, side.ref_max)(&ref, nullptr, player);
        const auto ranked = code<RankCostFn>(base, side.rank_cost);
        out.cost = step_cost(ranked(&ref, nullptr, price, max, from), now, lacks ? 0 : ranked(&ref, nullptr, price, max, held));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* local_player(const unsigned char* client) {
    __try { return *reinterpret_cast<void* const*>(client + rva_local_player); } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
} // namespace

const unsigned char* call_target(const unsigned char* site) {
    if (!site || *site != 0xE8) return nullptr;
    std::int32_t distance = 0;
    std::memcpy(&distance, site + 1, sizeof(distance));
    return site + 5 + distance;
}

int step_cost(int ranked, int now, int now_ranked) {
    if (ranked < 0 || ranked >= not_for_sale) return -1;
    if (now > 0 && now < not_for_sale && now_ranked > 0 && now_ranked < not_for_sale && now != now_ranked)
        return static_cast<int>((static_cast<long long>(ranked) * now + now_ranked / 2) / now_ranked);
    return ranked;
}

void init_player_trait(void (*log)(const char*)) { log_fn = log; }
void player_trait_engine_restart() { checked_sheet = {}; checked_world = {}; }

bool read_player_trait(const char* trait, int rank, BLSE_PlayerTrait& out) {
    const std::uint32_t size = out.struct_size;
    if (!trait || !*trait || size < sizeof(BLSE_PlayerTrait)) return false;
    std::memset(&out, 0, sizeof(out));
    out.struct_size = size;
    const int role = split_role();
    // The world's side of it: not in the split's window process, which has no world.
    bool have = false;
    void* world_player = role == BLSE_SPLIT_SCREEN ? nullptr : const_cast<void*>(entity_by_index(1));
    if (world_player && is_character(world_player)) {
        const unsigned char* base = base_of(world_side, checked_world);
        have = base && read_side(world_side, base, world_player, trait, rank, true, role == BLSE_SPLIT_WORLD, out);
    }
    if (role == BLSE_SPLIT_WORLD) return have;
    // The sheet's: its limits and prices are what the player is offered.
    const unsigned char* base = base_of(sheet_side, checked_sheet);
    return base && read_side(sheet_side, base, local_player(base), trait, rank, !have, true, out);
}
} // namespace blse
