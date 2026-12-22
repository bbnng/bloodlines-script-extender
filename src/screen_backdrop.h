#ifndef BLSE_SCREEN_BACKDROP_H
#define BLSE_SCREEN_BACKDROP_H
// Front-end screens for interface mods (0.8; docs/plugins/interface.md "Main menu and loading
// screen"): an image instead of the game menu's or the loading screen's own picture, and the
// loading progress.
//
// client.dll (Unofficial Patch, e88beae0...):
//   CVMainMenu (the main menu and the Esc menu, "game_menu"): its Paint (vtable slot 98, 0x10065AF0,
//   `push esi; mov esi,ecx; mov eax,[esi]`) renders the menu's 3D scene (camera, skybox, particles from
//   resource/MainMenuParticles.txt) and the title image; its buttons (CVMenuButton) are child panels.
//   CLoadingDiscPanel ("loading"): its Paint (slot 98, 0x10167460, `sub esp,2Ch; lea eax,[esp+0Ch]`)
//   draws the tip's background picture and overlay, the loading bar (the engine's progress) and sets
//   the tip text into its child TextEntry "TxtHelp"; +0x88 is its alpha (it fades out at the end).
//   The menu's Paint also runs a pressed button's action (0x10067750 with the id at +0x2E8) once the
//   buttons have faded out, so it must always run.
// With a backdrop set, the hooked Paint calls the game's and then draws the image over it (Direct3D 9,
// cover-fit, centred): in VGUI's paint order, so the screen's buttons and every dialog opened over it
// (Options, Load Game, ...) are drawn on top of it as usual.
//
// engine.dll: CEngineClient ("VEngineClient006") slot 59 (0x2001AA20): 0 while nothing loads, else the
// loading progress in percent (the value the loading bar shows).
#include "message_bus.h"
#include <string>
namespace blse {

// Pure, for tests: the part of an iw x ih image shown when it covers a sw x sh screen, centred.
void backdrop_cover_uv(int iw, int ih, int sw, int sh, float& u0, float& v0, float& u1, float& v1);
// "game_menu" -> 0, "loading" -> 1, else -1.
int backdrop_screen_index(const char* screen);

void init_screen_backdrop(void (*log)(const char*));
// image: an image file path as for hud_sprite ("materials/mymod/bg.jpg"); null or "" removes the
// owner's backdrop. The newest owner's image shows. False (why) for an unknown screen.
bool set_menu_backdrop(Owner owner, const char* screen, const char* image, std::string* why = nullptr);
void menu_backdrop_remove_owner(Owner owner);
// From the paint tick: installs the paint hooks once the screens have been open.
void screen_backdrop_tick();

// The engine's loading progress: 0..100, or -1 if unavailable. 0 while nothing loads.
int loading_progress();

// 0.8: transition deferral for fade-in overlays (CLoadGameDialog::OnCommand("Load") + ChangeLevel).
void transition_defer_set(Owner owner, bool enabled);
void transition_defer_remove_owner(Owner owner);
bool transition_defer_active();
bool transition_commit();

// 0.8: process-split menu backdrop & loading progress bridge (WORLD <-> SCREEN for Python).
void init_screen_backdrop_split();
void screen_backdrop_engine_restart();
}
#endif
