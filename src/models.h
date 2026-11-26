#ifndef BLSE_MODELS_H
#define BLSE_MODELS_H
// Models of server entities (b0.5.38): bone names and positions, and the model's scale.
//
// vampire.dll, analyzed build, each function checked by its first bytes and its scope-trace name:
//   CBaseAnimating::GetModelPtr(int) rva 0x952d0 (thiscall; -1 = the entity's own model): the
//     studiohdr_t, or null. In it +0xf0 the number of bones and +0xf4 the offset of the bone table
//     (from the header), 0xa0 bytes a bone whose first int is the offset of its name (from the bone).
//     LookupBone (rva 0x92550) compares names this way, ignoring case.
//   CBaseAnimating::GetBonePosition(int bone, Vector&, QAngle&) rva 0x926e0 (thiscall; the one at
//     0x92610 takes the bone's name): the bone's position and angles in the world, after setting
//     the bones up for the current frame.
//   m_flModelScale: a float at +0x684 of CBaseAnimating (0 until set: never used by the game), sent
//     to the client (8 bits, 0-8) and kept in saves. The game's client receives it (+0x568 of
//     C_BaseAnimating) but draws nothing differently: BLSE scales the skeleton the client builds
//     (install_model_scale_drawing).
// Entities are server entities by index (1 = the player) or handle; only CBaseAnimating ones
// (characters, props, items in the world) have models. Main thread, while a level runs.
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
class SaveStore;
bool init_models(void* vampire_dll, const char* build_profile, unsigned long main_thread);
bool models_available();
// client.dll: draws models with their scale (a patched call in C_BaseAnimating::SetupBones).
// Again after an engine restart (client.dll is loaded again).
bool install_model_scale_drawing(void* client_dll, const char** reason);
// An entity by a number from Python or a plugin: below 8192 an index, otherwise a handle.
const void* entity_from_ref(std::uint32_t ref);
// The names of the entity's bones, in the model's order. False if it has no model (or not now).
bool bone_names(std::uint32_t entity, std::vector<std::string>& out);
// The bone's index (name compared without regard to case), or -1.
int bone_index(std::uint32_t entity, const char* name);
// World position and angles (pitch, yaw, roll) of a bone, by name.
bool bone_position(std::uint32_t entity, const char* bone, float (&origin)[3], float (&angles)[3]);
// An entity's collision box, relative to its origin (CCollisionProperty mins +0x274, maxs +0x280).
bool entity_box(std::uint32_t entity, float (&mins)[3], float (&maxs)[3]);
// The model's scale (1 = normal; 0 = never set, drawn as 1) and the parts scaled with it (scale_*
// bits); false if the entity has no model.
bool model_scale(std::uint32_t entity, float& scale, unsigned* parts = nullptr);
// 0.05 .. 8 (the range the game sends to the client). By default (parts 0) only the picture
// changes. Parts, each an option (b0.5.38): scale_view the eye height (for the player also the
// crouched one), scale_hitboxes the bones the game tests hits and attachments with (and
// bone_position), scale_collision the entity's box (for the player also its movement hulls).
// Parts last until the entity is gone or the level ends (a load or level change); see scale_keep
// below for longer. False if a part is unavailable on this build.
bool set_model_scale(std::uint32_t entity, float scale, unsigned parts = 0);
constexpr float min_model_scale = 0.05f, max_model_scale = 8.0f;
constexpr unsigned scale_view = 1, scale_hitboxes = 2, scale_collision = 4;
// How long (b0.5.39). By default a scale lasts until the level ends: saves (and a level's state at
// a transition) hold the entity at the size it had before, so it loads at that size, and the parts
// end with the level; the same for the player and other characters (without the save guard, the
// picture's scale is saved). scale_keep: BLSE remembers the scale and its parts in the save (its own
// data in the game's script globals) and applies them again after a load, when the level is entered
// again, and for the player after every level change.
constexpr unsigned scale_keep = 8;
constexpr unsigned scale_body_parts = scale_view | scale_hitboxes | scale_collision;
// Where scale_keep's entries are kept (null: scale_keep is unavailable).
void set_models_store(SaveStore* store);
unsigned scale_parts_available();
// After every server frame (keeps the parts applied when the game sets its values again).
void models_tick();
// At level_init: parts end, the player's movement values are the game's own again; kept scales are
// applied again at the next game frame.
void models_level_changed();
// blse.entity_removed (b0.5.47): a removed entity's kept scale ends (a load does not end it).
void models_entity_removed(std::uint32_t handle);
// Exposed for tests: the kept entries as stored ("map\tindex\tclassname\tname\tx y z\tscale\tparts"
// lines; map "*" is the player's, applied on every map). Entities are found again after a load by
// class, name and position (noted when the game saves), as values on entities are.
// The entity's own box and eye height (before the scale) are kept too: when the entry is applied
// again and the entity already has the scaled ones, they are put back first, so they are never
// scaled twice.
struct KeptScale {
    std::string map; int index = 0; std::string classname, name; float position[3] = {0, 0, 0}; float scale = 1.0f; unsigned parts = 0;
    bool has_box = false, has_view = false; float box[6] = {}; float view[3] = {};
};
std::string format_kept(const std::vector<KeptScale>& entries);
std::vector<KeptScale> parse_kept(const std::string& text);
// "view hitboxes collision" / "all" / "" (words separated by spaces or commas; "model" is the
// picture, always scaled) to scale_* bits; ok false for an unknown word.
unsigned parse_scale_parts(const char* text, bool& ok);
std::string scale_parts_text(unsigned parts);

// Exposed for tests: the bone names in a studiohdr_t laid out as above (false if it looks wrong).
bool read_bone_names(const void* studio_header, std::vector<std::string>& out);

// For appearance.cpp (b0.5.47): the CBaseAnimating a reference names (null if none, or not on the
// main thread while a level runs), its model (studiohdr_t, null if none), and setting its bones up
// again (FlushBoneCache: hits and bone_position use changed bones at once).
const void* model_entity(std::uint32_t ref);
const void* model_header(const void* entity);
void refresh_model_bones(const void* entity);
#ifdef BLSE_OFFLINE_TESTS
void models_test_reset_move_state();
void models_test_send_move(float hull, float eyes);
#endif
}
#endif
