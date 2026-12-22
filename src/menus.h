#ifndef BLSE_MENUS_H
#define BLSE_MENUS_H
// Menu and screen events. Every VGUI panel, in client.dll (character sheet, journal, barter, map,
// ...) and in GameUI.dll (the game menu, load/save, options, ...), is shown and hidden through
// vgui2.dll's IPanel ("VGUI_Panel003"): slot 13 SetVisible(vpanel, state), slot 14
// IsVisible(vpanel), slot 1 Client(vpanel) -> the panel object. BLSE swaps slot 13 (each slot's
// code is checked first), names the panel by the RTTI class of its object, and publishes
// blse.menu_opened / blse.menu_closed for the known screens when the visibility really changes
// (a close only after an open: panels created visible and hidden at startup are not reported).
// Screens are tracked even without subscribers, so the open set is always right.
// Screens inside a closing screen (tabs; slot 18 GetParent) are reported closed first.
#include "message_bus.h"
#include <windows.h>
#include <string>
#include <vector>
namespace blse {
struct MenuEventsResult { bool installed; const char* reason; };
MenuEventsResult install_menu_events(MessageBus& bus, DWORD main_thread, void (*log)(const char*));

// Exposed for tests. The class name in an MSVC RTTI type name: ".?AVCharEditPanel@@" ->
// "CharEditPanel", ".?AVVPanel@vgui2@@" -> "VPanel". Empty if it is not a class type name.
std::string class_from_type_name(const char* type_name);
// The RTTI class name of a polymorphic object (vtable[-1] -> complete object locator), or "".
std::string rtti_class_name(const void* object);
// True if a reported screen is open (for which `filter(name)` is true, when given). Main thread.
bool screen_open(bool (*filter)(const char* name) = nullptr);
// Forgets the class cache and the open screens (an engine restart reloads the game DLLs).
void reset_menu_state();
// BLSE's name for a reported screen ("inventory", "character", ...), or null if it is not reported.
const char* screen_name(const std::string& class_name);
// Game menus' contents (b0.5.30). The VGUI_Panel003 interface once menu events are installed (else
// null); the VPANEL of the open screen called `name` (0 if it is not open); the open screens' names
// in the order they opened; whether the current thread is the main thread menus were installed on.
void* vgui_panels();
MessageBus* menu_bus(); // the bus menu events go to (null until installed)
unsigned open_screen_panel(const char* name);
// 0.8: the panel object of the open screen called `name` (null if it is not open).
void* open_screen_object(const char* name);
std::vector<std::string> open_screen_names();
bool on_menu_thread();
// The main menu shown before BLSE watched screens (startup, engine restart) is listed open.
// Called at paints; cheap (twice a second at most, only while game_menu is not listed).
void adopt_shown_main_menu();
// True if the polymorphic object's class is `type_name` or derives from it (MSVC RTTI class
// hierarchy, e.g. ".?AVLabel@vgui2@@"). Faults are contained.
bool rtti_derives_from(const void* object, const char* type_name);
// b0.5.46: keeping a game screen from opening ("inventory", "character", "journal", "map",
// "hotkeys", "game_menu"), so a mod shows its own instead: the key that opens it (by the command bound
// to it, Escape for the game menu) does nothing while the player is in the game, and
// blse.menu_blocked (class, name) is published. A screen open already stays open. Several mods may
// block the same screen; it opens again when none does. False for other names.
bool blockable_screen(const char* name);
// From the key hook: true (and blse.menu_blocked published, if `announce`) if the key, by its name or
// bound command, opens a blocked screen.
bool menu_key_blocked(const char* key_name, const char* binding, bool announce = true);
bool menu_block(Owner owner, const char* name, bool blocked);
void menu_unblock_owner(Owner owner);
std::vector<std::string> blocked_screens();
// For tests: a fake VGUI_Panel003 and screen lookup instead of the game's (null restores them).
void set_menu_test_panels(void* panels, unsigned (*screen)(const char* name), unsigned long main_thread);
// 0.8: non-VGUI screens tracked alongside VGUI screens (such as "terminal", class "C_BaseTerminal"):
// included in open_screen_names() and screen_open(), and published as blse.menu_opened / blse.menu_closed.
// open_screen_panel() returns 0 for them (they have no VGUI panel tree). Main thread only.
void set_virtual_screen_open(const char* cls, const char* name, bool open);

// 0.8: process-split menu state & screen-block bridge (WORLD <-> SCREEN for Python).
void init_menus_split();
}
#endif
