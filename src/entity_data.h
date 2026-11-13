#ifndef BLSE_ENTITY_DATA_H
#define BLSE_ENTITY_DATA_H
// Values stored on entities (b0.5.40) and finding entities
// near a point.
//
// Any mod sets named values on any entity (an NPC, the player, a prop); they are saved with the
// game and every mod can read them, so mods can mark entities for each other. Values follow the
// entity across saves and level changes: the player's always, other entities' while they exist.
// A loaded save (or a level entered again) gives entities new indexes but puts them back where
// they were saved: BLSE notes each entity's position whenever the game saves (a save, or the
// level's state at a transition) and finds it again by map, class, name and that position at the
// level's first frame. An entity that is removed (killed and cleaned up, picked up, deleted by a
// script) loses its values.
// Kept in BLSE's save data in the game's script globals: one entry per map ("blse.ent/<map>"),
// the player's in "blse.ent/*". Main thread, while a level runs.
//
// Values are typed: "s:" text, "i:" a whole number, "f:" a decimal number (as Python gives them),
// "j:" JSON (lists and dicts, b0.5.42).
// Keys: 1-63 of A-Z a-z 0-9 _ - . (compared without regard to case; prefix them with the mod's name).
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
class SaveStore;
void set_entity_data_store(SaveStore* store);  // null: values are unavailable (no Python)
void set_entity_data_thread(unsigned long main_thread);
bool valid_entity_data_key(const char* key);
// typed: "s:...", "i:...", "f:..." (up to 4096 characters after the prefix); null removes the key.
bool entity_data_set(std::uint32_t entity, const char* key, const std::string* typed);
bool entity_data_get(std::uint32_t entity, const char* key, std::string& typed);
bool entity_data_keys(std::uint32_t entity, std::vector<std::string>& keys);
#ifdef BLSE_OFFLINE_TESTS
// Permit the offline entity-list/store fixture to run without engine hooks.
void entity_data_test_level(bool running);
#endif
// Removes the entity's keys starting with `prefix` ("" all); -1 if unavailable or persistence failed.
// On persistence failure the values are restored.
int entity_data_clear(std::uint32_t entity, const char* prefix);
// The handles of this level's entities (and the player) that have `key`, in index order.
bool entity_data_find(const char* key, std::vector<std::uint32_t>& handles);
// At level_init (the values are looked up again at the next game frame, entity_data_tick), when an
// entity is removed, and just before the game saves (positions are noted).
void entity_data_level_changed();
void entity_data_tick();
void entity_data_before_save();
void entity_data_entity_removed(std::uint32_t handle, const char* classname, const char* name);

// Velocity (b0.5.41): CBaseEntity's absolute velocity (+0x3bc); a push adds to it with
// ApplyAbsVelocityImpulse (rva 0xb2aa0) or sets it with SetAbsVelocity (rva 0xb2770), both checked
// by their first bytes and scope-trace names. A push with an upward part first takes the entity off
// the ground (SetGroundEntity(null), rva 0xb1420): a character standing there ignores its velocity.
// b0.5.44: an NPC is flown by the game's own knockback with the velocity, a physics prop by its
// physics object's velocity (see entity_data.cpp); the player as before.
bool init_entity_actions(void* vampire_dll, const char* build_profile);
bool entity_velocity(std::uint32_t entity, float (&velocity)[3]);
bool push_entity(std::uint32_t entity, const float (&velocity)[3], bool add);

// Where an entity is (CBaseEntity::GetAbsOrigin, vtable +0x364, all entities). Main thread.
bool entity_position(std::uint32_t entity, float (&origin)[3]);
// Entities within `radius` of a point, nearest first. `classname`: "" any, "npc_*" a prefix, or an
// exact class (case is ignored). Flags: characters only (the player and NPCs), living only
// (characters that are not dead: NPCs whose AI state is not dead). The player is left out with
// `no_player`. At most `limit` (up to 512).
struct FoundEntity { std::uint32_t handle; std::string classname, name; float distance; };
constexpr unsigned find_characters = 1, find_alive = 2, find_no_player = 4;
bool find_entities(const float (&center)[3], float radius, const char* classname, unsigned flags, int limit, std::vector<FoundEntity>& out);
unsigned parse_find_flags(const char* text, bool& ok);

// An entity of this level restored from a save: the one with this class and name nearest to
// `position` (within 32 units), not in `taken` (indexes already matched); -1 if none. Main thread.
int find_restored_entity(const std::string& classname, const std::string& name, const float (&position)[3], const std::vector<int>& taken);

// Exposed for tests.
struct EntityRecord {
    int index = 0;
    std::string classname, name;
    float position[3] = {0, 0, 0}; // where it was when the game last saved (or the values were set)
    std::vector<std::pair<std::string, std::string>> values;
};
std::string format_entity_records(const std::vector<EntityRecord>& records);
std::vector<EntityRecord> parse_entity_records(const std::string& text);
bool classname_matches(const std::string& classname, const char* pattern);
}
#endif
