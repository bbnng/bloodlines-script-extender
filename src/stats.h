#ifndef BLSE_STATS_H
#define BLSE_STATS_H
// Stat changes: blood pool, health, humanity and every other character stat in Bloodlines lives in
// a CVStatList_t, and changes to a stat's base value go through a few of its methods (IncBase,
// DecBase, AddBase, SubBase, SetBase). BLSE detours them (build-specific, recognized profiles
// only, entry bytes checked) and publishes blse.stat_change after every change.
//
// The cause is read from the game's own scope-trace stack (g_ScopeTraceStack, which the game
// maintains for its crash reports): the names of the game functions that led to the change, e.g.
// "CBaseCombatCharacter::IncBloodPool < CBaseCombatCharacter::Feed".
#include "message_bus.h"
#include <windows.h>
#include <cstddef>
#include <string>
namespace blse {
struct StatsResult { bool installed; const char* reason; };
StatsResult install_stats(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DWORD main_thread,
                          void (*log)(const char*));

// Exposed for tests. A scope-trace entry as the game writes it (12 bytes).
struct ScopeEntry { const char* function; const char* entity; const char* extra; };
// The cause chain from the innermost `count` entries of the stack (innermost first, " < "
// between names), and the innermost entry's entity name. Faults are contained.
void read_cause(const ScopeEntry* stack, const int* depth, int count, std::string& cause, std::string& entity);
// Reads stat `index` of a CVStatList_t (count at +4, values at **(+8)). False if out of range or unreadable.
bool read_stat(const void* list, int index, int& value);
// Entity index of a stat list's owner (*(+0) -> +0x1c), or -1.
int stat_owner_index(const void* list);
// Name of stat `index` from the list's stat info table (+0xc: count +4, 0x13c-byte entries at *(+8),
// name pointer at +0x18), e.g. "BloodPool". False (and "") if unavailable.
bool read_stat_name(const void* list, int index, char (&name)[64]);
// For an ActiveDisciplines stat ("active_<discipline>"): an activation (0 -> level) or end (level ->
// 0) yields the topic, the Discipline's name and its level. False for other stats and changes.
bool discipline_event(const char* stat_name, int before, int after, const char*& topic, std::string& discipline, int& level);
// True if the innermost scope-trace entry is exactly `function`.
bool innermost_is(const ScopeEntry* stack, const int* depth, const char* function);
// Tests: delivers an event through the queue that keeps nested changes in order (b0.5.37).
void deliver_stat_event_for_tests(MessageBus* bus, const char* topic, const std::string& payload);
}
#endif
