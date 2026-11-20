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
// Rules, filters and animation event rules made before init_animation (scripts at their top and
// plugins at load run before it) are kept and applied by it; this starts keeping them again at an
// engine restart, before the scripts run again.
void animation_engine_restart();
// The game's main thread, known from BLSE's start, before plugins load and scripts run: calls kept
// before init_animation are accepted only from it.
void animation_set_main_thread(DWORD main_thread);
// subscribes animation's and the animation events' blse.level_init handlers (a level ends mods' plays and
// one entity's rules). Called at BLSE's start, before plugins and scripts subscribe: the bus calls
// subscribers in order, so a play or an entity rule a mod makes in its own level_init handler (as
// the docs advise) comes after this clean-up, not before it. Once per process (later calls: false).
bool animation_subscribe_level(MessageBus& bus);
bool animation_on_main_thread(); // false until the main thread is known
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

// the other places the game picks a sequence. Rules apply at all of them (by activity);
// filters added with add_animation_filter see `pick_activity` only, those of
// add_animation_filter_ex the kinds in `kinds` (bits 1 << kind). vampire.dll, analyzed build, each
// checked by its bytes:
//   gesture: AddGesture 0x991b0's call of SelectWeightedSequence (0x8dc40, via 0x125c1) at 0x991d8;
//   melee: ChooseMeleeAttackSequence 0x347180 (thiscall: weapon, target, activity, int* sequence;
//     returns true when it found an attack that can hit; inline hook, 5 bytes);
//   player melee: committed weapon virtual chooser at 0x3ea1a3 (player override 0x160f90),
//     and combo virtual force at 0x254302; one checked group.
//   knockback: the flight's next sequences, picked by name from the current one's description
//     (+0x2e8 next 0x345480 via 0x6fbe, +0x2ec after a wall 0x3454c0 via 0x10d8e), five calls in the
//     NPCs' task code for ACT_KNOCKBACK_FLYING_IDLE (143), _LAND, _WALL_HIT, _WALL_FALL, _WALL_LAND;
//   player: the player's animation setter 0x1644f0 (SelectWeightedSequence at 0x1645d5,
//     SelectHeaviestSequence 0x8dd30 via 0x4ec1 at 0x1645de) and its weapon layer 0x15fbb0 (0x15fbde).
//   viewmodel: the weapon's SendWeaponAnim 0x253390 (weapon slot +0x4cc): the weapon's
//     SelectWeightedSequence at 0x253491 (via 0x125c1) and the hands view model's SelectSameSequence
//     0x8de20 at 0x2536a8 (via 0x6a4b); one checked group.
//     Only rules whose who is a first-person form (viewmodel_who_channel) apply there, and those
//     forms mean nothing else there. Installed only for such a rule, a filter with its bit, or
//     report_viewmodel_picks: never just because someone listens to blse.anim_chosen.
enum AnimationPick { pick_activity = 0, pick_gesture = 1, pick_melee = 2, pick_knockback = 3, pick_player = 4, pick_viewmodel = 5, pick_kinds = 6 };
constexpr unsigned pick_all = (1u << pick_kinds) - 1;
constexpr unsigned pick_before_viewmodel = (1u << pick_viewmodel) - 1; // kinds 0-4
const char* animation_pick_name(int kind); // "activity", "gesture", "melee", "knockback", "player", "viewmodel"; "" otherwise
typedef int (*AnimationFilterEx)(void* user, std::uint32_t entity, int activity, int translated, int sequence, int kind);
bool add_animation_filter_ex(Owner owner, AnimationFilterEx filter, void* user, unsigned kinds);
unsigned animation_picks_installed(); // bits 1 << kind of the choice points hooked so far
// an owner asks for first-person picks to be reported as blse.anim_chosen (installs the
// viewmodel kind; counted: each on needs its own off). False if the kind cannot be hooked on this build.
bool report_viewmodel_picks(Owner owner, bool on);
// the player's active weapon, view model 0 (the weapon's) and view model 1 (the clan hands)
// as handles (no_viewmodel_entity if missing). False without a level or player.
constexpr std::uint32_t no_viewmodel_entity = 0xffffffffu;
bool viewmodel_entities(std::uint32_t& weapon, std::uint32_t& view, std::uint32_t& hands);

// A call in the game's code that BLSE points at its own function. `bytes` are the
// analyzed build's code from `window` (an rva), the call at `call_at`: a rel32 call (E8, 5 bytes,
// patch_size 5) or an indirect one through a register (6 bytes, patch_size 6: rewritten as a rel32
// call and a nop). Everything else in the window must match exactly.
struct CallSite {
    const char* what;
    std::uint32_t window;
    const unsigned char* bytes;
    std::size_t size, call_at, patch_size;
};
enum class SiteState { original, ours, differs };
// Pure: the state of `code` (the window as found at `window_address`) for a detour at `detour`.
SiteState compare_call_site(const unsigned char* code, std::uintptr_t window_address, const CallSite& site, std::uintptr_t detour);
// The rel32 target of the site's original call (rva), or 0 for an indirect call.
std::uint32_t call_site_target(const CallSite& site);
// Checks the site in vampire.dll and points it at `detour` (or finds it already does). False, logged
// with `label`, if the bytes differ or another owner patched them.
bool redirect_call_site(const CallSite& site, void* detour, const char* label);
// True if the code at `rva` is a jump thunk (E9 rel32) to `target_rva`.
bool thunk_jumps_to(std::uint32_t rva, std::uint32_t target_rva);
// True if the code at `rva` is exactly `bytes` (contained faults: false).
bool animation_code_is(std::uint32_t rva, const unsigned char* bytes, std::size_t size);

// For anim_events.cpp: what both modules share.
unsigned char* animation_module_base();     // vampire.dll as init_animation saw it, or null
void animation_sequence_name(const void* entity, int sequence, char (&out)[128]); // "" if none
void animation_model_name(const void* entity, char (&out)[128]);                  // "" if none
bool animation_is_player(const void* entity);

// --- pure parts (exposed for tests) ---
unsigned parse_animation_options(const char* text, bool& ok); // "loop still" -> bits; "" -> 0
std::vector<std::string> split_sequences(const char* text);   // by commas and spaces
// Whether `who` ("*", "#<handle>", "model:<text>", a classname or a targetname) matches an entity.
// `player`: the entity is the player, which "*" and "model:" match only when `every_entity`.
bool animation_who_matches(const std::string& who, std::uint32_t handle, const char* classname, const char* name, const char* model,
                           bool player, bool every_entity);
// The first rule for this activity whose `who` matches the entity, or null. The player (`player`)
// is matched only by its classname, name or handle.
const AnimationRule* match_animation_rule(const std::vector<AnimationRule>& rules, int activity, int translated, std::uint32_t handle,
                                          const char* classname, const char* name, const char* model, bool player = false);
// A filter's answer: `proposed` if it is a sequence the entity has (0 <= proposed < count), else `current`.
int accept_filter_choice(int proposed, int current, int count);
// first person. Which channel a rule's who names: 0 "viewmodel" or "viewmodel:<text>" (the
// weapon), 1 "hands" or "hands:<text>" (the clan hands), -1 neither (any case). Only these forms
// are matched for pick_viewmodel, and only there do they have this meaning (kinds 0-4 still read
// them as a classname or targetname, as before 0.7).
int viewmodel_who_channel(const std::string& who);
// Whether a first-person who matches: channel 0 "viewmodel" any weapon, "viewmodel:<text>" the
// weapon's classname equal to text or its model path containing it; channel 1 "hands" any hands,
// "hands:<text>" the hands model path containing it, or the weapon they hold (weapon_class equal to
// text or weapon_model containing it); case and slashes ignored.
bool viewmodel_who_matches(const std::string& who, int channel, const char* classname, const char* model, const char* weapon_class = nullptr,
                           const char* weapon_model = nullptr);
// The first first-person rule of this channel for the activity (or translated) that matches, or null.
const AnimationRule* match_viewmodel_rule(const std::vector<AnimationRule>& rules, int channel, int activity, int translated,
                                          const char* classname, const char* model, const char* weapon_class = nullptr,
                                          const char* weapon_model = nullptr);
// Pairing: the hands rule's position when the weapon's rule picked position `weapon_index` of
// `weapon_count` and the hands rule lists `hands_count` sequences: the same position when both
// lists are equally long, else -1 (the hands rule picks on its own).
int viewmodel_paired_index(int weapon_count, int weapon_index, int hands_count);
// The network sends a view model's sequence in 11 bits.
constexpr int max_viewmodel_sequences = 2048;
// accept_filter_choice for a view model: also below max_viewmodel_sequences.
int viewmodel_accept_choice(int proposed, int current, int count);
// The two call sites (0 the weapon's pick, 1 the hands'), for tests.
const CallSite& viewmodel_call_site(int channel);
// A committed player melee pick (a miss is valid), never an invalid sequence or an NPC probe.
bool player_melee_choice(bool player, int sequence);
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
