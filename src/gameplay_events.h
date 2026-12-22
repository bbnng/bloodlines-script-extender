#ifndef BLSE_GAMEPLAY_EVENTS_H
#define BLSE_GAMEPLAY_EVENTS_H
// Gameplay events (b0.5.28): blse.entity_input, blse.quest_changed, blse.attack.
//
// vampire.dll (the supported build):
//   0x100abc90 CBaseEntity::AcceptInput(const char* input, activator, caller, variant_t value, int
//              output_id) (thiscall, ret 0x24). Map I/O and game scripts' entity methods
//              (pc.AwardExperience("x") is the input "AwardExperience") both arrive here.
//   0x1017cc20 the player's SetQuest(const char* quest, int state) (thiscall, ret 8).
//   0x10238580 CWeaponRanged::Attack() (thiscall): the player's guns; weapon +0x918 counts the shots
//              fired in this call, weapon +0x88c is the owner's handle.
//   0x10346cd0 CBaseCombatCharacter::MeleeSwingUpdate() (thiscall), every frame of a swing; the byte
//              at +0xaa2 turns from 0 to 1 in the first update of each swing.
#include "message_bus.h"
#include "blse_api.h"
#include <windows.h>
#include <string>
#include <vector>
namespace blse {
struct GameplayResult { bool installed; const char* reason; };
GameplayResult install_gameplay_events(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DWORD main_thread,
                                       void (*log)(const char*));

// variant_t as passed by value (20 bytes): the value (or a string pointer) in the first 12 bytes,
// a handle at +12 and the field type at +16 (1 float, 2 string, 3 vector, 4 integer, 5 boolean,
// 12 entity handle in this engine).
struct GameVariant { unsigned char bytes[20]; };
// The value as text ("" for none or an unknown type). Faults are contained. Exposed for tests.
std::string variant_text(const GameVariant& value);
// Replaces the value with `text`, converted to its own type (float, string, vector, integer,
// boolean); false for types that cannot be replaced (none, handles). Strings are interned for the
// process lifetime (the entity may keep the pointer).
bool replace_variant(GameVariant& value, const char* text);

// Blocking and changing inputs (b0.5.29): Python rules and native filters, applied in AcceptInput.
// target "" = any; else classname or name. A change rule (b0.5.33) gives the input `value` instead
// of its own, only when its own is `when` if that is not "".
struct InputRule { Owner owner; std::string input, target; bool change; std::string value, when; };
class InputControl {
public:
    // Blocks (or unblocks) `input` for `target` (case-insensitive). False for an empty input name.
    bool block(Owner owner, const char* input, const char* target, bool blocked);
    // Changes the input's value (b0.5.33); value null removes the owner's change rule for the same
    // input, target and `when`. False for an empty input name or value, or a value longer than
    // 255 characters. Inputs without a value (most) cannot be changed: only blocked.
    bool change(Owner owner, const char* input, const char* target, const char* value, const char* when);
    bool add_filter(Owner owner, BLSE_InputFilterFn filter, void* user);
    void remove_owner(Owner owner); // rules and filters
    void clear_rules(Owner owner);
    bool active() const { return !rules_.empty() || !filters_.empty(); }
    // Rules first (a matching rule blocks), then every filter in order.
    void apply(BLSE_Input& input) const;
    std::size_t rule_count() const { return rules_.size(); }
private:
    struct Filter { Owner owner; BLSE_InputFilterFn fn; void* user; };
    std::vector<InputRule> rules_;
    std::vector<Filter> filters_;
};
InputControl& input_control();
// Sends an input to an entity (index or handle), as the map's I/O does (b0.5.45): through
// AcceptInput, so input rules, filters and blse.entity_input see it. value: null or "" for none,
// else given as text (1-1023 characters; the entity converts it). activator no_entity: the player
// (also the caller). True if the entity handled the input. Main thread, while a level runs.
bool fire_input(std::uint32_t entity, const char* input, const char* value, std::uint32_t activator);
// The combat state ("combat", "alert", "normal"; "" before the first check in a level).
// gameplay_tick runs at every game frame and publishes blse.combat_state when it changes.
void gameplay_tick();
const char* combat_state();
// b0.5.33: the NPCs fighting now (also publishes blse.npc_combat as they start, change target, stop).
struct NpcCombat {
    std::uint32_t npc = 0, target = 0; // entity handles
    std::string npc_class, npc_name, target_class, target_name;
};
std::vector<NpcCombat> combat_npcs();
// Asked for the combat state within the last 5 seconds (tick counts): the watch goes on without a subscriber.
bool combat_query_recent(std::uint32_t now, std::uint32_t asked);
}
#endif
