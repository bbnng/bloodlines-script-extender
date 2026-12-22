#include "stats.h"
#include "blse_api.h"
#include "inline_hook.h"
#include "module_check.h"
#include "plugin_guard.h"
#include "game_entities.h"
#include "disciplines.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <intrin.h>
namespace blse {
namespace {
constexpr std::uintptr_t preferred_base = 0x10000000; // vampire.dll's linked base; absolute addresses below assume it

// Profile vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd (vampire.dll c546f4de...). Every method
// starts by loading the scope-trace globals through vampire.dll's import table:
//   mov eax,[0x109f3680] (depth) ; mov edx,[0x109f3620] (stack)    -- or `push esi` second (SubBase)
struct Method { const char* name; std::size_t rva; int args; std::size_t stolen; };
const Method methods[] = {
    {"IncBase", 0x200d60, 1, 11}, // bool IncBase(int stat)
    {"DecBase", 0x200ea0, 1, 11}, // bool DecBase(int stat)
    {"AddBase", 0x200fc0, 2, 11}, // bool AddBase(int stat, int amount)
    {"SubBase", 0x201100, 2, 6},  // SubBase(int stat, int amount)
    {"SetBase", 0x2008e0, 2, 11}, // SetBase(int stat, int value)
};
constexpr int method_count = sizeof(methods) / sizeof(methods[0]);
const unsigned char prologue_long[11] = {0xA1, 0x80, 0x36, 0x9F, 0x10, 0x8B, 0x15, 0x20, 0x36, 0x9F, 0x10};
const unsigned char prologue_short[6] = {0xA1, 0x80, 0x36, 0x9F, 0x10, 0x56};
constexpr std::uintptr_t iat_depth = 0x109f3680, iat_stack = 0x109f3620;
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";

InlineHook hooks[method_count];
MessageBus* bus = nullptr;
DWORD main_thread = 0;
const ScopeEntry* const* scope_stack = nullptr; // vampire.dll import slots (point to the game's globals)
const int* const* scope_depth = nullptr;
bool reported_failure = false;
void (*log_fn)(const char*) = nullptr;

typedef std::uint32_t (__fastcall* Fn1)(void*, void*, int);
typedef std::uint32_t (__fastcall* Fn2)(void*, void*, int, int);

// Reads the game's current scope-trace stack and depth pointers (through vampire.dll's import slots).
void scope_pointers(const ScopeEntry*& stack, const int*& depth) {
    stack = nullptr;
    depth = nullptr;
    __try { stack = *scope_stack; depth = *scope_depth; } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// A change made by a native subscriber while another change is being delivered is queued and
// delivered after it (b0.5.37): subscribers see the changes in the order they happened.
struct Queued { const char* topic; std::string payload; };
std::vector<Queued>& queued() { static std::vector<Queued> v; return v; }
int publishing = 0;
const bool publishing_registered =
    register_fault_state([]() -> std::uintptr_t { return static_cast<std::uintptr_t>(publishing); },
                         [](std::uintptr_t v) { publishing = static_cast<int>(v); });
struct PublishingScope {
    PublishingScope() { ++publishing; }
    ~PublishingScope() { --publishing; }
};
void deliver_in_order(std::vector<Queued>& changes) {
    if (publishing) {
        for (auto& c : changes) queued().push_back(std::move(c));
        return;
    }
    PublishingScope scope;
    InternalsScope internals; // Python subscribers get these at the next safe point
    struct ClearQueue { ~ClearQueue() { queued().clear(); } } clear_queue; // also if a publish throws
    for (const auto& c : changes) bus->publish(c.topic, c.payload.data(), c.payload.size());
    // Delivered one at a time; a subscriber may queue more while it runs.
    for (std::size_t i = 0; i < queued().size(); ++i) {
        const Queued q = queued()[i];
        bus->publish(q.topic, q.payload.data(), q.payload.size());
    }
    queued().clear();
}

void publish_change(void* list, int method, int stat, int before, int after) {
    std::string cause, entity;
    const ScopeEntry* stack;
    const int* depth;
    scope_pointers(stack, depth);
    read_cause(stack, depth, 4, cause, entity);
    char name[64];
    if (!read_stat_name(list, stat, name)) name[0] = 0;
    // Payload: owner entity index, stat index, old, new, method, cause, entity name of the innermost
    // cause, stat name.
    std::string p;
    for (int number : {stat_owner_index(list), stat, before, after}) p.append(std::to_string(number)).push_back('\0');
    p.append(methods[method].name).push_back('\0');
    p.append(cause).push_back('\0');
    p.append(entity).push_back('\0');
    p.append(name);
    // The Discipline event (below) is worked out now too: when it is delivered later, the owner may differ.
    std::vector<Queued> changes;
    changes.push_back({BLSE_MSG_STAT_CHANGE, std::move(p)});
    // Disciplines are the ActiveDisciplines stats (active_potence, ...): 0 -> level is an
    // activation, level -> 0 the end.
    const char* topic = nullptr;
    std::string discipline;
    int level = 0;
    if (discipline_event(name, before, after, topic, discipline, level) && bus->subscriber_count(topic)) {
        // Payload: owner classname, owner targetname, owner entity index, Discipline, level.
        const int index = stat_owner_index(list);
        const void* owner = stat_list_owner(list, index); // null unless the index really is this list's character
        std::string d = entity_classname(owner);
        d.push_back('\0');
        d.append(entity_name(owner)).push_back('\0');
        d.append(std::to_string(index)).push_back('\0');
        d.append(discipline).push_back('\0');
        d.append(std::to_string(level));
        changes.push_back({topic, std::move(d)});
    }
    deliver_in_order(changes);
}

// Every character's stat lists are filled with their defaults when the character is created
// (CVStatList_t::Init, about 80 values per NPC, thousands per level load). That is setup, not a
// change, and is not reported.
bool initializing() {
    const ScopeEntry* stack;
    const int* depth;
    scope_pointers(stack, depth);
    return innermost_is(stack, depth, "CVStatList_t::Init");
}

bool wanted() {
    return bus && GetCurrentThreadId() == main_thread &&
           (bus->subscriber_count(BLSE_MSG_STAT_CHANGE) || bus->subscriber_count(BLSE_MSG_DISCIPLINE_ACTIVATED) ||
            bus->subscriber_count(BLSE_MSG_DISCIPLINE_ENDED)) &&
           !initializing();
}

// The methods call each other (SubBase adds a negative amount through AddBase). Only the outermost
// call for a list and stat reports, so each change is published once. Main thread only.
struct Active { const void* list; int stat; };
Active active[16];
int active_depth = 0;
const bool active_registered =
    register_fault_state([]() -> std::uintptr_t { return static_cast<std::uintptr_t>(active_depth); },
                         [](std::uintptr_t v) { active_depth = static_cast<int>(v); });
bool nested(const void* list, int stat) {
    for (int i = 0; i < active_depth; ++i) if (active[i].list == list && active[i].stat == stat) return true;
    return false;
}
struct ActiveScope {
    bool pushed = false;
    ActiveScope(const void* list, int stat) { if (list && active_depth < 16) { active[active_depth++] = {list, stat}; pushed = true; } }
    ~ActiveScope() { if (pushed) --active_depth; }
};

template <int M> std::uint32_t __fastcall hook1(void* self, void* edx, int stat) {
    int before = 0, after = 0;
    const bool watch = wanted() && !nested(self, stat) && read_stat(self, stat, before);
    if (!watch) return reinterpret_cast<Fn1>(hooks[M].original())(self, edx, stat);
    std::uint32_t r;
    {
        // Open only around the game's call: changes made by subscribers below are reported too.
        ActiveScope scope(self, stat);
        r = reinterpret_cast<Fn1>(hooks[M].original())(self, edx, stat);
    }
    if (read_stat(self, stat, after) && after != before) {
        try { publish_change(self, M, stat, before, after); }
        catch (...) { if (!reported_failure && log_fn) log_fn("stats: a subscriber threw a C++ exception (further reports suppressed)"); reported_failure = true; }
    }
    return r;
}

// Discipline control (disciplines.h). While an allowed activation with a changed blood cost runs,
// its cost factor is here; the blood cost it triggers (a nested AddBase from CVStatAction_t::Apply)
// is scaled. Main thread only; restored after a caught plugin crash.
constexpr int add_base = 2;
float activation_cost = -1.0f; // < 0: no activation with a changed cost is running
const bool cost_registered = register_fault_state(
    []() -> std::uintptr_t { std::uint32_t v; std::memcpy(&v, &activation_cost, 4); return v; },
    [](std::uintptr_t v) { const std::uint32_t bits = static_cast<std::uint32_t>(v); std::memcpy(&activation_cost, &bits, 4); });
struct CostScope {
    float previous;
    explicit CostScope(float cost) : previous(activation_cost) { if (cost >= 0.0f) activation_cost = cost; }
    ~CostScope() { activation_cost = previous; }
};

bool in_stat_action() {
    const ScopeEntry* stack;
    const int* depth;
    scope_pointers(stack, depth);
    return innermost_is(stack, depth, "CVStatAction_t::Apply");
}

// The game shows HUD notice 56 "Need More Blood" (Infobar_Strings in vdata/system/strings.txt) for a
// failed activation. vampire.dll sends Infobar notices with a cdecl function at rva 0x1cebc0:
// void SendInfobar(player, int index, int value) -> user message InfoBarCtrl. After BLSE blocks an
// activation, the next notice 56 within a second is not sent (the mod can explain the block itself).
constexpr std::size_t rva_send_infobar = 0x1cebc0;
const unsigned char send_infobar_prologue[8] = {0x83, 0xEC, 0x2C, 0x56, 0x8B, 0x74, 0x24, 0x34}; // sub esp,2Ch; push esi; mov esi,[esp+34h]
constexpr int notice_humanity_loss = 12;
constexpr int notice_humanity_gain = 13;
constexpr int notice_need_lockpick = 15;
constexpr int notice_lockpick_skill_low = 24;
constexpr int notice_need_more_blood = 56;
constexpr int notice_lockpick_succeeded = 75;
InlineHook infobar_hook;
std::uintptr_t vampire_base = 0;
DWORD blocked_at = 0;
bool block_pending = false;
bool logged_suppression = false;
typedef void (__cdecl* SendInfobarFn)(void*, int, int);

void __cdecl hook_send_infobar(void* player, int index, int value) {
    if (index == notice_need_more_blood && block_pending && GetCurrentThreadId() == main_thread) {
        block_pending = false;
        if (GetTickCount() - blocked_at < 1000) {
            if (!logged_suppression && log_fn) {
                char line[160];
                sprintf_s(line, "disciplines: hid the game's \"Need More Blood\" notice after a blocked activation (sent from vampire.dll+0x%x)",
                          static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - vampire_base));
                log_fn(line);
                logged_suppression = true;
            }
            return;
        }
    }
    if ((index == notice_humanity_loss || index == notice_humanity_gain) &&
        bus && GetCurrentThreadId() == main_thread &&
        bus->subscriber_count("blse.humanity_event") > 0) {
        const char* kind = (index == notice_humanity_loss) ? "loss" : "gain";
        try {
            InternalsScope internals;
            bus->publish("blse.humanity_event", kind, std::strlen(kind));
        } catch (...) {}
    }
    if (index == notice_need_lockpick &&
        bus && GetCurrentThreadId() == main_thread &&
        bus->subscriber_count("blse.need_lockpick") > 0) {
        try {
            InternalsScope internals;
            bus->publish("blse.need_lockpick", "1", 1);
        } catch (...) {}
    }
    if ((index == notice_need_lockpick || index == notice_lockpick_skill_low || index == notice_lockpick_succeeded) &&
        bus && GetCurrentThreadId() == main_thread &&
        bus->subscriber_count("blse.lockpick_event") > 0) {
        const char* kind = (index == notice_need_lockpick) ? "need_lockpick"
                         : (index == notice_lockpick_skill_low) ? "skill_low"
                         : "succeeded";
        std::string payload = kind;
        payload.push_back('\0');
        payload.append(std::to_string(value));
        try {
            InternalsScope internals;
            bus->publish("blse.lockpick_event", payload.data(), payload.size());
        } catch (...) {}
    }
    if (bus && GetCurrentThreadId() == main_thread &&
        bus->subscriber_count("blse.infobar_event") > 0) {
        std::string payload = std::to_string(index);
        payload.push_back('\0');
        payload.append(std::to_string(value));
        try {
            InternalsScope internals;
            bus->publish("blse.infobar_event", payload.data(), payload.size());
        } catch (...) {}
    }
    reinterpret_cast<SendInfobarFn>(infobar_hook.original())(player, index, value);
}

void publish_blocked(const DisciplineRequest& q) {
    blocked_at = GetTickCount();
    block_pending = true;
    if (!bus->subscriber_count(BLSE_MSG_DISCIPLINE_BLOCKED)) return;
    std::string d = q.owner_class;
    d.push_back('\0');
    d.append(q.owner_name).push_back('\0');
    d.append(std::to_string(q.owner_index)).push_back('\0');
    d.append(q.discipline).push_back('\0');
    d.append(std::to_string(q.level));
    InternalsScope internals;
    bus->publish(BLSE_MSG_DISCIPLINE_BLOCKED, d.data(), d.size());
}

// For AddBase: decides a Discipline activation (returns false to block) and scales the blood cost
// of one that is running. `cost` receives the factor for an allowed activation (-1 if unchanged).
bool control_discipline(void* list, int stat, int& value, float& cost) {
    cost = -1.0f;
    if (!bus || GetCurrentThreadId() != main_thread) return true;
    char name[64];
    if (value < 0) {
        if (activation_cost >= 0.0f && in_stat_action() && read_stat_name(list, stat, name) && !std::strcmp(name, "bloodpool"))
            value = scale_cost(value, activation_cost);
        return true;
    }
    int current = 0;
    if (value <= 0 || !discipline_control_active() || !read_stat_name(list, stat, name) || std::strncmp(name, "active_", 7) != 0 ||
        !name[7] || !read_stat(list, stat, current) || current != 0)
        return true;
    DisciplineRequest q;
    q.owner_index = stat_owner_index(list);
    const void* owner = stat_list_owner(list, q.owner_index);
    q.owner_class = entity_classname(owner);
    q.owner_name = entity_name(owner);
    q.discipline = name + 7;
    q.level = value;
    float factor = 1.0f;
    if (!decide_activation(q, factor)) {
        publish_blocked(q);
        return false;
    }
    if (factor != 1.0f) cost = factor;
    return true;
}

template <int M> std::uint32_t __fastcall hook2(void* self, void* edx, int stat, int value) {
    float cost = -1.0f;
    if (M == add_base && (activation_cost >= 0.0f || discipline_control_active())) {
        bool allow = true;
        try { allow = control_discipline(self, stat, value, cost); }
        catch (...) { if (!reported_failure && log_fn) log_fn("stats: a Discipline filter threw a C++ exception (further reports suppressed)"); reported_failure = true; }
        if (!allow) return 0; // blocked: the game's call (the effect and its blood cost) does not run
    }
    int before = 0, after = 0;
    const bool watch = wanted() && !nested(self, stat) && read_stat(self, stat, before);
    if (!watch && cost < 0.0f) return reinterpret_cast<Fn2>(hooks[M].original())(self, edx, stat, value);
    CostScope cost_scope(cost);
    std::uint32_t r;
    {
        // Open only around the game's call: changes made by subscribers below are reported too.
        ActiveScope scope(watch ? self : nullptr, stat);
        r = reinterpret_cast<Fn2>(hooks[M].original())(self, edx, stat, value);
    }
    if (watch && read_stat(self, stat, after) && after != before) {
        try { publish_change(self, M, stat, before, after); }
        catch (...) { if (!reported_failure && log_fn) log_fn("stats: a subscriber threw a C++ exception (further reports suppressed)"); reported_failure = true; }
    }
    return r;
}

void* const detours[method_count] = {
    reinterpret_cast<void*>(hook1<0>), reinterpret_cast<void*>(hook1<1>), reinterpret_cast<void*>(hook2<2>),
    reinterpret_cast<void*>(hook2<3>), reinterpret_cast<void*>(hook2<4>),
};

void relocate(unsigned char* bytes, std::size_t at, std::uintptr_t delta) {
    std::uint32_t v;
    std::memcpy(&v, bytes + at, 4);
    v += static_cast<std::uint32_t>(delta);
    std::memcpy(bytes + at, &v, 4);
}
}

void read_cause(const ScopeEntry* stack, const int* depth, int count, std::string& cause, std::string& entity) {
    cause.clear();
    entity.clear();
    if (!stack || !depth) return;
    const char* names[8] = {};
    const char* innermost_entity = nullptr;
    int got = 0;
    __try {
        int d = *depth;
        if (d < 0 || d > 4096) d = 0;
        for (int i = d - 1; i >= 0 && got < count && got < 8; --i) {
            names[got++] = stack[i].function;
            if (got == 1) innermost_entity = stack[i].entity;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        got = 0;
    }
    for (int i = 0; i < got; ++i) {
        char buf[128] = {};
        __try {
            if (names[i]) for (std::size_t k = 0; k < sizeof(buf) - 1 && names[i][k]; ++k) buf[k] = names[i][k];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            buf[0] = 0;
        }
        if (!buf[0]) continue;
        if (!cause.empty()) cause += " < ";
        cause += buf;
    }
    char ent[128] = {};
    __try {
        if (innermost_entity) for (std::size_t k = 0; k < sizeof(ent) - 1 && innermost_entity[k]; ++k) ent[k] = innermost_entity[k];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ent[0] = 0;
    }
    entity = ent;
}

bool discipline_event(const char* stat_name, int before, int after, const char*& topic, std::string& discipline, int& level) {
    if (!stat_name || std::strncmp(stat_name, "active_", 7) != 0 || !stat_name[7] || (before > 0) == (after > 0)) return false;
    topic = after > 0 ? BLSE_MSG_DISCIPLINE_ACTIVATED : BLSE_MSG_DISCIPLINE_ENDED;
    discipline = stat_name + 7;
    level = after > 0 ? after : before;
    return true;
}

bool innermost_is(const ScopeEntry* stack, const int* depth, const char* function) {
    if (!stack || !depth || !function) return false;
    __try {
        const int d = *depth;
        if (d <= 0 || d > 4096) return false;
        const char* name = stack[d - 1].function;
        if (!name) return false;
        std::size_t k = 0;
        for (; function[k]; ++k) if (name[k] != function[k]) return false;
        return name[k] == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_stat_name(const void* list, int index, char (&name)[64]) {
    name[0] = 0;
    if (!list || index < 0) return false;
    __try {
        const auto* p = static_cast<const unsigned char*>(list);
        const auto* info = *reinterpret_cast<const unsigned char* const*>(p + 0xc);
        if (!info || index >= *reinterpret_cast<const int*>(info + 4)) return false;
        const auto* entries = *reinterpret_cast<const unsigned char* const*>(info + 8);
        const char* s = *reinterpret_cast<const char* const*>(entries + index * 0x13c + 0x18);
        if (!s) return false;
        std::size_t k = 0;
        for (; k < sizeof(name) - 1 && s[k]; ++k) name[k] = s[k];
        name[k] = 0;
        return k > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        name[0] = 0;
        return false;
    }
}

bool read_stat(const void* list, int index, int& value) {
    if (!list || index < 0) return false;
    __try {
        const auto* p = static_cast<const unsigned char*>(list);
        const int count = *reinterpret_cast<const int*>(p + 4);
        if (index >= count) return false;
        const int* const* values = *reinterpret_cast<const int* const* const*>(p + 8);
        value = (*values)[index];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int stat_owner_index(const void* list) {
    if (!list) return -1;
    __try {
        const auto* owner = *static_cast<const unsigned char* const*>(list);
        return owner ? *reinterpret_cast<const int*>(owner + 0x1c) : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

StatsResult install_stats(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    auto* base = reinterpret_cast<unsigned char*>(vampire);
    const std::uintptr_t delta = reinterpret_cast<std::uintptr_t>(base) - preferred_base;
    // Install all or nothing: a partial set would report some changes and silently miss others.
    for (int i = 0; i < method_count; ++i) {
        unsigned char expected[11];
        const unsigned char* source = methods[i].stolen == 11 ? prologue_long : prologue_short;
        std::memcpy(expected, source, methods[i].stolen);
        relocate(expected, 1, delta);
        if (methods[i].stolen == 11) relocate(expected, 7, delta);
        void* target = base + methods[i].rva;
        if (!is_module_code(vampire, target)) return {false, "stat method address is not code in vampire.dll"};
        __try {
            if (std::memcmp(target, expected, methods[i].stolen) != 0 && static_cast<unsigned char*>(target)[0] != 0xE9)
                return {false, "stat method bytes differ from the analyzed build"};
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return {false, "stat method unreadable"};
        }
    }
    for (int i = 0; i < method_count; ++i) {
        unsigned char expected[11];
        const unsigned char* source = methods[i].stolen == 11 ? prologue_long : prologue_short;
        std::memcpy(expected, source, methods[i].stolen);
        relocate(expected, 1, delta);
        if (methods[i].stolen == 11) relocate(expected, 7, delta);
        const HookResult r = hooks[i].install(base + methods[i].rva, expected, methods[i].stolen, detours[i]);
        if (r != HookResult::installed && r != HookResult::already_installed) {
            if (log) { char line[160]; sprintf_s(line, "stats: %s not hooked: %s", methods[i].name, describe(r)); log(line); }
            for (int j = 0; j < i; ++j) hooks[j].uninstall(); // all or nothing
            return {false, "a stat method could not be hooked (see the line above); none is installed"};
        }
    }
    vampire_base = reinterpret_cast<std::uintptr_t>(base);
    // Optional: without it a blocked activation still works, the game just shows its notice.
    {
        void* target = base + rva_send_infobar;
        const HookResult r = is_module_code(vampire, target)
                                 ? infobar_hook.install(target, send_infobar_prologue, sizeof(send_infobar_prologue),
                                                        reinterpret_cast<void*>(hook_send_infobar))
                                 : HookResult::bad_arguments;
        if (r != HookResult::installed && r != HookResult::already_installed && log) {
            char line[160];
            sprintf_s(line, "disciplines: the \"Need More Blood\" notice hook is not installed (%s); blocked activations still show it", describe(r));
            log(line);
        }
    }
    scope_stack = reinterpret_cast<const ScopeEntry* const*>(iat_stack - preferred_base + reinterpret_cast<std::uintptr_t>(base));
    scope_depth = reinterpret_cast<const int* const*>(iat_depth - preferred_base + reinterpret_cast<std::uintptr_t>(base));
    bus = &message_bus;
    main_thread = thread;
    log_fn = log;
    return {true, "installed"};
}

void deliver_stat_event_for_tests(MessageBus* to, const char* topic, const std::string& payload) {
    MessageBus* const saved = bus;
    bus = to;
    std::vector<Queued> one;
    one.push_back({topic, payload});
    deliver_in_order(one);
    bus = saved;
}
}
