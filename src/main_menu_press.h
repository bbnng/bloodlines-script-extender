#ifndef BLSE_MAIN_MENU_PRESS_H
#define BLSE_MAIN_MENU_PRESS_H
// Presses of the main menu's / Esc menu's buttons from mods (menu_press on "game_menu").
// The game drops such a press without a word while something of its own is open (the console, the Load,
// Save or Options window, a question) or while it still works on an earlier press. When nothing of that is
// on screen, the block is a leftover: it is cleared, the press is tried again for a moment and at last the
// button's action is run directly. Every outcome is written to the log.
#include <windows.h>
namespace blse {

enum class MenuBlock { none, hidden, load_window, save_window, options_window, question, console, busy, unreadable };
const char* menu_block_name(MenuBlock block);

void init_main_menu_press(void (*log)(const char*));
// `press`: the menu's own press function (client.dll +0x675E0), `menu_global`: the variable with the menu.
// False: the game does not take the press now, for a reason the player can see, or not at all.
bool main_menu_press(void* const* menu_global, void* press, int id);
void main_menu_press_tick(unsigned long now); // each painted frame (GetTickCount)
void main_menu_press_engine_restart(); // forgets a press that was being followed
MenuBlock main_menu_block(void* const* menu_global, void* press); // why the game would drop a press now
}
#endif
