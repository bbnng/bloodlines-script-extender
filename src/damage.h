#ifndef BLSE_DAMAGE_H
#define BLSE_DAMAGE_H
// Damage: every hit that goes through CBaseEntity::TakeDamage(const CTakeDamageInfo&) in
// vampire.dll (weapons, melee, scripted damage, ...). BLSE detours it (build-specific, recognized
// profiles only, entry bytes checked) and, before the game applies the damage:
//   1. multiplies it by the matching damage rules (set from Python: blse.set_damage_multiplier),
//   2. lets native damage filters change it (host->add_damage_filter),
// then calls the game with a modified copy and publishes blse.damage (a read-only report).
#include "blse_api.h"
#include "message_bus.h"
#include <windows.h>
#include <string>
#include <vector>
namespace blse {
struct EntityLayout;

// Who a rule applies to: "*" (anyone), a classname ("player", "npc_VVampire"), a targetname, or
// "#<handle>" (b0.5.48: one entity, e.g. a companion without a name of its own; a handle ends with
// its entity, and loads give entities new handles).
struct DamageRule { Owner owner; std::string victim, attacker; float factor; };

class DamageRules {
public:
    // Sets the factor for (victim, attacker); factor 1 removes the rule. Keys are case-insensitive,
    // 1..63 characters. Returns false for invalid keys or a negative / non-finite factor.
    bool set(Owner owner, const char* victim, const char* attacker, float factor);
    void clear(Owner owner);
    // Product of every matching rule (1 if none).
    float factor(const char* victim_class, const char* victim_name, const char* attacker_class, const char* attacker_name,
                 std::uint32_t victim_handle = 0xFFFFFFFFu, std::uint32_t attacker_handle = 0xFFFFFFFFu) const;
    std::size_t size() const { return rules_.size(); }
    bool uses_handles() const; // a rule names an entity by "#<handle>"
private:
    std::vector<DamageRule> rules_;
};

class DamageFilters {
public:
    bool add(Owner owner, BLSE_DamageFilterFn filter, void* user);
    void remove_owner(Owner owner);
    // Calls every filter in order; each may change d->damage (negative values are clamped to 0).
    void run(BLSE_Damage& d) const;
    std::size_t size() const { return filters_.size(); }
private:
    struct Filter { Owner owner; BLSE_DamageFilterFn fn; void* user; };
    std::vector<Filter> filters_;
};

struct DamageResult { bool installed; const char* reason; };
DamageResult install_damage(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DamageRules& rules,
                            DamageFilters& filters, DWORD main_thread, void (*log)(const char*));

// b0.5.41: damage dealt by a mod, through the game's TakeDamage (so rules, filters, blse.damage and
// the victim's reaction to the attacker happen as for any hit). attacker may be null. Main thread;
// false if the damage hook is not installed.
bool deal_damage(void* victim, void* attacker, float amount, int type_bits);
// The kill check (b0.5.41): an entity whose health (+0x210) was above 0 and whose life state (+0x200)
// was alive before a hit, and whose health is 0 or less or life state is not alive after it, was
// killed by that hit: blse.entity_killed.
constexpr std::size_t entity_health = 0x210, entity_life_state = 0x200;

// Exposed for tests: the CTakeDamageInfo fields BLSE uses (offsets in this engine version).
// As vampire.dll's CTakeDamageInfo::Init (0x101c2910) and SetDamagePosition (0x101c29e0) write them:
// +0x10 m_vecDamageForce (float[3]), +0x1c m_vecDamagePosition (float[3]).
constexpr std::size_t damage_info_size = 0x4c, damage_force = 0x10, damage_position = 0x1c,
                      damage_inflictor = 0x28, damage_attacker = 0x2c,
                      damage_amount = 0x30, damage_max = 0x34, damage_type_bits = 0x38;
// Applies rules and filters to a copy of `info` (damage_info_size bytes) for `victim`, fills `report`
// (the blse.damage payload) and returns false if nothing needed to change.
bool process_damage(void* victim, unsigned char* info, const EntityLayout& layout, const DamageRules& rules,
                    const DamageFilters& filters, std::string& report, bool build_report = true);
}
#endif
