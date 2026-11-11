#ifndef BLSE_ANIMATION_H
#define BLSE_ANIMATION_H
// Animation: listing a model's sequences, playing one on an NPC (held against the NPC's
// own AI), reading the current animation, events when a sequence starts and ends, and rules and
// filters that change the sequence the game picks for an activity.
// vampire.dll, analyzed build; every function checked by its first bytes:
//   0x8f7b0 LookupSequence(name), 0x8fe80 GetSequenceName(seq), 0x90020 GetSequenceActivity(seq),
//   0x90ef0 GetSequenceFlags(seq), 0x91080 SequenceDuration(seq) (thiscall, ret 4; CBaseAnimating):
//     sequence numbers run over the entity's model and its included animation models.
//   0x260a50 ResetSequence(seq): m_nSequence +0x6f0 and ResetSequenceInfo.
//   0x90950 ResetSequenceInfo (hooked while anyone listens for the events): after every sequence change.
//   0x12bf2 the jump thunk to OnSequenceFinished (patched while anyone listens): StudioFrameAdvance
//     and DispatchAnimEvents call it when m_bSequenceFinished (+0x65c) becomes set.
//   0x2727d0 CAI_BaseNPC::MaintainActivity (hooked after the first play): the NPC's think puts its
//     ideal activity's sequence back; skipped for NPCs that play a mod's animation.
//   0x272130 CAI_BaseNPC::ResolveActivityToSequence(activity, int* seq, int* translated, int)
//     (hooked after the first rule or filter, or while anyone listens to blse.anim_chosen).
//   0x412520 / 0x412550 ActivityList_IndexForName / NameForIndex (cdecl).
// Fields: m_flAnimTime +0x174, m_bSequenceFinished +0x65c, m_bSequenceLoops +0x65d, m_nSequence
// +0x6f0, m_flPlaybackRate +0x6f4, m_flCycle +0x6f8; CBaseCombatCharacter m_Activity +0xfec,
// m_IdealActivity +0xff0. Main thread, while a level runs. Nothing is hooked until a mod uses it.
#include "message_bus.h"
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
struct AnimationResult { bool installed; const char* reason; };
AnimationResult init_animation(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DWORD main_thread, void (*log)(const char*));
bool animation_available();
// Every game frame: installs the event hooks when the first listener appears, starts plays waiting
// for the NPC to stand still.
void animation_tick();
// A plugin's rules and filters go (it unloaded or crashed).
void animation_remove_owner(Owner owner);

struct SequenceInfo {
    int index = 0;
    std::string name;
    int activity = -1;          // -1 none
    std::string activity_name;  // "" none
    int flags = 0;              // bit 1: loops
    float duration = 0;         // seconds at rate 1
};
// The entity's sequences in the game's numbering (its model's and the included animation models').
bool list_sequences(std::uint32_t entity, std::vector<SequenceInfo>& out);
// A sequence by name (case is ignored, as the game does) or by its number written in decimal; -1.
int lookup_sequence(std::uint32_t entity, const char* sequence);

constexpr unsigned anim_loop = 1;   // loop until stopped (otherwise once)
constexpr unsigned anim_still = 2;  // an NPC first stops (the game's WAIT_FOR_SCRIPT schedule)
constexpr float max_anim_rate = 16.0f;
// Plays a sequence on an entity with a model. NPCs keep it against their AI's own animation until
// it ends (once), stop_animation, or the game changes their sequence itself (death, a hit's
// flinch, a conversation, a scripted scene, a task that sets an activity). Other entities just get
// the sequence (the player's own movement animation takes over at once). rate 0..16 (1 normal).
bool play_animation(std::uint32_t entity, const char* sequence, float rate, unsigned flags);
bool stop_animation(std::uint32_t entity); // false if it plays none of a mod's

struct AnimationState {
    int sequence = -1;
    std::string name;
    int activity = -1;            // the sequence's activity
    std::string activity_name;
    int npc_activity = -1, ideal_activity = -1; // characters: m_Activity, m_IdealActivity (-1 otherwise)
    float cycle = 0, rate = 0;
    bool loops = false, finished = false;
    bool held = false;            // a mod's animation (play_animation) plays
};
bool animation_state(std::uint32_t entity, AnimationState& out);

int activity_id(const char* name);        // "ACT_WALK" (any case) or a number; -1
std::string activity_name(int activity);  // "" if unknown

// Rules: when the game picks a sequence for `activity` on a matching NPC, one of `sequences`
// (names separated by commas or spaces; one chosen at random) is used instead, if the model has it.
// who: "*" every NPC, "#<handle>" one entity, "model:<text>" models whose path contains the text,
// else a classname or targetname (case is ignored). activity: a name or number; the rule matches
// the activity asked for and the one the game translated it to (by weapon). sequences null or ""
// removes the rule. A later rule for the same who and activity replaces it.
bool set_animation_rule(Owner owner, const char* who, const char* activity, const char* sequences);
struct AnimationRule { Owner owner = 0; std::string who; int activity = -1; std::vector<std::string> sequences; };
std::vector<AnimationRule> animation_rules();
// Native filters, after the rules: return the sequence to use (`sequence` keeps the choice).
typedef int (*AnimationFilter)(void* user, std::uint32_t entity, int activity, int translated, int sequence);
bool add_animation_filter(Owner owner, AnimationFilter filter, void* user);

// --- pure parts (exposed for tests) ---
unsigned parse_animation_options(const char* text, bool& ok); // "loop still" -> bits; "" -> 0
std::vector<std::string> split_sequences(const char* text);   // by commas and spaces
// The first rule for this activity whose `who` matches the entity, or null.
const AnimationRule* match_animation_rule(const std::vector<AnimationRule>& rules, int activity, int translated, std::uint32_t handle,
                                          const char* classname, const char* name, const char* model);
// The number of sequences a model gives (as the game counts them): its own (+0x110), or, with
// included models (+0x194 entries of 0x74 bytes at +0x198), the last one's first number plus its
// count. -1 if the header looks wrong.
int header_sequence_count(const void* studio_header);
// a saved sequence number the model no longer has (a mod's animations gone); count <= 0 unknown.
bool sequence_out_of_range(int sequence, int count);
// A model's own sequence `index` from its table (+0x114, 0x2fc bytes each): name, activity name, flags.
bool header_sequence(const void* studio_header, int index, std::string& name, std::string& activity_name, int& flags);
}
#endif
