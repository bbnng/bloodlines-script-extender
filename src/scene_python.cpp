// 3D scenes' Python side: see scene_python.h. Kept apart from python_module.cpp: the functions are
// added to the `blse` module after it is installed. Wrong types and values raise TypeError or
// ValueError; a scene or object that does not exist, a missing model or a game build without scenes
// returns 0 or None (and the reason is in blse.log).
#include "scene_python.h"
#include "hud_overlay.h"
#include "python_module.h"
#include "scene_view.h"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
namespace blse {
namespace {
const py::Api* api = nullptr;
const Owner owner = python_owner;

py::Object* none() { py::incref(api->None); return api->None; }
py::Object* error(py::Object** type, const char* message) { api->ErrSetString(*type, message); return nullptr; }
py::Object* integer(long v) { return api->IntFromLong(v); }
bool is_none(py::Object* o) { return o == api->None; }
bool is_string(py::Object* o) { return o && o->type == api->StringType; }
bool is_int(py::Object* o) { return o && (o->type == api->IntType || o->type == api->LongType); }
bool is_number(py::Object* o) { return o && (is_int(o) || o->type == api->FloatType); }
bool number_of(py::Object* o, float& out) {
    if (!is_number(o)) return false;
    const double v = o->type == api->FloatType ? api->FloatAsDouble(o) : o->type == api->IntType ? static_cast<double>(api->IntAsLong(o))
                                                                                                  : static_cast<double>(api->LongAsLong(o));
    if (api->ErrOccurred()) { api->ErrClear(); return false; }
    out = static_cast<float>(v);
    return std::isfinite(out);
}
bool text_of(py::Object* o, std::string& out) {
    if (is_string(o)) {
        char* p = nullptr;
        int n = 0;
        if (api->StringAsStringAndSize(o, &p, &n) != 0) { api->ErrClear(); return false; }
        out.assign(p, static_cast<std::size_t>(n));
        return out.find('\0') == std::string::npos;
    }
    if (is_int(o)) {
        const long v = o->type == api->IntType ? api->IntAsLong(o) : api->LongAsLong(o);
        if (api->ErrOccurred()) { api->ErrClear(); return false; }
        char n[24];
        sprintf_s(n, "%ld", v);
        out = n;
        return true;
    }
    return false;
}
bool color_of(const char* text, std::uint32_t& out) { return text && parse_color(text, out); }

// 1 for ok; 0 for things that may legitimately be missing; an exception for bad arguments.
py::Object* result(SceneResult r, const char* fn) {
    if (r == SceneResult::ok) return integer(1);
    if (r == SceneResult::invalid) {
        char m[160];
        sprintf_s(m, "%s: invalid arguments (see docs/python/scenes.md)", fn);
        return error(api->ExcValueError, m);
    }
    return integer(0);
}

const char* const color_message = "colors are '#RRGGBB' or '#RRGGBBAA'";

// Light from the world: None (off), 'player', an entity (a number) or a point (x, y, z). Null when
// fine, else the message for a TypeError.
const char* world_source_of(py::Object* o, SceneWorldSource& source, std::uint32_t& entity, float point[3]) {
    const char* const message = "the world light's source is 'player', an entity, (x, y, z) or None";
    entity = 0;
    if (!o || is_none(o)) { source = SceneWorldSource::off; return nullptr; }
    if (is_string(o)) {
        std::string text;
        if (!text_of(o, text) || _stricmp(text.c_str(), "player") != 0) return message;
        source = SceneWorldSource::player;
        return nullptr;
    }
    if (is_int(o)) {
        const long v = o->type == api->IntType ? api->IntAsLong(o) : static_cast<long>(api->LongAsLong(o));
        if (api->ErrOccurred()) { api->ErrClear(); return message; }
        if (v == 0) return "the world light's entity is not 0";
        source = SceneWorldSource::entity;
        entity = static_cast<std::uint32_t>(v);
        return nullptr;
    }
    if (o->type == api->TupleType || o->type == api->ListType) {
        const int n = o->type == api->TupleType ? api->TupleSize(o) : api->ListSize(o);
        if (n != 3) return message;
        for (int i = 0; i < 3; ++i) {
            py::Object* item = o->type == api->TupleType ? api->TupleGetItem(o, i) : api->ListGetItem(o, i);
            if (!number_of(item, point[i])) return message;
        }
        source = SceneWorldSource::point;
        return nullptr;
    }
    return message;
}
const char* const world_values_message = "scene_world_light: mix is 0-1, scale 0-16, rate 1-60, turn 'view' or 'world', a point -100000 to 100000";

py::Object* m_scene_set(py::Object*, py::Object* args) {
    const char* id = nullptr;
    float x = 0, y = 0, w = 0, h = 0;
    py::Object* options = nullptr;
    if (!api->ArgParseTuple(args, "sffff|O:scene_set", &id, &x, &y, &w, &h, &options)) return nullptr;
    if (options && !is_none(options) && options->type != api->DictType) return error(api->ExcTypeError, "scene_set: options must be a dict");
    // Options are checked before anything changes.
    struct Opt { bool has = false; float v = 0; };
    Opt fov, ortho, znear, zfar;
    bool has_camera = false, camera_auto = false, has_ambient = false, has_clear = false, clear_on = false, has_tint = false;
    float camera[6] = {0, 0, 0, 0, 0, 0};
    std::uint32_t ambient = 0, clear = 0, tint = 0;
    bool has_world = false, has_world_mix = false;
    SceneWorldSource world_source = SceneWorldSource::off;
    std::uint32_t world_entity = 0;
    float world_point[3] = {0, 0, 0}, world_mix = 1;
    if (options && !is_none(options)) {
        const char* const numbers[] = {"fov", "ortho", "near", "far"};
        Opt* const targets[] = {&fov, &ortho, &znear, &zfar};
        for (int i = 0; i < 4; ++i) {
            py::Object* v = api->DictGetItemString(options, numbers[i]);
            if (!v) continue;
            if (!number_of(v, targets[i]->v)) return error(api->ExcValueError, "scene_set: 'fov', 'ortho', 'near' and 'far' are numbers");
            targets[i]->has = true;
        }
        if (py::Object* c = api->DictGetItemString(options, "camera")) {
            has_camera = true;
            if (is_none(c)) camera_auto = true;
            else {
                if (c->type != api->TupleType && c->type != api->ListType) return error(api->ExcTypeError, "scene_set: 'camera' is (x, y, z, pitch, yaw, roll) or None");
                const int n = c->type == api->TupleType ? api->TupleSize(c) : api->ListSize(c);
                if (n != 3 && n != 6) return error(api->ExcValueError, "scene_set: 'camera' has 3 or 6 numbers");
                for (int i = 0; i < n; ++i) {
                    py::Object* item = c->type == api->TupleType ? api->TupleGetItem(c, i) : api->ListGetItem(c, i);
                    if (!number_of(item, camera[i])) return error(api->ExcValueError, "scene_set: 'camera' has 3 or 6 numbers");
                }
            }
        }
        if (py::Object* v = api->DictGetItemString(options, "world_light")) {
            has_world = true;
            if (const char* why = world_source_of(v, world_source, world_entity, world_point)) return error(api->ExcTypeError, why);
            if (world_source == SceneWorldSource::point && !valid_scene_vector(world_point)) return error(api->ExcValueError, world_values_message);
        }
        if (py::Object* v = api->DictGetItemString(options, "world_mix")) {
            if (!number_of(v, world_mix) || !(world_mix >= 0.0f && world_mix <= 1.0f)) return error(api->ExcValueError, "scene_set: 'world_mix' is 0 to 1");
            has_world_mix = true;
        }
        const char* const colors[] = {"ambient", "clear", "tint"};
        for (int i = 0; i < 3; ++i) {
            py::Object* v = api->DictGetItemString(options, colors[i]);
            if (!v) continue;
            std::uint32_t c = 0;
            if (i == 1 && is_none(v)) { has_clear = true; clear_on = false; continue; }
            std::string text;
            if (!is_string(v) || !text_of(v, text) || !color_of(text.c_str(), c)) return error(api->ExcValueError, color_message);
            if (i == 0) { has_ambient = true; ambient = c; }
            else if (i == 1) { has_clear = true; clear_on = true; clear = c; }
            else { has_tint = true; tint = c; }
        }
    }
    // The values too: a refused option must not leave a new or changed scene behind. The
    // projection is checked with the values the scene will have (its own, or a new scene's).
    const bool projection = fov.has || ortho.has || znear.has || zfar.has;
    if (projection) {
        const Scene defaults;
        scene_store().sync(hud_overlay()); // as scene_set does: a scene whose element is gone starts anew
        const Scene* current = scene_store().find(owner, id);
        const Scene& base = current ? *current : defaults;
        if (!valid_scene_projection(fov.has ? fov.v : base.fov, ortho.has ? ortho.v : base.ortho, znear.has ? znear.v : base.znear,
                                    zfar.has ? zfar.v : base.zfar))
            return error(api->ExcValueError, "scene_set: 'fov' is 1-170, 'ortho' 0 or more, 'near' at least 0.01 and below 'far'");
    }
    if (has_camera && !camera_auto && (!valid_scene_vector(camera) || !valid_scene_vector(camera + 3)))
        return error(api->ExcValueError, "scene_set: 'camera' values are -100000 to 100000");
    SceneResult r = scene_set(owner, id, x, y, w, h);
    if (r != SceneResult::ok) return result(r, "scene_set");
    SceneStore& store = scene_store();
    const Scene* s = store.find(owner, id);
    if (projection) {
        r = store.set_projection(owner, id, fov.has ? fov.v : s->fov, ortho.has ? ortho.v : s->ortho, znear.has ? znear.v : s->znear, zfar.has ? zfar.v : s->zfar);
        if (r != SceneResult::ok) return result(r, "scene_set");
    }
    if (has_camera) {
        r = camera_auto ? store.set_camera(owner, id, nullptr, nullptr) : store.set_camera(owner, id, camera, camera + 3);
        if (r != SceneResult::ok) return result(r, "scene_set");
    }
    if (has_ambient) store.set_ambient(owner, id, ambient);
    if (has_clear) store.set_clear(owner, id, clear_on, clear);
    if (has_tint) store.set_tint(owner, id, tint);
    if (has_world || has_world_mix) { // the world light's other values stay; 'world_mix' alone changes the mix of the one set
        const SceneWorldLight& wl = s->world;
        const SceneWorldSource source = has_world ? world_source : wl.source;
        if (source != SceneWorldSource::off) {
            const float* point = has_world ? world_point : wl.point;
            r = store.set_world_light(owner, id, source, has_world ? world_entity : wl.entity, point, has_world_mix ? world_mix : wl.mix, wl.scale, wl.rate, wl.turn);
            if (r != SceneResult::ok) return result(r, "scene_set");
        } else if (has_world) {
            store.set_world_light(owner, id, SceneWorldSource::off, 0, nullptr, 1, 1, 10, SceneWorldTurn::view);
        }
    }
    scene_bridge_sync(owner, id);
    return integer(1);
}

py::Object* m_scene_world_light(py::Object*, py::Object* args) {
    const char* id = nullptr;
    py::Object* source_object = nullptr;
    float mix = 1, scale = 1, rate = 10;
    const char* turn_text = nullptr;
    if (!api->ArgParseTuple(args, "sO|fffz:scene_world_light", &id, &source_object, &mix, &scale, &rate, &turn_text)) return nullptr;
    SceneWorldSource source = SceneWorldSource::off;
    std::uint32_t entity = 0;
    float point[3] = {0, 0, 0};
    if (const char* why = world_source_of(source_object, source, entity, point)) return error(api->ExcTypeError, why);
    SceneWorldTurn turn = SceneWorldTurn::view;
    if (!parse_scene_turn(turn_text, turn)) return error(api->ExcValueError, world_values_message);
    const SceneResult r = scene_store().set_world_light(owner, id, source, entity, point, mix, scale, rate, turn);
    if (r == SceneResult::ok) scene_bridge_sync(owner, id);
    if (r == SceneResult::invalid) return error(api->ExcValueError, world_values_message);
    return result(r, "scene_world_light");
}

py::Object* set_item(py::Object* dict, const char* key, py::Object* value); // below

py::Object* m_scene_world_light_state(py::Object*, py::Object* args) {
    const char* id = nullptr;
    if (!api->ArgParseTuple(args, "s:scene_world_light_state", &id)) return nullptr;
    const Scene* s = scene_store().find(owner, id);
    if (!s) return none();
    const SceneWorldLight& w = s->world;
    py::Object* source = nullptr;
    switch (w.source) {
    case SceneWorldSource::player: source = api->StringFromString("player"); break;
    case SceneWorldSource::entity: source = api->IntFromLong(static_cast<long>(w.entity)); break;
    case SceneWorldSource::point: source = api->BuildValue("(fff)", static_cast<double>(w.point[0]), static_cast<double>(w.point[1]), static_cast<double>(w.point[2])); break;
    default: source = none(); break;
    }
    const bool active = w.source != SceneWorldSource::off && w.active;
    const float(*cube)[3] = w.shown_set ? w.shown : w.cube;
    py::Object* sides = api->BuildValue("((fff)(fff)(fff)(fff)(fff)(fff))", cube[0][0], cube[0][1], cube[0][2], cube[1][0], cube[1][1], cube[1][2], cube[2][0],
                                        cube[2][1], cube[2][2], cube[3][0], cube[3][1], cube[3][2], cube[4][0], cube[4][1], cube[4][2], cube[5][0], cube[5][1],
                                        cube[5][2]);
    const char* status = w.source == SceneWorldSource::off ? "off" : w.status.c_str();
    const char* why = nullptr;
    if (w.source != SceneWorldSource::off && !scene_world_light_available(&why) && why && *why) status = why;
    py::Object* d = api->DictNew();
    d = set_item(d, "source", source);
    d = set_item(d, "active", integer(active ? 1 : 0));
    d = set_item(d, "cube", sides);
    d = set_item(d, "lights", integer(active ? w.light_count : 0));
    d = set_item(d, "brightness", api->FloatFromDouble(active ? world_brightness(cube, w.lights, w.light_count) : 0.0));
    d = set_item(d, "point", api->BuildValue("(fff)", static_cast<double>(w.where[0]), static_cast<double>(w.where[1]), static_cast<double>(w.where[2])));
    d = set_item(d, "mix", api->FloatFromDouble(w.mix));
    d = set_item(d, "scale", api->FloatFromDouble(w.scale));
    d = set_item(d, "rate", api->FloatFromDouble(w.rate));
    d = set_item(d, "turn", api->StringFromString(scene_turn_name(w.turn)));
    d = set_item(d, "status", api->StringFromString(status));
    return d;
}

py::Object* m_scene_camera(py::Object*, py::Object* args) {
    const char* id = nullptr;
    py::Object* first = nullptr;
    float y = 0, z = 0, pitch = 0, yaw = 0, roll = 0, fov = -1;
    if (!api->ArgParseTuple(args, "sO|ffffff:scene_camera", &id, &first, &y, &z, &pitch, &yaw, &roll, &fov)) return nullptr;
    if (is_none(first)) {
        const SceneResult r = scene_store().set_camera(owner, id, nullptr, nullptr);
        if (r == SceneResult::ok) scene_bridge_sync(owner, id);
        return result(r, "scene_camera");
    }
    float x = 0;
    if (!number_of(first, x)) return error(api->ExcTypeError, "scene_camera: x is a number (or None for the automatic camera)");
    const float position[3] = {x, y, z}, angles[3] = {pitch, yaw, roll};
    const Scene* s = scene_store().find(owner, id);
    if (s && fov >= 0 && !valid_scene_projection(fov, s->ortho, s->znear, s->zfar)) // before the camera moves
        return result(SceneResult::invalid, "scene_camera");
    SceneResult r = scene_store().set_camera(owner, id, position, angles);
    if (r == SceneResult::ok && fov >= 0) {
        s = scene_store().find(owner, id);
        r = scene_store().set_projection(owner, id, fov, s->ortho, s->znear, s->zfar);
    }
    if (r == SceneResult::ok) scene_bridge_sync(owner, id);
    return result(r, "scene_camera");
}

py::Object* m_scene_projection(py::Object*, py::Object* args) {
    const char* id = nullptr;
    float fov = 0, ortho = -1, znear = -1, zfar = -1;
    if (!api->ArgParseTuple(args, "sf|fff:scene_projection", &id, &fov, &ortho, &znear, &zfar)) return nullptr;
    const Scene* s = scene_store().find(owner, id);
    if (!s) return integer(0);
    const SceneResult r = scene_store().set_projection(owner, id, fov, ortho >= 0 ? ortho : s->ortho, znear >= 0 ? znear : s->znear, zfar >= 0 ? zfar : s->zfar);
    if (r == SceneResult::ok) scene_bridge_sync(owner, id);
    return result(r, "scene_projection");
}

py::Object* m_scene_light(py::Object*, py::Object* args) {
    const char* id = nullptr;
    int n = 0;
    py::Object* first = nullptr;
    float y = 0, z = 0, range = 0, intensity = 1;
    const char* color_text = "#CCCCFF";
    if (!api->ArgParseTuple(args, "siO|ffsff:scene_light", &id, &n, &first, &y, &z, &color_text, &range, &intensity)) return nullptr;
    if (is_none(first)) {
        const SceneResult r = scene_store().set_light(owner, id, n, nullptr, 0, 0, 0);
        if (r == SceneResult::ok) scene_bridge_sync(owner, id);
        return result(r, "scene_light");
    }
    float x = 0;
    if (!number_of(first, x)) return error(api->ExcTypeError, "scene_light: x is a number (or None to remove the light)");
    std::uint32_t color = 0;
    if (!color_of(color_text, color)) return error(api->ExcValueError, color_message);
    const float position[3] = {x, y, z};
    const SceneResult r = scene_store().set_light(owner, id, n, position, color, range, intensity);
    if (r == SceneResult::ok) scene_bridge_sync(owner, id);
    return result(r, "scene_light");
}

py::Object* color_setter(py::Object* args, const char* format, int which) {
    const char* id = nullptr;
    py::Object* value = nullptr;
    if (!api->ArgParseTuple(args, format, &id, &value)) return nullptr;
    std::uint32_t color = 0;
    if (which == 1 && is_none(value)) {
        const SceneResult r = scene_store().set_clear(owner, id, false, 0);
        if (r == SceneResult::ok) scene_bridge_sync(owner, id);
        return result(r, "scene_clear");
    }
    std::string text;
    if (!is_string(value) || !text_of(value, text) || !color_of(text.c_str(), color)) return error(api->ExcValueError, color_message);
    SceneStore& store = scene_store();
    const SceneResult r = which == 0 ? store.set_ambient(owner, id, color) : which == 1 ? store.set_clear(owner, id, true, color) : store.set_tint(owner, id, color);
    if (r == SceneResult::ok) scene_bridge_sync(owner, id);
    return result(r, "scene color");
}
py::Object* m_scene_ambient(py::Object*, py::Object* args) { return color_setter(args, "sO:scene_ambient", 0); }
py::Object* m_scene_clear(py::Object*, py::Object* args) { return color_setter(args, "sO:scene_clear", 1); }
py::Object* m_scene_tint(py::Object*, py::Object* args) { return color_setter(args, "sO:scene_tint", 2); }

py::Object* m_scene_model(py::Object*, py::Object* args) {
    const char* id = nullptr;
    const char* object_id = nullptr;
    const char* model = nullptr;
    float v[7] = {0, 0, 0, 0, 0, 0, 1};
    const int count = api->TupleSize(args);
    if (!api->ArgParseTuple(args, "ssz|fffffff:scene_model", &id, &object_id, &model, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6])) return nullptr;
    // Unspecified parts of an existing object keep their values.
    const SceneObject* existing = scene_store().object(owner, id, object_id);
    float origin[3], angles[3], scale = v[6];
    for (int i = 0; i < 3; ++i) {
        origin[i] = count > 3 + i ? v[i] : existing ? existing->origin[i] : 0.0f;
        angles[i] = count > 6 + i ? v[3 + i] : existing ? existing->angles[i] : 0.0f;
    }
    if (count <= 9) scale = existing ? existing->scale : 1.0f;
    return result(scene_model(owner, id, object_id, model, origin, angles, scale), "scene_model");
}

py::Object* m_scene_animate(py::Object*, py::Object* args) {
    const char* id = nullptr;
    const char* object_id = nullptr;
    py::Object* sequence = nullptr;
    float rate = 1, cycle = -1;
    const char* mode = nullptr;
    if (!api->ArgParseTuple(args, "ssO|ffz:scene_animate", &id, &object_id, &sequence, &rate, &cycle, &mode)) return nullptr;
    std::string seq;
    const bool keep = is_none(sequence);
    if (!keep && !text_of(sequence, seq)) return error(api->ExcTypeError, "scene_animate: the sequence is a name, a number or None");
    SceneLoop loop = SceneLoop::model;
    if (!parse_scene_loop(mode, loop)) return error(api->ExcValueError, "scene_animate: mode is 'model', 'loop' or 'hold'");
    if (!keep && seq.empty()) return error(api->ExcValueError, "scene_animate: empty sequence name");
    return result(scene_animate(owner, id, object_id, keep ? nullptr : seq.c_str(), rate, cycle, loop), "scene_animate");
}

py::Object* m_scene_cycle(py::Object*, py::Object* args) {
    const char* id = nullptr;
    const char* object_id = nullptr;
    float cycle = -1;
    if (!api->ArgParseTuple(args, "ss|f:scene_cycle", &id, &object_id, &cycle)) return nullptr;
    if (api->TupleSize(args) > 2) {
        const SceneResult r = scene_store().set_cycle(owner, id, object_id, cycle);
        if (r == SceneResult::invalid) return error(api->ExcValueError, "scene_cycle: the cycle is 0 to 1");
        if (r != SceneResult::ok) return none();
        scene_bridge_sync(owner, id);
    }
    const SceneObject* o = scene_store().object(owner, id, object_id);
    return o ? api->FloatFromDouble(o->cycle) : none();
}

py::Object* set_item(py::Object* dict, const char* key, py::Object* value) {
    if (!dict) { py::decref(value); return nullptr; }
    if (!value) { py::decref(dict); return nullptr; }
    const int r = api->DictSetItemString(dict, key, value);
    py::decref(value);
    if (r != 0) { py::decref(dict); return nullptr; }
    return dict;
}

py::Object* m_scene_state(py::Object*, py::Object* args) {
    const char* id = nullptr;
    const char* object_id = nullptr;
    if (!api->ArgParseTuple(args, "ss:scene_state", &id, &object_id)) return nullptr;
    float cycle = 0;
    int sequence = 0;
    bool finished = false;
    std::string name;
    try {
        if (scene_object_state(owner, id, object_id, cycle, sequence, name, finished) != SceneResult::ok) return none();
    } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    const SceneObject* o = scene_store().object(owner, id, object_id);
    if (!o) return none();
    py::Object* d = api->DictNew();
    d = set_item(d, "model", api->StringFromString(o->model.c_str()));
    d = set_item(d, "sequence", integer(sequence));
    d = set_item(d, "name", api->StringFromString(name.c_str()));
    d = set_item(d, "cycle", api->FloatFromDouble(cycle));
    d = set_item(d, "rate", api->FloatFromDouble(o->rate));
    d = set_item(d, "mode", api->StringFromString(scene_loop_name(o->loop)));
    d = set_item(d, "finished", integer(finished ? 1 : 0));
    d = set_item(d, "skin", integer(o->skin));
    d = set_item(d, "body", integer(o->body));
    d = set_item(d, "scale", api->FloatFromDouble(o->scale));
    d = set_item(d, "visible", integer(o->visible ? 1 : 0));
    d = set_item(d, "loaded", integer(o->native ? 1 : 0));
    return d;
}

py::Object* m_scene_skin(py::Object*, py::Object* args) {
    const char* id = nullptr;
    const char* object_id = nullptr;
    int skin = 0, body = -1;
    if (!api->ArgParseTuple(args, "ssi|i:scene_skin", &id, &object_id, &skin, &body)) return nullptr;
    return result(scene_skin(owner, id, object_id, skin, body), "scene_skin");
}

py::Object* m_scene_bodygroup(py::Object*, py::Object* args) {
    const char* id = nullptr;
    const char* object_id = nullptr;
    py::Object* group = nullptr;
    int value = 0;
    if (!api->ArgParseTuple(args, "ssOi:scene_bodygroup", &id, &object_id, &group, &value)) return nullptr;
    std::string g;
    if (!text_of(group, g)) return error(api->ExcTypeError, "scene_bodygroup: the group is a name or a number");
    return result(scene_body_group(owner, id, object_id, g.c_str(), value), "scene_bodygroup");
}

py::Object* m_scene_visible(py::Object*, py::Object* args) {
    const char* id = nullptr;
    int on = 1;
    const char* object_id = nullptr;
    if (!api->ArgParseTuple(args, "si|z:scene_visible", &id, &on, &object_id)) return nullptr;
    const SceneResult r = scene_store().set_visible(owner, id, object_id, on != 0);
    if (r == SceneResult::ok) scene_bridge_sync(owner, id);
    return result(r, "scene_visible");
}

py::Object* m_scene_remove(py::Object*, py::Object* args) {
    const char* id = nullptr;
    const char* object_id = nullptr;
    if (!api->ArgParseTuple(args, "s|z:scene_remove", &id, &object_id)) return nullptr;
    return integer(scene_remove(owner, id, object_id) == SceneResult::ok ? 1 : 0);
}

py::Object* m_scene_sequences(py::Object*, py::Object* args) {
    const char* model = nullptr;
    if (!api->ArgParseTuple(args, "s:scene_sequences", &model)) return nullptr;
    std::vector<SceneSequence> list;
    try {
        const SceneResult r = scene_sequences(model, list);
        if (r == SceneResult::invalid) return error(api->ExcValueError, "scene_sequences: not a model path (models/....mdl)");
        if (r != SceneResult::ok) return none();
    } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    py::Object* out = api->ListNew(0);
    if (!out) return nullptr;
    for (const auto& s : list) {
        py::Object* item = api->BuildValue("(isfi)", s.index, s.name.c_str(), static_cast<double>(s.duration), s.loops ? 1 : 0);
        if (!item || api->ListAppend(out, item) != 0) { py::decref(item); py::decref(out); return nullptr; }
        py::decref(item);
    }
    return out;
}

py::Object* m_scene_bodygroups(py::Object*, py::Object* args) {
    const char* model = nullptr;
    if (!api->ArgParseTuple(args, "s:scene_bodygroups", &model)) return nullptr;
    std::vector<SceneBodyGroup> list;
    int skins = 0;
    try {
        const SceneResult r = scene_body_groups(model, list, skins);
        if (r == SceneResult::invalid) return error(api->ExcValueError, "scene_bodygroups: not a model path (models/....mdl)");
        if (r != SceneResult::ok) return none();
    } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    py::Object* groups = api->ListNew(0);
    if (!groups) return nullptr;
    for (const auto& g : list) {
        py::Object* item = api->BuildValue("(si)", g.name.c_str(), g.count);
        if (!item || api->ListAppend(groups, item) != 0) { py::decref(item); py::decref(groups); return nullptr; }
        py::decref(item);
    }
    py::Object* out = api->BuildValue("(Oi)", groups, skins);
    py::decref(groups);
    return out;
}

py::Object* m_scene_available(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":scene_available")) return nullptr;
    return integer(scenes_available() ? 1 : 0);
}

py::Object* m_scene_status(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":scene_status")) return nullptr;
    const char* reason = "";
    scenes_available(&reason);
    return api->StringFromString(reason ? reason : "");
}

py::MethodDef methods[] = {
    {"scene_set", m_scene_set, py::meth_varargs, "scene_set(id, x, y, w, h[, options]) -> 1 or 0. A 3D scene (HUD element) at x, y, w, h (screen fractions). options: {'fov', 'ortho', 'near', 'far', 'camera': (x, y, z, pitch, yaw, roll) or None, 'ambient', 'clear', 'tint'}."},
    {"scene_camera", m_scene_camera, py::meth_varargs, "scene_camera(id, x, y, z[, pitch, yaw, roll[, fov]]) -> 1 or 0; scene_camera(id, None): framed from all visible models again."},
    {"scene_projection", m_scene_projection, py::meth_varargs, "scene_projection(id, fov[, ortho[, near[, far]]]) -> 1 or 0. fov horizontal in degrees; ortho > 0: orthographic, view height in units."},
    {"scene_light", m_scene_light, py::meth_varargs, "scene_light(id, n, x, y, z[, color[, range[, intensity]]]) -> 1 or 0; n 0-3; scene_light(id, n, None) removes it."},
    {"scene_ambient", m_scene_ambient, py::meth_varargs, "scene_ambient(id, '#RRGGBB') -> 1 or 0. Light from every side ('#000000' none)."},
    {"scene_clear", m_scene_clear, py::meth_varargs, "scene_clear(id, '#RRGGBB[AA]' or None) -> 1 or 0. Fills the rectangle first (None: what is behind shows)."},
    {"scene_tint", m_scene_tint, py::meth_varargs, "scene_tint(id, '#RRGGBB[AA]') -> 1 or 0. Colour and opacity of the models."},
    {"scene_model", m_scene_model, py::meth_varargs, "scene_model(id, obj, model[, x, y, z[, pitch, yaw, roll[, scale]]]) -> 1 or 0. Adds or moves a model; model None keeps it."},
    {"scene_animate", m_scene_animate, py::meth_varargs, "scene_animate(id, obj, sequence[, rate[, cycle[, mode]]]) -> 1 or 0. sequence name, number or None; rate -16..16 (0 posed); mode 'model', 'loop', 'hold'."},
    {"scene_cycle", m_scene_cycle, py::meth_varargs, "scene_cycle(id, obj[, cycle]) -> the cycle (0..1), or None. Sets it when given."},
    {"scene_state", m_scene_state, py::meth_varargs, "scene_state(id, obj) -> {'model', 'sequence', 'name', 'cycle', 'rate', 'mode', 'finished', 'skin', 'body', 'scale', 'visible', 'loaded'} or None."},
    {"scene_skin", m_scene_skin, py::meth_varargs, "scene_skin(id, obj, skin[, body]) -> 1 or 0."},
    {"scene_bodygroup", m_scene_bodygroup, py::meth_varargs, "scene_bodygroup(id, obj, group, value) -> 1 or 0. group: name or number."},
    {"scene_visible", m_scene_visible, py::meth_varargs, "scene_visible(id, on[, obj]) -> 1 or 0. Shows or hides the scene or one object."},
    {"scene_remove", m_scene_remove, py::meth_varargs, "scene_remove(id[, obj]) -> 1 or 0. Removes one object, or the whole scene."},
    {"scene_sequences", m_scene_sequences, py::meth_varargs, "scene_sequences(model) -> [(index, name, duration, loops), ...] or None."},
    {"scene_bodygroups", m_scene_bodygroups, py::meth_varargs, "scene_bodygroups(model) -> ([(name, count), ...], skins) or None."},
    {"scene_world_light", m_scene_world_light, py::meth_varargs, "scene_world_light(id, source[, mix[, scale[, rate[, turn]]]]) -> 1 or 0. Lights the scene like a spot in the world: source 'player', an entity, (x, y, z), or None (off); mix 0-1 (default 1), scale 0-16 (1), rate 1-60 samples a second (10), turn 'view' or 'world'."},
    {"scene_world_light_state", m_scene_world_light_state, py::meth_varargs, "scene_world_light_state(id) -> {'source', 'active', 'cube', 'lights', 'brightness', 'point', 'mix', 'scale', 'rate', 'turn', 'status'} or None."},
    {"scene_available", m_scene_available, py::meth_varargs, "scene_available() -> 1 if 3D scenes work on this game build, else 0."},
    {"scene_status", m_scene_status, py::meth_varargs, "scene_status() -> '' or why 3D scenes are unavailable."},
    {nullptr, nullptr, 0, nullptr},
};
}

void install_scene_python(const py::Api& a, void (*logf)(const char*)) {
    api = &a;
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf) logf("scenes: the blse module is missing; the scene functions are not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf) logf("scenes: a blse function could not be added"); }
        py::decref(fn);
    }
}
}
