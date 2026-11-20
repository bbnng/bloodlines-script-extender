#ifndef BLSE_SKILL_ATTEMPTS_H
#define BLSE_SKILL_ATTEMPTS_H
// Skill attempts (lockpicking) taken over by mods (docs/python/world.md "Lockpicking and other skill
// attempts", docs/plugins/world-and-data.md).
//
// Every lockable thing (prop_doorknob, prop_padlock, item_container_lock, prop_doorknob_electronic) is a
// CBaseVampireSkillEntity. vampire.dll (the supported build; RVAs):
//   0x167d70 CBasePlayer::BeginSkillAttempt(ent) (thiscall, ret 4): ent->CanAttempt(player) (vtable slot 32:
//            key -> yes, requires_key -> no, item_g_lockpick -> yes, else "need lockpicks"), then
//            player+0x1040 = ent's handle, ent+0x8c = the player's handle, ent->Begin(player) (slot 39: the
//            key opens it, or OnSkillAttemptBegin + an Intrusion stimulus). Called only from PlayerUse.
//   0x167e00 the player's per-frame attempt update (thiscall): distance cancel, switches to the
//            lockpicks, advances the timed attempt and rolls (slots 40, 41, 43). Only from PlayerUse.
//   0x167fd0 CBasePlayer::EndSkillAttempt() (thiscall): slot 42 (the result message), weapon back,
//            player+0x1040 = -1. Called from ~20 places (damage, menus, the roll itself). PlayerUse calls it
//            when Use is pressed again and, every frame, when the lock's CanAttempt (slot 32) says no.
//   0x224910 CBaseLockableEnt::HasKey(player) (thiscall): the key named at +0x810 is in the inventory.
//   0x20b090 the roll (vtable slot 267, every skill entity): identifies a skill entity. The vtables hold
//            the incremental-link stub (0x9fe3: jmp 0x20b090), not the function: compare jump_target().
//            Skill entities: the 4 lock classes, prop_hacking, prop_keypad, CBaseTerminal.
// Skill entity fields: +0x77c difficulty, +0x780 m_LastRoll (< 3 = locked; Lock sets 1, Unlock 3),
// +0x784 skill type, +0x78c attempts. Lock classes only (vtables 0x48c364 doorknob, 0x48c89c padlock,
// 0x48cdd4 electronic, 0x48d30c container lock): +0x810 key name (string), +0x815 requires key.
// Result handlers (thiscall(ent, player), every skill entity): slot 269 botch, 270 success, 271 fail
// (fire OnSkillBotch / OnSkillSuccess / OnSkillFail, count the attempt).
//
// While a mod takes a class, the game's checks and Begin run as always (key, requires key, need
// lockpicks, Intrusion, OnSkillAttemptBegin), but its timed attempt does not: BLSE skips the per-frame
// update and publishes blse.skill_attempt. The mod ends it with skill_result. Doors the player has the
// key for, and unlocked ones, are never taken.
#include "message_bus.h"
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
struct SkillAttemptsResult { bool installed; const char* reason; };
SkillAttemptsResult install_skill_attempts(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DWORD main_thread,
                                           void (*log)(const char*));
bool skill_attempts_available();

// Take-over rules: which classes an owner takes ("*" = every skill entity). Pure, for tests.
class SkillTakers {
public:
    // Replaces the owner's classes (an empty list stops). Names are compared case-insensitively.
    void set(Owner owner, const std::vector<std::string>& classes);
    void remove_owner(Owner owner) { set(owner, {}); }
    void clear() { takers_.clear(); }
    // The first owner (in the order they took) taking `classname`; false if none.
    bool find(const std::string& classname, Owner& owner) const;
    bool active() const { return !takers_.empty(); }
    std::vector<std::string> classes_of(Owner owner) const;
private:
    struct Taker { Owner owner; std::vector<std::string> classes; };
    std::vector<Taker> takers_;
};
// Splits "a, b,c" into names; "" gives none. Exposed for tests.
std::vector<std::string> split_class_list(const char* text);
// The reason in blse.skill_attempt_end: skill_result's word (or "cancel"), else "use" only when PlayerUse
// ended it with Use pressed this frame (the player's doing), else "game". Exposed for tests.
const char* skill_end_reason(const char* result, bool from_player_use, bool use_pressed);
// Where code really starts: follows 'jmp rel32' (E9) stubs, up to 4. Exposed for tests.
const void* jump_target(const void* code);

// False if not available, not on the main thread, or a name is not 1-63 characters of a-z 0-9 _ (or "*").
bool take_skill_attempts(Owner owner, const std::vector<std::string>& classes, std::string* why = nullptr);
std::vector<std::string> taken_skill_classes(Owner owner);
// Plugins ending, Python starting again: their rules go, an attempt they hold is ended (no result).
void skill_attempts_remove_owner(Owner owner);

struct SkillInfo {
    std::uint32_t handle = 0;
    std::string classname, name, model, key;
    int difficulty = 0, skill = 0, roll = 0, attempts = 0;
    bool locked = false, requires_key = false, has_key = false;
    bool active = false;   // the player's current attempt is on this entity
    bool taken = false;    // ... and a mod holds it
    std::string taken_by;  // "python", a plugin's name, or ""
};
// `ref`: entity index or handle. False if it is not a skill entity (or not available).
bool skill_info(std::uint32_t ref, SkillInfo& out);

// result: "success" (unlocked), "fail", "botch" (the game's own handler with the player: outputs, the
// attempt count; roll 3 / 1 / 0), or "cancel" (no result). Each ends the player's attempt on that
// entity, if there is one. 1 done, 0 refused (`why`).
int skill_result(std::uint32_t ref, const char* result, std::string* why = nullptr);

// Who holds the player's current attempt: the entity's handle, or 0.
std::uint32_t taken_skill_attempt();
// Names a plugin owner in payloads (set by the plugin manager); python_owner is "python".
void set_skill_owner_namer(std::string (*namer)(Owner owner));
}
#endif
