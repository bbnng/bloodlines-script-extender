#include "patch_registry.h"
#include "saveload.h"
#include "blse_api.h"
#include "game_entities.h"
#include "game_events.h"
#include "inline_hook.h"
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
namespace blse {
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t engine_preferred_base = 0x20000000;
constexpr std::uint32_t rva_save_slot = 0x95980;       // CSaveRestore::SaveGameSlot (thiscall, ret 0xc)
constexpr std::uint32_t rva_load_game = 0x9a5a0;       // Host_LoadGame(name, int) (cdecl)
constexpr std::uint32_t rva_load_state = 0xd5e0b4;     // pending engine action; 1 = load the copied save
constexpr std::uint32_t rva_saverestore = 0x1a44e8;    // ISaveRestore* (the load function reads it)
// sub esp,2D4h; push ebx
const unsigned char save_prologue[7] = {0x81, 0xEC, 0xD4, 0x02, 0x00, 0x00, 0x53};
// mov ecx,[saverestore]; mov eax,[ecx]  (the absolute address is relocated before comparing)
unsigned char load_prologue[8] = {0x8B, 0x0D, 0, 0, 0, 0, 0x8B, 0x01};
constexpr std::size_t local_data = 0x1e40;             // CBasePlayer::m_Local (CPlayerLocalData)
constexpr std::size_t target_fields[3] = {0x50, 0x5c, 0x54}; // look, using, discipline

MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
InlineHook* save_hook = nullptr;
InlineHook* load_hook = nullptr;
const volatile int* load_state = nullptr;
std::string pending_load;    // the save being loaded, until it is restored or fails
bool targets_available = false;
int last_stealth = -1;
constexpr std::size_t stealth_field = 0x58; // CPlayerLocalData::m_tgtStealthInfo
// CPlayerLocalData::m_bDucked (bool): the player is crouched. Offset from the DT_Local send table
// ("m_bDucked", 0x9d); vampire.dll's own code reads it as player + 0x1edd.
constexpr std::size_t ducked_field = 0x9d;
// The last reported target of each kind (look, using, discipline): handle, or none.
struct LastTarget { std::uint32_t handle = 0xFFFFFFFFu; bool valid = false; };
LastTarget last_targets[3];
const char* const target_topics[3] = {BLSE_MSG_LOOK_TARGET_CHANGED, BLSE_MSG_USING_CHANGED, BLSE_MSG_DISCIPLINE_TARGET_CHANGED};
bool level_hooked = false;

// FindPickerEntity(CBasePlayer*) (cdecl): sub esp,24h; push esi; mov esi,[esp+2Ch]; push esi; call
constexpr std::uint32_t rva_find_picker = 0x172710;
const unsigned char picker_prologue[10] = {0x83, 0xEC, 0x24, 0x56, 0x8B, 0x74, 0x24, 0x2C, 0x56, 0xE8};
typedef void* (__cdecl* FindPickerFn)(const void* player);
FindPickerFn find_picker = nullptr;
const void* call_find_picker(const void* player) {
    __try { return find_picker(player); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool code_is(const void* code, const unsigned char* expected, std::size_t size) {
    __try { return std::memcmp(code, expected, size) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// The level ends: a mod tracking a target hears that it is gone.
void on_level_shutdown(const char*, const void*, std::size_t, void*) {
    for (int k = 0; k < 3; ++k) {
        if (!last_targets[k].valid) continue;
        last_targets[k] = LastTarget();
        if (bus) try { bus->publish(target_topics[k], "\0\0", 2); } catch (...) {}
    }
}

void logf(const char* format, ...) {
    if (!log_fn) return;
    char line[400];
    va_list args;
    va_start(args, format);
    vsnprintf_s(line, sizeof(line), _TRUNCATE, format, args);
    va_end(args);
    log_fn(line);
}

void publish(const char* topic, const std::string& payload) {
    if (bus) try { bus->publish(topic, payload.data(), payload.size()); } catch (...) {}
}

std::string fields(const char* a, const char* b) {
    std::string s(a ? a : "");
    s.push_back('\0');
    s += b ? b : "";
    return s;
}

typedef int (__fastcall* SaveSlotFn)(void*, void*, const char*, const char*, const char*);
int __fastcall hook_save_slot(void* self, void* edx, const char* name, const char* comment, const char* extra) {
    const std::string saved = name ? name : "";
    const int ok = reinterpret_cast<SaveSlotFn>(save_hook->original())(self, edx, name, comment, extra);
    if (GetCurrentThreadId() == main_thread) publish(BLSE_MSG_GAME_SAVED, fields(saved.c_str(), ok ? "1" : "0"));
    return ok;
}

int read_load_state() {
    __try { return load_state ? *load_state : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

typedef void (__cdecl* LoadGameFn)(const char*, int);
void __cdecl hook_load_game(const char* name, int flag) {
    const std::string requested = name ? name : "";
    const bool main = GetCurrentThreadId() == main_thread;
    if (main) publish(BLSE_MSG_BEFORE_LOAD, requested);
    reinterpret_cast<LoadGameFn>(load_hook->original())(name, flag);
    if (!main) return;
    if (read_load_state() == 1) pending_load = requested;
    else publish(BLSE_MSG_LOAD_FAILED, fields(requested.c_str(), "the save does not exist"));
}

// Deleted saves: the file system's DeleteFileA and remove, patched in its import table.
typedef BOOL (WINAPI* DeleteFileAFn)(LPCSTR);
typedef int (__cdecl* RemoveFn)(const char*);
DeleteFileAFn original_delete = nullptr;
RemoveFn original_remove = nullptr;
void report_deleted(const char* path) {
    if (!path || GetCurrentThreadId() != main_thread) return;
    const std::size_t n = std::strlen(path);
    if (n < 5 || _stricmp(path + n - 4, ".sav") != 0) return;
    const char* file = path;
    for (const char* p = path; *p; ++p) if (*p == '\\' || *p == '/') file = p + 1;
    std::string name(file, std::strlen(file) - 4);
    publish(BLSE_MSG_SAVE_DELETED, name);
}
BOOL WINAPI hook_delete_file(LPCSTR path) {
    const BOOL ok = original_delete(path);
    if (ok) report_deleted(path);
    return ok;
}
int __cdecl hook_remove(const char* path) {
    const int r = original_remove(path);
    if (r == 0) report_deleted(path);
    return r;
}


int read_raw(const void* player, std::size_t field) {
    __try {
        return *reinterpret_cast<const volatile int*>(static_cast<const unsigned char*>(player) + local_data + field);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -3;
    }
}
}

SaveLoadResult install_saveload(const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    log_fn = log;
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    const auto engine = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"engine.dll"));
    if (!engine) return {false, "engine.dll is not loaded"};
    bus = &message_bus;
    main_thread = thread;
    targets_available = true; // entity reads are guarded; vampire.dll layout is part of the profile
    void* save_target = reinterpret_cast<void*>(engine + rva_save_slot);
    void* load_target = reinterpret_cast<void*>(engine + rva_load_game);
    // Each part on its own: a hook that does not match leaves the others working.
    bool saves = true, loads = true;
    if (!save_hook || !jumps_to(save_target, reinterpret_cast<void*>(&hook_save_slot))) {
        auto* h = new InlineHook();
        const HookResult r = h->install(save_target, save_prologue, sizeof(save_prologue), reinterpret_cast<void*>(&hook_save_slot));
        if (r == HookResult::installed) save_hook = h;
        else { delete h; saves = false; logf("save/load: saves are not reported (%s)", describe(r)); }
    }
    if (!load_hook || !jumps_to(load_target, reinterpret_cast<void*>(&hook_load_game))) {
        const std::uint32_t operand = static_cast<std::uint32_t>(engine + rva_saverestore);
        std::memcpy(load_prologue + 2, &operand, 4);
        auto* h = new InlineHook();
        const HookResult r = h->install(load_target, load_prologue, sizeof(load_prologue), reinterpret_cast<void*>(&hook_load_game));
        if (r == HookResult::installed) load_hook = h;
        else { delete h; loads = false; logf("save/load: loads are not reported (%s)", describe(r)); }
    }
    load_state = reinterpret_cast<const volatile int*>(engine + rva_load_state);
    find_picker = nullptr;
    if (HMODULE vampire = GetModuleHandleW(L"vampire.dll")) {
        void* code = reinterpret_cast<unsigned char*>(vampire) + rva_find_picker;
        if (code_is(code, picker_prologue, sizeof(picker_prologue))) find_picker = reinterpret_cast<FindPickerFn>(code);
        else logf("save/load: the picker target is unavailable (FindPickerEntity differs)");
    }
    if (!level_hooked) {
        level_hooked = true;
        if (!message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, on_level_shutdown, nullptr))
            logf("save/load: internal error: could not watch level shutdowns");
    }
    if (HMODULE fs = GetModuleHandleW(L"filesystem_stdio.dll")) {
        if (void* p = patch_import(fs, "KERNEL32.dll", "DeleteFileA", reinterpret_cast<void*>(&hook_delete_file), "deleted-save events"))
            original_delete = reinterpret_cast<DeleteFileAFn>(p);
        for (const char* crt : {"MSVCRT.dll", "MSVCR71.dll", "MSVCR70.dll"})
            if (void* p = patch_import(fs, crt, "remove", reinterpret_cast<void*>(&hook_remove), "deleted-save events")) original_remove = reinterpret_cast<RemoveFn>(p);
        if (!original_delete && !original_remove) logf("save/load: deleted saves are not reported (the file system's imports differ)");
    }
    if (!saves && !loads) return {true, "player targets and deleted-save events only (the save and load hooks do not match)"};
    return {true, "save, load and deleted-save events, player targets"};
}

namespace {
bool resolve_target_entity(TargetKind kind, const void* player, const void*& out_entity, int& out_index, std::uint32_t& out_handle) {
    out_entity = nullptr;
    out_index = 0;
    out_handle = 0xFFFFFFFFu;
    if (!player) return false;
    const void* e = nullptr;
    int index = 0;
    if (kind == TargetKind::picker) {
        if (!find_picker || GetCurrentThreadId() != main_thread) return false;
        e = call_find_picker(player);
        if (!e || e == player) return false;
        out_handle = entity_handle(e);
        index = static_cast<int>(out_handle & 0x1fff);
        // Not the world itself (walls, and static props, which are part of it), nor an entity BLSE cannot name.
        if (index <= 1 || entity_by_index(index) != e) return false;
    } else {
        index = read_raw(player, target_fields[static_cast<int>(kind)]);
        if (index <= 1 || index >= max_entities) return false; // 0 none/world, 1 the player
        e = entity_by_index(index);
        if (!e) return false;
        out_handle = entity_handle(e);
    }
    out_entity = e;
    out_index = index;
    return true;
}
}

bool player_target(TargetKind kind, TargetInfo& out) {
    if (!targets_available || !world_level_running()) return false;
    const void* player = entity_by_index(1);
    const void* e = nullptr;
    int index = 0;
    std::uint32_t handle = 0xFFFFFFFFu;
    if (!resolve_target_entity(kind, player, e, index, handle)) return false;
    out.index = index;
    out.classname = entity_classname(e);
    out.name = entity_name(e);
    out.handle = handle;
    return !out.classname.empty();
}

std::string target_payload(const TargetInfo& t) {
    std::string s = t.classname;
    s.push_back('\0');
    s += t.name;
    s.push_back('\0');
    char number[16];
    sprintf_s(number, "%u", static_cast<unsigned>(t.handle));
    s += number;
    return s;
}

int player_stealth() {
    if (!targets_available || !world_level_running()) return -1;
    const void* player = entity_by_index(1);
    if (!player) return -1;
    const int v = read_raw(player, stealth_field);
    return v < 0 ? -1 : v;
}

int player_crouched() {
    if (!targets_available || !world_level_running()) return -1;
    const void* player = entity_by_index(1);
    if (!player) return -1;
    __try {
        return *(static_cast<const volatile unsigned char*>(player) + local_data + ducked_field) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

void saveload_tick() {
    if (!targets_available || !bus || GetCurrentThreadId() != main_thread || !world_level_running()) return;
    // Only poll stealth / targets (especially FindPickerEntity's 3D raycast) when a mod actually subscribes.
    const bool watch_stealth = bus->subscriber_count(BLSE_MSG_STEALTH_CHANGED) > 0;
    bool watch_target[3] = {
        bus->subscriber_count(target_topics[0]) > 0,
        bus->subscriber_count(target_topics[1]) > 0,
        bus->subscriber_count(target_topics[2]) > 0,
    };
    if (!watch_stealth) last_stealth = -1;
    for (int k = 0; k < 3; ++k) if (!watch_target[k]) last_targets[k] = LastTarget();
    if (!watch_stealth && !watch_target[0] && !watch_target[1] && !watch_target[2]) return;

    const void* player = entity_by_index(1);
    if (!player) return;

    if (watch_stealth) {
        // The stealth level (not the meter, which changes constantly): published when it changes.
        const int raw = read_raw(player, stealth_field);
        const int stealth = raw < 0 ? -1 : raw;
        const int level = stealth < 0 ? -1 : stealth >> 8;
        if (level >= 0 && last_stealth < 0) last_stealth = level; // the level's first reading: no change
        else if (level >= 0 && level != last_stealth) {
            char text[48];
            const int n = sprintf_s(text, "%d%c%d%c%d", last_stealth, 0, level, 0, stealth & 0xFF);
            last_stealth = level;
            if (n > 0) publish(BLSE_MSG_STEALTH_CHANGED, std::string(text, static_cast<std::size_t>(n)));
        }
    }
    for (int k = 0; k < 3; ++k) {
        if (!watch_target[k]) continue;
        const void* e = nullptr;
        int index = 0;
        std::uint32_t handle = 0xFFFFFFFFu;
        bool valid = resolve_target_entity(static_cast<TargetKind>(k), player, e, index, handle);
        if (!valid) handle = 0xFFFFFFFFu;
        // Skip string reads and allocations on every steady frame where the target handle hasn't changed.
        if (valid == last_targets[k].valid && handle == last_targets[k].handle) continue;
        TargetInfo t;
        if (valid) {
            t.index = index;
            t.classname = entity_classname(e);
            t.name = entity_name(e);
            t.handle = handle;
            if (t.classname.empty()) { valid = false; handle = 0xFFFFFFFFu; }
            if (valid == last_targets[k].valid && handle == last_targets[k].handle) continue;
        }
        last_targets[k].valid = valid;
        last_targets[k].handle = handle;
        publish(target_topics[k], valid ? target_payload(t) : std::string("\0\0", 2));
    }
}

void saveload_level_init(bool restored) {
    last_stealth = -1;
    for (auto& t : last_targets) t = LastTarget();
    if (pending_load.empty() || restored) return;
    // A level started that is not the save being restored: that load failed.
    const std::string name = pending_load;
    pending_load.clear();
    publish(BLSE_MSG_LOAD_FAILED, fields(name.c_str(), "the save could not be restored"));
}

void saveload_game_loaded(const char* map) {
    if (pending_load.empty()) return;
    const std::string name = pending_load;
    pending_load.clear();
    publish(BLSE_MSG_AFTER_LOAD, fields(name.c_str(), map));
}
}
