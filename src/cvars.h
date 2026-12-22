#ifndef BLSE_CVARS_H
#define BLSE_CVARS_H
// Console variables (b0.5.29). The engine's ICvar ("VEngineCvar001", engine.dll) finds a variable
// by name (slot 2, FindVar). ConVar layout (verified in vampire.dll's ConVar::Create, 0x10245fe0,
// and its use of sv_cheats): +4 parent (the registered object; its vtable slot 1 is IsCommand),
// +0x10 name, +0x14 help, +0x18 flags, +0x1c default, +0x20 string value, +0x28 float, +0x2c int.
// Vtable slot 6 is SetValue(const char*) (MSVC orders the overloads int 4, float 5, string 6);
// it forwards to the parent, converts and clamps.
//
// The list of all of them (b0.5.35): ICvar slot 3 GetCommands returns the head of the engine's list
// (its code is checked: a load of the list's address and a return); each node has the registered
// object at +4 and the next node at +8. blse.cvar_changed compares the values twice a second while
// someone listens (each DLL has its own copy of the ConVar code, so there is no single place to hook).
#include "message_bus.h"
#include <windows.h>
#include <string>
#include <vector>
namespace blse {
// Binds to engine.dll's ICvar (after every engine start). False if unavailable.
bool init_cvars(HMODULE engine_dll);
// Clears cached ConVar pointers across an engine restart (client.dll/vampire.dll reload even if engine.dll stays).
void cvars_engine_restart();
bool cvars_available();
struct CvarInfo { std::string value, default_value, help; int flags = 0; float number = 0; };
// False if there is no such variable (or it is a command), or outside the main thread.
bool cvar_get(const char* name, CvarInfo& out);
// Reads only the numeric float value of a ConVar (avoids copying strings on hot per-frame checks).
bool cvar_get_float(const char* name, float& out);
bool cvar_set(const char* name, const char* value);
// For tests: use these functions instead of the engine (null restores the engine binding).
typedef void* (*CvarFindFn)(const char* name);
void set_cvar_finder(CvarFindFn find, unsigned long main_thread);
// b0.5.35: every variable's name (and commands' too if asked), in the engine's order.
bool cvar_list_available();
std::vector<std::string> cvar_names(bool commands = false);
// Main thread, at every painted frame: publishes blse.cvar_changed (name, old, new).
void cvar_tick(MessageBus* bus);
void set_cvar_list(const void* const* head); // tests: the address holding the first node
}
#endif
