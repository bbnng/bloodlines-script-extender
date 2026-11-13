#ifndef BLSE_COMPANIONS_H
#define BLSE_COMPANIONS_H
// Companions (b0.5.48): NPCs that go with the player through level changes, with their
// whole saved state, the way the game carries the player's own items.
//
// The game decides which entities cross a level change in BuildChangeList (vampire.dll 0x101c7ff0):
// only the player, its items and its Discipline effects are marked "moveable" (FENTTABLE_MOVEABLE,
// 0x20000000). On the new level, CreateEntitiesInTransitionList (0x101a3c40) restores them with the
// landmark offset and keeps only those the player owns; any other is removed ("Suppressing %s").
// BLSE adds two small mid-function hooks, installed when the first companion is set:
//   A 0x101c83fb (mov eax,[edi+120h]): edi = the entity, [esp+18h] = the transition's level-list
//     entry (map name at +0, landmark at +32), [esp+24h] = the high word of its flags. A companion
//     (and every item in its inventory) gets 0x20000000, unless the destination is blocked, the
//     companion has 'stay', is dead, or is further from the player than its 'range'.
//   B 0x101a4386 (mov al,[esp+13h]; test al,al): [esp+28h] = the restored entity, byte [esp+13h] =
//     "the player owns it". An entity BLSE marked (same class and name, counted) gets 1: it stays.
// Everything else is the engine's own: the old level's copy is removed when that level is entered
// again (FENTTABLE_REMOVED), the NPC's fields (model, keyvalues, health, stats, inventory,
// relationships it saved, dialogue) come back as for a save game.
//
// BLSE's own data follows the companion: its entry (kept in the save, "blse.companions"), its
// entity values (entity_set), and its kept appearance and scale entries are moved to the new map
// and index at the first frame of the new level. Main thread, while a level runs.
#include "message_bus.h"
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
class SaveStore;
struct CompanionsResult { bool installed; const char* reason; };
// Checks the game's code at both hook points (bytes before, at and after them); the hooks themselves
// are installed when the first companion is set (or found again after a load).
CompanionsResult init_companions(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DWORD main_thread, void (*log)(const char*));
bool companions_available();
void set_companions_store(SaveStore* store); // null: companions are unavailable (no Python)
// Each safe point: arrivals, finding companions again after a load, dead or removed companions.
// Returns at once while no companion exists.
// Binding works on the initial registrations: calm arrivals, restore follow, then notify in
// registry order, at most once each. Callback removal/replacement cancels remaining work for
// that registration; additions get no old arrival notification. Level/store changes cancel
// the old batch, and nested ticks defer binding until the outer batch returns.
void companions_tick();

// Options: words in one string. "follow": BLSE's follow_npc(npc, player) again on every level and
// after loads. "stay": registered but does not go along. "range=<units>": goes along only when
// within that distance of the player at the level change (0 or left out: anywhere on the map).
bool set_companion(std::uint32_t npc, bool on, const char* options);
bool companion_options(std::uint32_t npc, std::string& options); // false: not a companion
struct CompanionInfo { std::uint32_t handle; std::string map, classname, name, options; };
// This level's companions (handle set), or with `all_maps` also those left on other maps (handle
// 0xFFFFFFFF).
bool list_companions(bool all_maps, std::vector<CompanionInfo>& out);
// No companion goes to `map` (cutscene maps, scripted sequences); not saved (set it when the script
// runs). Map names without ".bsp", compared without case.
bool block_companion_map(const char* map, bool block);
bool companion_map_blocked(const char* map);

// Exposed for tests. One entry per line: "map\tindex\tclass\tname\tx y z\toptions".
struct CompanionEntry {
    std::string map; int index = 0; std::string classname, name; float position[3] = {0, 0, 0}; std::string options;
};
std::string format_companions(const std::vector<CompanionEntry>& entries);
std::vector<CompanionEntry> parse_companions(const std::string& text);
// Checks and normalizes option words ("follow", "stay", "range=N"); false for an unknown word.
bool parse_companion_options(const char* text, std::string& normalized, bool& follow, bool& stay, float& range);
// Re-keys stored lines of the form "map\tindex\tclass\tname\tx y z\t..." (kept appearance and
// scale entries) from (old_map, old_index, class, name) to (new_map, new_index, position). Returns
// the text and how many lines changed.
std::string rekey_entity_lines(const std::string& text, const std::string& old_map, int old_index, const std::string& classname,
                               const std::string& name, const std::string& new_map, int new_index, const float (&position)[3], int& changed);
}
#endif
