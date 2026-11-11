#ifndef BLSE_NPC_AI_H
#define BLSE_NPC_AI_H
// NPC AI (b0.5.45): relationships and enemies, schedules, moving and following, perception, and
// events when an NPC's schedule or state changes. Everything goes through the game's own code
// (vampire.dll, analyzed build; each function checked by its first bytes):
//   0x10332ca0 CBaseCombatCharacter::AddEntityRelationship(entity, disposition, priority) (thiscall,
//              ret 0xc): adds or replaces the NPC's relationship to one entity (saved with the game).
//   CAI_BaseNPC vtable slot 404 IRelationType(entity), 405 IRelationPriority(entity).
//   0x10279a50 CAI_BaseNPC::SetEnemy(entity) (ret 4); slot 544 UpdateEnemyMemory(enemy, const
//              Vector& position, info) (ret 0xc): what aiscripted_schedule's "attack goal" does.
//   0x102c47e0 the NPC's own schedule number for a name ("SCHED_" put in front if needed; -1 if
//              its kind has no such schedule) (thiscall (name, context), ret 8): what the
//              ChangeSchedule input uses before it forces that schedule once (m_iForcedSchedule
//              +0x65c8). An unknown name would force schedule -1, so BLSE checks it first.
//   0x10280e50 CAI_BaseNPC::SetSchedule(CAI_Schedule*) (ret 4): every schedule change; the current
//              schedule is +0x5c38, its name at schedule +0x40.
//   0x102800c0 ScheduledMoveToGoalEntity(schedule, goal, movement activity) (ret 0xc): what the
//              aiscripted_schedule entity uses to send an NPC somewhere. The goal is kept in
//              m_pGoalEnt (+0x5de8, saved) and read again while walking, so a point goal is a
//              marker entity (info_target named "blse_goal") that stays; markers are reused.
//   0x1026e340 SetState(state) (ret 4): a calmed NPC (enemy cleared) goes back to idle, and the
//              ChangeSchedule input with "-" ends its schedule without forcing another (the game's
//              own interrupt), so it picks a peaceful one instead of taking cover forever.
//   Following is BLSE's own (b0.5.45 after testing): the game's follower code ends the game with
//   "Followers can not be in squads" for NPCs in a squad (cops), and pedestrians ignore a leader.
//   Twice a second a follower further than 160 units from its leader is sent after it with the
//   move above (running beyond 420). Not kept in saves or across levels.
//   0x1026a2a0 SetDistLook(float): the sight distance (CAI_Senses at +0x5cdc, m_LookDist +0x10).
//   +0x1574 m_flFieldOfView: the cosine of half the view angle.
//   Stealth perception ("inspection", VTMB's own): +0x63b0 level 1-10, +0x63b4 / +0x63bc vision
//   and hearing multipliers (-1: from the level's table), +0x63b8 / +0x63c0 the multipliers in
//   effect, worked out by 0x1028fb70.
//   NPC state +0x5cc0 in this game's order: 0 none, 1 idle, 2 combat, 3 alert, 4 script,
//   5 playdead, 6 prone, 7 dead, 8 fleeing, 9 retreating, 10 cowering, 11 hunting, 12 dialog,
//   13 oblivious, 14 criminal suspicion (the game's own state names).
// Main thread, while a level runs. NPC means an entity derived from CAI_BaseNPC.
#include "message_bus.h"
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
constexpr std::uint32_t no_entity = 0xFFFFFFFFu;
struct NpcAiResult { bool installed; const char* reason; };
NpcAiResult install_npc_ai(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DWORD main_thread, void (*log)(const char*));
bool npc_ai_available();
// Publishes blse.npc_state when an NPC's state changed (checked ten times a second while anyone
// listens). Every game frame.
void npc_ai_tick();

// Dispositions: 1 hate, 2 fear, 3 like, 4 neutral (the game's D_HT, D_FR, D_LI, D_NU).
int parse_disposition(const char* text); // "hate", "D_HT", ... (any case); 0 if unknown
const char* disposition_name(int disposition); // "hate", ...; "" if unknown
const char* npc_state_name(int state);         // "idle", ...; "unknown" otherwise

bool set_relationship(std::uint32_t npc, std::uint32_t target, int disposition, int priority);
bool relationship(std::uint32_t npc, std::uint32_t target, int& disposition, int& priority);
// target no_entity clears the enemy and calms the NPC (back to idle, its schedule ended). An NPC
// keeps an enemy only while it hates it.
bool set_enemy(std::uint32_t npc, std::uint32_t target);
std::uint32_t npc_enemy(std::uint32_t npc); // the enemy's handle, or no_entity
bool start_schedule(std::uint32_t npc, const char* name);
// Exposed for tests: the game's number of the shared schedule named at `index` of GetScheduleName's
// table (the table lacks SCHED_IDLE_PATHCORNER: index + 1 from 3 on), -1 outside the base schedules.
int shared_schedule_number(int index);
// A shared schedule ("SCHED_WAIT_FOR_SCRIPT") at once, as the game's own Faint and
// FleeAndDie inputs do (CAI_BaseNPC::ForceSchedule 0x102ae750), instead of start_schedule's request
// that waits for the running schedule to end (a walking NPC first walks on). An end or a schedule
// asked for earlier is dropped. False if not a shared schedule, the NPC is busy or dead, the game
// refused, or this build's function differs.
bool force_schedule_now(std::uint32_t npc, const char* name);
// Why start_schedule would fail (for logs), or nullptr if nothing stands in its way. `state` gets
// the NPC's AI state, `id` the schedule's number for this NPC (-1 none).
const char* schedule_problem(std::uint32_t npc, const char* name, int& state, int& id);
bool npc_schedule(std::uint32_t npc, std::string& name);
int npc_state(std::uint32_t npc); // -1 if not an NPC
bool move_npc(std::uint32_t npc, std::uint32_t goal, bool run);
bool move_npc_to(std::uint32_t npc, const float (&position)[3], bool run);
bool follow_npc(std::uint32_t npc, std::uint32_t leader); // leader no_entity stops following
std::uint32_t npc_leader(std::uint32_t npc);               // who it follows, or no_entity
// (b0.5.48) The AI conditions set on the NPC now (CAI_BaseNPC::HasCondition 0x10269aa0 for ids
// 0-255), e.g. 64 no ammo, 79 can fire, 99 a friend is in the line of fire.
bool npc_conditions(std::uint32_t npc, std::vector<int>& out);
// (b0.5.48) The weapon in its hands and the rounds in its clip; false if none.
bool npc_weapon(std::uint32_t npc, std::string& classname, int& clip);
void stop_following_for(const void* npc_entity);           // also when a mod moves it
struct NpcSenses {
    float sight = 0, fov = 0;          // units; degrees
    float vision = 0, hearing = 0;     // stealth multipliers in effect
    bool vision_set = false, hearing_set = false; // set by a mod (else from the level's table)
    int inspection = 0;                // the stealth level 1-10
};
bool npc_senses(std::uint32_t npc, NpcSenses& out);
// what: "sight" (units, 0-100000), "fov" (degrees, 1-360), "vision" / "hearing" (multipliers 0-100;
// a negative value gives the game's own back).
bool set_npc_sense(std::uint32_t npc, const char* what, float value);
}
#endif
