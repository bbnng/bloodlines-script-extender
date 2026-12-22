#include "damage.h"
#include "entity_outputs.h"
#include "game_entities.h"
#include "inline_hook.h"
#include "module_check.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
namespace blse {
namespace {
// Profile vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd: CBaseEntity::TakeDamage at 0x100a1250
// (thiscall, 1 argument, ret 4). Entry: sub esp,4Ch / push ebx / mov ebx,ecx.
struct DamageLayout { const char* profile; std::size_t take_damage_rva; unsigned char prologue[6]; };
const DamageLayout layouts[] = {
    {"vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd", 0xa1250, {0x83, 0xEC, 0x4C, 0x53, 0x8B, 0xD9}},
};
typedef void (__fastcall* TakeDamageFn)(void*, void*, const void*);

InlineHook hook;
const EntityLayout* entity_layout = nullptr;
MessageBus* bus = nullptr;
DamageRules* active_rules = nullptr;
DamageFilters* active_filters = nullptr;
DWORD main_thread = 0;
bool reported_failure = false;
void (*log_fn)(const char*) = nullptr;

bool valid_key(const char* key) {
    if (!key || !*key) return false;
    std::size_t n = 0;
    while (key[n] && n < 64) ++n;
    return n <= 63;
}

bool matches(const std::string& key, const char* cls, const char* name, std::uint32_t handle) {
    if (key.size() > 1 && key[0] == '#') { // one entity by its handle (b0.5.48)
        char* end = nullptr;
        const unsigned long h = std::strtoul(key.c_str() + 1, &end, 10);
        return end && !*end && handle != 0xFFFFFFFFu && h == handle;
    }
    return key == "*" || !_stricmp(key.c_str(), cls) || (*name && !_stricmp(key.c_str(), name));
}

float read_float(const unsigned char* p) { float f; std::memcpy(&f, p, sizeof(f)); return f; }
void* read_pointer(const unsigned char* p) { void* v; std::memcpy(&v, p, sizeof(v)); return v; }

bool read_int(const void* e, std::size_t offset, int& out) {
    __try { out = *reinterpret_cast<const int*>(static_cast<const unsigned char*>(e) + offset); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Alive and with health before a hit (the kill check, b0.5.41).
bool alive_before(const void* e) {
    int health = 0, life = 0;
    return read_int(e, entity_health, health) && read_int(e, entity_life_state, life) && health > 0 && life == 0;
}
bool dead_after(const void* e) {
    int health = 0, life = 0;
    return read_int(e, entity_health, health) && read_int(e, entity_life_state, life) && (health <= 0 || life != 0);
}
void publish_killed(void* victim, const unsigned char* info) {
    // victim class, name, handle; attacker class, name, handle; inflictor class, name, handle; damage; type bits.
    std::string p;
    auto add_entity = [&](const void* e) {
        p.append(e ? entity_classname(e) : std::string()).push_back('\0');
        p.append(e ? entity_name(e) : std::string()).push_back('\0');
        const std::uint32_t h = e ? entity_handle(e) : 0xFFFFFFFFu;
        p.append(h == 0xFFFFFFFFu ? std::string() : std::to_string(h)).push_back('\0');
    };
    add_entity(victim);
    add_entity(read_pointer(info + damage_attacker));
    add_entity(read_pointer(info + damage_inflictor));
    char number[48];
    std::snprintf(number, sizeof(number), "%g", static_cast<double>(read_float(info + damage_amount)));
    p.append(number).push_back('\0');
    std::snprintf(number, sizeof(number), "%d", *reinterpret_cast<const int*>(info + damage_type_bits));
    p.append(number);
    InternalsScope internals; // Python subscribers get this at the next safe point
    bus->publish(BLSE_MSG_ENTITY_KILLED, p.data(), p.size());
}

// blse.hit (companions): victim handle, class, name; attacker handle, class, name; damage; type bits.
void publish_hit(const void* victim, const unsigned char* info) {
    std::string p;
    auto add_entity = [&](const void* e) {
        const std::uint32_t h = e ? entity_handle(e) : 0xFFFFFFFFu;
        p.append(h == 0xFFFFFFFFu ? std::string() : std::to_string(h)).push_back('\0');
        p.append(e ? entity_classname(e) : std::string()).push_back('\0');
        p.append(e ? entity_name(e) : std::string()).push_back('\0');
    };
    add_entity(victim);
    add_entity(read_pointer(info + damage_attacker));
    char number[48];
    std::snprintf(number, sizeof(number), "%g", static_cast<double>(read_float(info + damage_amount)));
    p.append(number).push_back('\0');
    std::snprintf(number, sizeof(number), "%d", *reinterpret_cast<const int*>(info + damage_type_bits));
    p.append(number);
    InternalsScope internals; // Python subscribers get this at the next safe point
    bus->publish(BLSE_MSG_HIT, p.data(), p.size());
}

void __fastcall hook_take_damage(void* self, void* edx, const void* info) {
    auto original = reinterpret_cast<TakeDamageFn>(hook.original());
    if (!self || !info || !entity_layout || !active_rules || !active_filters || GetCurrentThreadId() != main_thread) {
        original(self, edx, info);
        return;
    }
    const bool need_modify = active_rules->size() != 0 || active_filters->size() != 0;
    const bool need_report = bus && bus->subscriber_count(BLSE_MSG_DAMAGE) != 0;
    // The game passes a const reference; change a copy, never the caller's structure.
    alignas(4) unsigned char copy[damage_info_size];
    std::string report;
    bool changed = false;
    if (need_modify || need_report) {
        try {
            std::memcpy(copy, info, sizeof(copy));
            changed = process_damage(self, copy, *entity_layout, *active_rules, *active_filters, report, need_report);
        } catch (...) {
            if (!reported_failure && log_fn) log_fn("damage: a damage filter threw a C++ exception (further reports suppressed)");
            reported_failure = true;
            original(self, edx, info);
            return;
        }
    }
    const bool watch_kill = bus && bus->subscriber_count(BLSE_MSG_ENTITY_KILLED) && alive_before(self);
    original(self, edx, changed ? copy : info);
    if (watch_kill && dead_after(self)) {
        try { publish_killed(self, changed ? copy : static_cast<const unsigned char*>(info)); }
        catch (...) {
            if (!reported_failure && log_fn) log_fn("damage: a subscriber of entity_killed threw a C++ exception (further reports suppressed)");
            reported_failure = true;
        }
    }
    if (bus && bus->subscriber_count(BLSE_MSG_HIT)) { // companions: the same hit with handles
        try { publish_hit(self, changed ? copy : static_cast<const unsigned char*>(info)); } catch (...) {}
    }
    if (report.empty() || !need_report) return;
    try {
        InternalsScope internals; // Python subscribers get this at the next safe point
        bus->publish(BLSE_MSG_DAMAGE, report.data(), report.size());
    } catch (...) {
        if (!reported_failure && log_fn) log_fn("damage: a subscriber threw a C++ exception (further reports suppressed)");
        reported_failure = true;
    }
}
}

namespace {
// TakeDamage of the vampire.dll loaded now (through BLSE's hook); null until the hook is installed on it.
// Not hook.target(): after an engine restart whose install failed, that is still the old, unloaded
// DLL's address.
void* take_damage_entry = nullptr;
bool call_take_damage(void* victim, const unsigned char* info) {
    __try { reinterpret_cast<TakeDamageFn>(take_damage_entry)(victim, nullptr, info); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}

bool deal_damage(void* victim, void* attacker, float amount, int type_bits) {
    if (!victim || !take_damage_entry || GetCurrentThreadId() != main_thread || !(amount >= 0) || !std::isfinite(amount)) return false;
    alignas(4) unsigned char info[damage_info_size] = {};
    std::memcpy(info + damage_inflictor, &attacker, sizeof(attacker));
    std::memcpy(info + damage_attacker, &attacker, sizeof(attacker));
    std::memcpy(info + damage_amount, &amount, sizeof(amount));
    std::memcpy(info + damage_max, &amount, sizeof(amount));
    std::memcpy(info + damage_type_bits, &type_bits, sizeof(type_bits));
    return call_take_damage(victim, info);
}

bool DamageRules::set(Owner owner, const char* victim, const char* attacker, float factor) {
    if (!valid_key(victim) || !valid_key(attacker) || !(factor >= 0.0f) || !std::isfinite(factor)) return false;
    for (auto it = rules_.begin(); it != rules_.end(); ++it) {
        if (it->owner != owner || _stricmp(it->victim.c_str(), victim) || _stricmp(it->attacker.c_str(), attacker)) continue;
        if (factor == 1.0f) rules_.erase(it);
        else it->factor = factor;
        return true;
    }
    if (factor != 1.0f) rules_.push_back({owner, victim, attacker, factor});
    return true;
}

void DamageRules::clear(Owner owner) {
    for (auto it = rules_.begin(); it != rules_.end();) it = it->owner == owner ? rules_.erase(it) : it + 1;
}

float DamageRules::factor(const char* vc, const char* vn, const char* ac, const char* an, std::uint32_t vh, std::uint32_t ah) const {
    float f = 1.0f;
    for (const auto& r : rules_) if (matches(r.victim, vc, vn, vh) && matches(r.attacker, ac, an, ah)) f *= r.factor;
    return f;
}

bool DamageRules::uses_handles() const {
    for (const auto& r : rules_)
        if (r.victim[0] == '#' || r.attacker[0] == '#') return true;
    return false;
}

bool DamageFilters::add(Owner owner, BLSE_DamageFilterFn fn, void* user) {
    if (!owner || !fn) return false;
    filters_.push_back({owner, fn, user});
    return true;
}

void DamageFilters::remove_owner(Owner owner) {
    for (auto it = filters_.begin(); it != filters_.end();) it = it->owner == owner ? filters_.erase(it) : it + 1;
}

void DamageFilters::run(BLSE_Damage& d) const {
    const std::vector<Filter> snapshot = filters_; // a filter may add filters
    for (const auto& f : snapshot) {
        OwnerScope scope(f.owner);
        f.fn(&d, f.user);
        if (!(d.damage >= 0.0f) || !std::isfinite(d.damage)) d.damage = 0.0f;
    }
}

bool process_damage(void* victim, unsigned char* info, const EntityLayout& layout, const DamageRules& rules,
                    const DamageFilters& filters, std::string& report, bool build_report) {
    char vc[128], vn[128], ac[128], an[128], ic[128], in[128];
    read_entity_string(victim, layout.classname_offset, vc);
    read_entity_string(victim, layout.name_offset, vn);
    read_entity_string(read_pointer(info + damage_attacker), layout.classname_offset, ac);
    read_entity_string(read_pointer(info + damage_attacker), layout.name_offset, an);
    if (filters.size() || build_report) {
        read_entity_string(read_pointer(info + damage_inflictor), layout.classname_offset, ic);
        read_entity_string(read_pointer(info + damage_inflictor), layout.name_offset, in);
    } else {
        ic[0] = in[0] = 0;
    }
    const float original = read_float(info + damage_amount);
    std::uint32_t type = 0;
    std::memcpy(&type, info + damage_type_bits, sizeof(type));

    std::uint32_t vh = 0xFFFFFFFFu, ah = 0xFFFFFFFFu;
    if (rules.uses_handles() || filters.size()) { // only then: two virtual calls per hit
        const void* attacker = read_pointer(info + damage_attacker);
        vh = entity_handle(victim);
        if (attacker) ah = entity_handle(attacker);
    }
    float damage = original * rules.factor(vc, vn, ac, an, vh, ah);
    if (!(damage >= 0.0f) || !std::isfinite(damage)) damage = 0.0f;
    if (filters.size()) {
        float pos[3] = {0.0f, 0.0f, 0.0f}, force[3] = {0.0f, 0.0f, 0.0f};
        std::memcpy(pos, info + damage_position, sizeof(pos));
        std::memcpy(force, info + damage_force, sizeof(force));
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(pos[i])) pos[i] = 0.0f;
            if (!std::isfinite(force[i])) force[i] = 0.0f;
        }
        BLSE_Damage d = {sizeof(BLSE_Damage), damage, original, type, vc, vn, ac, an, ic, in,
                         {pos[0], pos[1], pos[2]}, {force[0], force[1], force[2]}, vh, ah};
        filters.run(d);
        damage = d.damage;
    }
    report.clear();
    if (build_report) {
        // Report: victim class, victim name, attacker class, attacker name, inflictor class, inflictor
        // name, damage applied, original damage, damage type bits (NUL-separated text).
        char applied[32], before[32], bits[16];
        std::snprintf(applied, sizeof(applied), "%g", damage);
        std::snprintf(before, sizeof(before), "%g", original);
        std::snprintf(bits, sizeof(bits), "%u", type);
        for (const char* field : {static_cast<const char*>(vc), static_cast<const char*>(vn), static_cast<const char*>(ac),
                                  static_cast<const char*>(an), static_cast<const char*>(ic), static_cast<const char*>(in),
                                  static_cast<const char*>(applied), static_cast<const char*>(before)}) {
            report.append(field).push_back('\0');
        }
        report.append(bits);
    }
    if (damage == original) return false;
    std::memcpy(info + damage_amount, &damage, sizeof(damage));
    return true;
}

DamageResult install_damage(HMODULE vampire, const char* profile, MessageBus& message_bus, DamageRules& damage_rules,
                            DamageFilters& damage_filters, DWORD thread, void (*log)(const char*)) {
    take_damage_entry = nullptr;
    const EntityLayout* entities = entity_layout_for(profile);
    const DamageLayout* layout = nullptr;
    for (const auto& l : layouts) if (profile && !std::strcmp(l.profile, profile)) layout = &l;
    if (!layout || !entities) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    void* target = reinterpret_cast<unsigned char*>(vampire) + layout->take_damage_rva;
    if (!is_module_code(vampire, target)) return {false, "TakeDamage address is not code in vampire.dll"};
    const HookResult r = hook.install(target, layout->prologue, sizeof(layout->prologue), reinterpret_cast<void*>(hook_take_damage));
    if (r != HookResult::installed && r != HookResult::already_installed) return {false, describe(r)};
    if (!hook.original()) return {false, "hook state lost"};
    bus = &message_bus;
    active_rules = &damage_rules;
    active_filters = &damage_filters;
    main_thread = thread;
    log_fn = log;
    entity_layout = entities;
    take_damage_entry = target;
    return {true, describe(r)};
}
}
