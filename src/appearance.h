#ifndef BLSE_APPEARANCE_H
#define BLSE_APPEARANCE_H
// Appearance of characters and other models (b0.5.47): scale, offset and rotation per bone, facial
// expression (flex) values, kept in saves when asked.
//
// Bones. A bone's modifier M = T(offset) * R(angles) * S(scale) is applied in the bone's own
// space after the game built the skeleton: the client's (drawn) through the call BLSE already
// redirects in C_BaseAnimating::SetupBones (models.cpp hook_build), and with `hitboxes` the server's
// (hits, attachments, bone_position) through hook_server_bones. Children follow a modified bone
// unless it is `alone`. The client entity of a server entity is found in client.dll's entity list
// (pointer at rva 0x2b8e98 to rva 0x4a6da8, 12-byte entries by index: +4 the entity, +8 the serial).
//
// Flex. CBaseFlex keeps the weights of the model's flex controllers normalized 0..1 at +0x858
// (128 floats, sent to the client in 6 bits, saved by the game). The game blends them every update
// (CBaseCombatCharacter::UpdateExpressions, scenes); BLSE writes held values again after every
// server frame, so the client draws them (blinking and lip-sync still play on top). studiohdr:
// +0x160 the number of controllers, +0x164 their table (20 bytes: +4 the name's offset from the
// entry, +12 min, +16 max).
//
// Main thread, while a level runs; entities by index (below 8192; 1 = the player) or handle.
#include "message_bus.h"
#include <cstdint>
#include <string>
#include <vector>

namespace blse {
class SaveStore;
class LinkWriter;
class LinkReader;

// ---- bones
constexpr unsigned bone_hitboxes = 2, bone_keep = 8, bone_alone = 16; // the same bits as scale_hitboxes / scale_keep
constexpr float min_bone_scale = 0.05f, max_bone_scale = 8.0f, max_bone_offset = 256.0f;
struct BoneMod {
    float scale[3] = {1, 1, 1};  // along the bone's own axes
    float offset[3] = {0, 0, 0}; // in the bone's own axes, model units
    float angles[3] = {0, 0, 0}; // pitch, yaw, roll in degrees, in the bone's frame
    unsigned options = 0;        // bone_hitboxes | bone_keep | bone_alone
    bool identity() const;       // nothing changes (options aside)
    bool valid() const;          // finite, scale 0.05..8, offset within +-256
};
// The modifier of a bone (identity and options 0 if it has none); false without a model or bone.
bool bone_transform(std::uint32_t entity, const char* bone, BoneMod& out);
// Sets the bone's whole modifier; an identity one removes it. False: no model or bone, invalid
// values, an option unavailable on this build.
bool set_bone_transform(std::uint32_t entity, const char* bone, const BoneMod& mod);
// Removes one bone's modifier (bone null: all of the entity's), with their kept entries.
bool reset_bones(std::uint32_t entity, const char* bone);
// The names of the bones that have modifiers, in the order they were set.
bool modified_bones(std::uint32_t entity, std::vector<std::string>& out);
unsigned bone_options_available();
unsigned parse_bone_options(const char* text, bool& ok); // "hitboxes alone keep"
std::string bone_options_text(unsigned options);

// ---- flex
constexpr unsigned flex_keep = 8;
constexpr int max_flex_controllers = 128;
// The model's flex controller names, in its order; false if the entity has no flex model.
bool flex_names(std::uint32_t entity, std::vector<std::string>& out);
// A controller's value in its own units (min..max) and range; held: whether BLSE holds it.
bool flex_value(std::uint32_t entity, const char* name, float& value, float* min = nullptr, float* max = nullptr, bool* held = nullptr);
// Holds the controller at `value` (clamped to its range) until released, the entity is gone or the
// level ends; flex_keep: also kept in the save and held again after a load or a level change.
bool set_flex(std::uint32_t entity, const char* name, float value, unsigned options = 0);
// Releases one controller (name null: all of the entity's): the game's expressions return.
bool release_flex(std::uint32_t entity, const char* name);
unsigned flex_options_available();
unsigned parse_flex_options(const char* text, bool& ok); // "keep"

// ---- skins, body groups, colour. Fields the game sends to the client and saves itself:
// CBaseAnimating m_nSkin +0x670 (and m_nSkinCrossfade +0x674, the skin a fade starts from), m_nBody
// +0x67c; CBaseEntity m_nRenderFX +0x168, m_nRenderMode +0x16c, m_clrRender +0x1a0 (r, g, b, a).
// studiohdr: +0x138 the number of skins (families); +0x140 body parts, +0x144 their table (16
// bytes: +0 name offset, +4 sub-models, +8 base). look_keep: applied again after a load and when
// the level (for the player: any level) is entered again; the game keeps the values in its saves
// anyway, keep is for the player across levels and entities the level makes again.
constexpr unsigned look_keep = 8, look_fade = 16;
bool entity_skin(std::uint32_t entity, int& skin, int* count = nullptr);
// 0 <= skin < count; look_fade: the game's cross-fade (FadeToSkin) instead of at once.
bool set_entity_skin(std::uint32_t entity, int skin, unsigned options = 0);
struct BodyGroup { std::string name; int count = 0, value = 0; };
bool body_groups(std::uint32_t entity, std::vector<BodyGroup>& out);
// group by name (case ignored); 0 <= value < its count.
bool set_body_group(std::uint32_t entity, const char* group, int value, unsigned options = 0);
bool render_color(std::uint32_t entity, int (&rgba)[4], int* mode = nullptr, int* fx = nullptr);
// -1 keeps a component. An alpha below 255 also lowers the draw blend around the entity's
// InternalDrawModel (the way the game's skin cross-fade fades characters; m_clrRender's alpha alone
// does not fade them); until the entity is gone or the level ends, or with look_keep.
bool set_render_color(std::uint32_t entity, int r, int g, int b, int a, unsigned options = 0);
// 0..255 each, -1 keeps.
bool set_render_mode(std::uint32_t entity, int mode, int fx, unsigned options = 0);
unsigned look_options_available();
unsigned parse_look_options(const char* text, bool& ok); // "keep", "fade"

// ---- materials: one entity's model drawn with other materials (drawing only; other entities
// with the same model are unaffected). studiorender asks a callback for each mesh's material when
// one is set and no material is forced (CStudioRender +0x1168, +0x1164; null skips the mesh); BLSE
// sets it around the entity's own DrawModel call (engine CModelRender vtable rva 0x174c54 slot 2,
// while client C_BaseAnimating::InternalDrawModel rva 0x92970 draws that entity), never over the
// game's own effect passes. original: a material of the model, by its path or its name in the model
// (model_materials lists them); replacement: a material path (a .vmt under materials/), "" hides
// those meshes. look_keep: kept in the save.
bool set_entity_material(std::uint32_t entity, const char* original, const char* replacement, unsigned options = 0);
bool remove_entity_material(std::uint32_t entity, const char* original); // original null: all
bool entity_materials(std::uint32_t entity, std::vector<std::pair<std::string, std::string>>& out);
bool model_materials(std::uint32_t entity, std::vector<std::string>& out);
bool materials_available();
// studiorender.dll (b0.5.47): the iris, glint and eyelids of an eye follow its bone's scale (a
// scaled head or model kept them at their own size). Checked; again at every engine start.
bool install_eye_drawing(const char** reason);
// engine.dll's DrawModel slot and the material system, checked; once per engine.dll.
bool install_material_drawing(void* engine_dll, void* client_dll, const char** reason);
// The engine's DrawModel while BLSE's per-entity materials replaced its slot, else null (code that
// checks the engine's drawing path, e.g. scenes' light from the world, looks through BLSE's hook).
const void* appearance_original_draw_model();

// ---- wiring (models.cpp, runtime.cpp)
bool init_appearance(void* vampire_dll, const char* build_profile, unsigned long main_thread);
// client.dll's entity list, checked; again after an engine restart. False: bones are not drawn.
bool install_appearance_drawing(void* client_dll, const char** reason);
void set_appearance_store(SaveStore* store);
void appearance_tick();          // after every server frame
void appearance_level_changed(); // at level_init
// blse.entity_removed (published only while a level runs, never during a load): the entity's
// kept entries end with it.
void appearance_entity_removed(std::uint32_t handle);
void appearance_before_save();   // kept entries note where their entities are
// From the bone hooks: after the game built the client's bones (computed: its CBoneBitList), and
// the server's (mask: the bones asked for).
void appearance_client_bones(void* client_entity, const void* computed);
void appearance_server_bones(void* entity, float* bone_to_world, int mask);
bool appearance_has_client_bones(); // any bone modifiers or client bone callbacks (a quick test for hook_build)
bool appearance_has_server_bones(); // any modifier with `hitboxes` (a quick test for the hook)
void appearance_note_scaled_bones(); // a model's or 3D scene object's bones were built with a scale: the eye hooks look at the bones from now on

// ---- client-side bone callbacks (0.7.1): plugins read or overwrite world-space bone matrices right
// after client.dll's BuildTransformations (and BLSE's model scale / bone modifiers).
struct ClientBones {
    std::int32_t entity_index = -1;
    std::uint32_t entity_handle = 0xFFFFFFFFu;
    void* client_entity = nullptr;
    const void* studio_hdr = nullptr;
    float* bones = nullptr;
    std::int32_t bone_count = 0;
    const std::uint32_t* computed_bits = nullptr;
};
typedef void (*ClientBoneCallback)(void* user, const ClientBones& bones);
bool add_client_bone_callback(Owner owner, ClientBoneCallback fn, void* user);
bool remove_client_bone_callback(Owner owner, ClientBoneCallback fn, void* user);
void client_bone_remove_owner(Owner owner);
std::size_t client_bone_callback_count();
// Exposed for tests: dispatches registered client bone callbacks with a synthetic ClientBones.
void run_client_bone_callbacks(const ClientBones& bones);

// ---- pure parts, exposed for tests
// matrix3x4: 12 floats, rows [r0c0 r0c1 r0c2 tx | r1.. ty | r2.. tz].
void bone_mod_matrix(const BoneMod& mod, float (&m)[12]);
void concat_matrix(const float* a, const float* b, float* out); // out = a * b
bool invert_matrix(const float* m, float* out);                 // a general affine inverse
// Applies the modifiers to a skeleton the game just built. bones: count matrices; rebuilt[b]: the
// game wrote bone b in this pass (the others are final from an earlier pass); parent[b]: its parent
// (-1 root; a parent at or after b counts as none); mods[b]: null for none.
void apply_bone_mods(int count, const int* parent, const bool* rebuilt, const BoneMod* const* mods, float* bones);
constexpr int max_studio_bones = 350;

// Kept entries ("blse.appearance" in the save): one per line,
// "map\tindex\tclass\tname\tx y z\tkind\tkey\tvalue"; map "*" is the player's (every map). Kinds:
// "bone" (key the bone, value "sx sy sz ox oy oz pitch yaw roll options"), "flex" (key the
// controller, value in its units), "skin" (key "skin", value the skin), "body" (key the group, value
// its sub-model), "color" (key "color", value "r g b a"), "mode" (key "mode", value "mode fx").
struct KeptLook {
    std::string map; int index = 0; std::string classname, name; float position[3] = {0, 0, 0};
    std::string kind, key, value;
};
std::string format_looks(const std::vector<KeptLook>& entries);
std::vector<KeptLook> parse_looks(const std::string& text);
std::string format_bone_mod(const BoneMod& mod);
bool parse_bone_mod(const std::string& text, BoneMod& out);

// ---- split bridge codec & helpers (0.7.2, exposed for tests)
struct LinkLookBone { std::string name; BoneMod mod; };
struct LinkLook {
    std::uint16_t index = 0;
    std::vector<LinkLookBone> bones;
    std::vector<std::pair<std::string, std::string>> materials;
    std::int16_t alpha = -1; // -1 none, else 0..254
    bool empty() const { return bones.empty() && materials.empty() && alpha < 0; }
};
void encode_look(LinkWriter& w, const LinkLook& look);
bool decode_look(LinkReader& r, LinkLook& out);
#ifdef BLSE_OFFLINE_TESTS
void appearance_test_set_dirty_and_flush(int index, const LinkLook& look);
void appearance_test_apply_remote_look(const LinkLook& look);
void appearance_test_drop_remote();
std::size_t appearance_test_remote_look_count();
bool appearance_test_resolve_and_apply_remote(int index, const void* studio_hdr, const bool* rebuilt, float* bones);
#endif
}
#endif
