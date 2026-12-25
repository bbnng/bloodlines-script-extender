// Particle effect records and their behaviour across frames, levels, loads, saves and engine restarts
// (fx.h). No game code here: the backend does that, so this file is tested offline (tests/fx_test.cpp).
#include "fx.h"
#include "fx_screen.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
namespace blse {

const char* describe(FxResult r) {
    switch (r) {
    case FxResult::ok: return "ok";
    case FxResult::invalid: return "invalid arguments";
    case FxResult::unavailable: return "effects are unavailable on this game build";
    case FxResult::full: return "too many effects";
    case FxResult::no_entity: return "the entity does not exist (or has no client-side copy)";
    case FxResult::no_bone: return "the entity's model has no such bone or attachment";
    case FxResult::no_definition: return "no such particle definition (particles/<name>.txt)";
    case FxResult::table_full: return "the game's particle precache table is (almost) full";
    case FxResult::no_level: return "no level is running";
    case FxResult::failed: return "the game did not make the effect";
    case FxResult::no_effect: return "no such effect";
    }
    return "?";
}

bool valid_fx_id(const char* id) {
    if (!id || !*id) return false;
    std::size_t n = 0;
    for (const char* p = id; *p; ++p, ++n) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (n >= 63 || c < 0x20 || c == 0x7f || c == '"') return false;
    }
    return true;
}

bool valid_fx_definition(const char* name) {
    if (!name || !*name || *name == '.') return false;
    std::size_t n = 0;
    for (const char* p = name; *p; ++p, ++n) {
        const char c = *p;
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (n >= 63 || !ok) return false;
    }
    return std::strstr(name, "..") == nullptr;
}

namespace {
struct Named { const char* name; int value; int game; };
const Named attach_names[] = {{"origin", 0, 0}, {"bone", 1, 2}, {"attachment", 2, 6}, {"hitbox", 3, 4}, {"tree", 4, 1}, {"tree_colors", 5, 3}};
const Named screen_names[] = {{"center", 0, 14}, {"border", 1, 5}, {"bottom", 2, 7}, {"random", 3, 16}};
bool finite_in(float v, float limit) { return std::isfinite(v) && v >= -limit && v <= limit; }
}

bool fx_attach_from_name(const char* name, FxAttach& out) {
    if (!name) return false;
    for (const auto& n : attach_names)
        if (_stricmp(n.name, name) == 0) { out = static_cast<FxAttach>(n.value); return true; }
    return false;
}
bool fx_screen_from_name(const char* name, FxScreen& out) {
    if (!name) return false;
    for (const auto& n : screen_names)
        if (_stricmp(n.name, name) == 0) { out = static_cast<FxScreen>(n.value); return true; }
    return false;
}
const char* fx_attach_name(FxAttach a) {
    const int i = static_cast<int>(a);
    return i >= 0 && i < 6 ? attach_names[i].name : "?";
}
const char* fx_screen_name(FxScreen s) {
    const int i = static_cast<int>(s);
    return i >= 0 && i < 4 ? screen_names[i].name : "?";
}
int fx_game_attach_type(FxAttach a) {
    const int i = static_cast<int>(a);
    return i >= 0 && i < 6 ? attach_names[i].game : 0;
}
int fx_game_screen_type(FxScreen s) {
    const int i = static_cast<int>(s);
    return i >= 0 && i < 4 ? screen_names[i].game : 14;
}

bool valid_fx_place(const FxPlace& p) {
    switch (p.kind) {
    case FxPlaceKind::world:
        for (int i = 0; i < 3; ++i)
            if (!finite_in(p.position[i], max_fx_coordinate) || !finite_in(p.angles[i], 360000.0f)) return false;
        return true;
    case FxPlaceKind::entity: {
        const int a = static_cast<int>(p.attach);
        if (a < 0 || a > 5 || p.entity == 0 || p.entity == 0xFFFFFFFFu || p.name.size() > 63) return false;
        if (p.name.find('\0') != std::string::npos) return false;
        // A bone, an attachment and hit boxes need a name; the others take none.
        const bool named = p.attach == FxAttach::bone || p.attach == FxAttach::attachment;
        return named ? !p.name.empty() : true;
    }
    case FxPlaceKind::screen: {
        const int s = static_cast<int>(p.screen);
        return s >= 0 && s <= 3;
    }
    }
    return false;
}

bool valid_fx_options(const FxOptions& o) {
    return std::isfinite(o.rate) && o.rate >= 0 && o.rate <= 16 && std::isfinite(o.size) && o.size >= 0 && o.size <= 4 &&
           std::isfinite(o.alpha) && o.alpha >= 0 && o.alpha <= 1 && o.rgb <= 0xFFFFFFu && std::isfinite(o.life) && o.life >= 0 &&
           o.life <= max_fx_life;
}

bool fx_place_equal(const FxPlace& a, const FxPlace& b) {
    if (a.kind != b.kind) return false;
    switch (a.kind) {
    case FxPlaceKind::world:
        for (int i = 0; i < 3; ++i)
            if (a.position[i] != b.position[i] || a.angles[i] != b.angles[i]) return false;
        return true;
    case FxPlaceKind::entity:
        return (a.entity & 0x1FFFu) == (b.entity & 0x1FFFu) && a.attach == b.attach && a.name == b.name;
    case FxPlaceKind::screen:
        return a.screen == b.screen;
    }
    return false;
}

bool fx_options_equal(const FxOptions& a, const FxOptions& b) {
    return a.rate_set == b.rate_set && a.size_set == b.size_set && a.alpha_set == b.alpha_set && a.color_set == b.color_set &&
           (!a.rate_set || a.rate == b.rate) && (!a.size_set || a.size == b.size) && (!a.alpha_set || a.alpha == b.alpha) &&
           (!a.color_set || a.rgb == b.rgb) && a.third_person == b.third_person && a.life == b.life && a.until_death == b.until_death;
}

FxRecord* FxManager::find(Owner owner, const char* id) {
    if (!id) return nullptr;
    for (auto& r : records_)
        if (r.owner == owner && r.id == id) return &r;
    return nullptr;
}
const FxRecord* FxManager::find(Owner owner, const char* id) const { return const_cast<FxManager*>(this)->find(owner, id); }

void FxManager::erase(FxRecord* r) {
    const std::size_t i = static_cast<std::size_t>(r - records_.data());
    if (i < records_.size()) records_.erase(records_.begin() + static_cast<std::ptrdiff_t>(i));
}

void FxManager::say(const char* what, const FxRecord& r, const char* why) {
    if (!log_) return;
    char line[400];
    std::snprintf(line, sizeof(line), "fx: %s '%s' (%s): %s", what, r.id.c_str(), r.definition.c_str(), why ? why : "");
    log_(line);
}

std::size_t FxManager::count(FxPlaceKind kind) const {
    std::size_t n = 0;
    for (const auto& r : records_)
        if ((kind == FxPlaceKind::screen) == (r.place.kind == FxPlaceKind::screen)) ++n;
    return n;
}

// One try. A screen effect gets a new serial (its entity's name) for every entity made.
FxResult FxManager::make_now(FxRecord& r) {
    if (r.place.kind == FxPlaceKind::screen) r.serial = next_serial_++;
    r.error = FxResult::ok;
    const FxMake m = backend_.make(r);
    if (m == FxMake::made) {
        r.made = true;
        r.waiting = 0;
        r.screen_tries = 0;
        r.last_error.clear();
        return FxResult::ok;
    }
    if (m == FxMake::retry) return FxResult::ok;
    return r.error != FxResult::ok ? r.error : FxResult::failed;
}

FxResult FxManager::start(Owner owner, const char* id, const char* definition, const FxPlace& place, const FxOptions& options) {
    if (!valid_fx_id(id) || !valid_fx_definition(definition) || !valid_fx_place(place) || !valid_fx_options(options)) return FxResult::invalid;
    if (backend_.unavailable(place.kind)) return FxResult::unavailable;
    const bool screen = place.kind == FxPlaceKind::screen;
    const bool ready = backend_.level_ready();
    if (!screen && !ready) return FxResult::no_level; // world and entity effects belong to a level
    FxRecord* old = find(owner, id);
    // Limits count the effect being replaced as gone.
    const std::size_t same_kind = count(place.kind) - (old && (old->place.kind == FxPlaceKind::screen) == screen ? 1 : 0);
    const int limit = screen ? max_fx_screen : backend_.max_client_effects();
    if (same_kind >= static_cast<std::size_t>(limit)) return FxResult::full;
    if (ready) {
        const FxResult d = backend_.check_definition(definition);
        if (d != FxResult::ok) return d;
        // started before this level's first frame (an after_load handler): the leftovers go
        // first, else the sweep would remove the entity made now (named like a leftover).
        if (level_start_pending_) level_start();
    }
    if (old) {
        stop_record(*old, true);
        erase(old);
    }
    FxRecord r;
    r.owner = owner;
    r.id = id;
    r.definition = definition;
    r.place = place;
    r.options = options;
    records_.push_back(r);
    FxRecord& added = records_.back();
    if (!ready) return FxResult::ok; // a screen effect: made at the next level start
    const FxResult made = make_now(added);
    if (made != FxResult::ok) records_.pop_back();
    return made;
}

FxResult FxManager::start_from_link(Owner owner, const char* id, const char* definition, const FxPlace& place, const FxOptions& options,
                                    bool resolved, int client_index, int point) {
    if (!valid_fx_id(id) || !valid_fx_definition(definition) || !valid_fx_place(place) || !valid_fx_options(options))
        return FxResult::invalid;
    if (const char* why = backend_.unavailable(place.kind)) { (void)why; return FxResult::unavailable; }
    const bool screen = place.kind == FxPlaceKind::screen;
    const bool ready = backend_.level_ready();
    if (!screen && !ready) return FxResult::no_level;
    FxRecord* old = find(owner, id);
    if (old && old->definition == definition && fx_options_equal(old->options, options) && old->place.kind == place.kind) {
        bool same_place = false;
        if (place.kind == FxPlaceKind::entity) {
            const int old_idx = old->resolved ? old->client_index : static_cast<int>(old->place.entity & 0x1FFFu);
            const int new_idx = resolved ? client_index : static_cast<int>(place.entity & 0x1FFFu);
            same_place = old_idx == new_idx && old->place.attach == place.attach && old->place.name == place.name;
        } else {
            same_place = fx_place_equal(old->place, place);
        }
        if (same_place) {
            if (old->from_link) old->age = 0.0f; // re-started by world: refresh lifetime
            return FxResult::ok; // identical mirrored/snapshot start: do not restart
        }
    }
    const std::size_t same_kind = count(place.kind) - (old && (old->place.kind == FxPlaceKind::screen) == screen ? 1 : 0);
    const int limit = screen ? max_fx_screen : backend_.max_client_effects();
    if (same_kind >= static_cast<std::size_t>(limit)) return FxResult::full;
    if (ready) {
        const FxResult d = backend_.check_definition(definition);
        if (d != FxResult::ok) return d;
        if (level_start_pending_) level_start();
    }
    if (old) {
        stop_record(*old, true);
        erase(old);
    }
    FxRecord r;
    r.owner = owner;
    r.id = id;
    r.definition = definition;
    r.place = place;
    r.options = options;
    r.from_link = true;
    r.resolved = resolved;
    r.client_index = client_index;
    r.point = point;
    records_.push_back(r);
    FxRecord& added = records_.back();
    if (!ready) return FxResult::ok;
    const FxResult made = make_now(added);
    if (made != FxResult::ok) records_.pop_back();
    return made;
}

FxResult FxManager::move(Owner owner, const char* id, const FxPlace& place) {
    FxRecord* r = find(owner, id);
    if (!r) return FxResult::no_effect;
    if (!valid_fx_place(place)) return FxResult::invalid;
    if (r->place.kind == FxPlaceKind::world && place.kind == FxPlaceKind::world && r->made) {
        const FxPlace before = r->place;
        r->place = place;
        if (backend_.move(*r)) return FxResult::ok;
        r->place = before;
        return FxResult::failed;
    }
    // Anything else starts it again at the new place, with its definition and options.
    const std::string definition = r->definition;
    const FxOptions options = r->options;
    return start(owner, id, definition.c_str(), place, options);
}

FxResult FxManager::move_from_link(Owner owner, const char* id, const FxPlace& place, bool resolved, int client_index, int point) {
    FxRecord* r = find(owner, id);
    if (!r) return FxResult::no_effect;
    if (!valid_fx_place(place)) return FxResult::invalid;
    if (r->place.kind == FxPlaceKind::world && place.kind == FxPlaceKind::world && r->made) {
        const FxPlace before = r->place;
        r->place = place;
        if (backend_.move(*r)) return FxResult::ok;
        r->place = before;
        return FxResult::failed;
    }
    const std::string definition = r->definition;
    const FxOptions options = r->options;
    return start_from_link(owner, id, definition.c_str(), place, options, resolved, client_index, point);
}

FxResult FxManager::set_options(Owner owner, const char* id, const FxOptions& options) {
    FxRecord* r = find(owner, id);
    if (!r) return FxResult::no_effect;
    if (!valid_fx_options(options)) return FxResult::invalid;
    const bool restart = r->place.kind == FxPlaceKind::screen && r->options.third_person != options.third_person;
    const float age = r->age;
    r->options = options;
    if (restart && r->made) { // the third-person flag is read when the client registers the particle
        const std::string definition = r->definition;
        const FxPlace place = r->place;
        const FxResult s = start(owner, id, definition.c_str(), place, options);
        if (FxRecord* again = find(owner, id)) again->age = age;
        return s;
    }
    if (r->made && !backend_.apply_options(*r)) return FxResult::failed;
    return FxResult::ok;
}

void FxManager::stop_record(FxRecord& r, bool now) {
    if (!r.made) return;
    backend_.stop(r, now);
    if (r.place.kind == FxPlaceKind::screen && r.server_handle && !now) dying_.push_back({r.server_handle, fx_fade_time});
    r.made = false;
}

bool FxManager::stop(Owner owner, const char* id, bool now) {
    FxRecord* r = find(owner, id);
    if (!r) return false;
    stop_record(*r, now);
    erase(r);
    return true;
}

void FxManager::remove_owner(Owner owner) {
    for (std::size_t i = records_.size(); i-- > 0;) {
        if (records_[i].owner != owner) continue;
        stop_record(records_[i], true);
        records_.erase(records_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

void FxManager::remove_from_link() {
    for (std::size_t i = records_.size(); i-- > 0;) {
        if (!records_[i].from_link) continue;
        stop_record(records_[i], true);
        records_.erase(records_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

std::vector<std::string> FxManager::list(Owner owner) const {
    std::vector<std::string> out;
    for (const auto& r : records_)
        if (r.owner == owner) out.push_back(r.id);
    return out;
}

bool FxManager::state(Owner owner, const char* id, FxStateInfo& out) const {
    const FxRecord* r = find(owner, id);
    if (!r) return false;
    out.definition = r->definition;
    out.place = r->place;
    out.options = r->options;
    out.made = r->made;
    out.pending = !r->made;
    out.age = r->age;
    out.last_error = r->last_error;
    return true;
}

void FxManager::level_start() {
    // A new level (or a load): screen entities BLSE made before were not kept by the game, or came
    // back from a save switched off. Remove any, then make the screen effects again.
    level_start_pending_ = false;
    const int gone = backend_.clear_leftovers();
    if (gone > 0 && log_) {
        char line[120];
        std::snprintf(line, sizeof(line), "fx: %d effect entit%s from before the level start removed", gone, gone == 1 ? "y" : "ies");
        log_(line);
    }
    saved_off_ = false;
}

void FxManager::tick(float dt) {
    if (!(dt >= 0) || dt > 1.0f) dt = 0; // a hitch or a pause: no time passes for lives and waits
    // Faded screen effects: removed once their particles are gone.
    for (std::size_t i = dying_.size(); i-- > 0;) {
        dying_[i].left -= dt;
        if (dying_[i].left > 0) continue;
        backend_.remove_entity(dying_[i].handle);
        dying_.erase(dying_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (!backend_.level_ready()) return;
    if (level_start_pending_) level_start();
    for (std::size_t i = 0; i < records_.size();) {
        FxRecord& r = records_[i];
        const bool screen = r.place.kind == FxPlaceKind::screen;
        if (!r.made) {
            if (screen && r.screen_tries >= 3) { ++i; continue; } // given up for this level (logged)
            const FxResult m = make_now(r);
            if (!r.made) {
                if (screen) {
                    if (m != FxResult::ok && ++r.screen_tries >= 3) say("screen effect not made in this level", r, r.last_error.c_str());
                    ++i;
                    continue;
                }
                r.waiting += dt;
                if (m != FxResult::ok || r.waiting >= fx_pending_limit) {
                    say("not made", r, r.last_error.empty() ? "the game did not catch up in 2 seconds" : r.last_error.c_str());
                    records_.erase(records_.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;
                }
                ++i;
                continue;
            }
        }
        if (!backend_.alive(r)) {
            if (screen) {
                // Its entity went (killed by a map script, a level change mid-frame): made again.
                r.made = false;
                r.server_handle = 0;
                ++i;
                continue;
            }
            // A one-shot definition finished, or its entity is gone: the game freed the emitter.
            records_.erase(records_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        r.age += dt;
        if (r.options.life > 0 && r.age >= r.options.life) {
            stop_record(r, false);
            records_.erase(records_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (r.place.kind == FxPlaceKind::entity && r.options.until_death) {
            // A death, not a state: an entity without health (a prop) or a corpse is never "dying".
            if (!backend_.entity_dead(r)) {
                r.seen_alive = true;
            } else if (r.seen_alive) {
                stop_record(r, false); // its particles fade out
                records_.erase(records_.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
        }
        if (r.place.kind == FxPlaceKind::entity && r.place.attach == FxAttach::origin) backend_.follow(r);
        ++i;
    }
}

void FxManager::level_ended() {
    // World and entity effects end with their level (the game empties its client emitter pool).
    // Screen effects stay and are made again at the next level start; their entities are gone or
    // carried over, and found by name then.
    for (std::size_t i = records_.size(); i-- > 0;) {
        FxRecord& r = records_[i];
        if (r.place.kind != FxPlaceKind::screen) { records_.erase(records_.begin() + static_cast<std::ptrdiff_t>(i)); continue; }
        r.made = false;
        r.server_handle = 0;
        r.screen_tries = 0;
        r.emitter = nullptr;
    }
    dying_.clear(); // entity numbers never cross a level change or a load
    level_start_pending_ = true;
    saved_off_ = false;
}

void FxManager::before_save() {
    // Screen effects are saved switched off: the game does not show them after a load anyway, and a
    // save stays clean for a game without BLSE. Switched on again right after the save.
    for (auto& r : records_)
        if (r.place.kind == FxPlaceKind::screen && r.made) backend_.switch_screen(r, false);
    saved_off_ = true;
}

void FxManager::after_save() {
    if (!saved_off_) return;
    saved_off_ = false;
    for (auto& r : records_)
        if (r.place.kind == FxPlaceKind::screen && r.made) backend_.switch_screen(r, true);
}

void FxManager::engine_restart(Owner python) {
    // client.dll is loaded again at every engine restart: client emitters are gone. Python's effects
    // end with its state (the scripts run again and make theirs again); plugins' screen effects stay.
    level_ended();
    for (std::size_t i = records_.size(); i-- > 0;)
        if (records_[i].owner == python) records_.erase(records_.begin() + static_cast<std::ptrdiff_t>(i));
}

// ---------------------------------------------------------------- screen overlays (fx_screen.h)
const char* describe(OverlayResult r) {
    switch (r) {
    case OverlayResult::ok: return "ok";
    case OverlayResult::invalid: return "invalid arguments";
    case OverlayResult::full: return "16 screen overlays exist";
    case OverlayResult::unavailable: return "screen overlays are unavailable on this game build";
    case OverlayResult::no_material: return "no such material (materials/<name>.vmt)";
    case OverlayResult::no_overlay: return "no such screen overlay";
    }
    return "?";
}

bool valid_overlay_material(const char* name) {
    if (!name || !*name || *name == '/' || *name == '.') return false;
    std::size_t n = 0;
    for (const char* p = name; *p; ++p, ++n) {
        const char c = *p;
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '/' || c == '.' || c == '-';
        if (n >= 127 || !ok) return false;
    }
    return std::strstr(name, "..") == nullptr && std::strstr(name, "//") == nullptr;
}

OverlayResult ScreenOverlayList::set(const ScreenOverlay& o, bool* material_changed) {
    if (material_changed) *material_changed = false;
    if (!valid_fx_id(o.id.c_str()) || !valid_overlay_material(o.material.c_str()) || !std::isfinite(o.alpha) || o.alpha < 0 || o.alpha > 1 ||
        !std::isfinite(o.blur) || o.blur < 0 || o.blur > max_overlay_blur || o.frame < frame_none || o.frame > frame_delay || !std::isfinite(o.expand) || o.expand < 0 || o.expand > 1 || o.rgb > 0xFFFFFFu ||
        o.order < -100 || o.order > 100)
        return OverlayResult::invalid;
    if (ScreenOverlay* e = find(o.owner, o.id.c_str())) {
        const bool changed = _stricmp(e->material.c_str(), o.material.c_str()) != 0;
        if (material_changed) *material_changed = changed;
        void* handle = e->handle;
        void* module = e->handle_module;
        const bool pure_blur = e->pure_blur, no_alpha = e->no_alpha;
        const std::uint64_t made = e->made;
        *e = o;
        e->made = made;
        if (!changed) { e->handle = handle; e->handle_module = module; e->pure_blur = pure_blur; e->no_alpha = no_alpha; }
        return OverlayResult::ok;
    }
    if (list_.size() >= static_cast<std::size_t>(max_screen_overlays)) return OverlayResult::full;
    list_.push_back(o);
    list_.back().made = next_++;
    if (material_changed) *material_changed = true;
    return OverlayResult::ok;
}

bool ScreenOverlayList::remove(Owner owner, const char* id, ScreenOverlay* removed) {
    for (std::size_t i = 0; i < list_.size(); ++i) {
        if (list_[i].owner != owner || !id || list_[i].id != id) continue;
        if (removed) *removed = list_[i];
        list_.erase(list_.begin() + static_cast<std::ptrdiff_t>(i));
        return true;
    }
    return false;
}

std::vector<ScreenOverlay> ScreenOverlayList::remove_owner(Owner owner) {
    std::vector<ScreenOverlay> gone;
    for (std::size_t i = list_.size(); i-- > 0;) {
        if (list_[i].owner != owner) continue;
        gone.push_back(list_[i]);
        list_.erase(list_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    return gone;
}

std::vector<ScreenOverlay> ScreenOverlayList::remove_from_link() {
    std::vector<ScreenOverlay> gone;
    for (std::size_t i = list_.size(); i-- > 0;) {
        if (!list_[i].from_link) continue;
        gone.push_back(list_[i]);
        list_.erase(list_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    return gone;
}

ScreenOverlay* ScreenOverlayList::find(Owner owner, const char* id) {
    if (!id) return nullptr;
    for (auto& o : list_)
        if (o.owner == owner && o.id == id) return &o;
    return nullptr;
}
const ScreenOverlay* ScreenOverlayList::find(Owner owner, const char* id) const { return const_cast<ScreenOverlayList*>(this)->find(owner, id); }

std::vector<std::string> ScreenOverlayList::ids(Owner owner) const {
    std::vector<std::string> out;
    for (const auto& o : list_)
        if (o.owner == owner) out.push_back(o.id);
    return out;
}

std::vector<const ScreenOverlay*> ScreenOverlayList::drawing_order() const {
    std::vector<const ScreenOverlay*> out;
    for (const auto& o : list_)
        if (o.visible && o.alpha > 0) out.push_back(&o);
    std::stable_sort(out.begin(), out.end(), [](const ScreenOverlay* a, const ScreenOverlay* b) {
        return a->order != b->order ? a->order < b->order : a->made < b->made;
    });
    return out;
}

// ---------------------------------------------------------------- client particle pool (fx.h)
void* ClientParticlePool::read_slot_ptr(void* const* slot, ReadSlotFn read_slot) {
    return read_slot ? read_slot(slot) : *slot;
}

bool ClientParticlePool::write_slot_ptr(void** slot, void* value, WriteSlotFn write_slot) {
    if (write_slot) return write_slot(slot, value);
    *slot = value;
    return true;
}

void ClientParticlePool::attach(void** vanilla, bool expanded) {
    vanilla_ = vanilla;
    expanded_ = expanded && vanilla != nullptr;
    reset_extra();
}

void ClientParticlePool::detach() {
    vanilla_ = nullptr;
    expanded_ = false;
    reset_extra();
}

void ClientParticlePool::reset_extra() {
    std::memset(extra_, 0, sizeof(extra_));
    extra_used_ = 0;
    next_extra_hint_ = 0;
    last_allocated_slot_ = -1;
}

void* ClientParticlePool::at(int slot, ReadSlotFn read_slot) const {
    if (slot < 0) return nullptr;
    if (slot < vanilla_fx_pool_size) return vanilla_ ? read_slot_ptr(vanilla_ + slot, read_slot) : nullptr;
    const int extra_i = slot - vanilla_fx_pool_size;
    if (expanded_ && extra_i < extra_fx_pool_size) return extra_[extra_i];
    return nullptr;
}

int ClientParticlePool::find_free_slot(ReadSlotFn read_slot) const {
    if (!vanilla_) return -1;
    for (int i = 0; i < vanilla_fx_pool_size; ++i)
        if (!read_slot_ptr(vanilla_ + i, read_slot)) return i;
    if (!expanded_ || extra_used_ >= extra_fx_pool_size) return -1;
    for (int step = 0; step < extra_fx_pool_size; ++step) {
        const int idx = (next_extra_hint_ + step) % extra_fx_pool_size;
        if (!extra_[idx]) return vanilla_fx_pool_size + idx;
    }
    return -1;
}

bool ClientParticlePool::store_slot(int slot, void* obj, WriteSlotFn write_slot) {
    if (!vanilla_ || slot < 0) return false;
    if (slot < vanilla_fx_pool_size) {
        if (!write_slot_ptr(vanilla_ + slot, obj, write_slot)) return false;
        last_allocated_slot_ = obj ? slot : -1;
        return true;
    }
    const int extra_i = slot - vanilla_fx_pool_size;
    if (!expanded_ || extra_i >= extra_fx_pool_size) return false;
    const bool was_used = extra_[extra_i] != nullptr;
    const bool now_used = obj != nullptr;
    extra_[extra_i] = obj;
    if (!was_used && now_used) ++extra_used_;
    else if (was_used && !now_used && extra_used_ > 0) --extra_used_;
    next_extra_hint_ = now_used ? ((extra_i + 1) % extra_fx_pool_size) : extra_i;
    last_allocated_slot_ = now_used ? slot : -1;
    return true;
}

int ClientParticlePool::slot_of(const void* emitter, ReadSlotFn read_slot) const {
    if (!emitter || !vanilla_) return -1;
    if (last_allocated_slot_ >= 0 && at(last_allocated_slot_, read_slot) == emitter) return last_allocated_slot_;
    const int cap = capacity();
    for (int i = 0; i < cap; ++i)
        if (at(i, read_slot) == emitter) return i;
    return -1;
}

bool ClientParticlePool::contains(const void* emitter, int slot_hint, ReadSlotFn read_slot) const {
    if (!emitter || !vanilla_) return false;
    if (slot_hint >= 0 && slot_hint < capacity()) return at(slot_hint, read_slot) == emitter;
    return slot_of(emitter, read_slot) >= 0;
}

int ClientParticlePool::used_count(ReadSlotFn read_slot) const {
    if (!vanilla_) return 0;
    int used = extra_used_;
    for (int i = 0; i < vanilla_fx_pool_size; ++i)
        if (read_slot_ptr(vanilla_ + i, read_slot)) ++used;
    return used;
}
}
