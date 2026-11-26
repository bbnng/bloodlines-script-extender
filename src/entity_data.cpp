#include "entity_data.h"
#include "game_entities.h"
#include "game_events.h"
#include "menus.h"
#include "models.h"
#include "save_store.h"
#include "split_link.h"
#include "json_files.h"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace blse {
namespace {
SaveStore* store = nullptr;
unsigned long data_thread = 0;
bool loaded = false;
std::string loaded_map;
std::vector<EntityRecord> level_records;  // this map's entities
std::vector<EntityRecord> player_records; // the player's (index 1), on every map
constexpr std::size_t max_value = 4096;
constexpr int max_keys = 256; // per entity
constexpr std::size_t slot_abs_origin = 0x364 / 4, npc_state = 0x5cc0;
constexpr int npc_state_dead = 7;

std::string escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out += c;
    }
    return out;
}
std::string unescape(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char n = s[++i];
            out += n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n;
        } else {
            out += s[i];
        }
    }
    return out;
}
std::string lower(const char* s) {
    std::string out = s ? s : "";
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}
bool valid_typed(const std::string& v) {
    if (v.size() < 2 || v[1] != ':' || v.size() - 2 > max_value || v.find('\0') != std::string::npos) return false;
    const std::string body = v.substr(2);
    if (v[0] == 's') return true;
    if (body.empty()) return false;
    char* end = nullptr;
    errno = 0;
    if (v[0] == 'i') { std::strtoll(body.c_str(), &end, 10); return errno == 0 && end && *end == 0; }
    if (v[0] == 'f') { const double d = std::strtod(body.c_str(), &end); return end && *end == 0 && std::isfinite(d); }
    if (v[0] == 'j') { Json j; std::string error; return json_parse(body, j, error); } // b0.5.42: lists and dicts
    return false;
}

const void* call_abs_origin(const void* e) {
    __try { return reinterpret_cast<const void*(__fastcall*)(const void*, void*)>((*static_cast<void* const* const*>(e))[slot_abs_origin])(e, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool read_vector(const void* at, float (&v)[3]) {
    __try { std::memcpy(v, at, sizeof(v)); return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int read_int(const void* e, std::size_t offset) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(e) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

#ifdef BLSE_OFFLINE_TESTS
bool test_level_running = false;
#endif
bool ready() {
    if (split_refuse_world_feature(nullptr, nullptr)) return false;
    bool running = world_level_running();
#ifdef BLSE_OFFLINE_TESTS
    running = running || test_level_running;
#endif
    return store && GetCurrentThreadId() == data_thread && running;
}
std::string store_key(bool player) { return std::string("blse.ent/") + (player ? "*" : current_map()); }
std::vector<EntityRecord> read_records(bool player) {
    std::string text;
    if (!store->get_reserved(store_key(player).c_str(), text)) return {};
    return parse_entity_records(text);
}
// False if the store refused it (more than its 1 MB a key).
bool write_records(bool player) {
    const std::string text = format_entity_records(player ? player_records : level_records);
    return store->set_reserved(store_key(player).c_str(), text.empty() ? nullptr : text.data(), text.size());
}
bool same_entity(const EntityRecord& r, const void* e) {
    return e && entity_classname(e) == r.classname && entity_name(e) == r.name;
}
bool position_of(const void* e, float (&o)[3]) {
    const void* at = e ? call_abs_origin(e) : nullptr;
    return at && read_vector(at, o);
}
// This map's records (and the player's), matched to the level's entities once per level: by class,
// name and the position noted when the game saved (indexes change across loads).
bool load() {
    if (!ready()) return false;
    if (loaded && loaded_map == current_map()) return true;
    try {
        level_records = read_records(false);
        player_records = read_records(true);
    } catch (...) {
        return false;
    }
    bool changed = false;
    std::vector<int> taken;
    for (auto it = level_records.begin(); it != level_records.end();) {
        const int index = find_restored_entity(it->classname, it->name, it->position, taken);
        if (index < 0) { // gone
            it = level_records.erase(it);
            changed = true;
            continue;
        }
        if (index != it->index) { it->index = index; changed = true; }
        taken.push_back(index);
        ++it;
    }
    if (changed) write_records(false);
    player_records.erase(std::remove_if(player_records.begin(), player_records.end(), [](const EntityRecord& r) { return r.index != 1; }), player_records.end());
    loaded = true;
    loaded_map = current_map();
    return true;
}
// The record of an entity (made when `create`), and whether it is the player's.
EntityRecord* record_of(std::uint32_t ref, bool create, bool& player, const void** entity = nullptr) {
    if (!load()) return nullptr;
    const void* e = entity_from_ref(ref);
    if (!e) return nullptr;
    if (entity) *entity = e;
    const int index = static_cast<int>(entity_handle(e) & 0x1fff);
    if (index <= 0) return nullptr;
    player = index == 1 && e == entity_by_index(1);
    auto& records = player ? player_records : level_records;
    for (auto& r : records)
        if (r.index == index) {
            if (player || same_entity(r, e)) return &r;
            r = EntityRecord(); // another entity's (not cleaned up): start again
            r.index = index;
            r.classname = entity_classname(e);
            r.name = entity_name(e);
            position_of(e, r.position);
            return &r;
        }
    if (!create) return nullptr;
    EntityRecord r;
    r.index = index;
    r.classname = entity_classname(e);
    r.name = entity_name(e);
    position_of(e, r.position);
    records.push_back(r);
    return &records.back();
}
}

void set_entity_data_store(SaveStore* s) {
    store = s;
    loaded = false;
}
void set_entity_data_thread(unsigned long thread) { data_thread = thread; }
#ifdef BLSE_OFFLINE_TESTS
void entity_data_test_level(bool running) { test_level_running = running; loaded = false; }
#endif

bool valid_entity_data_key(const char* key) {
    if (!key || !*key || std::strlen(key) > 63) return false;
    for (const char* p = key; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-' || *p == '.')) return false;
    return true;
}

bool entity_data_set(std::uint32_t ref, const char* key, const std::string* typed) {
    if (split_refuse_world_feature("saved data", "kept by the world process of the split; not saved here")) return false;
    if (!valid_entity_data_key(key) || (typed && !valid_typed(*typed))) return false;
    bool player = false;
    EntityRecord* r = nullptr;
    try { r = record_of(ref, typed != nullptr, player); } catch (...) { return false; }
    if (!r) return !typed && load() && entity_from_ref(ref); // removing from an entity without values: done
    auto& records = player ? player_records : level_records;
    const std::vector<EntityRecord> before = records; // put back if the save store refuses the change
    const std::string k = lower(key);
    auto it = std::find_if(r->values.begin(), r->values.end(), [&](const std::pair<std::string, std::string>& v) { return v.first == k; });
    if (!typed) {
        if (it == r->values.end()) return true;
        r->values.erase(it);
    } else if (it != r->values.end()) {
        if (it->second == *typed) return true;
        it->second = *typed;
    } else {
        if (static_cast<int>(r->values.size()) >= max_keys) return false;
        r->values.emplace_back(k, *typed);
    }
    records.erase(std::remove_if(records.begin(), records.end(), [](const EntityRecord& x) { return x.values.empty(); }), records.end());
    bool written = false;
    try { written = write_records(player); } catch (...) {}
    if (!written) records = before;
    return written;
}

bool entity_data_get(std::uint32_t ref, const char* key, std::string& typed) {
    if (!valid_entity_data_key(key)) return false;
    bool player = false;
    const EntityRecord* r = record_of(ref, false, player);
    if (!r) return false;
    const std::string k = lower(key);
    for (const auto& v : r->values)
        if (v.first == k) { typed = v.second; return true; }
    return false;
}

bool entity_data_keys(std::uint32_t ref, std::vector<std::string>& keys) {
    keys.clear();
    bool player = false;
    const EntityRecord* r = record_of(ref, false, player);
    if (!r) return load() && entity_from_ref(ref); // an entity without values: none
    for (const auto& v : r->values) keys.push_back(v.first);
    return true;
}

int entity_data_clear(std::uint32_t ref, const char* prefix) {
    if (split_refuse_world_feature("saved data", "kept by the world process of the split; not saved here")) return -1;
    bool player = false;
    EntityRecord* r = record_of(ref, false, player);
    if (!r) return load() && entity_from_ref(ref) ? 0 : -1;
    const std::string p = lower(prefix);
    auto& records = player ? player_records : level_records;
    auto snapshot = records; // swap restores even if persistence ran out of memory
    const std::size_t before = r->values.size();
    r->values.erase(std::remove_if(r->values.begin(), r->values.end(),
                                   [&](const std::pair<std::string, std::string>& v) { return v.first.compare(0, p.size(), p) == 0; }),
                    r->values.end());
    const int removed = static_cast<int>(before - r->values.size());
    if (!removed) return 0;
    records.erase(std::remove_if(records.begin(), records.end(), [](const EntityRecord& x) { return x.values.empty(); }), records.end());
    bool written = false;
    try { written = write_records(player); } catch (...) {}
    if (!written) { records.swap(snapshot); return -1; }
    return removed;
}

bool entity_data_find(const char* key, std::vector<std::uint32_t>& handles) {
    handles.clear();
    if (!valid_entity_data_key(key) || !load()) return false;
    const std::string k = lower(key);
    std::vector<int> indexes;
    for (const auto* records : {&player_records, &level_records})
        for (const auto& r : *records) {
            // Only while the entity at the index is still the one the value is on.
            const void* e = entity_by_index(r.index);
            if (!e || (records == &level_records && !same_entity(r, e))) continue;
            for (const auto& v : r.values)
                if (v.first == k) indexes.push_back(r.index);
        }
    std::sort(indexes.begin(), indexes.end());
    for (int i : indexes)
        if (const void* e = entity_by_index(i)) handles.push_back(entity_handle(e));
    return true;
}

void entity_data_level_changed() { loaded = false; }

// The first game frame of a level: entities are matched before they move away from where they were saved.
void entity_data_tick() {
    if (!loaded && store && ready()) {
        try { load(); } catch (...) {}
    }
}

void entity_data_before_save() {
    if (!loaded || !ready() || loaded_map != current_map()) return;
    bool changed = false;
    for (auto& r : level_records) {
        const void* e = entity_by_index(r.index);
        float o[3];
        if (!same_entity(r, e) || !position_of(e, o)) continue;
        if (o[0] != r.position[0] || o[1] != r.position[1] || o[2] != r.position[2]) {
            std::memcpy(r.position, o, sizeof(o));
            changed = true;
        }
    }
    if (changed) try { write_records(false); } catch (...) {}
}

int find_restored_entity(const std::string& classname, const std::string& name, const float (&position)[3], const std::vector<int>& taken) {
    int best = -1;
    float best_distance = 32.0f;
    for (int i = 2; i < max_entities; ++i) { // the player (1) is matched by its index
        const void* e = entity_by_index(i);
        if (!e || std::find(taken.begin(), taken.end(), i) != taken.end()) continue;
        if (entity_classname(e) != classname || entity_name(e) != name) continue;
        float o[3];
        if (!position_of(e, o)) continue;
        const float dx = o[0] - position[0], dy = o[1] - position[1], dz = o[2] - position[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d <= best_distance) { best = i; best_distance = d; }
    }
    return best;
}

void entity_data_entity_removed(std::uint32_t handle, const char* classname, const char* name) {
    if (!loaded || !ready() || loaded_map != current_map()) return;
    const int index = static_cast<int>(handle & 0x1fff);
    if (index == 1) return; // the player's stay
    for (auto it = level_records.begin(); it != level_records.end(); ++it) {
        if (it->index != index || it->classname != (classname ? classname : "") || it->name != (name ? name : "")) continue;
        level_records.erase(it);
        try { write_records(false); } catch (...) {}
        return;
    }
}

namespace {
constexpr char actions_profile[] = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t rva_impulse = 0xb2aa0, rva_set_velocity = 0xb2770, rva_set_ground = 0xb1420;
// CBaseEntity::SetGroundEntity(CBaseEntity*) (thiscall): null clears the ground entity (+0x384) and the
// on-ground flag, so a character standing on the ground is moved by its velocity (b0.5.41).
const unsigned char set_ground_code[8] = {0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x74, 0x11, 0x8B}; // push esi; mov esi,ecx; test esi,esi; jz
typedef void(__fastcall* SetGroundFn)(const void* self, void* edx, const void* ground);
SetGroundFn set_ground_fn = nullptr;
bool call_set_ground(const void* e) {
    __try { set_ground_fn(e, nullptr, nullptr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
constexpr std::size_t abs_velocity = 0x3bc;
const unsigned char impulse_code[8] = {0x83, 0xEC, 0x0C, 0x56, 0x57, 0x8B, 0xF9, 0x85};      // sub esp,0Ch; push esi; push edi; mov edi,ecx; test
const unsigned char set_velocity_code[8] = {0x83, 0xEC, 0x0C, 0x53, 0x56, 0x8B, 0xF1, 0x57}; // sub esp,0Ch; push ebx; push esi; mov esi,ecx; push edi
typedef void(__fastcall* VectorFn)(const void* self, void* edx, const float* v);
VectorFn impulse_fn = nullptr, set_velocity_fn = nullptr;
bool matches_code(const void* code, const unsigned char* expected, std::size_t n) {
    __try { return std::memcmp(code, expected, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_vector(VectorFn fn, const void* e, const float* v) {
    __try { fn(e, nullptr, v); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// NPCs (b0.5.44): their movement code sets their velocity at every think, so a velocity alone does
// nothing. They fly by the game's own knockback (what a strong blow does): CAI_BaseNPC vtable slot 320
// (rva 0x2a01b0 through the jump stub 0xfda8; thiscall (attacker, activity) -> bool) checks that the
// NPC may be knocked back and has an animation for the activity, works out a velocity from the
// attacker and starts the flying-knockback schedule; its first task (TASK_MELEE_FLYING_KNOCKBACK_INTO)
// takes the NPC off the ground with m_KnockbackVelocity (+0x6004), which BLSE replaces before that.
constexpr std::uint32_t rva_knockback_stub = 0xfda8, rva_knockback = 0x2a01b0;
constexpr std::size_t slot_knockback = 320, knockback_velocity = 0x6004, abs_rotation = 0x410;
const unsigned char knockback_code[8] = {0x56, 0x57, 0x8B, 0xF1, 0xE8, 0xB2, 0x33, 0xD7}; // push esi; push edi; mov esi,ecx; call
// ACT_KNOCKBACK_FLYING_INTO_FORWARD / _RIGHT / _LEFT / _BACK.
constexpr int act_flying_forward = 139, act_flying_right = 140, act_flying_left = 141, act_flying_back = 142;
void* knockback_stub = nullptr;
typedef bool(__fastcall* KnockbackFn)(void* self, void* edx, void* attacker, int activity);
bool can_knock_back(const void* e) {
    __try { return knockback_stub && (*static_cast<void* const* const*>(e))[slot_knockback] == knockback_stub; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_knockback(void* e, int activity, bool& started) {
    __try {
        started = reinterpret_cast<KnockbackFn>((*static_cast<void***>(e))[slot_knockback])(e, nullptr, nullptr, activity);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_vector(void* at, const float* v) {
    __try { std::memcpy(at, v, 3 * sizeof(float)); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The flying animation for a push, from its direction seen from the NPC (yaw +0x414).
int knockback_activity(const void* e, const float* v) {
    float angles[3] = {};
    if (!read_vector(static_cast<const unsigned char*>(e) + abs_rotation, angles)) return act_flying_back;
    const float yaw = angles[1] * 3.14159265f / 180.0f;
    const float forward = v[0] * std::cos(yaw) + v[1] * std::sin(yaw);
    const float left = -v[0] * std::sin(yaw) + v[1] * std::cos(yaw);
    if (std::fabs(forward) >= std::fabs(left)) return forward >= 0 ? act_flying_forward : act_flying_back;
    return left >= 0 ? act_flying_left : act_flying_right;
}
bool knock_back(void* e, const float* v) {
    const int first = knockback_activity(e, v);
    for (int activity : {first, act_flying_back, act_flying_forward, act_flying_right, act_flying_left}) {
        bool started = false;
        if (!call_knockback(e, activity, started)) return false;
        if (started) return write_vector(static_cast<unsigned char*>(e) + knockback_velocity, v);
    }
    return false; // the NPC may not be knocked back now (in a conversation, dead, ...) or has no flying animation
}

// Physics props (b0.5.44): moved by the physics engine, not by the entity's velocity. Their
// IPhysicsObject (CBaseEntity +0x36c, vphysics.dll's CPhysicsObject, vtable rva 0xc9db0):
// slot 39 SetVelocity(const Vector*, const AngularImpulse*) (wakes the object; null keeps the spin),
// slot 40 GetVelocity(Vector*, AngularImpulse*). Inches a second, like the rest of the game.
constexpr std::size_t move_type = 0x35c;
constexpr int movetype_vphysics = 7;
constexpr std::size_t physics_object = 0x36c, slot_set_physics_velocity = 39, slot_get_physics_velocity = 40;
constexpr std::uint32_t rva_physics_object_vtable = 0xc9db0, rva_physics_set_velocity = 0x183b0, rva_physics_get_velocity = 0x17f50;
const unsigned char physics_set_code[8] = {0x56, 0x57, 0x8B, 0xF9, 0x8B, 0x07, 0xFF, 0x90}; // push esi; push edi; mov edi,ecx; mov eax,[edi]; call [eax+..]
const unsigned char physics_get_code[8] = {0x8B, 0x54, 0x24, 0x04, 0x85, 0xD2, 0x56, 0x8B}; // mov edx,[esp+4]; test edx,edx; push esi; mov
typedef void(__fastcall* PhysicsVelocityFn)(void* self, void* edx, float* velocity, float* spin);
const void* physics_vtable = nullptr;
bool physics_checked = false;
// The entity's physics object if it is the analyzed vphysics.dll's kind; null otherwise.
void* physics_of(const void* e) {
    if (!physics_checked) {
        if (HMODULE vphysics = GetModuleHandleW(L"vphysics.dll")) {
            physics_checked = true;
            auto* base = reinterpret_cast<unsigned char*>(vphysics);
            auto* const* vt = reinterpret_cast<unsigned char* const*>(base + rva_physics_object_vtable);
            __try {
                if (vt[slot_set_physics_velocity] == base + rva_physics_set_velocity && vt[slot_get_physics_velocity] == base + rva_physics_get_velocity &&
                    matches_code(base + rva_physics_set_velocity, physics_set_code, sizeof(physics_set_code)) &&
                    matches_code(base + rva_physics_get_velocity, physics_get_code, sizeof(physics_get_code)))
                    physics_vtable = vt;
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }
    if (!physics_vtable) return nullptr;
    __try {
        // Only entities the physics engine moves (m_MoveType +0x35c == MOVETYPE_VPHYSICS, 7 in this
        // build): characters have a physics object too (a shadow that follows them).
        if (*reinterpret_cast<const int*>(static_cast<const unsigned char*>(e) + move_type) != movetype_vphysics) return nullptr;
        void* object = *reinterpret_cast<void* const*>(static_cast<const unsigned char*>(e) + physics_object);
        return object && *static_cast<const void* const*>(object) == physics_vtable ? object : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool push_physics(void* object, const float* v, bool add) {
    float velocity[3] = {v[0], v[1], v[2]};
    auto* const* vt = static_cast<void* const*>(physics_vtable);
    __try {
        if (add) {
            float now[3] = {};
            reinterpret_cast<PhysicsVelocityFn>(vt[slot_get_physics_velocity])(object, nullptr, now, nullptr);
            for (int i = 0; i < 3; ++i) velocity[i] += now[i];
        }
        reinterpret_cast<PhysicsVelocityFn>(vt[slot_set_physics_velocity])(object, nullptr, velocity, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}

bool init_entity_actions(void* vampire, const char* profile) {
    impulse_fn = set_velocity_fn = nullptr;
    if (!vampire || !profile || std::strcmp(profile, actions_profile)) return false;
    auto* base = static_cast<unsigned char*>(vampire);
    const HMODULE module = static_cast<HMODULE>(vampire);
    if (matches_code(base + rva_impulse, impulse_code, sizeof(impulse_code)) && mentions_string(base + rva_impulse, 0x40, "CBaseEntity::ApplyAbsVelocityImpulse", module))
        impulse_fn = reinterpret_cast<VectorFn>(base + rva_impulse);
    if (matches_code(base + rva_set_velocity, set_velocity_code, sizeof(set_velocity_code)) && mentions_string(base + rva_set_velocity, 0x40, "CBaseEntity::SetAbsVelocity", module))
        set_velocity_fn = reinterpret_cast<VectorFn>(base + rva_set_velocity);
    set_ground_fn = nullptr;
    if (matches_code(base + rva_set_ground, set_ground_code, sizeof(set_ground_code)) && mentions_string(base + rva_set_ground, 0x40, "CBaseEntity::SetGroundEntity", module))
        set_ground_fn = reinterpret_cast<SetGroundFn>(base + rva_set_ground);
    knockback_stub = nullptr;
    std::int32_t rel = 0;
    if (matches_code(base + rva_knockback, knockback_code, sizeof(knockback_code)) && base[rva_knockback_stub] == 0xE9) {
        std::memcpy(&rel, base + rva_knockback_stub + 1, 4);
        if (base + rva_knockback_stub + 5 + rel == base + rva_knockback) knockback_stub = base + rva_knockback_stub;
    }
    physics_checked = false; // vphysics.dll is checked at the first push (it may load after vampire.dll)
    physics_vtable = nullptr;
    return impulse_fn && set_velocity_fn;
}

bool entity_velocity(std::uint32_t ref, float (&velocity)[3]) {
    if (GetCurrentThreadId() != data_thread || !world_level_running()) return false;
    const void* e = entity_from_ref(ref);
    return e && read_vector(static_cast<const unsigned char*>(e) + abs_velocity, velocity);
}

bool push_entity(std::uint32_t ref, const float (&velocity)[3], bool add) {
    if (GetCurrentThreadId() != data_thread || !world_level_running()) return false;
    for (float f : velocity)
        if (!std::isfinite(f) || std::fabs(f) > 10000.0f) return false;
    const VectorFn fn = add ? impulse_fn : set_velocity_fn;
    void* e = const_cast<void*>(entity_from_ref(ref));
    if (!fn || !e || e == entity_by_index(0)) return false; // not the world itself
    // An NPC: the game's flying knockback with this velocity (b0.5.44).
    if (can_knock_back(e)) {
        float v[3] = {velocity[0], velocity[1], velocity[2]};
        if (add) {
            float now[3] = {};
            if (read_vector(static_cast<const unsigned char*>(e) + abs_velocity, now))
                for (int i = 0; i < 3; ++i) v[i] += now[i];
        }
        return knock_back(e, v);
    }
    // A physics prop: its physics object's velocity (b0.5.44).
    if (void* object = physics_of(e)) return push_physics(object, velocity, add);
    // Upwards: off the ground first, or a character standing there ignores its velocity.
    if (velocity[2] > 0 && set_ground_fn) call_set_ground(e);
    return call_vector(fn, e, velocity);
}

bool entity_position(std::uint32_t ref, float (&origin)[3]) {
    if (GetCurrentThreadId() != data_thread || !world_level_running()) return false;
    const void* e = entity_from_ref(ref);
    const void* at = e ? call_abs_origin(e) : nullptr;
    return at && read_vector(at, origin);
}

bool classname_matches(const std::string& classname, const char* pattern) {
    if (!pattern || !*pattern) return true;
    const std::size_t n = std::strlen(pattern);
    if (pattern[n - 1] == '*') return classname.size() >= n - 1 && _strnicmp(classname.c_str(), pattern, n - 1) == 0;
    return _stricmp(classname.c_str(), pattern) == 0;
}

unsigned parse_find_flags(const char* text, bool& ok) {
    ok = true;
    unsigned flags = 0;
    std::string word;
    for (const char* c = text ? text : "";; ++c) {
        if (*c && *c != ' ' && *c != ',' && *c != '|' && *c != '+') { word += static_cast<char>(std::tolower(static_cast<unsigned char>(*c))); continue; }
        if (!word.empty()) {
            if (word == "characters") flags |= find_characters;
            else if (word == "alive") flags |= find_alive | find_characters;
            else if (word == "noplayer" || word == "no_player") flags |= find_no_player;
            else ok = false;
            word.clear();
        }
        if (!*c) break;
    }
    return flags;
}

bool find_entities(const float (&center)[3], float radius, const char* classname, unsigned flags, int limit, std::vector<FoundEntity>& out) {
    out.clear();
    if (GetCurrentThreadId() != data_thread || !world_level_running() || !(radius >= 0) || !std::isfinite(radius)) return false;
    for (float c : center) if (!std::isfinite(c)) return false;
    if (limit <= 0 || limit > 512) limit = 512;
    const void* player = entity_by_index(1);
    for (int i = 1; i < max_entities; ++i) {
        const void* e = entity_by_index(i);
        if (!e || ((flags & find_no_player) && e == player)) continue;
        const std::string cls = entity_classname(e);
        if (!classname_matches(cls, classname)) continue;
        if ((flags & find_characters) && !is_character(e)) continue;
        if ((flags & find_alive) && e != player && rtti_derives_from(e, ".?AVCAI_BaseNPC@@") && read_int(e, npc_state) == npc_state_dead) continue;
        float o[3];
        const void* at = call_abs_origin(e);
        if (!at || !read_vector(at, o)) continue;
        const float dx = o[0] - center[0], dy = o[1] - center[1], dz = o[2] - center[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > radius) continue;
        out.push_back({entity_handle(e), cls, entity_name(e), d});
    }
    std::sort(out.begin(), out.end(), [](const FoundEntity& a, const FoundEntity& b) { return a.distance < b.distance; });
    if (out.size() > static_cast<std::size_t>(limit)) out.resize(static_cast<std::size_t>(limit));
    return true;
}

std::string format_entity_records(const std::vector<EntityRecord>& records) {
    std::string out;
    for (const auto& r : records) {
        if (r.values.empty()) continue;
        char where[96];
        sprintf_s(where, "%.2f %.2f %.2f", static_cast<double>(r.position[0]), static_cast<double>(r.position[1]), static_cast<double>(r.position[2]));
        out += std::to_string(r.index) + '\t' + escape(r.classname) + '\t' + escape(r.name) + '\t' + where;
        for (const auto& v : r.values) out += '\t' + escape(v.first) + '\t' + escape(v.second);
        out += '\n';
    }
    return out;
}

std::vector<EntityRecord> parse_entity_records(const std::string& text) {
    std::vector<EntityRecord> out;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        std::vector<std::string> f;
        std::size_t from = 0;
        for (;;) {
            const std::size_t tab = line.find('\t', from);
            f.push_back(unescape(line.substr(from, tab == std::string::npos ? std::string::npos : tab - from)));
            if (tab == std::string::npos) break;
            from = tab + 1;
        }
        if (f.size() < 6 || (f.size() - 4) % 2 != 0) continue;
        EntityRecord r;
        char* index_end = nullptr;
        errno = 0;
        const long index = std::strtol(f[0].c_str(), &index_end, 10);
        if (errno || index_end != f[0].c_str() + f[0].size() || index <= 0 || index >= max_entities) continue;
        r.index = static_cast<int>(index);
        r.classname = f[1];
        r.name = f[2];
        char extra = 0;
        if (f[3].find('\0') != std::string::npos ||
            sscanf_s(f[3].c_str(), "%f %f %f %c", &r.position[0], &r.position[1], &r.position[2], &extra, 1u) != 3 ||
            !std::isfinite(r.position[0]) || !std::isfinite(r.position[1]) || !std::isfinite(r.position[2])) continue;
        for (std::size_t k = 4; k + 1 < f.size(); k += 2)
            if (valid_entity_data_key(f[k].c_str()) && valid_typed(f[k + 1])) r.values.emplace_back(lower(f[k].c_str()), f[k + 1]);
        if (!r.values.empty()) out.push_back(r);
    }
    return out;
}
}
