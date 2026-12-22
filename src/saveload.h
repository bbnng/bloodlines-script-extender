#ifndef BLSE_SAVELOAD_H
#define BLSE_SAVELOAD_H
// Save and load lifecycle (b0.5.27) and what the player is looking at.
//
// engine.dll (analyzed build):
//   0x20095980 CSaveRestore::SaveGameSlot(const char* name, const char* comment, const char* ?)
//              (thiscall, ret 0xc, returns nonzero on success). Every save goes through it: the
//              `save` console command (the game menu and quicksave use it) and autosaves.
//   0x2009a5a0 void Host_LoadGame(const char* name, int) (cdecl): checks the save exists (else
//              "Save file %s can't be found!"), copies the name and sets the pending-load state
//              (int at 0x20d5e0b4) to 1; the engine loads it on a later frame.
//   filesystem_stdio.dll deletes files with DeleteFileA or remove (imports patched).
// vampire.dll: CPlayerLocalData m_Local is embedded in the player at +0x1e40 (datamap "m_Local");
// in it +0x50 m_targetEntityIndex (what the crosshair is on, the entity whose name the HUD shows),
// +0x54 m_tgtDisciplineEntIdx (the creature a targeted Discipline would hit, the game's own pick, redone
// every frame) and +0x5c m_idxInteractiveUseEntity (the index of the entity whose handle is at player
// +0x1040: the entity the player is in a lasting Use interaction with, e.g. a door knob being tried or
// picked, a sign being read, a carried prop; cleared when it ends). All are entity indexes.
#include "message_bus.h"
#include <windows.h>
#include <string>
namespace blse {
struct SaveLoadResult { bool installed; const char* reason; };
SaveLoadResult install_saveload(const char* build_profile, MessageBus& bus, DWORD main_thread, void (*log)(const char*));

// picker (b0.5.34): the console's "!picker", vampire.dll FindPickerEntity(player) (0x10172710, cdecl):
// the entity straight ahead (a trace), else the one nearest the crosshair (within a 0.95 cone); any
// entity, also ones the HUD does not name. Main thread only.
enum class TargetKind { look = 0, in_use = 1, discipline = 2, picker = 3 };
// The entity the player targets: false if there is none, no level runs, or the build is unknown.
struct TargetInfo { std::string classname, name; std::uint32_t handle; int index; };
bool player_target(TargetKind kind, TargetInfo& out);
// "class\0name\0handle" for an entity target (the payload of blse.look_target_changed).
std::string target_payload(const TargetInfo& t);
// The player's stealth indicator (m_Local +0x58 m_tgtStealthInfo, b0.5.29): level * 256 + meter,
// where level is 0 unseen (green), 1 noticed (yellow), 2 detected (red / "!") and meter the
// percentage the HUD shows. -1 outside a level.
int player_stealth();
// 1 while the player is crouched (m_Local +0x9d m_bDucked, 0.8), 0 standing, -1 outside a level.
int player_crouched();
// At every game frame: publishes blse.look_target_changed when the crosshair target changes,
// blse.using_changed / blse.discipline_target_changed (b0.5.34) when those do, and
// blse.stealth_changed when the stealth indicator does.
void saveload_tick();
// Load bookkeeping, called from the runtime's level_init and game_loaded subscribers.
void saveload_level_init(bool restored);
void saveload_game_loaded(const char* map);
}
#endif
