#include "patch_registry.h"
#include "mod_files.h"
#include "game_events.h"
#include "blse_api.h"
#include "message_bus.h"
#include "module_check.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace blse {
namespace {
typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
// thiscall methods, called through fastcall with an unused EDX: identical stack layout and cleanup.
typedef bool (__fastcall* LevelInitFn)(void*, void*, const char*, const char*, const char*, const char*, bool);
typedef void (__fastcall* GameFrameFn)(void*, void*, bool);
typedef void (__fastcall* VoidFn)(void*, void*);
typedef void (__fastcall* SaveFn)(void*, void*, void*); // void Save(CSaveRestoreData*)

constexpr int slot_level_init = 3, slot_game_frame = 5, slot_level_shutdown = 6, slots_needed = 7;
// Save is slot 18 in the analyzed build; it is hooked only after the function there is verified to
// be CServerGameDLL::Save (it names itself in the game's scope trace), so other layouts are safe.
constexpr int slot_save = 18;
SaveFn original_save = nullptr;

MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
LevelInitFn original_level_init = nullptr;
GameFrameFn original_game_frame = nullptr;
VoidFn original_level_shutdown = nullptr;
bool reported_failure = false;
bool level_active = false; // a level_init was published and its level_shutdown was not
void (*safe_point)() = nullptr;
void (*frame_work)() = nullptr; // runs first at every safe point (e.g. publishing spawned entities)
bool inside_level_call = false; // inside the game's LevelInit or LevelShutdown
void run_safe_point() {
    if (GetCurrentThreadId() != main_thread) return;
    if (frame_work) { try { frame_work(); } catch (...) {} }
    if (safe_point) { try { safe_point(); } catch (...) {} }
}
bool load_pending = false;  // a save game is being loaded: publish game_loaded on the next frame
std::string loaded_map;
char map_now[64] = {}; // for crash reports

void publish(const char* topic, const void* payload, std::size_t size) {
    if (!bus || GetCurrentThreadId() != main_thread) return;
    try {
        bus->publish(topic, payload, size);
    } catch (...) {
        if (!reported_failure && log_fn) log_fn("game events: a subscriber threw a C++ exception (further reports suppressed)");
        reported_failure = true;
    }
}

bool __fastcall hook_level_init(void* self, void* edx, const char* map, const char* entities, const char* old_level,
                                const char* landmark, bool load_game) {
    // Mods' entity patches (mod_files.cpp): the server parses this text only for a fresh map load
    // (a new game, the map command, a map's first visit), not for a save or a revisited map.
    const char* patched = mod_patch_map_entities(map, entities);
    inside_level_call = true;
    const bool result = original_level_init(self, edx, map, patched, old_level, landmark, load_game);
    inside_level_call = false;
    // The engine passes load_game = true both for loading a save and for a level transition
    // (a transition restores the destination level from its transition data). In practice
    // only transitions have a landmark. BLSE reports "loaded from a save" for real loads only.
    const bool from_save = load_game && !(landmark && *landmark);
    // Payload: map NUL old_level NUL landmark NUL "0"|"1" (loaded from a save game)
    std::string payload;
    try {
        payload.append(map ? map : "").push_back('\0');
        payload.append(old_level ? old_level : "").push_back('\0');
        payload.append(landmark ? landmark : "").push_back('\0');
        payload.push_back(from_save ? '1' : '0');
    } catch (...) { return result; }
    level_active = true;
    strncpy_s(map_now, map ? map : "", _TRUNCATE);
    run_safe_point(); // outputs fired while the level was set up come before level_init
    if (from_save) {
        try { loaded_map = map ? map : ""; load_pending = true; } catch (...) {}
    }
    publish(BLSE_MSG_LEVEL_INIT, payload.data(), payload.size());
    return result;
}

void (*game_loaded_fn)(const char*) = nullptr;
void __fastcall hook_game_frame(void* self, void* edx, bool simulating) {
    original_game_frame(self, edx, simulating);
    run_safe_point();
    if (load_pending) {
        load_pending = false;
        publish(BLSE_MSG_GAME_LOADED, loaded_map.data(), loaded_map.size());
        if (game_loaded_fn) { try { game_loaded_fn(loaded_map.c_str()); } catch (...) {} }
    }
    // Cheap when nobody listens; avoids building a payload every frame.
    if (bus && bus->subscriber_count(BLSE_MSG_GAME_FRAME)) {
        const char flag = simulating ? '1' : '0';
        publish(BLSE_MSG_GAME_FRAME, &flag, 1);
    }
}

// Before the game writes a save (a save game, an autosave, or the level state kept for a level
// transition). Called before the original so that subscribers' changes to G are saved.
void __fastcall hook_save(void* self, void* edx, void* data) {
    run_safe_point(); // queued Python messages first, so what their handlers change is saved too
    publish(BLSE_MSG_BEFORE_SAVE, map_now, std::strlen(map_now));
    original_save(self, edx, data);
}

void __fastcall hook_level_shutdown(void* self, void* edx) {
    // The engine also calls LevelShutdown when no level is loaded (before loading a save, at
    // exit), so it is only published as the counterpart of a level_init.
    load_pending = false;
    run_safe_point();
    if (level_active) {
        level_active = false;
        publish(BLSE_MSG_LEVEL_SHUTDOWN, nullptr, 0); // entities still exist here
        map_now[0] = 0;
    }
    inside_level_call = true;
    original_level_shutdown(self, edx);
    inside_level_call = false;
}

// blse.level_change (b0.5.48): IVEngineServer::ChangeLevel (VEngineServer014 slot 9, in engine.dll:
// "changelevel2 %s %s" or "changelevel %s" into the command buffer, run on a later frame). Every
// level change of the game goes through it: trigger_changelevel (CChangeLevel::ChangeLevelNow,
// vampire.dll 0x101c7890) and the script/taxi/map change (0x101c7b80), both with a landmark.
typedef void (__fastcall* ChangeLevelFn)(void*, void*, const char*, const char*);
constexpr int slot_change_level = 9;
ChangeLevelFn original_change_level = nullptr;
void __fastcall hook_change_level(void* self, void* edx, const char* map, const char* landmark) {
    if (map && bus && bus->subscriber_count(BLSE_MSG_LEVEL_CHANGE) && GetCurrentThreadId() == main_thread) {
        try {
            std::string p = map;
            p.push_back('\0');
            p += landmark ? landmark : "";
            InternalsScope internals; // inside game code: Python gets it at the next safe point
            publish(BLSE_MSG_LEVEL_CHANGE, p.data(), p.size());
        } catch (...) {}
    }
    original_change_level(self, edx, map, landmark);
}

bool swap_slot(void** slot, void* replacement, void** original) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    *original = InterlockedExchangePointer(slot, replacement);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), old, &ignored);
    claim_internal_patch(slot, sizeof(void*), PatchKind::pointer, "game events");
    return true;
}
}

void set_safe_point_callback(void (*callback)()) { safe_point = callback; }
void set_frame_work_callback(void (*callback)()) { frame_work = callback; }
void set_game_loaded_callback(void (*callback)(const char* map)) { game_loaded_fn = callback; }
bool level_running() { return level_active && !inside_level_call; }

const void* follow_jumps(const void* code) {
    const auto* p = static_cast<const unsigned char*>(code);
    __try {
        for (int hop = 0; p && hop < 4 && p[0] == 0xE9; ++hop) {
            std::int32_t rel;
            std::memcpy(&rel, p + 1, 4);
            p = p + 5 + rel;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    return p;
}

bool mentions_string(const void* code, std::size_t length, const char* text, HMODULE module) {
    if (!code || !text || !*text || !module) return false;
    const std::size_t n = std::strlen(text);
    const auto* bytes = static_cast<const unsigned char*>(code);
    __try {
        for (std::size_t i = 0; i + 4 <= length; ++i) {
            std::uintptr_t value;
            std::memcpy(&value, bytes + i, 4);
            const char* s = reinterpret_cast<const char*>(value);
            if (!module_contains(module, s) || !module_contains(module, s + n)) continue;
            if (std::memcmp(s, text, n + 1) == 0) return true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

bool install_level_change_event(HMODULE engine) {
    static bool done = false; // engine.dll stays loaded across engine restarts
    if (done) return true;
    auto create = engine ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(engine, "CreateInterface")) : nullptr;
    int code = 0;
    void* server = create ? create("VEngineServer014", &code) : nullptr;
    if (!server || !module_contains(engine, server)) return false;
    void** vtable = *static_cast<void***>(server);
    if (!module_contains(engine, vtable) || !module_contains(engine, vtable + slot_change_level)) return false;
    void* fn = vtable[slot_change_level];
    if (fn == reinterpret_cast<void*>(hook_change_level)) { done = true; return true; }
    if (!is_module_code(engine, fn) || !mentions_string(fn, 0x60, "changelevel2 %s %s\n", engine)) return false;
    original_change_level = reinterpret_cast<ChangeLevelFn>(fn);
    void* previous = nullptr;
    if (!swap_slot(&vtable[slot_change_level], reinterpret_cast<void*>(hook_change_level), &previous)) return false;
    done = true;
    return true;
}

GameEventsResult install_game_events(HMODULE vampire, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    if (!vampire) return {false, "vampire.dll is not loaded"};
    auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(vampire, "CreateInterface"));
    if (!create) return {false, "vampire.dll has no CreateInterface export"};
    int code = 0;
    void* game = create("ServerGameDLL002", &code);
    if (!game || !module_contains(vampire, game)) return {false, "ServerGameDLL002 interface unavailable"};
    void** vtable = *static_cast<void***>(game);
    if (!module_contains(vampire, vtable) || !module_contains(vampire, vtable + slots_needed - 1)) return {false, "server interface vtable is outside vampire.dll"};
    // Each method must be code in some loaded module. Another mod may already have hooked a slot;
    // that is fine (we chain to whatever is there) and is reported for diagnosis.
    for (int i = 0; i < slots_needed; ++i) {
        HMODULE owner = module_of(vtable[i]);
        if (!owner || !is_module_code(owner, vtable[i])) {
            char line[160];
            sprintf_s(line, "game events: server interface slot %d (%p) is not code in any loaded module", i, vtable[i]);
            if (log) log(line);
            return {false, "server interface vtable failed validation"};
        }
        if (owner != vampire && log) {
            wchar_t name[MAX_PATH] = L"?"; char utf8[MAX_PATH * 3] = "?";
            GetModuleFileNameW(owner, name, MAX_PATH);
            WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof(utf8), nullptr, nullptr);
            char line[MAX_PATH * 3 + 80];
            sprintf_s(line, "game events: slot %d is already hooked by %s; chaining", i, utf8);
            log(line);
        }
    }
    // vampire.dll is reloaded on engine restart, so a fresh vtable is expected each time. If the
    // same one is still hooked (DLL was not unloaded), keep the existing hooks.
    if (vtable[slot_level_init] == reinterpret_cast<void*>(hook_level_init)) return {true, "already installed"};
    // The save slot is optional and verified by name; the vtable must be long enough first.
    bool hook_saves = false;
    if (module_contains(vampire, vtable + slot_save) && is_module_code(vampire, vtable[slot_save])) {
        const void* body = follow_jumps(vtable[slot_save]);
        hook_saves = body && is_module_code(vampire, body) && mentions_string(body, 0x60, "CServerGameDLL::Save", vampire);
    }

    bus = &message_bus; main_thread = thread; log_fn = log; level_active = false; load_pending = false;
    void* a = nullptr; void* b = nullptr; void* c = nullptr;
    // Originals must be set before the slot points at the hook.
    original_level_init = reinterpret_cast<LevelInitFn>(vtable[slot_level_init]);
    original_game_frame = reinterpret_cast<GameFrameFn>(vtable[slot_game_frame]);
    original_level_shutdown = reinterpret_cast<VoidFn>(vtable[slot_level_shutdown]);
    if (!swap_slot(&vtable[slot_level_init], reinterpret_cast<void*>(hook_level_init), &a)) return {false, "could not write vtable"};
    if (!swap_slot(&vtable[slot_game_frame], reinterpret_cast<void*>(hook_game_frame), &b) ||
        !swap_slot(&vtable[slot_level_shutdown], reinterpret_cast<void*>(hook_level_shutdown), &c)) {
        void* ignored = nullptr;
        swap_slot(&vtable[slot_level_init], a, &ignored);
        if (b) swap_slot(&vtable[slot_game_frame], b, &ignored);
        return {false, "could not write vtable"};
    }
    void* d = nullptr;
    if (hook_saves) {
        original_save = reinterpret_cast<SaveFn>(vtable[slot_save]);
        if (swap_slot(&vtable[slot_save], reinterpret_cast<void*>(hook_save), &d)) return {true, "installed (with before_save)"};
    }
    if (log) log("game events: the save method (server interface slot 18) is not CServerGameDLL::Save or is already hooked by "
                 "another mod; blse.before_save is unavailable");
    return {true, "installed"};
}

const char* current_map() { return map_now; }
}
