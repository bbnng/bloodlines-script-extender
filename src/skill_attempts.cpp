// Skill attempts taken over by mods: see skill_attempts.h.
#include "skill_attempts.h"
#include "blse_api.h"
#include "game_entities.h"
#include "inline_hook.h"
#include "models.h"
#include "module_check.h"
#include "python_module.h"
#include <intrin.h>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
namespace blse {
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t rva_begin = 0x167d70, rva_frame = 0x167e00, rva_end = 0x167fd0, rva_has_key = 0x224910, rva_roll = 0x20b090;
// CBasePlayer::PlayerUse: it ends the attempt when the player presses Use again (0x167b4d), and every frame
// when the lock's CanAttempt (slot 32) says no (0x1678f1: unlocked by something else, the lockpicks gone,
// another user). Only the first is the player's doing: "use" needs Use pressed in this frame.
constexpr std::uint32_t rva_player_use = 0x167850, rva_player_use_end = 0x167c53;
constexpr std::size_t player_buttons_pressed = 0x208c; // m_afButtonPressed (datadesc)
constexpr int in_use = 0x20;                           // IN_USE
// push esi; mov esi,[esp+8]; push edi; mov edi,ecx
const unsigned char begin_prologue[8] = {0x56, 0x8B, 0x74, 0x24, 0x08, 0x57, 0x8B, 0xF9};
// sub esp,34h; push ebx; push esi; push edi; mov edi,ecx
const unsigned char frame_prologue[8] = {0x83, 0xEC, 0x34, 0x53, 0x56, 0x57, 0x8B, 0xF9};
// push ebx; mov ebx,ecx; push esi; mov eax,[ebx+1040h]
const unsigned char end_prologue[10] = {0x53, 0x8B, 0xD9, 0x56, 0x8B, 0x83, 0x40, 0x10, 0x00, 0x00};
// mov eax,[ecx+810h]; test eax,eax
const unsigned char has_key_prologue[8] = {0x8B, 0x81, 0x10, 0x08, 0x00, 0x00, 0x85, 0xC0};
// push ecx; mov eax,[gpGlobals]
const unsigned char roll_prologue[2] = {0x51, 0xA1};
constexpr std::size_t off_difficulty = 0x77c, off_roll = 0x780, off_skill = 0x784, off_attempts = 0x78c,
                      off_key = 0x810, off_requires_key = 0x815, off_model = 0x388, player_skill_target = 0x1040;
constexpr int slot_roll = 267, slot_botch = 269, slot_success = 270, slot_fail = 271;
// The vtables of the lock classes (CBaseLockableEnt: the key fields): CPropDoorknob, CPropPadlock,
// CPropDoorknobElectronic, CItemContainerLock. The other skill entities (prop_hacking, prop_keypad,
// terminals) have no key.
constexpr std::uint32_t rva_lock_vtables[4] = {0x48c364, 0x48c89c, 0x48cdd4, 0x48d30c};

MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
InlineHook begin_hook, frame_hook, end_hook;
void* roll_fn = nullptr;       // the roll: every skill entity's vtable slot 267 leads here (through a jmp stub)
const void* lock_vtables[4] = {};
void* has_key_fn = nullptr;
void* end_fn = nullptr;        // EndSkillAttempt (hooked: the call goes through the detour)
const unsigned char* player_use_begin = nullptr;
const unsigned char* player_use_end = nullptr;
bool available = false;
bool unavailable = false; // the hooks were tried and do not fit this build
bool subscribed = false;
SkillTakers takers;
std::string (*owner_namer)(Owner) = nullptr;

// The player's attempt a mod holds.
std::uint32_t taken_entity = 0;  // handle; 0 = none
Owner taken_owner = 0;
const char* ending_reason = nullptr; // set by skill_result while it ends the attempt

void logf(const char* format, ...) {
    if (!log_fn) return;
    char line[300];
    va_list args;
    va_start(args, format);
    vsnprintf_s(line, sizeof(line), _TRUNCATE, format, args);
    va_end(args);
    log_fn(line);
}

bool prologue_is(const void* code, const unsigned char* expected, std::size_t size) {
    __try { return std::memcmp(code, expected, size) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int read_int(const void* base, std::size_t offset) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(base) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
std::uint32_t read_u32(const void* base, std::size_t offset) { return static_cast<std::uint32_t>(read_int(base, offset)); }
unsigned char read_byte(const void* base, std::size_t offset) {
    __try { return *(static_cast<const unsigned char*>(base) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool write_int(void* base, std::size_t offset, int value) {
    __try { *reinterpret_cast<int*>(static_cast<unsigned char*>(base) + offset) = value; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// A string_t field (a char pointer) as text, up to 255 characters; "" if unreadable.
void read_string_field(const void* base, std::size_t offset, char (&out)[256]) {
    out[0] = 0;
    __try {
        const char* p = *reinterpret_cast<const char* const*>(static_cast<const unsigned char*>(base) + offset);
        if (!p) return;
        std::size_t i = 0;
        for (; i < sizeof(out) - 1 && p[i]; ++i) out[i] = p[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
}
void* vtable_slot(const void* object, int slot) {
    __try { return (*reinterpret_cast<void* const* const*>(object))[slot]; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool is_skill_entity(const void* entity) {
    if (!entity || !roll_fn) return false;
    const void* slot = vtable_slot(entity, slot_roll);
    return slot && jump_target(slot) == roll_fn;
}
bool is_lock(const void* entity) {
    if (!entity) return false;
    const void* vtable = reinterpret_cast<const void*>(read_u32(entity, 0));
    for (const void* v : lock_vtables)
        if (v && vtable == v) return true;
    return false;
}
const void* player() { return entity_by_index(1); }

typedef char (__fastcall* HasKeyFn)(const void*, void*, const void*);
bool has_key(const void* entity, const void* who) {
    if (!has_key_fn || !entity || !who || !is_lock(entity)) return false;
    __try { return reinterpret_cast<HasKeyFn>(has_key_fn)(entity, nullptr, who) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
typedef void (__fastcall* ResultFn)(void*, void*, void*);
bool call_result(void* entity, int slot, void* who) {
    void* fn = vtable_slot(entity, slot);
    if (!fn || !is_code(fn)) return false;
    __try { reinterpret_cast<ResultFn>(fn)(entity, nullptr, who); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
typedef void (__fastcall* EndFn)(void*, void*);
bool call_end(void* who) {
    if (!end_fn || !who) return false;
    __try { reinterpret_cast<EndFn>(end_fn)(who, nullptr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

std::string owner_name(Owner owner) {
    if (owner == python_owner) return "python";
    if (owner_namer) {
        try { return owner_namer(owner); } catch (...) {}
    }
    return "";
}

void add(std::string& s, const std::string& field, bool last = false) {
    s += field;
    if (!last) s.push_back('\0');
}

void publish(const char* topic, const std::string& payload) {
    if (!bus || !bus->subscriber_count(topic)) return;
    try {
        InternalsScope internals; // Python gets it at the next safe point (the game is mid-update)
        bus->publish(topic, payload.data(), payload.size());
    } catch (...) {}
}

void fill_info(const void* e, SkillInfo& out) {
    char text[256];
    out.handle = entity_handle(e);
    out.classname = entity_classname(e);
    out.name = entity_name(e);
    read_string_field(e, off_model, text);
    out.model = text;
    const bool lock = is_lock(e);
    text[0] = 0;
    if (lock) read_string_field(e, off_key, text);
    out.key = text;
    out.difficulty = read_int(e, off_difficulty);
    out.roll = read_int(e, off_roll);
    out.skill = read_int(e, off_skill);
    out.attempts = read_int(e, off_attempts);
    out.locked = out.roll < 3;
    out.requires_key = lock && read_byte(e, off_requires_key) != 0;
    const void* p = player();
    out.has_key = !out.key.empty() && has_key(e, p);
    out.active = p && read_u32(p, player_skill_target) == out.handle && out.handle != 0xFFFFFFFFu;
    out.taken = out.active && taken_entity == out.handle;
    out.taken_by = out.taken ? owner_name(taken_owner) : std::string();
}

std::string attempt_payload(const SkillInfo& i) {
    std::string s;
    char number[16];
    sprintf_s(number, "%u", static_cast<unsigned>(i.handle));
    add(s, number);
    add(s, i.classname);
    add(s, i.name);
    add(s, i.model);
    add(s, std::to_string(i.skill));
    add(s, std::to_string(i.difficulty));
    add(s, i.taken_by, true);
    return s;
}

// CBasePlayer::BeginSkillAttempt(ent)
typedef int (__fastcall* BeginFn)(void*, void*, void*);
int __fastcall hook_begin(void* self, void* edx, void* ent) {
    const auto original = reinterpret_cast<BeginFn>(begin_hook.original());
    Owner owner = 0;
    bool take = false;
    try {
        take = GetCurrentThreadId() == main_thread && takers.active() && self == player() && is_skill_entity(ent) &&
               takers.find(entity_classname(ent), owner) && read_int(ent, off_roll) < 3 && !has_key(ent, self);
    } catch (...) { take = false; }
    const int r = original(self, edx, ent);
    if (!take) return r;
    const std::uint32_t handle = entity_handle(ent);
    if (handle == 0xFFFFFFFFu || read_u32(self, player_skill_target) != handle) return r; // the game refused it
    taken_entity = handle;
    taken_owner = owner;
    try {
        SkillInfo info;
        fill_info(ent, info);
        logf("skill attempts: %s \"%s\" (difficulty %d) taken by %s", info.classname.c_str(), info.name.c_str(), info.difficulty,
             info.taken_by.empty() ? "a plugin" : info.taken_by.c_str());
        publish(BLSE_MSG_SKILL_ATTEMPT, attempt_payload(info));
    } catch (...) {}
    return r;
}

// The player's per-frame attempt update: skipped while a mod holds the attempt.
typedef void (__fastcall* FrameFn)(void*, void*);
void __fastcall hook_frame(void* self, void* edx) {
    if (taken_entity) {
        if (read_u32(self, player_skill_target) == taken_entity) return;
        taken_entity = 0; // the player's attempt changed without an end (should not happen)
    }
    reinterpret_cast<FrameFn>(frame_hook.original())(self, edx);
}

// CBasePlayer::EndSkillAttempt()
typedef void (__fastcall* EndHookFn)(void*, void*);
void __fastcall hook_end(void* self, void* edx) {
    const auto* caller = static_cast<const unsigned char*>(_ReturnAddress());
    const bool from_player_use = player_use_begin && caller >= player_use_begin && caller < player_use_end;
    const bool use_pressed = from_player_use && (read_int(self, player_buttons_pressed) & in_use) != 0;
    std::uint32_t ended = 0;
    if (taken_entity && read_u32(self, player_skill_target) == taken_entity) ended = taken_entity;
    if (ended) taken_entity = 0; // before the call: the game may start something new inside it
    reinterpret_cast<EndHookFn>(end_hook.original())(self, edx);
    if (!ended) return;
    try {
        char number[16];
        sprintf_s(number, "%u", static_cast<unsigned>(ended));
        std::string s;
        add(s, number);
        add(s, skill_end_reason(ending_reason, from_player_use, use_pressed), true);
        publish(BLSE_MSG_SKILL_ATTEMPT_END, s);
    } catch (...) {}
}

void on_level_end(const char*, const void*, std::size_t, void*) {
    if (!taken_entity) return;
    const std::uint32_t ended = taken_entity;
    taken_entity = 0;
    try {
        char number[16];
        sprintf_s(number, "%u", static_cast<unsigned>(ended));
        std::string s;
        add(s, number);
        add(s, "game", true);
        publish(BLSE_MSG_SKILL_ATTEMPT_END, s);
    } catch (...) {}
}

bool valid_class_name(const std::string& n) {
    if (n == "*") return true;
    if (n.empty() || n.size() > 63) return false;
    for (char c : n)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return false;
    return true;
}
bool same_name(const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) == 0; }
}

const char* skill_end_reason(const char* result, bool from_player_use, bool use_pressed) {
    if (result) return result;
    return from_player_use && use_pressed ? "use" : "game";
}

const void* jump_target(const void* code) {
    const unsigned char* p = static_cast<const unsigned char*>(code);
    for (int hops = 0; p && hops < 4; ++hops) {
        __try {
            if (p[0] != 0xE9) return p;
            std::int32_t rel;
            std::memcpy(&rel, p + 1, sizeof(rel));
            p = p + 5 + rel;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return p; }
    }
    return p;
}

void SkillTakers::set(Owner owner, const std::vector<std::string>& classes) {
    for (auto it = takers_.begin(); it != takers_.end(); ++it) {
        if (it->owner != owner) continue;
        if (classes.empty()) takers_.erase(it);
        else it->classes = classes;
        return;
    }
    if (!classes.empty()) takers_.push_back({owner, classes});
}

bool SkillTakers::find(const std::string& classname, Owner& owner) const {
    for (const auto& t : takers_)
        for (const auto& c : t.classes)
            if (c == "*" || same_name(c, classname)) { owner = t.owner; return true; }
    return false;
}

std::vector<std::string> SkillTakers::classes_of(Owner owner) const {
    for (const auto& t : takers_)
        if (t.owner == owner) return t.classes;
    return {};
}

std::vector<std::string> split_class_list(const char* text) {
    std::vector<std::string> out;
    if (!text) return out;
    std::string cur;
    for (const char* p = text;; ++p) {
        if (*p == ',' || *p == 0) {
            std::size_t a = cur.find_first_not_of(" \t"), b = cur.find_last_not_of(" \t");
            if (a != std::string::npos) out.push_back(cur.substr(a, b - a + 1));
            cur.clear();
            if (!*p) break;
        } else cur.push_back(*p);
    }
    return out;
}

bool skill_attempts_available() { return available; }

bool take_skill_attempts(Owner owner, const std::vector<std::string>& classes, std::string* why) {
    // Rules may come before the hooks are installed (plugins load and scripts run before vampire.dll's
    // hooks): they are kept and apply once the hooks are in. Refused only when the build is known not to fit.
    if (unavailable) { if (why) *why = "not available for this game build"; return false; }
    if (main_thread && GetCurrentThreadId() != main_thread) { if (why) *why = "not on the main thread"; return false; }
    for (const auto& c : classes)
        if (!valid_class_name(c)) { if (why) *why = "a class name must be 1-63 characters of a-z 0-9 _, or *"; return false; }
    takers.set(owner, classes);
    return true;
}

std::vector<std::string> taken_skill_classes(Owner owner) { return takers.classes_of(owner); }

void skill_attempts_remove_owner(Owner owner) {
    takers.remove_owner(owner);
    if (!taken_entity || taken_owner != owner || GetCurrentThreadId() != main_thread) return;
    // Its attempt ends without a result (the game's own end: weapon back, player free).
    void* p = const_cast<void*>(player());
    if (p && read_u32(p, player_skill_target) == taken_entity) {
        ending_reason = "cancel";
        call_end(p);
        ending_reason = nullptr;
    }
    taken_entity = 0;
}

bool skill_info(std::uint32_t ref, SkillInfo& out) {
    if (!available || GetCurrentThreadId() != main_thread) return false;
    const void* e = entity_from_ref(ref);
    if (!is_skill_entity(e)) return false;
    try { fill_info(e, out); } catch (...) { return false; }
    return true;
}

int skill_result(std::uint32_t ref, const char* result, std::string* why) {
    if (!available) { if (why) *why = "not available for this game build"; return 0; }
    if (GetCurrentThreadId() != main_thread) { if (why) *why = "not on the main thread"; return 0; }
    void* e = const_cast<void*>(entity_from_ref(ref));
    if (!is_skill_entity(e)) { if (why) *why = "not a lock (skill entity)"; return 0; }
    const char* r = result ? result : "";
    int slot = 0, roll = 0;
    if (!std::strcmp(r, "success")) { slot = slot_success; roll = 3; }
    else if (!std::strcmp(r, "fail")) { slot = slot_fail; roll = 1; }
    else if (!std::strcmp(r, "botch")) { slot = slot_botch; roll = 0; }
    else if (std::strcmp(r, "cancel")) { if (why) *why = "result must be 'success', 'fail', 'botch' or 'cancel'"; return 0; }
    void* p = const_cast<void*>(player());
    if (slot) {
        if (!p) { if (why) *why = "no player (no level running)"; return 0; }
        if (!write_int(e, off_roll, roll) || !call_result(e, slot, p)) { if (why) *why = "the game's result handler failed"; return 0; }
    }
    const std::uint32_t handle = entity_handle(e);
    if (p && handle != 0xFFFFFFFFu && read_u32(p, player_skill_target) == handle) {
        ending_reason = r;
        call_end(p);
        ending_reason = nullptr;
    }
    return 1;
}

std::uint32_t taken_skill_attempt() { return taken_entity; }
void set_skill_owner_namer(std::string (*namer)(Owner)) { owner_namer = namer; }

SkillAttemptsResult install_skill_attempts(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    log_fn = log;
    bus = &message_bus;
    main_thread = thread;
    available = false;
    if (!profile || std::strcmp(profile, supported_profile)) { unavailable = true; return {false, "not available for this game build (needs a recognized build profile)"}; }
    if (!vampire) return {false, "vampire.dll is not loaded"};
    auto* base = reinterpret_cast<unsigned char*>(vampire);
    struct Check { std::uint32_t rva; const unsigned char* bytes; std::size_t size; const char* what; };
    const Check checks[] = {
        {rva_has_key, has_key_prologue, sizeof(has_key_prologue), "HasKey"},
        {rva_roll, roll_prologue, sizeof(roll_prologue), "the skill roll"},
    };
    for (const auto& c : checks)
        if (!is_module_code(vampire, base + c.rva) || !prologue_is(base + c.rva, c.bytes, c.size)) {
            unavailable = true;
            logf("skill attempts: %s does not match this build", c.what);
            return {false, "game code differs (see the line above)"};
        }
    has_key_fn = base + rva_has_key;
    roll_fn = base + rva_roll;
    for (int i = 0; i < 4; ++i) {
        const void* vtable = base + rva_lock_vtables[i];
        const void* slot = nullptr;
        if (module_contains(vampire, vtable)) slot = vtable_slot(&vtable, slot_roll);
        if (!slot || jump_target(slot) != roll_fn) {
            unavailable = true;
            roll_fn = nullptr;
            logf("skill attempts: the lock classes (vtable %d) do not match this build", i);
            return {false, "game code differs (see the line above)"};
        }
        lock_vtables[i] = vtable;
    }
    struct Spec { InlineHook* hook; std::uint32_t rva; const unsigned char* prologue; std::size_t size; void* detour; const char* what; };
    const Spec specs[] = {
        {&begin_hook, rva_begin, begin_prologue, sizeof(begin_prologue), reinterpret_cast<void*>(&hook_begin), "BeginSkillAttempt"},
        {&frame_hook, rva_frame, frame_prologue, sizeof(frame_prologue), reinterpret_cast<void*>(&hook_frame), "the attempt's frame update"},
        {&end_hook, rva_end, end_prologue, sizeof(end_prologue), reinterpret_cast<void*>(&hook_end), "EndSkillAttempt"},
    };
    for (const auto& s : specs) {
        void* target = base + s.rva;
        HookResult r = HookResult::bad_arguments;
        if (is_module_code(vampire, target)) r = s.hook->install(target, s.prologue, s.size, s.detour, internal_owner, "BLSE: skill attempts");
        if (r != HookResult::installed && r != HookResult::already_installed) {
            // All or nothing: a taken attempt needs all three.
            for (const auto& u : specs) u.hook->uninstall();
            unavailable = true;
            logf("skill attempts: %s: %s", s.what, describe(r));
            return {false, "a hook did not match this build (see the line above)"};
        }
    }
    end_fn = base + rva_end;
    player_use_begin = base + rva_player_use;
    player_use_end = base + rva_player_use_end;
    available = true;
    unavailable = false;
    if (!subscribed) {
        subscribed = true;
        message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, on_level_end, nullptr);
    }
    return {true, "lockpicking and other skill attempts can be taken by mods"};
}
}
