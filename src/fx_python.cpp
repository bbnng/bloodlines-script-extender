// Particle effects and screen overlays, the Python side (fx_python.h, docs/python/effects.md). Added to
// the `blse` module after it is installed, like the scene functions. Wrong types and values raise
// TypeError or ValueError; what may legitimately fail in the game (no level, a missing definition or
// bone, an unavailable build) returns 0 or None, with the reason in blse.log.
#include "fx_python.h"
#include "fx.h"
#include "fx_screen.h"
#include "hud_overlay.h"
#include "log.h"
#include "python_module.h"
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
bool is_sequence(py::Object* o) { return o && (o->type == api->TupleType || o->type == api->ListType); }
int sequence_size(py::Object* o) { return o->type == api->TupleType ? api->TupleSize(o) : api->ListSize(o); }
py::Object* sequence_item(py::Object* o, int i) { return o->type == api->TupleType ? api->TupleGetItem(o, i) : api->ListGetItem(o, i); }
bool number_of(py::Object* o, float& out) {
    if (!is_number(o)) return false;
    const double v = o->type == api->FloatType ? api->FloatAsDouble(o) : o->type == api->IntType ? static_cast<double>(api->IntAsLong(o))
                                                                                                  : static_cast<double>(api->LongAsLong(o));
    if (api->ErrOccurred()) { api->ErrClear(); return false; }
    out = static_cast<float>(v);
    return std::isfinite(out);
}
bool long_of(py::Object* o, long& out) {
    if (!is_int(o)) return false;
    out = o->type == api->IntType ? api->IntAsLong(o) : api->LongAsLong(o);
    if (api->ErrOccurred()) { api->ErrClear(); return false; }
    return true;
}
bool text_of(py::Object* o, std::string& out) {
    if (!is_string(o)) return false;
    char* p = nullptr;
    int n = 0;
    if (api->StringAsStringAndSize(o, &p, &n) != 0) { api->ErrClear(); return false; }
    out.assign(p, static_cast<std::size_t>(n));
    return out.find('\0') == std::string::npos;
}
bool rgb_of(py::Object* o, std::uint32_t& rgb) {
    std::string text;
    std::uint32_t c = 0;
    if (!text_of(o, text) || !parse_color(text.c_str(), c)) return false;
    rgb = c >> 8; // 0xRRGGBBAA -> 0xRRGGBB
    return true;
}

void say(const char* fn, const char* id, const char* why) { log::writef("fx: %s('%s'): %s", fn, id ? id : "", why); }

// place: ('world', x, y, z[, pitch, yaw, roll]) | ('entity', entity, kind[, name]) | ('screen'[, kind])
const char* parse_place(py::Object* o, FxPlace& p) {
    if (!is_sequence(o) || sequence_size(o) < 1) return "a place is a tuple: ('world', x, y, z), ('entity', entity, kind[, name]) or ('screen'[, kind])";
    std::string kind;
    if (!text_of(sequence_item(o, 0), kind)) return "a place starts with 'world', 'entity' or 'screen'";
    const int n = sequence_size(o);
    if (kind == "world") {
        if (n != 4 && n != 7) return "('world', x, y, z[, pitch, yaw, roll])";
        p.kind = FxPlaceKind::world;
        for (int i = 1; i < n; ++i) {
            float v = 0;
            if (!number_of(sequence_item(o, i), v)) return "('world', x, y, z[, pitch, yaw, roll]): numbers";
            (i <= 3 ? p.position[i - 1] : p.angles[i - 4]) = v;
        }
        return nullptr;
    }
    if (kind == "entity") {
        if (n < 3 || n > 4) return "('entity', entity, kind[, name])";
        long e = 0;
        if (!long_of(sequence_item(o, 1), e) || e <= 0) return "('entity', entity, kind[, name]): entity is an index or a handle";
        p.kind = FxPlaceKind::entity;
        p.entity = static_cast<std::uint32_t>(e);
        std::string attach;
        if (!text_of(sequence_item(o, 2), attach) || !fx_attach_from_name(attach.c_str(), p.attach))
            return "entity kinds: 'origin', 'bone', 'attachment', 'hitbox', 'tree', 'tree_colors'";
        if (n == 4) {
            py::Object* name = sequence_item(o, 3);
            if (!is_none(name) && !text_of(name, p.name)) return "the bone or attachment name is a string";
        }
        return nullptr;
    }
    if (kind == "screen") {
        if (n > 2) return "('screen'[, kind])";
        p.kind = FxPlaceKind::screen;
        std::string s = "center";
        if (n == 2 && !text_of(sequence_item(o, 1), s)) return "screen kinds: 'center', 'border', 'bottom', 'random'";
        if (!fx_screen_from_name(s.c_str(), p.screen)) return "screen kinds: 'center', 'border', 'bottom', 'random'";
        return nullptr;
    }
    if (kind == "view" || kind == "scene") return "'view' and 'scene' places are not available yet (docs/python/effects.md)";
    return "a place starts with 'world', 'entity' or 'screen'";
}

// options: {'rate', 'size', 'alpha', 'color', 'third_person', 'life', 'until_death'}; unknown keys are refused.
const char* parse_options(py::Object* o, FxOptions& out) {
    if (!o || is_none(o)) return nullptr;
    if (o->type != api->DictType) return "options must be a dict";
    int pos = 0;
    py::Object* key = nullptr;
    py::Object* value = nullptr;
    while (api->DictNext(o, &pos, &key, &value)) {
        std::string k;
        if (!text_of(key, k)) return "option names are strings";
        float v = 0;
        if (k == "rate") { if (!number_of(value, v)) return "'rate' is a number"; out.rate = v; out.rate_set = true; }
        else if (k == "size") { if (!number_of(value, v)) return "'size' is a number"; out.size = v; out.size_set = true; }
        else if (k == "alpha") { if (!number_of(value, v)) return "'alpha' is a number"; out.alpha = v; out.alpha_set = true; }
        else if (k == "life") { if (!number_of(value, v)) return "'life' is a number"; out.life = v; }
        else if (k == "third_person") { if (!number_of(value, v)) return "'third_person' is 0 or 1"; out.third_person = v != 0; }
        else if (k == "until_death") { if (!number_of(value, v)) return "'until_death' is 0 or 1"; out.until_death = v != 0; }
        else if (k == "color") { if (!rgb_of(value, out.rgb)) return "'color' is '#RRGGBB'"; out.color_set = true; }
        else return "unknown option (rate, size, alpha, color, third_person, life, until_death)";
    }
    if (!valid_fx_options(out)) return "option out of range: rate 0-16, size 0-4, alpha 0-1, life 0-3600";
    return nullptr;
}

py::Object* fx_result(FxResult r, const char* fn, const char* id) {
    if (r == FxResult::ok) return integer(1);
    if (r == FxResult::invalid) {
        char m[200];
        sprintf_s(m, "%s: invalid arguments (id 1-63 characters, definition 1-63 of A-Z a-z 0-9 _ . -; see docs/python/effects.md)", fn);
        return error(api->ExcValueError, m);
    }
    say(fn, id, describe(r));
    return integer(0);
}

py::Object* m_fx_start(py::Object*, py::Object* args) {
    const char* id = nullptr;
    const char* definition = nullptr;
    py::Object* place = nullptr;
    py::Object* options = nullptr;
    if (!api->ArgParseTuple(args, "ssO|O:fx_start", &id, &definition, &place, &options)) return nullptr;
    FxPlace p;
    FxOptions o;
    if (const char* why = parse_place(place, p)) return error(api->ExcValueError, why);
    if (const char* why = parse_options(options, o)) return error(api->ExcValueError, why);
    try { return fx_result(fx_manager().start(owner, id, definition, p, o), "fx_start", id); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
}

py::Object* m_fx_move(py::Object*, py::Object* args) {
    const char* id = nullptr;
    py::Object* place = nullptr;
    if (!api->ArgParseTuple(args, "sO:fx_move", &id, &place)) return nullptr;
    FxPlace p;
    if (const char* why = parse_place(place, p)) return error(api->ExcValueError, why);
    try { return fx_result(fx_manager().move(owner, id, p), "fx_move", id); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
}

py::Object* m_fx_options(py::Object*, py::Object* args) {
    const char* id = nullptr;
    py::Object* options = nullptr;
    if (!api->ArgParseTuple(args, "sO:fx_options", &id, &options)) return nullptr;
    FxStateInfo info;
    if (!fx_manager().state(owner, id, info)) return integer(0);
    FxOptions o = info.options; // changes only the options given
    if (const char* why = parse_options(options, o)) return error(api->ExcValueError, why);
    try { return fx_result(fx_manager().set_options(owner, id, o), "fx_options", id); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
}

py::Object* m_fx_stop(py::Object*, py::Object* args) {
    const char* id = nullptr;
    int now = 0;
    if (!api->ArgParseTuple(args, "s|i:fx_stop", &id, &now)) return nullptr;
    return integer(fx_manager().stop(owner, id, now != 0) ? 1 : 0);
}

py::Object* m_fx_list(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":fx_list")) return nullptr;
    py::Object* out = api->ListNew(0);
    if (!out) return nullptr;
    for (const auto& id : fx_manager().list(owner)) {
        py::Object* s = api->StringFromString(id.c_str());
        if (!s || api->ListAppend(out, s) != 0) { py::decref(s); py::decref(out); return nullptr; }
        py::decref(s);
    }
    return out;
}

bool put(py::Object* d, const char* key, py::Object* v) {
    if (!v) return false;
    const bool ok = api->DictSetItemString(d, key, v) == 0;
    py::decref(v);
    return ok;
}

py::Object* m_fx_state(py::Object*, py::Object* args) {
    const char* id = nullptr;
    if (!api->ArgParseTuple(args, "s:fx_state", &id)) return nullptr;
    FxStateInfo s;
    if (!fx_manager().state(owner, id, s)) return none();
    py::Object* d = api->DictNew();
    if (!d) return nullptr;
    py::Object* place = nullptr;
    switch (s.place.kind) {
    case FxPlaceKind::world:
        place = api->BuildValue("(sffffff)", "world", s.place.position[0], s.place.position[1], s.place.position[2], s.place.angles[0],
                                s.place.angles[1], s.place.angles[2]);
        break;
    case FxPlaceKind::entity:
        place = api->BuildValue("(sls)", "entity", static_cast<long>(s.place.entity), fx_attach_name(s.place.attach));
        if (place && !s.place.name.empty()) { py::decref(place); place = api->BuildValue("(slss)", "entity", static_cast<long>(s.place.entity), fx_attach_name(s.place.attach), s.place.name.c_str()); }
        break;
    case FxPlaceKind::screen: place = api->BuildValue("(ss)", "screen", fx_screen_name(s.place.screen)); break;
    }
    char color[8];
    sprintf_s(color, "#%06X", static_cast<unsigned>(s.options.rgb));
    const bool ok = put(d, "definition", api->StringFromString(s.definition.c_str())) && put(d, "place", place) &&
                    put(d, "running", integer(s.made ? 1 : 0)) && put(d, "pending", integer(s.pending ? 1 : 0)) &&
                    put(d, "age", api->FloatFromDouble(s.age)) && put(d, "life", api->FloatFromDouble(s.options.life)) &&
                    put(d, "rate", api->FloatFromDouble(s.options.rate)) && put(d, "size", api->FloatFromDouble(s.options.size)) &&
                    put(d, "alpha", api->FloatFromDouble(s.options.alpha)) && put(d, "color", api->StringFromString(color)) &&
                    put(d, "third_person", integer(s.options.third_person ? 1 : 0)) &&
                    put(d, "until_death", integer(s.options.until_death ? 1 : 0)) && put(d, "error", api->StringFromString(s.last_error.c_str()));
    if (!ok) { py::decref(d); return nullptr; }
    return d;
}

bool kind_of(const char* text, FxPlaceKind& out) {
    if (!text || !*text || !std::strcmp(text, "world") || !std::strcmp(text, "entity")) { out = text && !std::strcmp(text, "entity") ? FxPlaceKind::entity : FxPlaceKind::world; return true; }
    if (!std::strcmp(text, "screen")) { out = FxPlaceKind::screen; return true; }
    return false;
}

py::Object* m_fx_available(py::Object*, py::Object* args) {
    const char* kind = nullptr;
    if (!api->ArgParseTuple(args, "|s:fx_available", &kind)) return nullptr;
    FxPlaceKind k;
    if (!kind_of(kind, k)) return error(api->ExcValueError, "fx_available: 'world', 'entity' or 'screen'");
    return integer(fx_available(k) ? 1 : 0);
}

py::Object* m_fx_status(py::Object*, py::Object* args) {
    const char* kind = nullptr;
    if (!api->ArgParseTuple(args, "|s:fx_status", &kind)) return nullptr;
    FxPlaceKind k;
    if (!kind_of(kind, k)) return error(api->ExcValueError, "fx_status: 'world', 'entity' or 'screen'");
    const char* why = "";
    fx_available(k, &why);
    return api->StringFromString(why ? why : "");
}

py::Object* m_precache_particle(py::Object*, py::Object* args) {
    const char* name = nullptr;
    if (!api->ArgParseTuple(args, "s:precache_particle", &name)) return nullptr;
    const FxResult r = fx_precache(name);
    if (r == FxResult::invalid) return error(api->ExcValueError, "precache_particle: a definition name is 1-63 of A-Z a-z 0-9 _ . -");
    if (r != FxResult::ok) say("precache_particle", name, describe(r));
    return integer(r == FxResult::ok ? 1 : 0);
}

py::Object* m_view_model(py::Object*, py::Object* args) {
    int index = 0;
    if (!api->ArgParseTuple(args, "|i:view_model", &index)) return nullptr;
    if (index < 0 || index > 1) return error(api->ExcValueError, "view_model: index 0 or 1");
    const std::uint32_t h = fx_view_model(index);
    return h ? api->IntFromLong(static_cast<long>(h)) : none();
}

// screen_effect(id, material[, alpha[, options]]); material None removes.
py::Object* m_screen_effect(py::Object*, py::Object* args) {
    const char* id = nullptr;
    py::Object* material = nullptr;
    float alpha = 1;
    py::Object* options = nullptr;
    if (!api->ArgParseTuple(args, "sO|fO:screen_effect", &id, &material, &alpha, &options)) return nullptr;
    if (is_none(material)) return integer(screen_overlay_remove(owner, id) ? 1 : 0);
    std::string name;
    if (!text_of(material, name)) return error(api->ExcTypeError, "screen_effect: material is a string or None");
    int order = 0, frame = frame_full;
    float expand = 0, blur = 0;
    std::uint32_t rgb = 0xFFFFFF;
    if (const ScreenOverlay* existing = screen_overlay(owner, id)) { // options not given keep their values
        blur = existing->blur; order = existing->order; expand = existing->expand; rgb = existing->rgb; frame = existing->frame;
    }
    if (options && !is_none(options)) {
        if (options->type != api->DictType) return error(api->ExcTypeError, "screen_effect: options must be a dict");
        int pos = 0;
        py::Object* key = nullptr;
        py::Object* value = nullptr;
        while (api->DictNext(options, &pos, &key, &value)) {
            std::string k;
            if (!text_of(key, k)) return error(api->ExcValueError, "screen_effect: option names are strings");
            float v = 0;
            long l = 0;
            if (k == "blur") { if (!number_of(value, v) || v < 0 || v > max_overlay_blur) return error(api->ExcValueError, "screen_effect: 'blur' is a radius 0-0.05 (the game uses 0.002-0.005)"); blur = v; }
            else if (k == "order") { if (!long_of(value, l) || l < -100 || l > 100) return error(api->ExcValueError, "screen_effect: 'order' is -100 to 100"); order = static_cast<int>(l); }
            else if (k == "expand") { if (!number_of(value, v) || v < 0 || v > 1) return error(api->ExcValueError, "screen_effect: 'expand' is 0-1"); expand = v; }
            else if (k == "frame") {
                std::string f;
                if (number_of(value, v)) frame = v != 0 ? frame_full : frame_none;
                else if (text_of(value, f) && (f == "full" || f == "delay" || f == "none")) frame = f == "full" ? frame_full : f == "delay" ? frame_delay : frame_none;
                else return error(api->ExcValueError, "screen_effect: 'frame' is 'full', 'delay' or 'none' (1 or 0)");
            }
            else if (k == "color") { if (!rgb_of(value, rgb)) return error(api->ExcValueError, "screen_effect: 'color' is '#RRGGBB'"); }
            else return error(api->ExcValueError, "screen_effect: unknown option (blur, expand, color, frame, order)");
        }
    }
    if (!std::isfinite(alpha) || alpha < 0 || alpha > 1) return error(api->ExcValueError, "screen_effect: alpha is 0-1");
    try {
        const OverlayResult r = screen_overlay_set(owner, id, name.c_str(), alpha, blur, expand, rgb, frame, order);
        if (r == OverlayResult::invalid) return error(api->ExcValueError, "screen_effect: invalid id or material name (docs/python/effects.md)");
        if (r != OverlayResult::ok) say("screen_effect", id, describe(r));
        return integer(r == OverlayResult::ok ? 1 : 0);
    } catch (...) {
        return error(api->ExcRuntimeError, "out of memory");
    }
}

py::Object* m_screen_effect_alpha(py::Object*, py::Object* args) {
    const char* id = nullptr;
    float alpha = 0;
    if (!api->ArgParseTuple(args, "sf:screen_effect_alpha", &id, &alpha)) return nullptr;
    if (!std::isfinite(alpha) || alpha < 0 || alpha > 1) return error(api->ExcValueError, "screen_effect_alpha: alpha is 0-1");
    return integer(screen_overlay_alpha(owner, id, alpha) ? 1 : 0);
}

py::Object* m_screen_effects(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":screen_effects")) return nullptr;
    py::Object* out = api->ListNew(0);
    if (!out) return nullptr;
    for (const auto& id : screen_overlay_ids(owner)) {
        py::Object* s = api->StringFromString(id.c_str());
        if (!s || api->ListAppend(out, s) != 0) { py::decref(s); py::decref(out); return nullptr; }
        py::decref(s);
    }
    return out;
}

py::Object* m_screen_effect_status(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":screen_effect_status")) return nullptr;
    const char* why = "";
    screen_overlays_available(&why);
    return api->StringFromString(why ? why : "");
}

py::MethodDef methods[] = {
    {"fx_start", m_fx_start, py::meth_varargs, "fx_start(id, definition, place[, options]) -> 1 or 0. place: ('world', x, y, z[, pitch, yaw, roll]), ('entity', entity, kind[, name]) (kind 'origin', 'bone', 'attachment', 'hitbox', 'tree', 'tree_colors'), ('screen'[, kind]) (kind 'center', 'border', 'bottom', 'random'). options: {'rate', 'size', 'alpha', 'color', 'third_person', 'life', 'until_death'}."},
    {"fx_move", m_fx_move, py::meth_varargs, "fx_move(id, place) -> 1 or 0. A world effect moves; other places start it again there."},
    {"fx_options", m_fx_options, py::meth_varargs, "fx_options(id, options) -> 1 or 0. Changes the options given."},
    {"fx_stop", m_fx_stop, py::meth_varargs, "fx_stop(id[, now]) -> 1 or 0. Stops spawning (the particles fade); now=1 removes it at once."},
    {"fx_list", m_fx_list, py::meth_varargs, "fx_list() -> [id, ...] of this script's effects."},
    {"fx_state", m_fx_state, py::meth_varargs, "fx_state(id) -> {'definition', 'place', 'running', 'pending', 'age', 'life', 'rate', 'size', 'alpha', 'color', 'third_person', 'until_death', 'error'} or None."},
    {"fx_available", m_fx_available, py::meth_varargs, "fx_available([kind]) -> 1 if effects of that kind ('world' default, 'entity', 'screen') work on this game build."},
    {"fx_status", m_fx_status, py::meth_varargs, "fx_status([kind]) -> '' or why effects of that kind are unavailable."},
    {"precache_particle", m_precache_particle, py::meth_varargs, "precache_particle(definition) -> 1 or 0. Puts particles/<definition>.txt into the game's precache table."},
    {"view_model", m_view_model, py::meth_varargs, "view_model([index]) -> the handle of the player's view model (0: the hands), or None."},
    {"screen_effect", m_screen_effect, py::meth_varargs, "screen_effect(id, material[, alpha[, options]]) -> 1 or 0. A full-screen material drawn like the Disciplines' overlays, under the HUD. material None removes it. options: {'blur' (radius 0-0.05), 'expand', 'color', 'frame' ('full', 'delay', 'none'), 'order'}."},
    {"screen_effect_alpha", m_screen_effect_alpha, py::meth_varargs, "screen_effect_alpha(id, alpha) -> 1 or 0. Fades an existing screen effect (0-1)."},
    {"screen_effects", m_screen_effects, py::meth_varargs, "screen_effects() -> [id, ...] of this script's screen effects."},
    {"screen_effect_status", m_screen_effect_status, py::meth_varargs, "screen_effect_status() -> '' or why screen effects are unavailable."},
    {nullptr, nullptr, 0, nullptr},
};
}

void install_fx_python(const py::Api& a, void (*logf)(const char*)) {
    api = &a;
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf) logf("fx: the blse module is missing; the effect functions are not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf) logf("fx: a blse function could not be added"); }
        py::decref(fn);
    }
}
}
