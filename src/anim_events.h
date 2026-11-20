#ifndef BLSE_ANIM_EVENTS_H
#define BLSE_ANIM_EVENTS_H
// Model animation events: the events a model's sequences fire at points of their cycle (NPC
// footsteps, script sounds, weapon events, VTMB's own), seen before the game handles them, with
// rules and native filters that block or change them. vampire.dll, analyzed build:
//   0x91880 CBaseAnimating::DispatchAnimEvents(?, handler): for each event of the entity's sequence
//     whose cycle was passed (numbers below 5000; client events are the client's), it builds an
//     animevent_t on its stack (+0 event, +4 options -> a 64-byte copy, +8 cycle, +0xc time,
//     +0x10 the entity) and calls handler->HandleAnimEvent (vtable +0x40c) at 0x91b60.
//   0x98cd0 the same for one gesture layer (CAnimationLayer, 0x30 bytes from the entity's +0x734;
//     its sequence at +8), called four times by CBaseAnimatingOverlay::DispatchAnimEvents 0x98c80
//     (the call at 0x98ca9); HandleAnimEvent called at 0x98e19.
// BLSE rewrites the two 6-byte HandleAnimEvent calls into calls of its own (which call the game's
// handler unless the event is blocked) and the layer call, so it knows which layer fires. Nothing
// is patched until the first rule, filter or blse.anim_event subscriber. Main thread.
#include "message_bus.h"
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
// Called by init_animation (again after an engine restart: hooks go in again on use).
void init_anim_events(MessageBus& bus, DWORD main_thread, void (*log)(const char*));
void anim_events_tick(); // installs the hooks when the first subscriber appears
void anim_events_remove_owner(Owner owner);
void anim_events_set_main_thread(DWORD main_thread); // from animation_set_main_thread
bool anim_events_subscribe_level(MessageBus& bus);    // from animation_subscribe_level (once per process)
void anim_events_init_failed();    // animation is unavailable: rules and filters kept from before init are dropped
void anim_events_engine_restart(); // keep rules and filters again until init_anim_events (vampire.dll reloads)
bool anim_events_installed();

constexpr int max_anim_event = 999999;
constexpr std::size_t max_anim_event_options = 63;
// What a rule does: block the event, or let the game handle another event number and/or options.
struct AnimEventAction {
    bool remove = false; // internal: a removal kept from before init (an empty action)
    bool block = false;
    int event = -1;           // -1 keep the number
    bool set_options = false; // replace the options with `options`
    std::string options;
};
// "block" | "<number>" | "<number> <options>" | "* <options>" (case of "block" ignored; the options
// are the rest of the text after one space or tab, 1..63 characters). False if not one of these.
bool parse_anim_event_action(const char* text, AnimEventAction& out);
std::string describe_anim_event_action(const AnimEventAction& action); // back to the text form
// Applies `action` to an event: false if it blocks it; otherwise `event` and `options` as changed.
bool apply_anim_event_action(const AnimEventAction& action, int& event, std::string& options);

struct AnimEventRule { Owner owner = 0; std::string who; int event = -1; AnimEventAction action; };
// The first rule for `event` whose `who` matches the entity ("*" is every entity), or null.
const AnimEventRule* match_anim_event_rule(const std::vector<AnimEventRule>& rules, int event, std::uint32_t handle, const char* classname,
                                           const char* name, const char* model, bool player);

// who: "*" (every entity with a model), "#<handle>", "model:<text>", a classname or a targetname.
// action null or "" removes the rule for this who and event; a later rule replaces it. Entity rules
// ("#...") end with the level.
bool set_anim_event_rule(Owner owner, const char* who, int event, const char* action);
std::vector<AnimEventRule> anim_event_rules();

struct AnimEventInfo {
    int event;
    float cycle;
    int sequence;
    int layer;          // -1 the entity's sequence, 0..3 a gesture layer
    char options[64];
};
// Native filters, after the rules: change `event` in place; return false to block it.
typedef bool (*AnimEventFilter)(void* user, std::uint32_t entity, AnimEventInfo& event);
bool add_anim_event_filter(Owner owner, AnimEventFilter filter, void* user);
}
#endif
