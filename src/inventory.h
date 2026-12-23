#ifndef BLSE_INVENTORY_H
#define BLSE_INVENTORY_H
// Inventory events. Every character's inventory changes go through four CBaseCombatCharacter
// methods (vampire.dll, build-specific, entry bytes checked), each taking the item entity:
//   Inventory_Insert  -> blse.item_added       Inventory_Remove  -> blse.item_removed
//   Inventory_Wield   -> blse.item_equipped    Inventory_Unwield -> blse.item_unequipped
// Published after the game's call: item_added / item_removed only if the item is now in / no longer
// in the owner's inventory; item_equipped / item_unequipped for each Wield / Unwield call, except an
// exact repeat of the character's previous equip event (switching weapons repeats Unwield).
// Nothing is published while a level loads or shuts down (items restored or handed out then).
#include "message_bus.h"
#include <windows.h>
#include <string>
#include <vector>
namespace blse {
struct InventoryResult { bool installed; const char* reason; };
InventoryResult install_inventory(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DWORD main_thread,
                                  void (*log)(const char*));
// Where Python and plugins get inventories from (inventory_of in the game; tests use fakes).
using InventorySource = bool (*)(const char* name, std::vector<std::string>& classnames);
// The item classnames carried by the character named `name` (or the player when null/empty), in
// slot order. False if inventories are unavailable or there is no such entity.
bool inventory_of(const char* name, std::vector<std::string>& classnames);
// 0.8: Expand CBaseCombatCharacter inventory capacity from 32/section (224 total) to 256/section
// (1,792 total across 7 sections) with seamless vanilla-save migration and save/load recovery.
// Returns active total slot count (1792 when expanded, 224 otherwise), or 0 if unavailable.
int set_inventory_cap(int slots_per_section);
void init_inventory_split();
void inventory_level_init();
void inventory_level_shutdown();
// vampire.dll was loaded again: the expansion is forgotten and applied again by install_inventory.
void inventory_engine_restart();
void inventory_entity_removed(std::uint32_t handle);
// Around the game writing its entities to a save (no subscriber runs in between): with the larger
// capacity the items take the slots the game itself uses, so the save also loads without it.
void inventory_save_begin();
void inventory_save_end();
// The game's own slots (0..223, -1 none left) for items in the slots of the larger inventory, given
// in ascending order. Exposed for the tests.
std::vector<int> game_inventory_layout(const std::vector<int>& expanded, bool player);
// With the larger inventory: where the item is that other mods find at place `slot` of the character's own
// array of 224 (sections of 32), which is the number they give `inven_wield`. Exposed for the tests.
int expanded_wield_slot(int slot);
}
#endif
