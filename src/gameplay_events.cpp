#include "gameplay_events.h"
#include "blse_api.h"
#include "entity_outputs.h"
#include "game_entities.h"
#include "game_events.h"
#include "inline_hook.h"
#include "saveload.h"
#include "module_check.h"
#include "models.h"
#include "menus.h"
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
namespace blse {
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t rva_fire_bullets = 0x268900; // FireBullets(info) of the shooter (thiscall, ret 4)
// sub esp,6Ch; push ebx; mov ebx,ecx
const unsigned char fire_prologue[6] = {0x83, 0xEC, 0x6C, 0x53, 0x8B, 0xD9};
constexpr std::uint32_t rva_accept_input = 0xabc90, rva_set_quest = 0x17cc20, rva_ranged_attack = 0x238580, rva_melee_update = 0x346cd0;
// sub esp,24h; push ebx; mov ebx,ecx; push ebp; push esi
const unsigned char accept_prologue[8] = {0x83, 0xEC, 0x24, 0x53, 0x8B, 0xD9, 0x55, 0x56};
// sub esp,8; mov eax,[esp+0Ch]; push ebx
const unsigned char quest_prologue[8] = {0x83, 0xEC, 0x08, 0x8B, 0x44, 0x24, 0x0C, 0x53};
// push ecx; push ebx; push esi; push edi; mov esi,ecx
const unsigned char ranged_prologue[6] = {0x51, 0x53, 0x56, 0x57, 0x8B, 0xF1};
// sub esp,30h; push ebx; push ebp; push esi; mov esi,ecx
const unsigned char melee_prologue[8] = {0x83, 0xEC, 0x30, 0x53, 0x55, 0x56, 0x8B, 0xF1};
constexpr std::size_t weapon_shots = 0x918, weapon_owner = 0x88c, swing_started = 0xaa2;
constexpr std::size_t classname_offset = 0x11c, name_offset = 0x26c;

MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
InlineHook accept_hook, quest_hook, ranged_hook, melee_hook, fire_hook;
int diagnostics = 0; // the first attacks are logged, to check the layout in game

bool wanted(const char* topic) { return bus && GetCurrentThreadId() == main_thread && bus->subscriber_count(topic); }

void publish(const char* topic, const std::string& payload) {
    try {
        InternalsScope internals; // Python gets it at the next safe point (the game is mid-update)
        bus->publish(topic, payload.data(), payload.size());
    } catch (...) {}
}

void add(std::string& s, const char* field, bool last = false) {
    s += field ? field : "";
    if (!last) s.push_back('\0');
}

int read_int(const void* base, std::size_t offset) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(base) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
unsigned char read_byte(const void* base, std::size_t offset) {
    __try { return *(static_cast<const unsigned char*>(base) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// Copies a C string (up to 255 characters) from game memory; "" if unreadable.
void read_text(const char* p, char (&out)[256]) {
    out[0] = 0;
    if (!p) return;
    __try {
        std::size_t i = 0;
        for (; i < sizeof(out) - 1 && p[i]; ++i) out[i] = p[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

void add_entity(std::string& s, const void* entity, bool last = false) {
    char cls[128], name[128];
    read_entity_string(entity, classname_offset, cls);
    read_entity_string(entity, name_offset, name);
    add(s, cls);
    add(s, name, last);
}

// CBaseEntity::AcceptInput
typedef char (__fastcall* AcceptFn)(void*, void*, const char*, void*, void*, GameVariant, int);
char __fastcall hook_accept_input(void* self, void* edx, const char* input, void* activator, void* caller, GameVariant value, int output_id) {
    const auto original = reinterpret_cast<AcceptFn>(accept_hook.original());
    const bool main = GetCurrentThreadId() == main_thread;
    const bool control = main && input_control().active();
    const bool report = wanted(BLSE_MSG_ENTITY_INPUT);
    if (!control && !report) return original(self, edx, input, activator, caller, value, output_id);
    bool blocked = false;
    std::string payload, shown;
    try {
        char name[256], target_class[128], target_name[128], act_class[128], act_name[128], call_class[128], call_name[128];
        read_text(input, name);
        read_entity_string(self, classname_offset, target_class);
        read_entity_string(self, name_offset, target_name);
        read_entity_string(activator, classname_offset, act_class);
        read_entity_string(activator, name_offset, act_name);
        read_entity_string(caller, classname_offset, call_class);
        read_entity_string(caller, name_offset, call_name);
        shown = variant_text(value);
        if (control) {
            BLSE_Input in = {};
            in.struct_size = sizeof(BLSE_Input);
            in.input = name; in.target_class = target_class; in.target_name = target_name; in.value = shown.c_str();
            in.activator_class = act_class; in.activator_name = act_name; in.caller_class = call_class; in.caller_name = call_name;
            input_control().apply(in);
            blocked = in.block != 0;
            in.new_value[sizeof(in.new_value) - 1] = 0;
            if (!blocked && in.new_value[0] && replace_variant(value, in.new_value)) shown = variant_text(value);
        }
        if (report) {
            add(payload, name);
            add(payload, target_class);
            add(payload, target_name);
            add(payload, shown.c_str());
            add(payload, act_class);
            add(payload, act_name);
            add(payload, call_class);
            add(payload, call_name);
            add(payload, blocked ? "1" : "0", true);
        }
    } catch (...) { payload.clear(); }
    // A blocked input counts as handled (no "unhandled input" message); the entity never sees it.
    const char r = blocked ? 1 : original(self, edx, input, activator, caller, value, output_id);
    if (!payload.empty()) publish(BLSE_MSG_ENTITY_INPUT, payload);
    return r;
}

// The player's SetQuest
typedef void (__fastcall* SetQuestFn)(void*, void*, const char*, int);
void __fastcall hook_set_quest(void* self, void* edx, const char* quest, int state) {
    std::string payload;
    if (wanted(BLSE_MSG_QUEST_CHANGED)) {
        try {
            char name[256];
            read_text(quest, name);
            char number[16];
            sprintf_s(number, "%d", state);
            add(payload, name);
            add(payload, number, true);
        } catch (...) { payload.clear(); }
    }
    reinterpret_cast<SetQuestFn>(quest_hook.original())(self, edx, quest, state);
    if (!payload.empty()) publish(BLSE_MSG_QUEST_CHANGED, payload);
}

std::string attack_payload(const char* kind, const void* attacker, const char* weapon, int shots) {
    std::string s;
    add(s, kind);
    add_entity(s, attacker);
    char number[16];
    sprintf_s(number, "%u", static_cast<unsigned>(entity_handle(attacker)));
    add(s, number);
    add(s, weapon);
    sprintf_s(number, "%d", shots);
    add(s, number, true);
    return s;
}

void diagnose(const char* what, const std::string& payload) {
    if (!log_fn || diagnostics >= 12) return;
    ++diagnostics;
    std::string line = "gameplay: ";
    line += what;
    for (char c : payload) line.push_back(c ? c : '|');
    log_fn(line.c_str());
}

// CWeaponRanged::Attack
typedef void (__fastcall* AttackFn)(void*, void*);
void __fastcall hook_ranged_attack(void* self, void* edx) {
    reinterpret_cast<AttackFn>(ranged_hook.original())(self, edx);
    if (!wanted(BLSE_MSG_ATTACK)) return;
    try {
        const void* owner = entity_from_handle(static_cast<std::uint32_t>(read_int(self, weapon_owner)));
        const int shots = read_int(self, weapon_shots);
        if (!owner || shots <= 0 || shots > 100) return; // the counter is only kept for the player's guns
        char weapon[128];
        read_entity_string(self, classname_offset, weapon);
        const std::string payload = attack_payload("ranged", owner, weapon, shots);
        diagnose("attack ", payload);
        publish(BLSE_MSG_ATTACK, payload);
    } catch (...) {}
}

// FireBullets (0x10268900): every gun's shot, NPCs' too; info[0] is the number of shots. The
// player's shots are reported from CWeaponRanged::Attack, so only other shooters here.
constexpr std::size_t npc_active_weapon = 0x19a4; // CBaseCombatCharacter::m_hActiveWeapon
typedef void (__fastcall* FireFn)(void*, void*, int*);
void __fastcall hook_fire_bullets(void* self, void* edx, int* info) {
    const int shots = info ? read_int(info, 0) : 0;
    reinterpret_cast<FireFn>(fire_hook.original())(self, edx, info);
    if (!self || self == entity_by_index(1) || shots <= 0 || !wanted(BLSE_MSG_ATTACK)) return;
    try {
        char weapon[128];
        read_entity_string(entity_from_handle(static_cast<std::uint32_t>(read_int(self, npc_active_weapon))), classname_offset, weapon);
        const std::string payload = attack_payload("ranged", self, weapon, shots > 100 ? 100 : shots);
        diagnose("attack ", payload);
        publish(BLSE_MSG_ATTACK, payload);
    } catch (...) {}
}

// CBaseCombatCharacter::MeleeSwingUpdate
void __fastcall hook_melee_update(void* self, void* edx) {
    const bool before = read_byte(self, swing_started) != 0;
    reinterpret_cast<AttackFn>(melee_hook.original())(self, edx);
    if (before || read_byte(self, swing_started) == 0 || !wanted(BLSE_MSG_ATTACK)) return;
    try {
        const std::string payload = attack_payload("melee", self, "", 1);
        diagnose("attack ", payload);
        publish(BLSE_MSG_ATTACK, payload);
    } catch (...) {}
}

struct HookSpec { InlineHook* hook; std::uint32_t rva; const unsigned char* prologue; std::size_t size; void* detour; const char* what; };
}

std::string variant_text(const GameVariant& value) {
    int type = 0;
    std::memcpy(&type, value.bytes + 16, 4);
    char out[256];
    out[0] = 0;
    switch (type) {
    case 1: { float f; std::memcpy(&f, value.bytes, 4); sprintf_s(out, "%g", static_cast<double>(f)); break; }
    case 2: { const char* p; std::memcpy(&p, value.bytes, sizeof(p)); read_text(p, out); break; }
    case 3: {
        float v[3];
        std::memcpy(v, value.bytes, 12);
        sprintf_s(out, "%g %g %g", static_cast<double>(v[0]), static_cast<double>(v[1]), static_cast<double>(v[2]));
        break;
    }
    case 4: { int i; std::memcpy(&i, value.bytes, 4); sprintf_s(out, "%d", i); break; }
    case 5: sprintf_s(out, "%d", value.bytes[0] ? 1 : 0); break;
    case 12: {
        std::uint32_t h;
        std::memcpy(&h, value.bytes + 12, 4);
        char cls[128];
        read_entity_string(entity_from_handle(h), classname_offset, cls);
        sprintf_s(out, "%.120s", cls);
        break;
    }
    default: break;
    }
    return out;
}

namespace {
constexpr std::size_t max_interned = 20000;
std::set<std::string>& interned() { static std::set<std::string> s; return s; }
bool same(const std::string& a, const char* b) { return b && _stricmp(a.c_str(), b) == 0; }
std::string last_combat; // this level's state ("" before the first check)
std::string announced;   // what subscribers last heard (survives level changes)
bool subscribed = false;
bool combat_watching = false; // true while gameplay_tick is actively tracking combat for subscribers
DWORD last_combat_tick = 0;
// A mod that asks (combat_state(), combat_npcs()) instead of subscribing keeps the watch going too, so it
// also gets the calm-down times. Only its first question, before the watch runs, is answered from one scan.
bool combat_queried = false;
DWORD combat_query_tick = 0;
bool on_demand_known = false;
DWORD on_demand_tick = 0;
std::string on_demand_combat;
std::vector<NpcCombat> on_demand_fights;

// Cached RTTI check per entity vtable (cleared on vampire.dll load/reload): avoids walking the
// MSVC RTTI hierarchy and running strcmp on every entity in the level 10 times a second.
constexpr int npc_vtable_cache_cap = 256;
struct NpcVtableEntry { const void* vtable; bool is_npc; };
NpcVtableEntry npc_vtable_cache[npc_vtable_cache_cap] = {};
int npc_vtable_cache_count = 0;

void clear_npc_vtable_cache() { npc_vtable_cache_count = 0; }

const void* read_vtable(const void* e) {
    __try { return *static_cast<const void* const*>(e); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool is_npc_entity(const void* e) {
    const void* vt = read_vtable(e);
    if (!vt) return false;
    for (int i = 0; i < npc_vtable_cache_count; ++i)
        if (npc_vtable_cache[i].vtable == vt) return npc_vtable_cache[i].is_npc;
    const bool yes = rtti_derives_from(e, ".?AVCAI_BaseNPC@@");
    if (npc_vtable_cache_count < npc_vtable_cache_cap) npc_vtable_cache[npc_vtable_cache_count++] = {vt, yes};
    return yes;
}

bool combat_wanted() {
    if (bus && (bus->subscriber_count(BLSE_MSG_COMBAT_STATE) || bus->subscriber_count(BLSE_MSG_NPC_COMBAT))) return true;
    if (combat_queried && !combat_query_recent(GetTickCount(), combat_query_tick)) combat_queried = false;
    return combat_queried;
}
void note_combat_query() {
    if (GetCurrentThreadId() != main_thread) return;
    combat_queried = true;
    combat_query_tick = GetTickCount();
}

// Combat state from the NPCs themselves (CAI_BaseNPC m_NPCState +0x5cc0, m_hEnemy +0x5ce0):
// "combat" while a living NPC has the player as its enemy and hates it (in game, fighters stay in
// state 2 and dead ones are 7; fleeing bystanders also target the player, but fear it), "alert" while nobody fights but the stealth meter shows the player noticed or
// detected, else "normal". Downgrades wait 2 seconds so a brief lapse does not flicker.
constexpr std::size_t npc_state = 0x5cc0, npc_enemy = 0x5ce0;
constexpr int npc_state_none = 0, npc_state_idle = 1, npc_state_dead = 7; // fighters are 2, dead 7
// CBaseCombatCharacter::IRelationType(CBaseEntity* target) (vampire.dll 0x10333340, thiscall): the
// disposition D_HT 1 (hate), D_FR 2 (fear), D_LI 3, D_NU 4. Panicking bystanders keep the player
// as their enemy while they run, but fear it: only hate counts as a fight.
constexpr std::uint32_t rva_relation = 0x333340;
constexpr int disposition_hate = 1;
// push ecx; push ebx; push ebp; push esi; push edi; mov edi,ecx; test edi,edi; je +11h; mov ecx,[edi+26Ch]
const unsigned char relation_prologue[17] = {0x51, 0x53, 0x55, 0x56, 0x57, 0x8B, 0xF9, 0x85, 0xFF, 0x74, 0x11, 0x8B, 0x8F, 0x6C, 0x02, 0x00, 0x00};
typedef int (__fastcall* RelationFn)(const void*, void*, const void*);
RelationFn relation_fn = nullptr;
int relation(const void* npc, const void* target) {
    __try { return relation_fn(npc, nullptr, target); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool prologue_is(const void* code, const unsigned char* expected, std::size_t size) {
    __try { return std::memcmp(code, expected, size) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

DWORD downgrade_since = 0;
int combat_logs = 0;
void publish_combat(const char* state) {
    last_combat = state;
    announced = state;
    if (log_fn && combat_logs < 20) {
        ++combat_logs;
        char line[80];
        sprintf_s(line, "gameplay: combat state %s", state);
        log_fn(line);
    }
    if (bus) try { bus->publish(BLSE_MSG_COMBAT_STATE, state, std::strlen(state)); } catch (...) {}
}

// Each NPC's fight (b0.5.33): an NPC fights while it is alive, not idle, and has an enemy it hates
// (the player or anyone else). "start" when it begins, "target" when it turns to another enemy,
// "stop" 3 seconds after it stopped (at once when it dies or is removed, and at the level's end):
// in game, cops losing sight of the player for a moment stopped and started again within a second.
constexpr DWORD npc_stop_delay_ms = 3000;
std::vector<NpcCombat> fights;
std::vector<DWORD> fights_lost; // per fight: when it was last seen not fighting (0: fighting)

void publish_npc(const char* what, const NpcCombat& f) {
    if (!bus) return;
    try {
        std::string s;
        char number[16];
        add(s, what);
        sprintf_s(number, "%u", static_cast<unsigned>(f.npc));
        add(s, number);
        add(s, f.npc_class.c_str());
        add(s, f.npc_name.c_str());
        sprintf_s(number, "%u", static_cast<unsigned>(f.target));
        add(s, number);
        add(s, f.target_class.c_str());
        add(s, f.target_name.c_str(), true);
        bus->publish(BLSE_MSG_NPC_COMBAT, s.data(), s.size());
    } catch (...) {}
}

void end_fights() {
    const auto ended = fights;
    fights.clear();
    fights_lost.clear();
    for (const auto& f : ended) publish_npc("stop", f);
}

void on_level(const char*, const void*, std::size_t, void*) {
    last_combat.clear();
    downgrade_since = 0;
    fights.clear();
    fights_lost.clear();
    combat_watching = false;
    on_demand_known = false;
    on_demand_combat.clear();
    on_demand_fights.clear();
}
// The level ends (quit, load, level change) while a fight or alert was announced: it is over.
void on_level_end(const char*, const void*, std::size_t, void*) {
    if (!announced.empty() && announced != "normal") publish_combat("normal");
    last_combat.clear();
    downgrade_since = 0;
    combat_watching = false;
    on_demand_known = false;
    on_demand_combat.clear();
    on_demand_fights.clear();
    end_fights();
}

struct SeenFight { std::uint32_t npc, target; };

// Scans all active NPCs in a single guarded pass over the entity list + vtable RTTI cache.
bool scan_active_fights(const void* player, std::vector<SeenFight>& now) {
    now.clear();
    const std::uint32_t player_handle = entity_handle(player);
    static const void* entities[max_entities];
    const int count = list_non_null_entities(2, max_entities, entities, max_entities);
    bool fighting_player = false;
    for (int i = 0; i < count; ++i) {
        const void* e = entities[i];
        if (!is_npc_entity(e)) continue; // NPC fields follow (not a container)
        const int s = read_int(e, npc_state);
        if (s == npc_state_dead || s == npc_state_none || s == npc_state_idle) continue;
        const std::uint32_t enemy = static_cast<std::uint32_t>(read_int(e, npc_enemy));
        const void* target = enemy ? entity_from_handle(enemy) : nullptr;
        if (!target || target == e) continue;
        // Fighters stay in state 2 in this game; an NPC fleeing from its enemy does not fight it.
        if (relation_fn && relation(e, target) != disposition_hate) continue;
        now.push_back({entity_handle(e), enemy});
        if (enemy == player_handle) fighting_player = true;
    }
    return fighting_player;
}

void refresh_on_demand_combat() {
    if (GetCurrentThreadId() != main_thread) return;
    const DWORD tick = GetTickCount();
    if (on_demand_known && tick - on_demand_tick < 100) return;
    on_demand_known = true;
    on_demand_tick = tick;
    on_demand_fights.clear();
    const void* player = entity_by_index(1);
    if (!player) { on_demand_combat.clear(); return; }
    std::vector<SeenFight> now;
    bool fighting = false;
    try { fighting = scan_active_fights(player, now); } catch (...) { return; }
    char cls[128], name[128];
    for (const auto& n : now) {
        const void* npc_now = entity_from_handle(n.npc);
        const void* target_now = entity_from_handle(n.target);
        if (!npc_now || !target_now) continue;
        NpcCombat f;
        f.npc = n.npc;
        f.target = n.target;
        read_entity_string(npc_now, classname_offset, cls);
        read_entity_string(npc_now, name_offset, name);
        f.npc_class = cls;
        f.npc_name = name;
        read_entity_string(target_now, classname_offset, cls);
        read_entity_string(target_now, name_offset, name);
        f.target_class = cls;
        f.target_name = name;
        on_demand_fights.push_back(std::move(f));
    }
    const int stealth = player_stealth();
    const bool hunted = !fighting && stealth >= 256;
    on_demand_combat = fighting ? "combat" : hunted ? "alert" : "normal";
}

// Updates the fights from what the NPCs do now; true if one of them fights the player.
bool update_fights(const void* player, DWORD tick) {
    std::vector<SeenFight> now;
    const bool fighting_player = scan_active_fights(player, now);
    for (const auto& n : now) {
        std::size_t k = 0;
        while (k < fights.size() && fights[k].npc != n.npc) ++k;
        char cls[128], name[128];
        if (k == fights.size()) {
            NpcCombat f;
            f.npc = n.npc;
            f.target = n.target;
            // Looked up again: a subscriber to an earlier event of this loop may have removed it.
            const void* npc_now = entity_from_handle(n.npc);
            const void* target_now = entity_from_handle(n.target);
            if (!npc_now || !target_now) continue;
            read_entity_string(npc_now, classname_offset, cls);
            read_entity_string(npc_now, name_offset, name);
            f.npc_class = cls;
            f.npc_name = name;
            read_entity_string(target_now, classname_offset, cls);
            read_entity_string(target_now, name_offset, name);
            f.target_class = cls;
            f.target_name = name;
            fights.push_back(f);
            fights_lost.push_back(0);
            publish_npc("start", f);
            continue;
        }
        fights_lost[k] = 0;
        if (fights[k].target == n.target) continue;
        const void* target_now = entity_from_handle(n.target);
        if (!target_now) continue;
        fights[k].target = n.target;
        read_entity_string(target_now, classname_offset, cls);
        read_entity_string(target_now, name_offset, name);
        fights[k].target_class = cls;
        fights[k].target_name = name;
        publish_npc("target", fights[k]);
    }
    for (std::size_t k = 0; k < fights.size();) {
        bool seen = false;
        for (const auto& n : now) if (n.npc == fights[k].npc) seen = true;
        if (seen) { ++k; continue; }
        const void* e = entity_from_handle(fights[k].npc);
        const bool gone = !e || read_int(e, npc_state) == npc_state_dead;
        if (!gone) {
            if (!fights_lost[k]) fights_lost[k] = tick | 1;
            if (tick - fights_lost[k] < npc_stop_delay_ms) { ++k; continue; }
        }
        const NpcCombat ended = fights[k];
        fights.erase(fights.begin() + static_cast<std::ptrdiff_t>(k));
        fights_lost.erase(fights_lost.begin() + static_cast<std::ptrdiff_t>(k));
        publish_npc("stop", ended);
    }
    return fighting_player;
}
}

bool combat_query_recent(std::uint32_t now, std::uint32_t asked) { return now - asked < 5000; }

std::vector<NpcCombat> combat_npcs() {
    note_combat_query();
    if (combat_watching) return fights;
    if (!world_level_running()) return {};
    try { refresh_on_demand_combat(); } catch (...) {}
    return on_demand_fights;
}

void gameplay_tick() {
    if (!bus || GetCurrentThreadId() != main_thread || !world_level_running()) return;
    if (!combat_wanted()) {
        if (combat_watching) {
            combat_watching = false;
            last_combat.clear();
            downgrade_since = 0;
            fights.clear();
            fights_lost.clear();
        }
        return;
    }
    const DWORD tick = GetTickCount();
    if (combat_watching && tick - last_combat_tick < 100) return; // ten times a second is enough
    combat_watching = true;
    last_combat_tick = tick;
    const void* player = entity_by_index(1);
    if (!player) return;
    bool fighting = false, hunted = false;
    try { fighting = update_fights(player, tick); } catch (...) { return; }
    // Nobody fighting, but the stealth meter shows the player noticed or detected: alert.
    const int stealth = player_stealth();
    hunted = !fighting && stealth >= 256;
    const char* state = fighting ? "combat" : hunted ? "alert" : "normal";
    if (last_combat == state) { downgrade_since = 0; return; }
    const int rank_new = fighting ? 2 : hunted ? 1 : 0;
    const int rank_old = last_combat == "combat" ? 2 : last_combat == "alert" ? 1 : last_combat.empty() ? -1 : 0;
    if (rank_new < rank_old) { // calming down: only after it lasted
        const DWORD now = GetTickCount();
        if (!downgrade_since) { downgrade_since = now; return; }
        if (now - downgrade_since < 2000) return;
    }
    downgrade_since = 0;
    if (last_combat.empty() && !fighting && !hunted) { // the level starts calm: no news (unless a fight was announced)
        last_combat = "normal";
        if (!announced.empty() && announced != "normal") publish_combat("normal");
        return;
    }
    publish_combat(state);
}

bool replace_variant(GameVariant& value, const char* text) {
    if (!text) return false;
    int type = 0;
    std::memcpy(&type, value.bytes + 16, 4);
    switch (type) {
    case 1: {
        const float f = static_cast<float>(std::atof(text));
        if (!std::isfinite(f)) return false;
        std::memcpy(value.bytes, &f, 4);
        return true;
    }
    case 2: {
        try {
            auto& pool = interned();
            if (pool.size() >= max_interned && !pool.count(text)) return false;
            const char* s = pool.insert(text).first->c_str();
            std::memcpy(value.bytes, &s, sizeof(s));
            return true;
        } catch (...) { return false; }
    }
    case 3: {
        float v[3] = {0, 0, 0};
        if (sscanf_s(text, "%f %f %f", &v[0], &v[1], &v[2]) != 3) return false;
        for (float f : v) if (!std::isfinite(f)) return false;
        std::memcpy(value.bytes, v, 12);
        return true;
    }
    case 4: { const int i = std::atoi(text); std::memcpy(value.bytes, &i, 4); return true; }
    case 5: value.bytes[0] = std::atoi(text) != 0 ? 1 : 0; return true;
    default: return false;
    }
}

bool InputControl::block(Owner owner, const char* input, const char* target, bool blocked) {
    if (!input || !*input) return false;
    const std::string t = target ? target : "";
    for (auto it = rules_.begin(); it != rules_.end(); ++it) {
        if (it->change || it->owner != owner || !same(it->input, input) || !same(it->target, t.c_str())) continue;
        if (!blocked) rules_.erase(it);
        return true;
    }
    if (blocked) rules_.push_back({owner, input, t, false, std::string(), std::string()});
    return true;
}
bool InputControl::change(Owner owner, const char* input, const char* target, const char* value, const char* when) {
    // An empty value cannot be given (an empty new_value means "unchanged" to AcceptInput's hook).
    if (!input || !*input || (value && (!*value || std::strlen(value) >= sizeof(BLSE_Input::new_value)))) return false;
    const std::string t = target ? target : "", w = when ? when : "";
    for (auto it = rules_.begin(); it != rules_.end(); ++it) {
        if (!it->change || it->owner != owner || !same(it->input, input) || !same(it->target, t.c_str()) || !same(it->when, w.c_str()))
            continue;
        if (value) it->value = value;
        else rules_.erase(it);
        return true;
    }
    if (value) rules_.push_back({owner, input, t, true, value, w});
    return true;
}
bool InputControl::add_filter(Owner owner, BLSE_InputFilterFn filter, void* user) {
    if (!filter) return false;
    filters_.push_back({owner, filter, user});
    return true;
}
void InputControl::remove_owner(Owner owner) {
    clear_rules(owner);
    filters_.erase(std::remove_if(filters_.begin(), filters_.end(), [owner](const Filter& f) { return f.owner == owner; }), filters_.end());
}
void InputControl::clear_rules(Owner owner) {
    rules_.erase(std::remove_if(rules_.begin(), rules_.end(), [owner](const InputRule& r) { return r.owner == owner; }), rules_.end());
}
void InputControl::apply(BLSE_Input& in) const {
    auto matches = [&in](const InputRule& r) {
        return same(r.input, in.input) && (r.target.empty() || same(r.target, in.target_class) || same(r.target, in.target_name));
    };
    for (const auto& r : rules_) {
        if (!r.change && matches(r)) { in.block = 1; return; }
    }
    // The first matching change rule (filters see it in new_value and may still change it).
    for (const auto& r : rules_) {
        if (!r.change || !matches(r) || (!r.when.empty() && !same(r.when, in.value))) continue;
        strncpy_s(in.new_value, r.value.c_str(), _TRUNCATE);
        break;
    }
    const auto filters = filters_; // a filter may add or remove filters
    for (const auto& f : filters) {
        f.fn(&in, f.user);
        if (in.block) return;
    }
}
InputControl& input_control() {
    static InputControl c;
    return c;
}
const char* combat_state() {
    note_combat_query();
    if (combat_watching || !last_combat.empty()) return last_combat.c_str();
    if (!world_level_running()) return "";
    try { refresh_on_demand_combat(); } catch (...) {}
    return on_demand_combat.c_str();
}

namespace {
void* accept_entry = nullptr; // AcceptInput (its hooked entry: rules, filters and events apply)
bool call_accept(void* self, const char* input, void* activator, void* caller, const GameVariant& value, char& handled) {
    __try {
        handled = reinterpret_cast<AcceptFn>(accept_entry)(self, nullptr, input, activator, caller, value, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}

bool fire_input(std::uint32_t entity, const char* input, const char* value, std::uint32_t activator) {
    if (!accept_entry || GetCurrentThreadId() != main_thread || !world_level_running()) return false;
    if (!input || !*input || std::strlen(input) > 127 || (value && std::strlen(value) > 1023)) return false;
    void* target = const_cast<void*>(entity_from_ref(entity));
    if (!target || target == entity_by_index(0)) return false; // not the world itself
    void* by = const_cast<void*>(activator == 0xFFFFFFFFu ? entity_by_index(1) : entity_from_ref(activator));
    if (activator != 0xFFFFFFFFu && !by) return false;
    GameVariant v = {};
    const char* name = nullptr;
    try {
        // Entities may keep the strings (a name, a schedule): interned for the process lifetime, so
        // their number is capped (a mod sending ever new values would otherwise grow it forever).
        auto& pool = interned();
        const bool known = pool.count(input) && (!value || !*value || pool.count(value));
        if (!known && pool.size() >= max_interned) {
            static bool told = false;
            if (!told && log_fn) { told = true; log_fn("gameplay: fire_input refused: 20000 different input texts were sent this game start"); }
            return false;
        }
        name = pool.insert(input).first->c_str();
        if (value && *value) {
            const char* text = pool.insert(value).first->c_str();
            const int type = 2; // string
            std::memcpy(v.bytes, &text, sizeof(text));
            std::memcpy(v.bytes + 16, &type, 4);
        }
    } catch (...) { return false; }
    char handled = 0;
    return call_accept(target, name, by, by, v, handled) && handled != 0;
}

GameplayResult install_gameplay_events(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    log_fn = log;
    clear_npc_vtable_cache();
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    auto* base = reinterpret_cast<unsigned char*>(vampire);
    bus = &message_bus;
    main_thread = thread;
    const HookSpec specs[] = {
        {&accept_hook, rva_accept_input, accept_prologue, sizeof(accept_prologue), reinterpret_cast<void*>(&hook_accept_input), "entity inputs"},
        {&quest_hook, rva_set_quest, quest_prologue, sizeof(quest_prologue), reinterpret_cast<void*>(&hook_set_quest), "quests"},
        {&ranged_hook, rva_ranged_attack, ranged_prologue, sizeof(ranged_prologue), reinterpret_cast<void*>(&hook_ranged_attack), "ranged attacks"},
        {&melee_hook, rva_melee_update, melee_prologue, sizeof(melee_prologue), reinterpret_cast<void*>(&hook_melee_update), "melee attacks"},
        {&fire_hook, rva_fire_bullets, fire_prologue, sizeof(fire_prologue), reinterpret_cast<void*>(&hook_fire_bullets), "NPC gunfire"},
    };
    int ok = 0;
    for (const auto& s : specs) {
        void* target = base + s.rva;
        HookResult r = HookResult::bad_arguments;
        if (is_module_code(vampire, target)) r = s.hook->install(target, s.prologue, s.size, s.detour, internal_owner, "BLSE: gameplay events");
        if (r == HookResult::installed || r == HookResult::already_installed) ++ok;
        else if (log) {
            char line[200];
            sprintf_s(line, "gameplay: %s are not reported (%s)", s.what, describe(r));
            log(line);
        }
    }
    accept_entry = accept_hook.target() || (is_module_code(vampire, base + rva_accept_input) && prologue_is(base + rva_accept_input, accept_prologue, sizeof(accept_prologue))) ? base + rva_accept_input : nullptr;
    void* relation_code = base + rva_relation;
    relation_fn = is_module_code(vampire, relation_code) && prologue_is(relation_code, relation_prologue, sizeof(relation_prologue))
                      ? reinterpret_cast<RelationFn>(relation_code) : nullptr;
    if (!relation_fn && log) log("gameplay: NPC relationships unavailable: NPCs fleeing from the player count as fighting");
    if (!subscribed) {
        subscribed = true;
        if (!message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_INIT, on_level, nullptr) ||
            !message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, on_level_end, nullptr))
            if (log) log("gameplay: internal error: combat state and NPC shots are not reported");
    }
    if (!ok) return {false, "none of the gameplay hooks match this build"};
    return {true, ok == 5 ? "entity inputs, quests, attacks" : "some events (see the lines above)"};
}
}
