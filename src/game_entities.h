#ifndef BLSE_GAME_ENTITIES_H
#define BLSE_GAME_ENTITIES_H
// Access to the game's server entities (vampire.dll, recognized builds only). The engine keeps
// every entity in a list of 8192 entries of 12 bytes {CBaseEntity*, serial, ?} that starts 4 bytes
// into the structure a vampire.dll global points to. An EHANDLE is (serial << 13) | index; it is
// valid only while the entry's serial matches. All reads contain faults.
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
constexpr int max_entities = 8192;
// `global` is the relocated address of the pointer to the entity list (null disables lookups).
void set_entity_list(const std::uintptr_t* global);
// Sets the list from vampire.dll on the analyzed build; false (lookups disabled) otherwise.
bool init_game_entities(void* vampire_dll, const char* build_profile);
const void* entity_from_handle(std::uint32_t handle);
const void* entity_by_index(int index); // 1 = the player
// Copies non-null entity pointers for indices [start, end) in a single guarded scan. Returns the count written.
int list_non_null_entities(int start, int end, const void** out, int capacity);
// The first entity whose targetname (+0x26c) is `name` (case-insensitive), or null. With
// `characters_only`, entities that are not characters are skipped (names are not unique: a cop
// and his car can share one).
const void* find_entity_by_name(const char* name, bool characters_only = false);
std::string entity_classname(const void* entity); // +0x11c
std::string entity_name(const void* entity);      // +0x26c
// 0.8: the player's chosen character name (CPlayerState::netname at +0x2078), or "".
std::string player_character_name(); // in the game's code page (the system's), not UTF-8

// An entity's own handle (IHandleEntity::GetRefEHandle, vtable slot 1), or -1.
std::uint32_t entity_handle(const void* entity);
// CBaseCombatCharacter embeds a CVStatListManager_t at +0x13a8: +0x14 number of
// stat lists (4: Attributes, Abilities, Disciplines, ActiveDisciplines), +0x18 the array of
// list pointers, +0x1c the owner's entity index. Every list's first field points back to it.
// True if `entity` has such a manager naming its own index: a character (the player or an NPC).
constexpr std::size_t stat_manager_offset = 0x13a8;
bool is_character(const void* entity);// The character that owns stat list `list` (whose owner index is `index`), or null.
const void* stat_list_owner(const void* list, int index);

// A character's inventory: 224 inline EHANDLEs at +0x1624 (CBaseCombatCharacter, analyzed build),
// optionally expanded up to 1,792 slots (256/section * 7) via BLSE's inventory uncap.
constexpr int inventory_slots = 224;
constexpr std::size_t inventory_offset = 0x1624;
using InventoryOverflowReader = bool (*)(const void* character, std::vector<std::uint32_t>& out);
void set_inventory_overflow_reader(InventoryOverflowReader reader, int total_slots);
int active_inventory_slots();
bool read_inventory_handles(const void* character, std::vector<std::uint32_t>& out);
struct InventoryItem { int slot; std::string classname, name; };
bool read_inventory(const void* character, std::vector<InventoryItem>& out);
// The slot holding `item` in `character`'s inventory, or -1.
int inventory_slot(const void* character, const void* item);
}
#endif
