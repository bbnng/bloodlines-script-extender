#ifndef BLSE_FX_H
#define BLSE_FX_H
// Particle effects (user docs docs/python/effects.md and docs/plugins/effects.md).
//
// An effect is a particle definition (particles/<name>.txt) shown at a place, under an id that is
// scoped to its owner (a plugin, or Python), like HUD element ids:
//   world   a position (and angles) in the level: a client-side emitter, drawn by the game's
//           translucent pass (depth-tested, cut by walls). Not saved; ends with the level.
//   entity  on a character or prop: its origin, a bone, a model attachment, its hit boxes or its
//           whole bone tree. A client-side emitter parented to the client entity; it follows the
//           bones. Not saved; ends with the level or when the entity goes.
//   screen  on the screen (centre, border, bottom and sides, random): the player's own
//           PlayHUDParticle input makes a server env_particle on the view model, drawn by the game's
//           view-model pass under the HUD. Kept by BLSE across level changes and loads (made again
//           at each level start; the game neither keeps nor restores these, in-game result
//           2026-11-17), switched off in saves.
// Client-side emitters come from client.dll's own pool (128 slots, the `particle` command's and the
// flamethrower's creator); BLSE uses at most 64 of them.
//
// FxManager holds the records and decides what happens when; FxBackend does the game work (fx.cpp
// has the game backend). Main thread only.
#include "message_bus.h"
#include <cstdint>
#include <string>
#include <vector>
namespace blse {

enum class FxPlaceKind { world = 0, entity = 1, screen = 2 };
// Entity attach kinds (the game's attach types in parentheses): origin (BLSE moves the emitter to the
// entity every frame), bone (2, BoneSinglePoint), attachment (6, a model attachment), hitbox (4, the
// hit box volumes of a bone's set), tree (1, BoneTree), tree_colors (3, BoneTreeWithColors).
enum class FxAttach { origin = 0, bone = 1, attachment = 2, hitbox = 3, tree = 4, tree_colors = 5 };
// Screen kinds: center (14, ScreenCenter), border (5, ScreenBorder), bottom (7, ScreenBottomAndSides),
// random (16, ScreenRandom).
enum class FxScreen { center = 0, border = 1, bottom = 2, random = 3 };

constexpr int max_fx_client = 64;   // world and entity effects, all owners (client.dll's pool has 128)
constexpr int max_fx_screen = 16;   // screen effects, all owners
constexpr float max_fx_life = 3600.0f;
constexpr float fx_pending_limit = 2.0f; // seconds a world/entity effect may wait to be made
constexpr float fx_fade_time = 2.0f;     // a stopped screen effect is removed this long after TurnOff
constexpr float max_fx_coordinate = 65536.0f;

struct FxPlace {
    FxPlaceKind kind = FxPlaceKind::world;
    float position[3] = {0, 0, 0};
    float angles[3] = {0, 0, 0};
    std::uint32_t entity = 0;          // index (1 = player) or handle
    FxAttach attach = FxAttach::origin;
    std::string name;                  // bone or attachment name
    FxScreen screen = FxScreen::center;
};

struct FxOptions {
    float rate = 1;                    // emission rate scale, 0..16
    float size = 1;                    // particle size scale, 0..4
    float alpha = 1;                   // opacity (the game's mask scale), 0..1
    std::uint32_t rgb = 0xFFFFFF;      // colour scale 0xRRGGBB (white = the definition's own colours)
    bool rate_set = false, size_set = false, alpha_set = false, color_set = false;
    bool third_person = false;         // screen: also drawn in third person
    float life = 0;                    // seconds until it stops by itself (0 = until stopped)
    bool until_death = false;          // entity: stops when the entity dies (default: follows the body; corpses
                                       // can stay in the level, e.g. with a no-despawn mod)
};

enum class FxResult { ok, invalid, unavailable, full, no_entity, no_bone, no_definition, table_full, no_level, failed, no_effect };
const char* describe(FxResult r);

// What the backend reports for one try to make an effect.
enum class FxMake { made, retry, failed };

struct FxRecord {
    Owner owner = 0;
    std::string id;
    std::string definition;
    FxPlace place;
    FxOptions options;
    bool made = false;
    float age = 0;           // seconds since it was made (life)
    float waiting = 0;       // seconds spent pending (world/entity)
    int screen_tries = 0;    // screen: failed tries this level
    std::string last_error;  // why the last try failed (the backend sets it)
    bool seen_alive = false; // until_death: the entity was seen alive; only a death after that stops it
                             // (a prop has health 0 from the start, a corpse is dead already)
    FxResult error = FxResult::ok; // the backend's result for a failed try
    // Backend data.
    void* emitter = nullptr;            // client: the C_EnvParticle
    std::uint32_t client_handle = 0;    // client: its client entity handle (checked before every use)
    std::uint32_t server_handle = 0;    // screen: the env_particle's handle; entity: the entity's (this level only)
    std::uint32_t serial = 0;           // screen: the number in its targetname ("blse_fx_<serial>")
};

// Checks (shared with the Python and plugin layers).
bool valid_fx_id(const char* id);          // 1-63 printable characters, no quotes
bool valid_fx_definition(const char* name); // 1-63 of [A-Za-z0-9_.-], not starting with '.'
bool fx_attach_from_name(const char* name, FxAttach& out);
bool fx_screen_from_name(const char* name, FxScreen& out);
const char* fx_attach_name(FxAttach a);
const char* fx_screen_name(FxScreen s);
int fx_game_attach_type(FxAttach a);  // the game's attach type number
int fx_game_screen_type(FxScreen s);
bool valid_fx_place(const FxPlace& place); // finite numbers in range, names short
bool valid_fx_options(const FxOptions& options);

class FxBackend {
public:
    virtual ~FxBackend() {}
    // Null if this kind of place works on this build; else why not.
    virtual const char* unavailable(FxPlaceKind kind) = 0;
    // A level runs and its player exists (effects can be made now).
    virtual bool level_ready() = 0;
    // Checks the definition before an effect is recorded (the file exists, the precache table has room).
    virtual FxResult check_definition(const char* definition) = 0;
    virtual FxMake make(FxRecord& r) = 0;                 // fills the backend data when made
    virtual bool alive(const FxRecord& r) = 0;
    virtual void stop(FxRecord& r, bool now) = 0;         // the record is dropped afterwards
    virtual bool move(FxRecord& r) = 0;                   // world: r.place.position/angles are new
    virtual void follow(FxRecord& r) = 0;                 // entity origin: put the emitter at the entity
    virtual bool apply_options(FxRecord& r) = 0;          // r.options changed
    virtual void remove_entity(std::uint32_t server_handle) = 0; // a faded screen effect's entity (Kill)
    virtual int clear_leftovers() = 0;                    // kills every "blse_fx_*" entity; how many
    virtual void switch_screen(FxRecord& r, bool on) = 0; // before a save (off) and after it (on)
    virtual bool entity_dead(const FxRecord&) { return false; } // entity places: health 0 or not alive
};

struct FxStateInfo {
    std::string definition;
    FxPlace place;
    FxOptions options;
    bool made = false, pending = false;
    float age = 0;
    std::string last_error;
};

class FxManager {
public:
    explicit FxManager(FxBackend& backend) : backend_(backend) {}
    // Makes (or replaces) the owner's effect `id`. ok: made now, or waiting for the client to catch
    // up (a new precache, an entity spawned this frame: world/entity wait up to 2 seconds; screen
    // effects wait for the next level start when no level runs).
    FxResult start(Owner owner, const char* id, const char* definition, const FxPlace& place, const FxOptions& options);
    // Same kind of place: world moves the emitter; entity, screen and another kind start it again.
    FxResult move(Owner owner, const char* id, const FxPlace& place);
    FxResult set_options(Owner owner, const char* id, const FxOptions& options);
    // Stops spawning (particles fade out), or removes at once.
    bool stop(Owner owner, const char* id, bool now);
    void remove_owner(Owner owner);
    std::vector<std::string> list(Owner owner) const;
    bool state(Owner owner, const char* id, FxStateInfo& out) const;
    std::size_t count(FxPlaceKind kind) const;
    std::size_t size() const { return records_.size(); }

    // Lifecycle (fx.cpp wires them to BLSE's events).
    void tick(float dt);         // every game frame
    void level_ended();          // level shutdown, a load starting
    void before_save();
    void after_save();
    void engine_restart(Owner python); // client.dll is new: client records end; Python's records end
    // For tests and status.
    bool level_start_pending() const { return level_start_pending_; }
    std::size_t dying() const { return dying_.size(); }
    void set_log(void (*log)(const char*)) { log_ = log; }
private:
    FxRecord* find(Owner owner, const char* id);
    const FxRecord* find(Owner owner, const char* id) const;
    void erase(FxRecord* r);
    FxResult make_now(FxRecord& r);
    void level_start(); // the first ready moment of a level: BLSE's leftover entities removed (once)
    void stop_record(FxRecord& r, bool now);
    void say(const char* what, const FxRecord& r, const char* why);
    FxBackend& backend_;
    std::vector<FxRecord> records_;
    struct Dying { std::uint32_t handle; float left; };
    std::vector<Dying> dying_;
    bool level_start_pending_ = true;
    bool saved_off_ = false;
    std::uint32_t next_serial_ = 1;
    void (*log_)(const char*) = nullptr;
};

// ---- The game (fx.cpp). Main thread.
FxManager& fx_manager();
// The checks of client.dll, engine.dll and vampire.dll ran (at first use, again after an engine restart).
bool fx_available(FxPlaceKind kind, const char** reason = nullptr);
// Puts a particle definition into the game's precache table (the server's PrecacheParticle).
// unavailable / no_definition (no particles/<name>.txt) / table_full (BLSE leaves 16 of the game's
// 256 entries free) / no_level.
FxResult fx_precache(const char* definition);
// The handle of the player's view model 0 (hands) or 1, or 0 when there is none.
std::uint32_t fx_view_model(int index);
// Wiring: subscribes to level, load and save events; the game frame and engine restart.
void init_fx(MessageBus& bus, unsigned long main_thread, void (*log)(const char*));
void fx_tick();
void fx_engine_restart(); // before scripts run again
void fx_remove_owner(Owner owner);
}
#endif
