#ifndef BLSE_SCENE_VIEW_H
#define BLSE_SCENE_VIEW_H
// 3D scenes in the HUD overlay (user docs docs/python/scenes.md and docs/plugins/scenes.md).
//
// A scene is a HUD overlay element (HudKind::scene: same ids, drawing order, hud_in_menus, removal)
// with its own camera, lights and game models (.mdl). BLSE draws it from the overlay's paint point
// (no new hook) the way client.dll's CStudiomodelPanel draws the character sheet's model:
//   IMatSystemSurface (vguimatsurface.dll, "MatSystemSurface001", this+4 of the surface)
//     slot 3 Begin3DPaint(l, t, r, b), slot 4 End3DPaint();
//   IMaterialSystem ("VMaterialSystem074") slots 70 MatrixMode, 81 LoadIdentity, 82 Ortho,
//     83 PerspectiveX, 86 Rotate, 87 Translate, 56 ClearBuffers, 125 ClearColor4ub;
//   IVModelRender ("VEngineModel006", CModelRender) slot 0 GetStudiomodel(model_t*),
//     6 SetupLighting(count, LightDesc_t[88 bytes each], origin), 7 lighting off, 15 DestroyInstance;
//   IVRenderView ("VEngineRenderView008", CVRenderView) slot 6 SetBlend, 8 SetColorModulation;
//   IVEngineClient ("VEngineClient006", CEngineClient) slot 36 LoadModel(name): the client-side
//     model load (a missing file would become models/error.mdl, so BLSE checks the file first);
//   client.dll's CGUIClientRenderable (0x1B0 bytes, ctor rva 0x189af0, dtor rva 0x189c50): a
//     renderable that is not an entity. Fields: +0x0c sequence, +0x10 model instance (word),
//     +0x14 origin, +0x20 angles, +0x2c model_t*, +0x30 cycle, +0x34 body, +0x38 skin, +0x68 studio
//     header, +0x70 model_t* again (bone setup). Its IClientRenderable (+4) slot 9 draws it
//     (IVModelRender::DrawModel), slot 18/19 give its bounds; its own table (+0) slot 11 builds the
//     bone matrices (BLSE wraps it in a copy of the table: per-object scale, and later bone
//     overrides). Sequences: client functions at rva 0x8d9d0 (seqdesc by number, included models
//     too), 0x8c2d0 (duration), 0x7a030 (flags; 1 = loops).
// Every function is checked before use: its bytes (addresses masked), the class names in the
// vtables' RTTI, the scope names the engine functions record, and the fields the client code reads.
// A failed check turns scenes off with a reason in blse.log; the rest of BLSE is not affected.
//
// Main thread only. Scene definitions survive level changes, loads and engine restarts; the
// engine-side objects are made again when needed (renderables are destroyed before client.dll
// unloads). Models loaded through LoadModel carry the loader's client-DLL flag (8), which only
// IVEngineClient::UnloadModel clears: a level change does not free them (it frees unreferenced
// "scenery" models only), and model data the cache dropped is loaded again by the engine itself
// (CModelLoader::GetExtraData, which also links the includes). Checked in engine.dll.
//
// The engine's model table: CModelLoader keeps 1024 slots of
// 0x184 bytes (name first) at +4 and their count at +0xC2004 (FindModel, slot 5's first call). A new
// name past 1024 stops the game ("out of models . . increase MAX_KNOWN_MODELS"), or, with every slot
// taken, FindModel hands back the last slot (another model). A slot is freed only by
// UnloadUnreferenced: at a level change only for unused models named "*..." or containing "scenery",
// at engine shutdown all of them. UnloadModel (CEngineClient slot 37 -> CModelLoader slot 6) only
// clears flag 8, one bit that client.dll and BLSE share (not a count): it would free no slot of a
// normal model, and would let a level change free (zero and reuse) a scenery model that client.dll
// still holds. So BLSE never unloads; it limits what it adds (SceneModelBudget) and lists body
// groups from the file instead of loading the model.
#include "message_bus.h"
#include <cstdint>
#include <set>
#include <string>
#include <vector>
namespace blse {
class HudOverlay;

constexpr int max_scene_objects = 16;    // models in one scene
constexpr int max_scene_lights = 4;      // point lights in one scene
constexpr int max_scenes = 16;           // scenes at once (all owners)
constexpr float max_scene_rate = 16.0f;  // playback rate -16..16
constexpr float max_scene_coordinate = 1.0e5f;
constexpr float min_scene_scale = 0.01f, max_scene_scale = 100.0f;
constexpr float min_scene_fov = 1.0f, max_scene_fov = 170.0f;
constexpr float max_scene_range = 1.0e5f;
constexpr float max_scene_intensity = 16.0f;

enum class SceneLoop { model = 0, loop = 1, hold = 2 };
// The engine's model table (see above): BLSE adds no new model once the engine knows
// scene_model_table_limit models (the rest is left for the maps), and at most max_scene_new_models
// in one engine session (the only limit when the table cannot be read).
constexpr int engine_model_slots = 1024;
constexpr int scene_model_table_limit = 768;
constexpr int max_scene_new_models = 384;

enum class SceneResult { ok, invalid, no_scene, no_object, full, unavailable, missing_model, not_studio, no_sequence, model_limit };
const char* describe(SceneResult r);

struct SceneLight {
    bool on = false;
    float position[3] = {0, 0, 0};
    std::uint32_t color = 0xCCCCFFFFu; // 0xRRGGBBAA (alpha unused)
    float range = 0;                   // 0 = automatic
    float intensity = 1;
};

// ---- light from the world. Optional per scene: the engine's
// lighting at a world spot (the player, an entity or a point) lights the scene's models, the way the
// engine lights a model standing there: engine.dll's LightcacheGet (found through CModelRender slot
// 20, GetLightsOnModel, and checked by its bytes) gives the ambient cube (6 colours) and up to 8
// local lights (88-byte descriptions, the LightDesc_t layout scenes already build). BLSE copies
// them, moves the lights into the scene (same offsets from the lit point, turned about the vertical
// axis) and feeds them through the same SetupLighting path as the scene's own lights.
constexpr int max_world_lights = 8;       // the engine's lighting state holds 8 local lights
constexpr float max_world_scale = 16.0f;  // brightness of the world's part
constexpr float min_world_rate = 1.0f, max_world_rate = 60.0f; // samples a second
constexpr float world_follow_seconds = 0.15f; // the cube drawn follows the samples this smoothly
enum class SceneWorldSource { off = 0, player = 1, entity = 2, point = 3 };
enum class SceneWorldTurn { view = 0, world = 1 };
struct SceneWorldLight {
    SceneWorldSource source = SceneWorldSource::off;
    std::uint32_t entity = 0;       // SceneWorldSource::entity: the entity (index or handle)
    float point[3] = {0, 0, 0};     // SceneWorldSource::point
    float mix = 1;                  // 0..1: share of the world's light (the scene's own get 1 - mix)
    float scale = 1;                // 0..max_world_scale
    float rate = 10;                // samples a second
    SceneWorldTurn turn = SceneWorldTurn::view;
    // The last sample (engine side; copies only, nothing points into the engine).
    bool active = false;            // a sample is in use (else the scene's own lighting only)
    long long sampled = 0;          // QueryPerformanceCounter of the last try (0 = sample at once)
    float where[3] = {0, 0, 0};     // the world point sampled
    float cube[6][3] = {};          // the sampled ambient cube (+X, -X, +Y, -Y, +Z, -Z), linear
    float shown[6][3] = {};         // the cube drawn: follows `cube` (world_follow_seconds)
    float total[6][3] = {};         // the sampled total light (the state's second block: every light's
                                    // directional part), which studiorender's lighting curve reads
    float shown_total[6][3] = {};   // the total drawn: follows `total`
    bool shown_set = false;
    int light_count = 0;
    float lights[max_world_lights][22] = {}; // descriptions; positions relative to `where`
    float view_yaw = 0;             // the player's view yaw when sampled (turn 'view')
    std::string status = "not sampled yet"; // why not active ("" when active)
    // 0.8: split-link world entity/player position mirrored from BLSE_SPLIT_WORLD to BLSE_SPLIT_SCREEN.
    // A scene made in the window's process (a plugin) asks the world for it at every sample.
    bool remote_pos_known = false;  // an answer came
    bool remote_pos_valid = false;
    float remote_pos[3] = {0, 0, 0};
    long long remote_pos_sent = 0;
};

struct SceneNative; // the engine-side object (scene_view.cpp)

struct SceneObject {
    std::string id;
    std::string model;              // normalized path ("models/....mdl")
    float origin[3] = {0, 0, 0};
    float angles[3] = {0, 0, 0};    // pitch, yaw, roll
    float scale = 1;
    std::string sequence_name;      // asked for by name ("" = by number)
    int sequence = 0;
    float rate = 1, cycle = 0;
    SceneLoop loop = SceneLoop::model;
    bool finished = false;          // a held (non-looping) sequence reached its end
    int skin = 0, body = 0;
    bool visible = true;
    std::uint32_t anim_rev = 0;     // 0.8: bumped when sequence/cycle is explicitly set (split sync)
    SceneNative* native = nullptr;  // made on first use
    // Later: per-bone overrides and particles attach here (docs/python/scenes.md, "Later").
};

struct Scene {
    Owner owner = 0;
    std::string id;
    bool camera_set = false;        // false: framed from the first visible model
    float camera[3] = {0, 0, 0};
    float camera_angles[3] = {0, 0, 0};
    float fov = 40;                 // horizontal, degrees
    float ortho = 0;                // > 0: orthographic, view height in model units
    float znear = 1, zfar = 4096;
    SceneLight lights[max_scene_lights];
    bool lights_set = false;        // false: one light placed from the framing
    std::uint32_t ambient = 0x404040FFu;
    bool clear = false;
    std::uint32_t clear_color = 0x000000FFu;
    std::uint32_t tint = 0xFFFFFFFFu; // colour modulation and alpha
    bool visible = true;
    std::vector<SceneObject> objects;
    long long last_tick = 0;        // QueryPerformanceCounter of the last animation step
    SceneWorldLight world;          // light from the world (source off: the scene's own only)
};

// ---- helpers (exposed for tests)
// A model path for scenes: normalized like the other model paths, at most 127 characters (the
// engine copies names into 128 bytes) and without ".bsp", ".spr" or ".vmt" in it (the loader would
// treat it as another kind of model). False if refused.
bool scene_model_path(const char* path, std::string& out);
bool valid_scene_id(const char* id);   // 1-63 printable characters (HUD ids)
bool parse_scene_loop(const char* text, SceneLoop& out); // "model"/"auto"/"", "loop", "hold"
const char* scene_loop_name(SceneLoop loop);
// The next cycle after `seconds` at `rate` through a sequence `duration` seconds long. Looping wraps
// into [0, 1); holding stops at 0 or 1 and sets `finished`.
float advance_cycle(float cycle, float rate, double seconds, float duration, bool loops, bool& finished);
// A body value with one group set: groups are packed as value * base (base = product of the
// previous groups' sizes). False if the group's size or base is invalid or value out of range.
bool set_body_group_value(int body, int base, int count, int value, int& out);
// Camera framing for a model's bounds: the camera sits on +X of the centre, looking back (yaw 180),
// far enough for a sphere of `radius` to fit a horizontal field of view `fov` (degrees) and the
// vertical one that follows from `aspect` (width / height of the rectangle; a wide rectangle has a
// smaller vertical view, so the camera moves back).
void frame_bounds(const float mins[3], const float maxs[3], float fov, float aspect, float out_position[3], float out_angles[3], float& out_radius);
// A model's box (its own space: mins, maxs) placed in the scene: scaled, turned by `angles` (pitch,
// yaw, roll, turned as the engine turns models: AngleMatrix) and moved to `origin`; out = the box
// around the result (for the automatic camera).
void scene_object_box(const float mins[3], const float maxs[3], const float origin[3], const float angles[3], float scale, float out_mins[3],
                      float out_maxs[3]);
// A table of a studio header (count entries of entry_size bytes at offset table) lies inside the
// model's data (length: studiohdr +0x8c in Bloodlines). count 0 fits; a negative count, a table
// outside (0, length) or one that runs past the end does not.
bool studio_table_fits(std::int32_t count, std::int32_t table, std::int32_t entry_size, std::int32_t length);
// Range checks of the store, also used by the Python side to check options before anything
// changes: a position or angles (finite, within max_scene_coordinate); a projection (fov, ortho,
// near and far as set_projection takes them).
bool valid_scene_vector(const float* v);
bool valid_scene_projection(float fov, float ortho, float znear, float zfar);
// Light from the world (exposed for tests).
bool parse_scene_turn(const char* text, SceneWorldTurn& out); // "view"/"" or "world"
const char* scene_turn_name(SceneWorldTurn turn);
bool valid_world_light(float mix, float scale, float rate);   // 0..1, 0..16, 1..60
// A vector turned about +Z by `yaw` degrees (counter-clockwise seen from above, as Source's yaw).
void turn_about_z(const float in[3], float yaw, float out[3]);
// An ambient cube turned about +Z: each new side is the old cube evaluated in the direction that
// turns onto it (Source's cube: colour(n) = n.x^2 * side(x) + n.y^2 * side(y) + n.z^2 * side(z)).
void turn_cube(const float in[6][3], float yaw, float out[6][3]);
// out += the cube turned about +Z by `yaw` and times `k` (a world cube added to the scene's).
void add_turned_cube(float out[6][3], const float in[6][3], float yaw, float k);
// Moves `shown` towards `target`: the part 1 - exp(-seconds / follow) of the way (all of it when
// follow <= 0). Nothing when seconds <= 0.
void follow_cube(float shown[6][3], const float target[6][3], double seconds, float follow);
// How bright the world is at the sampled point, roughly as the eye sees it (0.3 R + 0.59 G + 0.11 B,
// the engine's weights): the cube's average plus each local light at its distance (constant, linear,
// quadratic attenuation; a sky light counts in full). 1 is about fully lit white.
float world_brightness(const float cube[6][3], const float (*lights)[22], int count);
// A sampled world light (positions relative to the sampled point) as a scene light: placed at
// anchor + the turned offset, its direction turned, its intensity times `strength`. A sky light
// (type 3, traced by the engine from the origin it is evaluated at) becomes a far point light from
// the same direction; a radius of 0 reaches the scene. False for kinds a scene cannot use.
bool world_light_in_scene(const float in[22], const float anchor[3], float yaw, float strength, float out[22]);
struct SceneBodyGroup { std::string name; int count; };
// A model file's body groups and skin count, the same fields scene_body_groups read from a loaded
// model (studiohdr +0x140/+0x144 body parts, +0x138 skin families). False if it is not a studio
// model or its length (+0x8c) or a table lies outside the file.
bool studio_body_groups(const unsigned char* file, std::size_t size, std::vector<SceneBodyGroup>& out, int& skins);

// BLSE's share of the engine's model table (main thread). Models stay loaded until the engine
// restarts (see above), so this only counts and refuses; nothing is released.
class SceneModelBudget {
public:
    // May BLSE load `path` now? known: the engine's model count (-1 if it could not be read);
    // in_table: the engine has the name already (no new slot). A name the engine or BLSE has is
    // always allowed; a new one only below both limits.
    bool allow(const std::string& path, int known, bool in_table) const;
    // After a load: the name is counted once; one that was not in the table counts as added.
    void loaded(const std::string& path, bool in_table);
    void refused() { ++refused_; }
    bool has(const std::string& path) const;
    std::size_t added() const { return added_; }      // new names BLSE put in the engine's table
    std::size_t names() const { return names_.size(); } // every name BLSE loaded
    std::size_t refused_count() const { return refused_; }
    void reset();                                      // the engine restarted: its table is empty
private:
    static std::string key(const std::string& path);   // lower case (the engine compares with stricmp)
    std::set<std::string> names_;
    std::size_t added_ = 0, refused_ = 0;
};
SceneModelBudget& scene_model_budget();
// Bytes against a pattern such as "56 8B F1 ?? 28" (?? = any byte). False on a fault or mismatch.
bool code_matches(const void* code, const char* pattern);
// The class name in a vtable's RTTI (MSVC: vtable[-1] = complete object locator, +4 the subobject's
// offset, +12 the type descriptor whose name starts at +8). Every pointer must lie in [lo, hi).
bool rtti_class_is(const void* vtable, const char* type_name, std::uint32_t offset, std::uintptr_t lo, std::uintptr_t hi);
// A scope name an engine function records: `mov dword ptr [ecx], offset name` at fn + at (C7 01 imm32).
bool scope_name_is(const void* fn, std::size_t at, const char* name, std::uintptr_t lo, std::uintptr_t hi);

// ---- the definitions (main thread). Tests use a store of their own.
class SceneStore {
public:
    Scene* find(Owner owner, const char* id);
    const Scene* find(Owner owner, const char* id) const;
    // A scene for a HUD element just made (kept if it exists). Null when max_scenes exist.
    Scene* add(Owner owner, const char* id);
    bool remove(Owner owner, const char* id);
    void remove_owner(Owner owner);
    // Removes scenes whose HUD element is gone or is no longer a scene.
    void sync(const HudOverlay& hud);
    SceneObject* object(Owner owner, const char* id, const char* object_id);
    // Adds or changes an object. model null keeps the current one (an object must have one).
    SceneResult set_object(Owner owner, const char* id, const char* object_id, const char* model, const float* origin,
                           const float* angles, float scale);
    SceneResult remove_object(Owner owner, const char* id, const char* object_id);
    // sequence: a name or a number in decimal; null keeps it. cycle < 0 keeps it.
    SceneResult animate(Owner owner, const char* id, const char* object_id, const char* sequence, float rate, float cycle, SceneLoop loop);
    SceneResult set_cycle(Owner owner, const char* id, const char* object_id, float cycle);
    SceneResult set_skin(Owner owner, const char* id, const char* object_id, int skin, int body);
    SceneResult set_camera(Owner owner, const char* id, const float* position, const float* angles);
    SceneResult set_projection(Owner owner, const char* id, float fov, float ortho, float znear, float zfar);
    SceneResult set_light(Owner owner, const char* id, int n, const float* position, std::uint32_t color, float range, float intensity);
    SceneResult set_ambient(Owner owner, const char* id, std::uint32_t color);
    SceneResult set_clear(Owner owner, const char* id, bool on, std::uint32_t color);
    SceneResult set_tint(Owner owner, const char* id, std::uint32_t color);
    SceneResult set_visible(Owner owner, const char* id, const char* object_id, bool visible);
    // Light from the world: source off clears it (the scene is lit as before). A new source, entity
    // or point drops the last sample (the next draw samples at once); mix, scale, rate and turn
    // alone keep it. point is needed for SceneWorldSource::point.
    SceneResult set_world_light(Owner owner, const char* id, SceneWorldSource source, std::uint32_t entity, const float* point, float mix,
                                float scale, float rate, SceneWorldTurn turn);
    std::vector<Scene>& scenes() { return scenes_; }
    const std::vector<Scene>& scenes() const { return scenes_; }
    // Engine objects of removed scenes and objects, for the engine side to destroy.
    std::vector<SceneNative*>& graveyard() { return graveyard_; }
private:
    void bury(SceneObject& o);
    std::vector<Scene> scenes_;
    std::vector<SceneNative*> graveyard_;
};
SceneStore& scene_store();

// ---- the engine side (main thread)
// Whether scenes can be drawn: runs the checks once per loaded set of game DLLs. `reason` is set
// when unavailable (also logged once).
bool scenes_available(const char** reason = nullptr);
// Sets the log function (blse.log) and the main thread. Once at start.
void init_scenes(void (*log)(const char*), unsigned long main_thread);

// The API used by Python and plugins: HUD element plus scene definition. Scenes need the overlay
// (they are its elements); the engine side is checked when a model is first added or drawn.
SceneResult scene_set(Owner owner, const char* id, float x, float y, float w, float h);
// Adds or changes a model. The model file is checked and loaded at once (a first load may take a
// moment): missing_model if the file is not found, not_studio if it is not a studio model,
// model_limit if it would be a new model past the model table limits (nothing changes then).
SceneResult scene_model(Owner owner, const char* id, const char* object_id, const char* model, const float* origin, const float* angles,
                        float scale);
SceneResult scene_animate(Owner owner, const char* id, const char* object_id, const char* sequence, float rate, float cycle, SceneLoop loop);
SceneResult scene_skin(Owner owner, const char* id, const char* object_id, int skin, int body);
SceneResult scene_body_group(Owner owner, const char* id, const char* object_id, const char* group, int value);
// The object's current cycle, sequence number and name.
SceneResult scene_object_state(Owner owner, const char* id, const char* object_id, float& cycle, int& sequence, std::string& name, bool& finished);
// The whole scene (object_id null) or one object; the scene also removes its HUD element.
SceneResult scene_remove(Owner owner, const char* id, const char* object_id);
struct SceneSequence { int index; std::string name; float duration; bool loops; };
// A model's sequences (loads the model client-side, within the model table limits: model_limit).
SceneResult scene_sequences(const char* model, std::vector<SceneSequence>& out);
// A model's body groups and skins, read from the file (the model is not loaded); only if the file
// cannot be read whole is it loaded, within the limits.
SceneResult scene_body_groups(const char* model, std::vector<SceneBodyGroup>& out, int& skins);

// Whether light from the world can be sampled on this game build (engine.dll's lighting query was
// found and checked); `reason` is set when not. Scenes work without it.
bool scene_world_light_available(const char** reason = nullptr);

// Draws one scene element (called by the HUD overlay with the surface it paints with).
void draw_scene(void* surface, Owner owner, const char* id, int x0, int y0, int x1, int y1, int screen_w, int screen_h);
// Every painted frame (main thread): frees removed objects, drops scenes whose element is gone.
void scenes_tick();
// client.dll is about to unload (CHLClient::Shutdown): every engine object is destroyed now.
void scenes_client_shutdown();
// After an engine restart: checks run again; objects that survived (no shutdown call) are dropped.
void scenes_engine_restart();
// For blse_debug: scenes, objects and engine objects alive.
void scene_counts(std::size_t& scenes, std::size_t& objects, std::size_t& natives);
// For blse_debug: new models BLSE added to the engine's table, the engine's model count (-1 if it
// cannot be read) and the loads refused by the limits.
void scene_model_counts(std::size_t& added, int& engine_known, std::size_t& refused);

// 0.8: process-split 3D scenes bridge (WORLD <-> SCREEN for Python).
void init_scenes_split();
void scenes_world_tick();
void scene_bridge_sync(Owner owner, const char* id);
void scene_bridge_remove(Owner owner, const char* id, const char* object_id = nullptr);
void scene_bridge_clear(Owner owner);
}
#endif
