#ifndef BLSE_WEAPON_SELECT_H
#define BLSE_WEAPON_SELECT_H
// The game's weapon selection list and the selected Discipline, for HUD replacements (0.8;
// docs/plugins/interface.md "Weapon selection and the selected Discipline").
//
// client.dll (Unofficial Patch, e88beae0...): CHudWeaponSelection draws the list that F1 (slot2, melee),
// F2 (slot3, ranged), slot4 (thrown), slot5 (armor), slot1 (Disciplines) and the mouse wheel open. Its
// paint (0x101A7BC0, thiscall, 1 argument) starts `push esi; mov esi,[local player]`; byte +0x1C is set
// while the list is up (0x101A79F0 opens, 0x101A7A00 closes). The local player (C_BaseHLPlayer) holds:
//   +0x1614 the list's category (0 Disciplines, 1 melee, 2 ranged, 3 thrown, 4 armor, 7 maintenance),
//   +0x1618 the highlighted Discipline row; vtable slot 166 GetWeapon(bucket, position, 1) gives the weapon
//   at each place of a bucket (bucket = category - 1, positions 0..6), slot 167 the weapon the list has
//   highlighted; a weapon is listed if its slot 177 says so; 0x1007B160 gives its item data (classname at +8);
//   +0x14D8 the selected Discipline (an index of the player's "Disciplines" stat list; 31 or < 0 none),
//   +0x14E0 the level chosen for it; vtable slot 148 the weapon in hand, whose ammunition type is at +0x7A4
//   (> 0 and its item data's +9288 set: it uses ammunition), its clip at +0x7AC, its slot 148(0) the clip
//   size, and the rounds carried at player +0xFDC + 4 * type (as CTargeted's "5/6" at 0x100641C8 reads
//   them); the stat lists are at +0x117C (count +0x1178), each list's kind at +0x10 (2 = Disciplines),
//   names as stats.cpp's read_stat_name reads them.
// Hiding (BLSE_HUD_PART_WEAPON_LIST, a part of hide_game_hud_parts that is not a CHudManager part): the
// paint is hooked and skips the weapon lists (categories 1-6); the Discipline list and category 7 still draw,
// and the list keeps working (keys, wheel, choosing).
#include "blse_api.h"
#include "message_bus.h"
#include <cstddef>
namespace blse {

constexpr int hud_part_weapon_list = 0x400000; // BLSE_HUD_PART_WEAPON_LIST

// Pure, for tests: whether a paint of the list is skipped while hiding is asked for.
bool weapon_list_paint_skipped(bool hide, int category);
// Pure, for tests: whether a paint of CHudWeaponSelection is skipped when weapon and/or Discipline lists are hidden.
bool discipline_list_paint_skipped(bool hide_weapons, bool hide_disciplines, int category);
// Lower-case copy of a stat name into out (at most capacity - 1 characters). Pure, for tests.
void lower_stat_name(const char* in, char* out, std::size_t capacity);

void init_weapon_select(void (*log)(const char*));
// 0.8: process-split weapon selection & selected discipline bridge.
void init_weapon_select_split();
void weapon_select_tick();
void weapon_select_level_shutdown();
void weapon_select_engine_restart();
// From game_hud's apply(): the weapon lists are hidden while `hide` (installs the hook the first time).
void set_weapon_list_hidden(bool hide);
// Per-owner request to hide the game's Available Disciplines list (slot1 / category 0).
bool set_discipline_list_hidden(Owner owner, bool hide);
void discipline_list_remove_owner(Owner owner);
bool discipline_list_hidden();
// Main thread, window (or single) process (or world process via split mirror). False if unavailable.
bool read_discipline_list(BLSE_DisciplineList& out);
// Main thread, window (or single) process. False if unavailable (no level, unknown client.dll, a fault).
bool read_weapon_selection(BLSE_WeaponSelection& out);
// The rounds of a weapon the player carries, in hand or not (-1 each: it uses none). False: not carried,
// unavailable, or the world process of the split. Client.dll keeps the local player's items in a list
// (0x1049D8F8, filled at 0x1009B2C0); each item's loaded rounds and ammunition type are networked to its
// owner (DT_LocalWeaponData), so they are right for holstered weapons too.
bool read_weapon_ammo(const char* classname, BLSE_WeaponAmmo& out);
// The selected Discipline's stats.txt name in lower case ("" none) and its chosen level. False if unavailable.
bool read_selected_discipline(char* name, std::size_t capacity, int& level);
}
#endif
