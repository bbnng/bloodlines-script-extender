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
}
#endif
