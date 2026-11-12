// Player outfits' Python side: see outfits_python.h.
#include "outfits_python.h"
#include "outfits.h"
#include "python_module.h"
#include <string>
namespace blse {
namespace {
const py::Api* api = nullptr;
void (*log_fn)(const char*) = nullptr;

py::Object* none() { py::incref(api->None); return api->None; }
py::Object* error(py::Object** type, const char* message) { api->ErrSetString(*type, message); return nullptr; }
void log_refusal(const char* what, const std::string& why) {
    if (log_fn) log_fn((std::string("outfits: ") + what + " refused: " + why).c_str());
}
// A Python value as text: None -> "", anything else as str() gives it.
bool text_of(py::Object* o, std::string& out) {
    out.clear();
    if (o == api->None) return true;
    py::Object* s = o->type == api->StringType ? (py::incref(o), o) : api->ObjectStr(o);
    if (!s) return false;
    char* p = nullptr;
    int n = 0;
    const bool ok = api->StringAsStringAndSize(s, &p, &n) == 0 && p;
    if (ok) out.assign(p, static_cast<std::size_t>(n));
    py::decref(s);
    return ok;
}

py::Object* m_add_outfit(py::Object*, py::Object* args) {
    const char* id = nullptr;
    py::Object* fields = nullptr;
    if (!api->ArgParseTuple(args, "sO:add_outfit", &id, &fields)) return nullptr;
    if (!fields || fields->type != api->DictType) return error(api->ExcTypeError, "add_outfit: fields must be a dict, e.g. {'male': 'models/...mdl'}");
    int r = 0;
    std::string why;
    try {
        OutfitDef d;
        if (!valid_outfit_id(id, d.id)) return error(api->ExcValueError, "add_outfit: the id must be 1-63 characters of a-z 0-9 _");
        int pos = 0;
        py::Object* key = nullptr;
        py::Object* value = nullptr;
        while (api->DictNext(fields, &pos, &key, &value)) {
            std::string k, v;
            if (!key || key->type != api->StringType || !text_of(key, k)) return error(api->ExcTypeError, "add_outfit: the keys must be strings");
            if (!text_of(value, v)) return nullptr;
            if (!parse_outfit_field(d, k, v, why)) return error(api->ExcValueError, ("add_outfit: " + why).c_str());
        }
        d.who = "python";
        r = register_outfit(python_owner, d, &why);
    } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (r == 0) return error(api->ExcValueError, ("add_outfit: " + why).c_str());
    return api->IntFromLong(r > 0 ? 1 : 0);
}

py::Object* m_outfits(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":outfits")) return nullptr;
    py::Object* out = api->ListNew(0);
    if (!out) return nullptr;
    try {
        for (const auto& d : outfit_registrations()) {
            py::Object* s = api->StringFromString(d.id.c_str());
            if (!s || api->ListAppend(out, s) != 0) { py::decref(s); py::decref(out); return nullptr; }
            py::decref(s);
        }
    } catch (...) { py::decref(out); return error(api->ExcRuntimeError, "out of memory"); }
    return out;
}

bool put(py::Object* dict, const std::string& key, const std::string& value) {
    py::Object* v = api->StringFromString(value.c_str());
    const bool ok = v && api->DictSetItemString(dict, key.c_str(), v) == 0;
    py::decref(v);
    return ok;
}

py::Object* m_outfit_info(py::Object*, py::Object* args) {
    const char* id = nullptr;
    if (!api->ArgParseTuple(args, "s:outfit_info", &id)) return nullptr;
    OutfitDef d;
    try { if (!find_outfit(id, d)) return none(); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    py::Object* out = api->DictNew();
    if (!out) return nullptr;
    bool ok = true;
    try {
        ok = put(out, "id", d.id) && put(out, "who", d.who);
        if (ok && !d.name.empty()) ok = put(out, "name", d.name);
        if (ok && !d.male.empty()) ok = put(out, "male", d.male);
        if (ok && !d.female.empty()) ok = put(out, "female", d.female);
        for (const auto& p : d.clan_male) ok = ok && put(out, "male." + p.first, p.second);
        for (const auto& p : d.clan_female) ok = ok && put(out, "female." + p.first, p.second);
        if (ok && d.skin >= 0) ok = put(out, "skin", std::to_string(d.skin));
        for (const auto& b : d.body) ok = ok && put(out, "body." + b.first, std::to_string(b.second));
        for (const auto& m : d.materials) ok = ok && put(out, "material." + m.first, m.second);
    } catch (...) { ok = false; }
    if (!ok) { py::decref(out); return nullptr; }
    return out;
}

py::Object* m_wear_outfit(py::Object*, py::Object* args) {
    const char* id = nullptr;
    if (!api->ArgParseTuple(args, "s:wear_outfit", &id)) return nullptr;
    int r = 0;
    std::string why;
    try { r = wear_outfit(id, &why); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (r <= 0) log_refusal(id, why);
    return api->IntFromLong(r > 0 ? 1 : 0);
}

py::Object* m_take_off_outfit(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":take_off_outfit")) return nullptr;
    bool r = false;
    try { r = take_off_outfit(); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    return api->IntFromLong(r ? 1 : 0);
}

py::Object* m_worn_outfit(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":worn_outfit")) return nullptr;
    std::string id;
    try { id = worn_outfit(); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    return id.empty() ? none() : api->StringFromString(id.c_str());
}

py::Object* m_set_player_model(py::Object*, py::Object* args) {
    const char* model = nullptr;
    const char* options = nullptr;
    if (!api->ArgParseTuple(args, "z|s:set_player_model", &model, &options)) return nullptr;
    bool ok = true;
    const unsigned o = parse_outfit_options(options, ok);
    if (!ok) return error(api->ExcValueError, "set_player_model: options: 'keep' or ''");
    int r = 0;
    std::string why;
    try { r = set_player_model(model, o, &why); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (r <= 0) log_refusal(model && *model ? model : "removing the player model", why);
    return api->IntFromLong(r > 0 ? 1 : 0);
}

py::Object* m_player_model_override(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":player_model_override")) return nullptr;
    std::string m;
    try { m = player_model_override(); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    return m.empty() ? none() : api->StringFromString(m.c_str());
}

py::Object* m_player_model(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":player_model")) return nullptr;
    std::string m;
    try { m = player_model(); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    return m.empty() ? none() : api->StringFromString(m.c_str());
}

py::MethodDef methods[] = {
    {"add_outfit", m_add_outfit, py::meth_varargs, "add_outfit(id, fields) -> 1, or 0 if not available on this build. Registers an outfit the player can wear; fields: {'male': 'models/...mdl', 'female': ..., 'skin': 1, 'body.<group>': 2, 'material.<original>': 'replacement', 'male.<clan>': ...}."},
    {"outfits", m_outfits, py::meth_varargs, "outfits() -> the ids of all registered outfits."},
    {"outfit_info", m_outfit_info, py::meth_varargs, "outfit_info(id) -> the outfit's fields as a dict (plus 'id' and 'who'), or None."},
    {"wear_outfit", m_wear_outfit, py::meth_varargs, "wear_outfit(id) -> 1 or 0. The player wears the outfit (armor keeps its protection); kept in the save. The reason for 0 is in blse.log."},
    {"take_off_outfit", m_take_off_outfit, py::meth_varargs, "take_off_outfit() -> 1, or 0 if nothing was worn. The game's own model (clan and armor) comes back."},
    {"worn_outfit", m_worn_outfit, py::meth_varargs, "worn_outfit() -> the id of the outfit the player wears, or None."},
    {"set_player_model", m_set_player_model, py::meth_varargs, "set_player_model(model[, options]) -> 1 or 0. The player wears this model, even after armor or weapon changes; None or '' removes it. options 'keep': kept in the save (else until the level ends)."},
    {"player_model_override", m_player_model_override, py::meth_varargs, "player_model_override() -> the model set with set_player_model, or None."},
    {"player_model", m_player_model, py::meth_varargs, "player_model() -> the model the player has now, or None."},
    {nullptr, nullptr, 0, nullptr},
};
}

void install_outfits_python(const py::Api& a, void (*logf)(const char*)) {
    api = &a;
    log_fn = logf;
    outfits_forget_owner(python_owner); // the previous Python start's outfits (scripts register them again)
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf) logf("outfits: the blse module is missing; its functions are not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf) logf("outfits: a blse function could not be added"); }
        py::decref(fn);
    }
}
}
