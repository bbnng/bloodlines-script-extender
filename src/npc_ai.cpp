#include "npc_ai.h"
#include "blse_api.h"
#include "entity_outputs.h"
#include "game_entities.h"
#include "game_events.h"
#include "gameplay_events.h"
#include "inline_hook.h"
#include "menus.h"
#include "models.h"
#include "module_check.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>
namespace blse {
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t rva_add_relationship = 0x332ca0, rva_set_enemy = 0x279a50, rva_schedule_id = 0x2c47e0,
                        rva_set_schedule = 0x280e50, rva_move_to_goal = 0x2800c0, rva_set_state = 0x26e340,
                        rva_set_look = 0x26a2a0, rva_inspection = 0x28fb70, rva_create = 0x0a9ab0, rva_spawn = 0x1d1280,
                        rva_set_origin = 0x0b2be0, rva_has_condition = 0x269aa0;
// b0.5.49: the shared schedules are not found by name (the game's lookup knows only each NPC kind's own
// schedules), so BLSE gives their numbers. Names come from the table GetScheduleName uses (rva 0x2c36b0,
// 0x5d1488), but that table does not match the numbers the game registers (the calls from rva 0x2ca000
// on: push id; push name; mov ecx, 0x1090ff08): it lacks SCHED_IDLE_PATHCORNER (3), so from its index 3
// on a name's number is index + 1 (SCHED_DIE_RAGDOLL 44, SCHED_WAIT_FOR_SCRIPT 45), and its Troika part
// has two names glued together (index 73, a missing comma), so only the base AI schedules are used:
// table indexes 0..66, numbers 0..67. Index 44 sent the NPCs into SCHED_DIE_RAGDOLL (the moan).
constexpr std::uint32_t rva_force_schedule = 0x2ae7f0, rva_shared_schedule_names = 0x5d1488;
constexpr int shared_schedule_count = 67;
constexpr std::size_t schedule_interrupts = 0x14bc;
constexpr std::uint32_t change_schedule_bits = 0x82000000u;
// The bit IsScheduleValid (rva 0x280ff0) reads to end the running schedule ("-" or a forced one);
// it is only read while the NPC's navigator is not moving it, so a walking NPC walks on first.
constexpr std::uint32_t end_schedule_bit = 0x02000000u;
constexpr std::size_t forced_schedule = 0x65c8;
// CAI_BaseNPC::ForceSchedule(type, bool) (rva 0x2ae750, thiscall, ret 8): the game's own
// immediate change (GetScheduleOfType, ForceScheduleChange, SetSchedule), used by its Faint and
// FleeAndDie inputs. Refuses a dead or dying NPC itself. mov eax,[esp+4]; push esi; push eax;
// mov esi,ecx; call GetScheduleOfType
constexpr std::uint32_t rva_force_now = 0x2ae750, rva_force_now_inner = 0x2ae780;
const unsigned char force_now_code[9] = {0x8B, 0x44, 0x24, 0x04, 0x56, 0x50, 0x8B, 0xF1, 0xE8};
// push esi; mov esi,ecx; mov eax,7; cmp [esi+5CC0h],eax (state dead)
const unsigned char force_now_inner_code[14] = {0x56, 0x8B, 0xF1, 0xB8, 0x07, 0x00, 0x00, 0x00, 0x39, 0x86, 0xC0, 0x5C, 0x00, 0x00};
// mov eax,[esp+4]; mov [ecx+65C8h],eax; retn 4
const unsigned char force_schedule_code[13] = {0x8B, 0x44, 0x24, 0x04, 0x89, 0x81, 0xC8, 0x65, 0x00, 0x00, 0xC2, 0x04, 0x00};
// push ecx; push ebx; push ebp; push esi; mov esi,ecx; test esi,esi; push edi; jz; mov ecx,[esi+26Ch]
const unsigned char add_relationship_code[16] = {0x51, 0x53, 0x55, 0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x57, 0x74, 0x11, 0x8B, 0x8E, 0x6C, 0x02, 0x00};
// (mov edx,[abs]) push esi; mov esi,ecx; push edi; mov eax,[esi+5CE0h]
const unsigned char set_enemy_code[10] = {0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x86, 0xE0, 0x5C, 0x00, 0x00};
// sub esp,100h; push ebx; mov ebx,[esp+108h]; push esi; push edi
const unsigned char schedule_id_code[16] = {0x81, 0xEC, 0x00, 0x01, 0x00, 0x00, 0x53, 0x8B, 0x9C, 0x24, 0x08, 0x01, 0x00, 0x00, 0x56, 0x57};
// push ebx; push ebp; mov ebp,[esp+0Ch]; push esi; mov esi,ecx; push edi
const unsigned char set_schedule_code[10] = {0x53, 0x55, 0x8B, 0x6C, 0x24, 0x0C, 0x56, 0x8B, 0xF1, 0x57};
// sub esp,40h; mov eax,[esp+44h]; push ebx; push esi; push edi; push eax; mov esi,ecx
const unsigned char move_to_goal_code[13] = {0x83, 0xEC, 0x40, 0x8B, 0x44, 0x24, 0x44, 0x53, 0x56, 0x57, 0x50, 0x8B, 0xF1};
// push ebx; push esi; mov esi,ecx; push edi; mov edi,[esp+10h]; mov ebx,[esi+5CC0h]
const unsigned char set_state_code[15] = {0x53, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x7C, 0x24, 0x10, 0x8B, 0x9E, 0xC0, 0x5C, 0x00, 0x00};
// mov eax,[ecx+5CDCh]; mov ecx,[esp+4]; mov [eax+10h],ecx; retn 4
const unsigned char set_look_code[16] = {0x8B, 0x81, 0xDC, 0x5C, 0x00, 0x00, 0x8B, 0x4C, 0x24, 0x04, 0x89, 0x48, 0x10, 0xC2, 0x04, 0x00};
// push esi; mov esi,ecx; cmp dword ptr [esi+63B4h],0BF800000h
const unsigned char inspection_code[13] = {0x56, 0x8B, 0xF1, 0x81, 0xBE, 0xB4, 0x63, 0x00, 0x00, 0x00, 0x00, 0x80, 0xBF};
// (mov eax,[abs]; mov edx,[abs]) push esi; push edi; mov eax,[eax]; mov edi,[esp+0Ch]; push edi
const unsigned char create_code_tail[9] = {0x56, 0x57, 0x8B, 0x00, 0x8B, 0x7C, 0x24, 0x0C, 0x57};
// push esi; push edi; mov edi,[esp+0Ch]; test edi,edi; jz
const unsigned char spawn_code[10] = {0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x85, 0xFF, 0x0F, 0x84};
// push esi; mov esi,ecx; test esi,esi; push edi; jz; mov ecx,[esi+26Ch]
const unsigned char set_origin_code[10] = {0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x57, 0x74, 0x11, 0x8B, 0x8E};
// CAI_BaseNPC::HasCondition(int) (b0.5.48): push esi; mov esi,[esp+8]; push edi; cmp esi,1000000000;
// mov edi,ecx; jl: ids below 1e9 are translated through the NPC's condition table first.
const unsigned char has_condition_code[16] = {0x56, 0x8B, 0x74, 0x24, 0x08, 0x57, 0x81, 0xFE, 0x00, 0xCA, 0x9A, 0x3B, 0x8B, 0xF9, 0x7C, 0x05};

constexpr std::size_t classname_offset = 0x11c, name_offset = 0x26c;
constexpr std::size_t npc_state_offset = 0x5cc0, npc_enemy_offset = 0x5ce0, npc_schedule_offset = 0x5c38, schedule_name = 0x40;
constexpr std::size_t npc_senses_offset = 0x5cdc, senses_look = 0x10, npc_fov = 0x1574, npc_goal = 0x5de8;
constexpr std::size_t inspection_level = 0x63b0, vision_base = 0x63b4, vision_now = 0x63b8, hearing_base = 0x63bc, hearing_now = 0x63c0;
constexpr std::size_t slot_classify = 94, slot_abs_origin = 217, slot_relation_type = 404, slot_relation_priority = 405,
                      slot_update_enemy_memory = 544;
constexpr std::size_t enemy_memory_info = 0x3d4; // the third argument the game passes (an address in the enemy)
// The active weapon (b0.5.48): its handle at +0x19a4 (CBaseCombatCharacter::GetActiveWeapon 0x1032e7b0);
// the weapon's clip at +0x74c (the ranged weapons' range check 0x1024f670 reads it: 0 or less is
// "no ammo").
constexpr std::size_t active_weapon_offset = 0x19a4, weapon_clip_offset = 0x74c;
constexpr int max_condition_id = 256; // the ids asked by npc_conditions (the game's own go to about 110)
constexpr int state_idle = 1, state_combat = 2, state_alert = 3, state_script = 4, state_dead = 7, state_dialog = 12;
constexpr int schedule_idle_walk = 2;                        // what aiscripted_schedule passes
constexpr int act_walk = 9, act_run = 19, act_crawl = 34;     // the movement activities it picks from
constexpr float table_value = -1.0f;                         // a multiplier base taken from the level's table
// Following (BLSE's own: the game's follower code ends the game for NPCs in a squad, and most NPCs
// ignore a leader): checked twice a second, the NPC is sent after its leader when it is further
// than follow_far, running beyond follow_run; again when the leader moved follow_moved from where
// it was sent.
constexpr DWORD follow_check_ms = 500;
constexpr float follow_far = 160.0f, follow_run = 420.0f, follow_moved = 96.0f;

MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
bool available = false;
bool force_now_available = false; // ForceSchedule matched the analyzed build
unsigned char* base = nullptr;
InlineHook schedule_hook;
char goal_name[] = "blse_goal"; // the markers' name (BLSE stays loaded while the game runs)

typedef void(__fastcall* AddRelationshipFn)(void*, void*, void*, int, int);
typedef void(__fastcall* SetEnemyFn)(void*, void*, void*);
typedef int(__fastcall* ScheduleIdFn)(void*, void*, const char*, const char*);
typedef void(__fastcall* SetScheduleFn)(void*, void*, void*);
typedef char(__fastcall* MoveToGoalFn)(void*, void*, int, void*, int);
typedef char(__fastcall* SetStateFn)(void*, void*, int);
typedef void(__fastcall* FloatFn)(void*, void*, float);
typedef void(__fastcall* VoidFn)(void*, void*);
typedef int(__fastcall* EntityIntFn)(void*, void*, const void*);
typedef int(__fastcall* IntFn)(void*, void*);
typedef char(__fastcall* EnemyMemoryFn)(void*, void*, void*, const void*, void*);
typedef const void*(__fastcall* OriginFn)(const void*, void*);
typedef void*(__cdecl* CreateFn)(const char*, const float*, const float*, void*);
typedef int(__cdecl* SpawnFn)(void*);
typedef void(__fastcall* SetOriginFn)(void*, void*, const float*);

bool code_is(const void* code, const unsigned char* expected, std::size_t n) {
    __try { return std::memcmp(code, expected, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
template <class T> T at(std::uint32_t rva) { return reinterpret_cast<T>(base + rva); }
void* vfunc(const void* e, std::size_t slot) { return (*static_cast<void* const* const*>(e))[slot]; }

int read_int(const void* e, std::size_t offset) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(e) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
float read_float(const void* e, std::size_t offset) {
    __try { return *reinterpret_cast<const float*>(static_cast<const unsigned char*>(e) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
const void* read_pointer(const void* e, std::size_t offset) {
    __try { return *reinterpret_cast<const void* const*>(static_cast<const unsigned char*>(e) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool write_float(void* e, std::size_t offset, float v) {
    __try { *reinterpret_cast<float*>(static_cast<unsigned char*>(e) + offset) = v; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_pointer(void* e, std::size_t offset, const void* v) {
    __try { *reinterpret_cast<const void**>(static_cast<unsigned char*>(e) + offset) = v; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// A schedule's name ("" if none or unreadable), up to 127 characters.
void schedule_text(const void* schedule, char (&out)[128]) {
    out[0] = 0;
    if (!schedule) return;
    __try {
        const char* p = *reinterpret_cast<const char* const*>(static_cast<const unsigned char*>(schedule) + schedule_name);
        std::size_t i = 0;
        if (p) for (; i < sizeof(out) - 1 && p[i]; ++i) out[i] = p[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

bool ready() { return available && GetCurrentThreadId() == main_thread && world_level_running(); }
bool is_npc(const void* e) { return e && rtti_derives_from(e, ".?AVCAI_BaseNPC@@"); }
// An NPC by index or handle, or null.
void* npc_of(std::uint32_t ref) {
    const void* e = entity_from_ref(ref);
    return is_npc(e) ? const_cast<void*>(e) : nullptr;
}
// The NPC may be steered now: alive, not in a scripted sequence or a conversation.
bool steerable(const void* npc) {
    const int s = read_int(npc, npc_state_offset);
    return s != state_dead && s != state_script && s != state_dialog;
}

// --- calls (faults contained) ---
bool call_add_relationship(void* npc, void* target, int disposition, int priority) {
    __try { at<AddRelationshipFn>(rva_add_relationship)(npc, nullptr, target, disposition, priority); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_relation(void* npc, const void* target, int& disposition, int& priority) {
    __try {
        disposition = reinterpret_cast<EntityIntFn>(vfunc(npc, slot_relation_type))(npc, nullptr, target);
        priority = reinterpret_cast<EntityIntFn>(vfunc(npc, slot_relation_priority))(npc, nullptr, target);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_set_enemy(void* npc, void* target) {
    __try {
        at<SetEnemyFn>(rva_set_enemy)(npc, nullptr, target);
        if (target) {
            const void* where = reinterpret_cast<OriginFn>(vfunc(target, slot_abs_origin))(target, nullptr);
            if (where)
                reinterpret_cast<EnemyMemoryFn>(vfunc(npc, slot_update_enemy_memory))(npc, nullptr, target, where,
                                                                                      static_cast<unsigned char*>(target) + enemy_memory_info);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_set_state(void* npc, int state) {
    __try { at<SetStateFn>(rva_set_state)(npc, nullptr, state); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}
// The game's number for the name at `index` of GetScheduleName's table (see above), -1 if not usable.
int shared_schedule_number(int index) {
    if (index < 0 || index >= shared_schedule_count) return -1;
    return index < 3 ? index : index + 1;
}
namespace {
// A shared schedule's number by its name ("SCHED_WAIT_FOR_SCRIPT" or "WAIT_FOR_SCRIPT"), or -1.
int shared_schedule_id(const char* name) {
    if (!name) return -1;
    const char* bare = _strnicmp(name, "SCHED_", 6) == 0 ? name + 6 : name;
    __try {
        const char* const* table = reinterpret_cast<const char* const*>(base + rva_shared_schedule_names);
        for (int k = 0; k < shared_schedule_count; ++k) {
            const char* n = table[k];
            if (n && _strnicmp(n, "SCHED_", 6) == 0 && _stricmp(n + 6, bare) == 0) return shared_schedule_number(k);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return -1;
}
bool call_force_schedule(void* npc, int id) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, int)>(base + rva_force_schedule)(npc, nullptr, id);
        *reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(npc) + schedule_interrupts) |= change_schedule_bits;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The game's immediate change; then an end or a schedule still asked for earlier (a 'still' that
// just ended sent "-", which would end the new schedule at the NPC's next think) is dropped.
bool call_force_schedule_now(void* npc, int id) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, int, int)>(base + rva_force_now)(npc, nullptr, id, 0);
        *reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(npc) + schedule_interrupts) &= ~end_schedule_bit;
        *reinterpret_cast<int*>(static_cast<unsigned char*>(npc) + forced_schedule) = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int call_schedule_id(void* npc, const char* name) {
    __try { return at<ScheduleIdFn>(rva_schedule_id)(npc, nullptr, name, "BLSE start_schedule"); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int call_classify(void* npc) {
    __try { return reinterpret_cast<IntFn>(vfunc(npc, slot_classify))(npc, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool call_move(void* npc, void* goal, int activity, bool& started) {
    __try { started = at<MoveToGoalFn>(rva_move_to_goal)(npc, nullptr, schedule_idle_walk, goal, activity) != 0; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_set_look(void* npc, float distance) {
    __try { at<FloatFn>(rva_set_look)(npc, nullptr, distance); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_inspection(void* npc) {
    __try { at<VoidFn>(rva_inspection)(npc, nullptr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* call_create(const char* classname, const float* origin) {
    const float angles[3] = {0, 0, 0};
    __try { return at<CreateFn>(rva_create)(classname, origin, angles, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool call_spawn(void* e) {
    __try { return at<SpawnFn>(rva_spawn)(e) >= 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_set_origin(void* e, const float* origin) {
    __try { at<SetOriginFn>(rva_set_origin)(e, nullptr, origin); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool position_of(const void* e, float (&out)[3]) {
    __try {
        const float* p = static_cast<const float*>(reinterpret_cast<OriginFn>(vfunc(e, slot_abs_origin))(e, nullptr));
        if (!p) return false;
        out[0] = p[0]; out[1] = p[1]; out[2] = p[2];
        return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
float distance(const float (&a)[3], const float (&b)[3]) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}

// --- goals: marker entities ---
// The game keeps the goal entity as a plain pointer (m_pGoalEnt) and reads it again while the NPC
// walks, so the goal is never the target itself (it could be removed meanwhile) but a marker placed
// where the target is: an info_target named "blse_goal" that BLSE never removes.
bool is_marker(const void* e) {
    char cls[128], name[128];
    read_entity_string(e, classname_offset, cls);
    if (_stricmp(cls, "info_target") != 0) return false;
    read_entity_string(e, name_offset, name);
    return _stricmp(name, goal_name) == 0;
}
// The marker for `npc`: the one it walks to already, else one no NPC uses (also markers restored
// from a save), else a new one. The NPC's goal pointer is only compared with entities that exist,
// never followed (it may point to an entity that is gone).
void* marker_for(const void* npc, const float (&position)[3]) {
    const void* mine = read_pointer(npc, npc_goal);
    std::vector<const void*> markers, used;
    for (int i = 2; i < max_entities; ++i) {
        const void* e = entity_by_index(i);
        if (!e) continue;
        if (is_marker(e)) markers.push_back(e);
        else if (e != npc && is_npc(e)) {
            if (const void* g = read_pointer(e, npc_goal)) used.push_back(g);
        }
    }
    void* chosen = nullptr;
    for (const void* m : markers) if (m == mine) chosen = const_cast<void*>(m);
    for (std::size_t k = 0; !chosen && k < markers.size(); ++k) {
        bool taken = false;
        for (const void* u : used) taken = taken || u == markers[k];
        if (!taken) chosen = const_cast<void*>(markers[k]);
    }
    if (chosen) return call_set_origin(chosen, position) ? chosen : nullptr;
    void* created = call_create("info_target", position);
    if (!created) return nullptr;
    if (!write_pointer(created, name_offset, goal_name) || !call_spawn(created)) return nullptr;
    return entity_handle(created) != no_entity ? created : nullptr;
}

bool start_move(void* npc, const float (&position)[3], bool run) {
    if (!steerable(npc)) return false;
    void* goal = marker_for(npc, position);
    if (!goal) return false;
    const int kind = call_classify(npc);
    const int activity = kind == 5 || kind == 6 ? act_crawl : run ? act_run : act_walk; // as aiscripted_schedule does
    bool started = false;
    return call_move(npc, goal, activity, started) && started;
}

// --- following ---
struct Follower { std::uint32_t npc, leader; float sent_to[3]; bool sent; char walking[128]; };
std::vector<Follower> followers;
bool call_has_condition(void* npc, int id) {
    typedef bool (__fastcall* HasConditionFn)(void*, void*, int);
    __try { return at<HasConditionFn>(rva_has_condition)(npc, nullptr, id); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// The NPC has a living enemy and hates it.
bool has_hated_enemy(void* npc) {
    const std::uint32_t h = static_cast<std::uint32_t>(read_int(npc, npc_enemy_offset));
    const void* enemy = h != no_entity ? entity_from_handle(h) : nullptr;
    if (!enemy || enemy == npc) return false;
    if (rtti_derives_from(enemy, ".?AVCAI_BaseNPC@@") && read_int(enemy, npc_state_offset) == state_dead) return false;
    int disposition = 0, priority = 0;
    return call_relation(npc, enemy, disposition, priority) && disposition == 1; // D_HT
}

void follow_tick() {
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    if (followers.empty() || now - last < follow_check_ms) return;
    last = now;
    for (std::size_t k = 0; k < followers.size();) {
        Follower& f = followers[k];
        void* npc = const_cast<void*>(entity_from_handle(f.npc));
        const void* leader = entity_from_handle(f.leader);
        if (!npc || !leader || read_int(npc, npc_state_offset) == state_dead) { followers.erase(followers.begin() + static_cast<std::ptrdiff_t>(k)); continue; }
        ++k;
        const int s = read_int(npc, npc_state_offset);
        // A fight, a scripted sequence or a conversation goes first. A fight is also an NPC that lost
        // sight of an enemy it still hates (state alert or hunting while it looks for it): sending it
        // back to its leader there ended its fights (b0.5.48).
        if (!steerable(npc) || s == state_combat || has_hated_enemy(npc)) continue;
        float at_npc[3], at_leader[3];
        if (!position_of(npc, at_npc) || !position_of(leader, at_leader)) continue;
        const float d = distance(at_npc, at_leader);
        if (d <= follow_far) { f.sent = false; continue; }
        char schedule[128];
        schedule_text(read_pointer(npc, npc_schedule_offset), schedule);
        if (f.sent && distance(f.sent_to, at_leader) < follow_moved && std::strcmp(schedule, f.walking) == 0) continue; // on its way
        // `f` must not be used after start_move: the schedule change it causes is published to native
        // subscribers at once, and one may add or remove followers (the vector may move).
        const std::uint32_t id = f.npc;
        if (start_move(npc, at_leader, d > follow_run)) {
            schedule_text(read_pointer(npc, npc_schedule_offset), schedule); // the walk, as this NPC's kind names it
            for (auto& g : followers) {
                if (g.npc != id) continue;
                g.sent = true;
                std::memcpy(g.sent_to, at_leader, sizeof(at_leader));
                strncpy_s(g.walking, schedule, _TRUNCATE);
                break;
            }
        }
    }
}

// --- events ---
bool wanted(const char* topic) { return bus && GetCurrentThreadId() == main_thread && bus->subscriber_count(topic); }
void add(std::string& s, const char* field, bool last = false) {
    s += field ? field : "";
    if (!last) s.push_back('\0');
}
void add_npc(std::string& s, const void* npc) {
    char text[128], number[16];
    sprintf_s(number, "%u", static_cast<unsigned>(entity_handle(npc)));
    add(s, number);
    read_entity_string(npc, classname_offset, text);
    add(s, text);
    read_entity_string(npc, name_offset, text);
    add(s, text);
}
void publish(const char* topic, const std::string& payload) {
    try {
        InternalsScope internals; // Python gets it at the next safe point (the NPC is mid-think)
        bus->publish(topic, payload.data(), payload.size());
    } catch (...) {}
}

void __fastcall hook_set_schedule(void* self, void* edx, void* schedule) {
    const auto original = reinterpret_cast<SetScheduleFn>(schedule_hook.original());
    if (!wanted(BLSE_MSG_NPC_SCHEDULE)) return original(self, edx, schedule);
    char old_name[128], new_name[128];
    schedule_text(read_pointer(self, npc_schedule_offset), old_name);
    original(self, edx, schedule);
    schedule_text(schedule, new_name);
    try {
        std::string payload;
        add_npc(payload, self);
        add(payload, old_name);
        add(payload, new_name, true);
        publish(BLSE_MSG_NPC_SCHEDULE, payload);
    } catch (...) {}
}

std::map<std::uint32_t, int> known_states; // NPC handle -> its last state (while anyone listens)
bool watching_states = false;
void on_level(const char*, const void*, std::size_t, void*) {
    known_states.clear();
    followers.clear(); // handles of the old level mean nothing now
}

void state_tick() {
    if (!wanted(BLSE_MSG_NPC_STATE)) {
        if (watching_states) { known_states.clear(); watching_states = false; }
        return;
    }
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    if (watching_states && now - last < 100) return;
    last = now;
    const bool first = !watching_states; // the first look only notes the states
    watching_states = true;
    std::map<std::uint32_t, int> seen;
    for (int i = 2; i < max_entities; ++i) {
        const void* e = entity_by_index(i);
        if (!is_npc(e)) continue;
        const std::uint32_t h = entity_handle(e);
        const int s = read_int(e, npc_state_offset);
        seen[h] = s;
        const auto it = known_states.find(h);
        if (first || it == known_states.end() || it->second == s) continue;
        std::string payload;
        add_npc(payload, e);
        add(payload, npc_state_name(it->second));
        add(payload, npc_state_name(s), true);
        publish(BLSE_MSG_NPC_STATE, payload);
    }
    known_states.swap(seen);
}
}

int parse_disposition(const char* text) {
    if (!text) return 0;
    static const char* const names[][2] = {{"hate", "D_HT"}, {"fear", "D_FR"}, {"like", "D_LI"}, {"neutral", "D_NU"}};
    for (int i = 0; i < 4; ++i)
        if (_stricmp(text, names[i][0]) == 0 || _stricmp(text, names[i][1]) == 0) return i + 1;
    return 0;
}
const char* disposition_name(int d) {
    static const char* const names[] = {"", "hate", "fear", "like", "neutral"};
    return d >= 1 && d <= 4 ? names[d] : "";
}
const char* npc_state_name(int state) {
    static const char* const names[] = {"none", "idle", "combat", "alert", "script", "playdead", "prone", "dead",
                                        "fleeing", "retreating", "cowering", "hunting", "dialog", "oblivious", "criminal_suspicion"};
    return state >= 0 && state < 15 ? names[state] : "unknown";
}

NpcAiResult install_npc_ai(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    log_fn = log;
    available = false;
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    base = reinterpret_cast<unsigned char*>(vampire);
    bus = &message_bus;
    main_thread = thread;
    struct Check { std::uint32_t rva; std::size_t skip; const unsigned char* code; std::size_t size; const char* what; };
    const Check checks[] = {
        {rva_add_relationship, 0, add_relationship_code, sizeof(add_relationship_code), "AddEntityRelationship"},
        {rva_set_enemy, 6, set_enemy_code, sizeof(set_enemy_code), "SetEnemy"},
        {rva_schedule_id, 0, schedule_id_code, sizeof(schedule_id_code), "schedule names"},
        {rva_move_to_goal, 0, move_to_goal_code, sizeof(move_to_goal_code), "ScheduledMoveToGoalEntity"},
        {rva_set_state, 0, set_state_code, sizeof(set_state_code), "SetState"},
        {rva_set_look, 0, set_look_code, sizeof(set_look_code), "SetDistLook"},
        {rva_inspection, 0, inspection_code, sizeof(inspection_code), "stealth perception"},
        {rva_create, 11, create_code_tail, sizeof(create_code_tail), "CreateNoSpawn"},
        {rva_spawn, 0, spawn_code, sizeof(spawn_code), "DispatchSpawn"},
        {rva_set_origin, 0, set_origin_code, sizeof(set_origin_code), "SetOrigin"},
        {rva_has_condition, 0, has_condition_code, sizeof(has_condition_code), "HasCondition"},
        {rva_force_schedule, 0, force_schedule_code, sizeof(force_schedule_code), "the forced schedule"},
    };
    force_now_available = false;
    for (const auto& c : checks) {
        if (!is_module_code(vampire, base + c.rva) || !code_is(base + c.rva + c.skip, c.code, c.size)) {
            static char reason[96];
            sprintf_s(reason, "the game's %s differs from the analyzed build", c.what);
            return {false, reason};
        }
    }
    if (!mentions_string(base + rva_create, 0x40, "CBaseEntity::CreateNoSpawn", vampire) ||
        !mentions_string(base + rva_set_origin, 0x40, "CBaseEntity::SetOrigin", vampire))
        return {false, "the game's entity creation differs from the analyzed build"};
    available = true;
    // Optional: without it 'still' asks for the schedule as ChangeSchedule does (the NPC walks on first).
    force_now_available = is_module_code(vampire, base + rva_force_now) && code_is(base + rva_force_now, force_now_code, sizeof(force_now_code)) &&
                          code_is(base + rva_force_now_inner, force_now_inner_code, sizeof(force_now_inner_code));
    if (!force_now_available && log) log("npc ai: schedules cannot be changed at once (the game's ForceSchedule differs); 'still' waits for the NPC's schedule to end");
    // SetSchedule: checked by the hook itself (its first bytes; an earlier install is kept).
    const HookResult r = schedule_hook.install(base + rva_set_schedule, set_schedule_code, 6, reinterpret_cast<void*>(&hook_set_schedule),
                                               internal_owner, "BLSE: NPC schedules");
    if (r != HookResult::installed && r != HookResult::already_installed && log) {
        char line[160];
        sprintf_s(line, "npc ai: schedule changes are not reported (%s)", describe(r));
        log(line);
    }
    static bool subscribed = false;
    if (!subscribed) {
        subscribed = true;
        message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_INIT, on_level, nullptr);
    }
    return {true, "relationships, enemies, schedules, moving, following, senses"};
}

bool npc_ai_available() { return available; }

void npc_ai_tick() {
    if (!available || GetCurrentThreadId() != main_thread || !world_level_running()) return;
    try { follow_tick(); } catch (...) {}
    try { state_tick(); } catch (...) {}
}

bool set_relationship(std::uint32_t npc_ref, std::uint32_t target_ref, int disposition, int priority) {
    if (!ready() || disposition < 1 || disposition > 4) return false;
    void* npc = npc_of(npc_ref);
    void* target = const_cast<void*>(entity_from_ref(target_ref));
    if (!npc || !target || npc == target) return false;
    return call_add_relationship(npc, target, disposition, priority);
}

bool relationship(std::uint32_t npc_ref, std::uint32_t target_ref, int& disposition, int& priority) {
    if (!ready()) return false;
    void* npc = npc_of(npc_ref);
    const void* target = entity_from_ref(target_ref);
    if (!npc || !target) return false;
    return call_relation(npc, target, disposition, priority);
}

bool set_enemy(std::uint32_t npc_ref, std::uint32_t target_ref) {
    if (!ready()) return false;
    void* npc = npc_of(npc_ref);
    if (!npc) return false;
    if (target_ref != no_entity) {
        void* target = const_cast<void*>(entity_from_ref(target_ref));
        // A character: the game's enemy memory reads character fields of the target.
        if (!target || target == npc || read_int(npc, npc_state_offset) == state_dead ||
            !rtti_derives_from(target, ".?AVCBaseCombatCharacter@@")) return false;
        return call_set_enemy(npc, target);
    }
    // Calming down: no enemy, back to idle, and the schedule it runs now (taking cover, chasing)
    // ends, so it picks a peaceful one; until then it stays "in combat" and will not talk.
    if (!call_set_enemy(npc, nullptr)) return false;
    const int s = read_int(npc, npc_state_offset);
    if (s == state_combat || s == state_alert) call_set_state(npc, state_idle);
    // The game's own ChangeSchedule with "-": ends the schedule without forcing another.
    fire_input(entity_handle(npc), "ChangeSchedule", "-", no_entity);
    return true;
}

std::uint32_t npc_enemy(std::uint32_t npc_ref) {
    if (!ready()) return no_entity;
    const void* npc = npc_of(npc_ref);
    if (!npc) return no_entity;
    const std::uint32_t h = static_cast<std::uint32_t>(read_int(npc, npc_enemy_offset));
    return h != no_entity && entity_from_handle(h) ? h : no_entity;
}

bool start_schedule(std::uint32_t npc_ref, const char* name) {
    if (!ready() || !name || !*name || std::strlen(name) > 120 || name[0] == '-') return false;
    void* npc = npc_of(npc_ref);
    if (!npc || !steerable(npc)) return false;
    const int shared = shared_schedule_id(name);
    if (shared >= 0) return call_force_schedule(npc, shared); // b0.5.49: by number (see above)
    if (call_schedule_id(npc, name) < 0) return false; // the NPC's kind has no such schedule
    // The game's own input: the schedule is forced once, then the NPC's AI carries on.
    return fire_input(entity_handle(npc), "ChangeSchedule", name, no_entity);
}

bool force_schedule_now(std::uint32_t npc_ref, const char* name) {
    if (!ready() || !force_now_available || !name) return false;
    void* npc = npc_of(npc_ref);
    if (!npc || !steerable(npc)) return false;
    const int shared = shared_schedule_id(name);
    if (shared <= 0) return false; // SCHED_NONE is no schedule
    if (!call_force_schedule_now(npc, shared)) return false;
    char now[128];
    schedule_text(read_pointer(npc, npc_schedule_offset), now);
    const char* bare = _strnicmp(name, "SCHED_", 6) == 0 ? name + 6 : name;
    return std::strstr(now, bare) != nullptr; // the NPC's kind may name it with its own prefix
}

const char* schedule_problem(std::uint32_t npc_ref, const char* name, int& state, int& id) {
    state = -1;
    id = -1;
    if (!ready()) return "the NPC AI functions are not installed";
    void* npc = npc_of(npc_ref);
    if (!npc) return "not an NPC";
    state = read_int(npc, npc_state_offset);
    if (!steerable(npc)) return "busy (dead, in a scripted scene or talking)";
    id = shared_schedule_id(name);
    if (id < 0) id = call_schedule_id(npc, name);
    if (id < 0) return "its kind has no such schedule";
    return nullptr;
}

bool npc_schedule(std::uint32_t npc_ref, std::string& name) {
    if (!ready()) return false;
    const void* npc = npc_of(npc_ref);
    if (!npc) return false;
    char text[128];
    schedule_text(read_pointer(npc, npc_schedule_offset), text);
    name = text;
    return true;
}

int npc_state(std::uint32_t npc_ref) {
    if (!ready()) return -1;
    const void* npc = npc_of(npc_ref);
    return npc ? read_int(npc, npc_state_offset) : -1;
}

bool move_npc(std::uint32_t npc_ref, std::uint32_t goal_ref, bool run) {
    if (!ready()) return false;
    void* npc = npc_of(npc_ref);
    const void* goal = entity_from_ref(goal_ref);
    float where[3];
    if (!npc || !goal || goal == npc || !position_of(goal, where)) return false;
    stop_following_for(npc);
    return start_move(npc, where, run);
}

bool move_npc_to(std::uint32_t npc_ref, const float (&position)[3], bool run) {
    if (!ready()) return false;
    for (float f : position)
        if (!std::isfinite(f) || std::fabs(f) > 65536.0f) return false;
    void* npc = npc_of(npc_ref);
    if (!npc) return false;
    stop_following_for(npc);
    return start_move(npc, position, run);
}

bool follow_npc(std::uint32_t npc_ref, std::uint32_t leader_ref) {
    if (!ready()) return false;
    void* npc = npc_of(npc_ref);
    if (!npc) return false;
    const std::uint32_t self = entity_handle(npc);
    if (leader_ref == no_entity) {
        stop_following_for(npc);
        return true;
    }
    const void* leader = entity_from_ref(leader_ref);
    if (!leader || leader == npc || read_int(npc, npc_state_offset) == state_dead) return false;
    const std::uint32_t lead = entity_handle(leader);
    if (lead == no_entity || self == no_entity) return false;
    try {
        stop_following_for(npc);
        Follower f = {self, lead, {0, 0, 0}, false, {0}};
        followers.push_back(f);
    } catch (...) { return false; }
    return true;
}

bool npc_conditions(std::uint32_t npc_ref, std::vector<int>& out) {
    out.clear();
    if (!ready()) return false;
    void* npc = const_cast<void*>(npc_of(npc_ref));
    if (!npc) return false;
    for (int id = 0; id < max_condition_id; ++id)
        if (call_has_condition(npc, id)) out.push_back(id);
    return true;
}

bool npc_weapon(std::uint32_t npc_ref, std::string& classname, int& clip) {
    classname.clear();
    clip = 0;
    if (!ready()) return false;
    const void* npc = npc_of(npc_ref);
    if (!npc) return false;
    const std::uint32_t h = static_cast<std::uint32_t>(read_int(npc, active_weapon_offset));
    const void* weapon = h != no_entity ? entity_from_handle(h) : nullptr;
    if (!weapon) return false;
    classname = entity_classname(weapon);
    clip = read_int(weapon, weapon_clip_offset);
    return true;
}

std::uint32_t npc_leader(std::uint32_t npc_ref) {
    if (!ready()) return no_entity;
    const void* npc = npc_of(npc_ref);
    if (!npc) return no_entity;
    const std::uint32_t self = entity_handle(npc);
    for (const auto& f : followers)
        if (f.npc == self && entity_from_handle(f.leader)) return f.leader;
    return no_entity;
}

void stop_following_for(const void* npc) {
    const std::uint32_t self = entity_handle(npc);
    for (std::size_t k = 0; k < followers.size();) {
        if (followers[k].npc == self) followers.erase(followers.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
}

bool npc_senses(std::uint32_t npc_ref, NpcSenses& out) {
    if (!ready()) return false;
    const void* npc = npc_of(npc_ref);
    if (!npc) return false;
    const void* senses = read_pointer(npc, npc_senses_offset);
    out.sight = senses ? read_float(senses, senses_look) : 0;
    const float cosine = read_float(npc, npc_fov);
    out.fov = static_cast<float>(2.0 * std::acos(std::fmax(-1.0, std::fmin(1.0, static_cast<double>(cosine)))) * 180.0 / 3.14159265358979);
    out.vision = read_float(npc, vision_now);
    out.hearing = read_float(npc, hearing_now);
    out.vision_set = read_float(npc, vision_base) != table_value;
    out.hearing_set = read_float(npc, hearing_base) != table_value;
    out.inspection = read_int(npc, inspection_level);
    return true;
}

bool set_npc_sense(std::uint32_t npc_ref, const char* what, float value) {
    if (!ready() || !what || !std::isfinite(value)) return false;
    void* npc = npc_of(npc_ref);
    if (!npc) return false;
    if (_stricmp(what, "sight") == 0) {
        if (value < 0 || value > 100000.0f || !read_pointer(npc, npc_senses_offset)) return false;
        return call_set_look(npc, value);
    }
    if (_stricmp(what, "fov") == 0) {
        if (value < 1 || value > 360) return false;
        return write_float(npc, npc_fov, static_cast<float>(std::cos(value / 2.0 * 3.14159265358979 / 180.0)));
    }
    const bool vision = _stricmp(what, "vision") == 0;
    if (!vision && _stricmp(what, "hearing") != 0) return false;
    if (value > 100.0f) return false;
    return write_float(npc, vision ? vision_base : hearing_base, value < 0 ? table_value : value) && call_inspection(npc);
}
}
