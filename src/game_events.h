#ifndef BLSE_GAME_EVENTS_H
#define BLSE_GAME_EVENTS_H
#include "message_bus.h"
#include <windows.h>
#include <cstdint>
namespace blse {
// Publishes game events by wrapping methods of the server game interface that the engine
// obtains from vampire.dll with CreateInterface("ServerGameDLL002"). The vtable is located
// at runtime through that same export, so no build-specific addresses are involved: the
// slot layout is the ABI contract between engine.dll and vampire.dll for that version.
//
//   slot 3  bool LevelInit(map, entities, old_level, landmark, bool load_game)  (thiscall, 5 args)
//   slot 5  void GameFrame(bool simulating)                                     (thiscall, 1 arg)
//   slot 6  void LevelShutdown()                                                (thiscall)
//   slot 18 void Save(CSaveRestoreData*)  -> blse.before_save; hooked only if verified by name
//
// Events are published only on `main_thread`. Exceptions from subscribers are logged and
// never propagate into the engine.
struct GameEventsResult { bool installed; const char* reason; };
// Called on the main thread at safe points: after every server frame and before level_init and
// level_shutdown are published. Used to deliver queued Python messages.
void set_safe_point_callback(void (*callback)());
// Also at every safe point, before the safe-point callback (native work that publishes events).
void set_frame_work_callback(void (*callback)());
// Called with the map name after blse.game_loaded was delivered (save/load: blse.after_load follows it).
void set_game_loaded_callback(void (*callback)(const char* map));
// True while a level is running: after level_init, before level_shutdown, and not inside the
// game's own LevelInit/LevelShutdown (where it creates or destroys the level's entities).
bool level_running();
// True while this process's own server (vampire.dll) runs a level (0.7.2: false in the linked
// game window process of a process split, where client.dll only shows the world process's level).
bool world_level_running();
// Memory Expansion's process split, game process: client.dll shows a level of the world's process
// (split_link.cpp), so the client-side features see a running level.
void set_client_level_running(bool running);
#ifdef BLSE_OFFLINE_TESTS
void set_level_state_for_tests(bool server_active, bool inside_call);
#endif
GameEventsResult install_game_events(HMODULE vampire_dll, MessageBus& bus, DWORD main_thread, void (*log)(const char*));
// blse.level_change (b0.5.48): engine.dll's IVEngineServer::ChangeLevel (VEngineServer014 slot 9),
// hooked at its entry (5 bytes), not in the slot, so a mod that hooks the slot (CaineWorld) keeps
// working in any load order and BLSE reports only the changes that reach the engine. Found through
// the slot, or, when another mod's hook is there, by its code in engine.dll; recognized by its
// layout and its "changelevel %s" / "changelevel2 %s %s" texts. After install_game_events, at every
// engine start: a hook still in place is kept; one an engine.dll reload removed (the GOG launcher
// reloads engine.dll at an engine restart) goes in again. Null when installed, else why not.
const char* install_level_change_event(HMODULE engine_dll);
// Exposed for tests: the load-independent bytes of ChangeLevel's first 0x40 (analyzed build:
// engine.dll 0x108a50) and the addresses in it (the frame counter, the last change's frame, texts).
struct ChangeLevelLayout { std::uint32_t frame = 0, last = 0, text1 = 0, text2 = 0; };
bool change_level_layout(const unsigned char* code, ChangeLevelLayout& out);
// Exposed for tests: follows up to 4 `jmp rel32` thunks from `code`; null if unreadable.
const void* follow_jumps(const void* code);
// True if the first `length` bytes of `code` contain a pointer to the NUL-terminated `text`
// inside `module` (how BLSE recognizes a game function by its scope-trace name).
bool mentions_string(const void* code, std::size_t length, const char* text, HMODULE module);
// 0.7.2: Memory Expansion's world process only. Wraps IDedicatedServerAPI::RunFrame (engine.dll,
// VENGINE_HLDS_API_VERSION001 slot 2, which that process's loop calls every tick): after a RunFrame in
// which no GameFrame ran (main menu, menus, Character Creation, or sv.paused), `work` runs on the main
// thread. Null when installed, else why not.
const char* install_world_paused_frames(HMODULE engine_dll, void (*work)());
// The map of the running level ("" when none), for crash reports.
const char* current_map();
// 0.8: executes a ChangeLevel deferred by transition_defer_active(). Main thread only.
bool commit_pending_change_level();
}
#endif
