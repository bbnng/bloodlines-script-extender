#ifndef BLSE_WORLD_H
#define BLSE_WORLD_H
// Spawning and teleporting entities, and inventory actions (b0.5.46). The game's own code
// (vampire.dll, analyzed build; each function checked by its first bytes):
//   0x100a9ab0 CBaseEntity::CreateNoSpawn(classname, origin, angles, owner) (cdecl), then the
//              entity's KeyValue(key, value) (vtable slot 110, the map's keyvalues: "model",
//              "targetname", ...) and DispatchSpawn (0x101d1280, cdecl): what the game's Python
//              CreateEntityNoSpawn / CallEntitySpawn do, and maps for their entities.
//   CBaseEntity vtable slot 181 Teleport(origin, angles, velocity) (null keeps each).
//   Inventories (characters and containers: CItemContainer is a CBaseCombatCharacter):
//   the player's GiveNamedItem (vtable slot 459, what pc.GiveItem uses); for NPCs and containers
//   0x1021fe50 (owner, classname, 1) (cdecl), how maps put items into containers
//   (SpawnItemInContainer); Inventory_Find 0x10335950 (classname); Inventory_Remove 0x10335470 and
//   the item's removal 0x1024f7b0 (what pc.RemoveItem does; a stack, item vtable slot 371 and its
//   count at +0x8d0, loses one); slot 388 switches to an item (Weapon_Switch: equips it); 0x1032d0c0
//   drops one (the inventory screen's drop, refused for items that may not be dropped); slot 383
//   takes an item into an inventory (Weapon_Equip, what AddEntityToContainer uses).
// Main thread, while a level runs.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
namespace blse {
// Null if available, else why not.
const char* init_world(void* vampire_dll, const char* build_profile, unsigned long main_thread);
// Models, sounds and particles a mod loads during play reach the game's drawing side. nullptr, or why not.
const char* install_late_names(void* engine_dll);
bool world_available();
using KeyValuePairs = std::vector<std::pair<std::string, std::string>>;
// classname: 1-63 of [A-Za-z0-9_]; keys likewise; values up to 255 characters. Not "player" or
// "worldspawn". Returns the new entity's handle, or 0xFFFFFFFF (`error` says why).
std::uint32_t spawn_entity(const char* classname, const float (&origin)[3], float yaw, const KeyValuePairs& keyvalues, std::string& error);
// origin, angles (pitch, yaw, roll): null keeps it.
bool teleport_entity(std::uint32_t entity, const float* origin, const float* angles);
// One keyvalue, as the map sets it (KeyValue, vtable slot 110): "targetname" renames the entity,
// "dialogname" gives an NPC another conversation. key as a classname, value up to 255 characters.
// Keys the entity reads only when it spawns change nothing afterwards (b0.5.48).
bool set_keyvalue(std::uint32_t entity, const char* key, const char* value);
bool valid_entity_class(const char* name); // exposed for tests
// Inventories: the player, NPCs and containers.
bool give_item(std::uint32_t owner, const char* classname); // one more of a stack it has; false for a second unstackable one
int remove_item(std::uint32_t owner, const char* classname, int count); // how many were removed
int item_count(std::uint32_t owner, const char* classname);           // stacks count their items; -1 not an inventory
bool equip_item(std::uint32_t owner, const char* classname);
bool drop_item(std::uint32_t owner, const char* classname);           // one item (one of a stack)
bool move_item(std::uint32_t from, std::uint32_t to, const char* classname); // the item (a whole stack); not the one in its hands
}
#endif
