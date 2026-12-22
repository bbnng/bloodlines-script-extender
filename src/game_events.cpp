#include "patch_registry.h"
#include "mod_files.h"
#include "game_events.h"
#include "inventory.h"
#include "screen_backdrop.h"
#include "blse_api.h"
#include "message_bus.h"
#include "module_check.h"
#include "inline_hook.h"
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
bool pending_change_level = false;
bool committing_change_level = false;
void* pending_cl_self = nullptr;
std::string pending_cl_map;
std::string pending_cl_landmark;
bool pending_cl_has_landmark = false;
ULONGLONG pending_cl_since = 0;

void check_pending_change_level_timeout();

void run_safe_point() {
    if (GetCurrentThreadId() != main_thread) return;
    check_pending_change_level_timeout();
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
volatile LONG game_frames = 0; // GameFrame calls, so a world RunFrame without one is known (paused)
void __fastcall hook_game_frame(void* self, void* edx, bool simulating) {
    InterlockedIncrement(&game_frames);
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
    struct GameInventoryLayout { // after the subscribers: they see the inventories as they are
        GameInventoryLayout() { inventory_save_begin(); }
        ~GameInventoryLayout() { inventory_save_end(); }
    } layout;
    original_save(self, edx, data);
}

void __fastcall hook_level_shutdown(void* self, void* edx) {
    // The engine also calls LevelShutdown when no level is loaded (before loading a save, at
    // exit), so it is only published as the counterpart of a level_init.
    load_pending = false;
    pending_change_level = false;
    pending_cl_self = nullptr;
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
// Hooked at its entry (engine.dll 0x108a50, analyzed build), not in the vtable: another mod may
// own the slot (CaineWorld swaps it and checks it still holds the game's function; it holds a walk-
// through until its fade ends, drops a trigger's repeats, then calls this function). At the entry
// BLSE sees only the changes that go through, in any load order. The function's first check: a
// second call in the same frame does nothing (a frame counter against the last call's).
typedef void (__fastcall* ChangeLevelFn)(void*, void*, const char*, const char*);
constexpr int slot_change_level = 9;
InlineHook change_level_hook;
const volatile LONG* change_level_frame = nullptr; // the engine's frame counter
const volatile LONG* change_level_last = nullptr;  // the frame of its last level change
bool reported_off_thread = false;
void __fastcall hook_change_level(void* self, void* edx, const char* map, const char* landmark) {
    const bool runs = *change_level_frame != *change_level_last; // read before the game sets it
    if (runs && map && *map && !committing_change_level && transition_defer_active() &&
        GetCurrentThreadId() == main_thread && bus && bus->subscriber_count(BLSE_MSG_TRANSITION_REQUEST)) {
        if (pending_change_level) return; // debounce repeated trigger_changelevel touches while fading in
        try {
            pending_cl_self = self;
            pending_cl_map = map;
            pending_cl_landmark = landmark ? landmark : "";
            pending_cl_has_landmark = (landmark != nullptr);
            pending_cl_since = GetTickCount64();
            pending_change_level = true;
            std::string p = "changelevel";
            p.push_back('\0');
            p += map;
            p.push_back('\0');
            p += landmark ? landmark : "";
            InternalsScope internals;
            publish(BLSE_MSG_TRANSITION_REQUEST, p.data(), p.size());
            return;
        } catch (...) {
            pending_change_level = false;
            pending_cl_self = nullptr;
        }
    }
    if (runs && map && bus && bus->subscriber_count(BLSE_MSG_LEVEL_CHANGE)) {
        if (GetCurrentThreadId() == main_thread) {
            try {
                std::string p = map;
                p.push_back('\0');
                p += landmark ? landmark : "";
                InternalsScope internals; // inside game code: Python gets it at the next safe point
                publish(BLSE_MSG_LEVEL_CHANGE, p.data(), p.size());
            } catch (...) {}
        } else if (!reported_off_thread) {
            reported_off_thread = true;
            if (log_fn) log_fn("level change event: a level change came from another thread (another mod's hook?); not published");
        }
    }
    reinterpret_cast<ChangeLevelFn>(change_level_hook.original())(self, edx, map, landmark);
}

void check_pending_change_level_timeout() {
    if (!pending_change_level) return;
    if (GetTickCount64() - pending_cl_since >= 2500) {
        commit_pending_change_level();
    }
}

// The bytes of engine.dll's ChangeLevel that do not depend on where it is loaded.
constexpr std::size_t change_level_size = 0x40;
const unsigned char change_level_code[change_level_size] = {
    0xA1, 0, 0, 0, 0,                   // mov eax, [frame]
    0x3B, 0x05, 0, 0, 0, 0,             // cmp eax, [last]
    0x74, 0x41,                         // je ret
    0xA3, 0, 0, 0, 0,                   // mov [last], eax
    0x8B, 0x44, 0x24, 0x08,             // mov eax, [esp+8] (landmark)
    0x85, 0xC0, 0x75, 0x1B,             // test eax, eax; jne changelevel2
    0x8B, 0x44, 0x24, 0x04, 0x50,       // mov eax, [esp+4]; push eax
    0x68, 0, 0, 0, 0,                   // push "changelevel %s\n"
    0xE8, 0, 0, 0, 0, 0x50, 0xE8, 0, 0, 0, 0, 0x83, 0xC4, 0x0C, 0xC2, 0x08, 0x00,
    0x8B, 0x4C, 0x24, 0x04, 0x50, 0x51, // mov ecx, [esp+4]; push eax; push ecx
    0x68, 0, 0, 0, 0,                   // push "changelevel2 %s %s\n"
};
constexpr std::size_t change_level_wild[][2] = {{1, 4}, {7, 4}, {14, 4}, {32, 4}, {37, 4}, {43, 4}, {60, 4}};
std::uint32_t read32(const unsigned char* p) { std::uint32_t v; std::memcpy(&v, p, 4); return v; }
}

bool change_level_layout(const unsigned char* code, ChangeLevelLayout& out) {
    if (!code) return false;
    for (std::size_t i = 0; i < change_level_size; ++i) {
        bool wild = false;
        for (const auto& w : change_level_wild) wild = wild || (i >= w[0] && i < w[0] + w[1]);
        if (!wild && code[i] != change_level_code[i]) return false;
    }
    if (read32(code + 7) != read32(code + 14)) return false; // the same "last" compared and written
    out.frame = read32(code + 1);
    out.last = read32(code + 7);
    out.text1 = read32(code + 32);
    out.text2 = read32(code + 60);
    return true;
}

namespace {
bool readable_layout(const void* fn, ChangeLevelLayout& out) {
    __try {
        return change_level_layout(static_cast<const unsigned char*>(fn), out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool is_text(HMODULE module, std::uint32_t address, const char* text) {
    const char* s = reinterpret_cast<const char*>(static_cast<std::uintptr_t>(address));
    const std::size_t n = std::strlen(text);
    if (!module_contains(module, s) || !module_contains(module, s + n)) return false;
    __try {
        return std::memcmp(s, text, n + 1) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// engine.dll's ChangeLevel: the code at `fn` with its layout, its texts and variables in engine.dll.
bool is_change_level(HMODULE engine, const void* fn, ChangeLevelLayout& layout) {
    if (!fn || !is_module_code(engine, fn) || !readable_layout(fn, layout)) return false;
    const auto inside = [&](std::uint32_t a) {
        const auto* p = reinterpret_cast<const unsigned char*>(static_cast<std::uintptr_t>(a));
        return module_contains(engine, p) && module_contains(engine, p + 3) && !is_module_code(engine, p);
    };
    return inside(layout.frame) && inside(layout.last) && is_text(engine, layout.text1, "changelevel %s\n") &&
           is_text(engine, layout.text2, "changelevel2 %s %s\n");
}
// When another mod's function is in the slot: the one function in engine.dll's code that pushes the
// "changelevel2 %s %s" text at its place in the analyzed layout.
const void* find_change_level(HMODULE engine) {
    auto* base = reinterpret_cast<const unsigned char*>(engine);
    const void* found = nullptr;
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
        for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++section) {
            if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            const unsigned char* p = base + section->VirtualAddress;
            const std::size_t size = section->Misc.VirtualSize;
            constexpr std::size_t push_at = 59; // push "changelevel2 %s %s\n"
            for (std::size_t i = push_at; i + 5 <= size; ++i) {
                const unsigned char* start = p + i - push_at;
                if (p[i] != 0x68 || start[0] != 0xA1 || start[5] != 0x3B) continue;
                ChangeLevelLayout layout;
                if (!is_change_level(engine, start, layout)) continue;
                if (found) return nullptr; // two: not the layout BLSE knows
                found = start;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    return found;
}

bool swap_slot(void** slot, void* replacement, void** original) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    *original = InterlockedExchangePointer(slot, replacement);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), old, &ignored);
    claim_internal_patch(slot, sizeof(void*), PatchKind::pointer, "game events", original);
    return true;
}
}

void set_safe_point_callback(void (*callback)()) { safe_point = callback; }
void set_frame_work_callback(void (*callback)()) { frame_work = callback; }
void set_game_loaded_callback(void (*callback)(const char* map)) { game_loaded_fn = callback; }
bool client_level_active = false; // the game process of a process split shows the world's level (split_link.cpp)
void set_client_level_running(bool running) { client_level_active = running; }
bool level_running() { return (level_active || client_level_active) && !inside_level_call; }
bool world_level_running() { return level_active && !inside_level_call; }
#ifdef BLSE_OFFLINE_TESTS
void set_level_state_for_tests(bool server_active, bool inside_call) {
    level_active = server_active;
    inside_level_call = inside_call;
}
#endif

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

const char* install_level_change_event(HMODULE engine) {
    // not "once per process". Some launchers (the GOG Vampire.exe) load engine.dll again
    // at an engine restart, also at the same address: its code is the original again and the hook
    // must go in again (with the new copy's frame counters). Only a hook still in place is kept.
    if (change_level_hook.in_place()) return nullptr;
    auto create = engine ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(engine, "CreateInterface")) : nullptr;
    int code = 0;
    void* server = create ? create("VEngineServer014", &code) : nullptr;
    if (!server || !module_contains(engine, server)) return "engine.dll's VEngineServer014 interface not found";
    void** vtable = *static_cast<void***>(server);
    if (!module_contains(engine, vtable) || !module_contains(engine, vtable + slot_change_level)) return "engine.dll's VEngineServer014 table looks wrong";
    // The slot's function, or, when another mod's hook is in the slot, the game's function it calls.
    ChangeLevelLayout layout;
    const void* fn = vtable[slot_change_level];
    if (!is_change_level(engine, fn, layout)) fn = find_change_level(engine);
    if (!fn || !is_change_level(engine, fn, layout)) return "engine.dll's ChangeLevel differs (another build, or another mod patched it)";
    change_level_frame = reinterpret_cast<const volatile LONG*>(static_cast<std::uintptr_t>(layout.frame));
    change_level_last = reinterpret_cast<const volatile LONG*>(static_cast<std::uintptr_t>(layout.last));
    unsigned char expected[5];
    std::memcpy(expected, fn, sizeof(expected)); // mov eax, [frame]: checked above, moved as it is
    const HookResult r = change_level_hook.install(const_cast<void*>(fn), expected, sizeof(expected),
                                                   reinterpret_cast<void*>(hook_change_level), internal_owner, "level change event");
    if (r != HookResult::installed && r != HookResult::already_installed) return describe(r);
    return nullptr;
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
    pending_change_level = false; pending_cl_self = nullptr; committing_change_level = false;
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

// 0.7.2: Memory Expansion's world process. Its loop calls the engine's IDedicatedServerAPI::RunFrame
// (VENGINE_HLDS_API_VERSION001, slot 2) every tick; on the main menu (no level yet) and while the world
// is paused (the game's menus and Character Creation, sv.paused) the engine runs no GameFrame, so nothing
// at a safe point runs. Single player does its menu/console/chargen work in the same process, but here
// the window's messages wait in the link: `paused_work` reads them in such frames.
namespace {
typedef bool(__fastcall* RunFrameFn)(void*, void*);
RunFrameFn original_run_frame = nullptr;
void (*paused_work)() = nullptr;
constexpr int slot_run_frame = 2;
bool __fastcall hook_run_frame(void* self, void* edx) {
    const LONG before = game_frames;
    const bool result = original_run_frame(self, edx);
    if (game_frames == before && !inside_level_call && GetCurrentThreadId() == main_thread) {
        check_pending_change_level_timeout();
        if (paused_work) {
            try { paused_work(); } catch (...) {}
        }
    }
    return result;
}
}

const char* install_world_paused_frames(HMODULE engine, void (*work)()) {
    if (!engine) return "engine.dll is not loaded";
    if (!main_thread) return "game events are not installed";
    auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(engine, "CreateInterface"));
    int code = 0;
    void* hlds = create ? create("VENGINE_HLDS_API_VERSION001", &code) : nullptr;
    if (!hlds || !module_contains(engine, hlds)) return "engine.dll's VENGINE_HLDS_API_VERSION001 interface not found";
    void** vtable = *static_cast<void***>(hlds);
    if (!module_contains(engine, vtable) || !module_contains(engine, vtable + slot_run_frame)) return "engine.dll's dedicated server table looks wrong";
    paused_work = work;
    if (vtable[slot_run_frame] == reinterpret_cast<void*>(hook_run_frame)) return nullptr; // already
    HMODULE owner = module_of(vtable[slot_run_frame]);
    if (!owner || !is_module_code(owner, vtable[slot_run_frame])) return "the dedicated server's RunFrame is not code";
    original_run_frame = reinterpret_cast<RunFrameFn>(vtable[slot_run_frame]);
    void* old = nullptr;
    if (!swap_slot(&vtable[slot_run_frame], reinterpret_cast<void*>(hook_run_frame), &old)) return "could not write the dedicated server's table";
    return nullptr;
}

bool commit_pending_change_level() {
    if (!pending_change_level || !pending_cl_self || !change_level_hook.in_place()) {
        pending_change_level = false;
        pending_cl_self = nullptr;
        return false;
    }
    void* self = pending_cl_self;
    std::string map = std::move(pending_cl_map);
    std::string landmark = std::move(pending_cl_landmark);
    const bool has_landmark = pending_cl_has_landmark;
    pending_change_level = false;
    pending_cl_self = nullptr;
    committing_change_level = true;
    try {
        hook_change_level(self, nullptr, map.c_str(), has_landmark ? landmark.c_str() : nullptr);
    } catch (...) {}
    committing_change_level = false;
    return true;
}
}
