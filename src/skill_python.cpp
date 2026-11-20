// Skill attempts' Python side: see skill_python.h.
#include "skill_python.h"
#include "skill_attempts.h"
#include "python_module.h"
#include <string>
#include <vector>
namespace blse {
namespace {
const py::Api* api = nullptr;
void (*log_fn)(const char*) = nullptr;

py::Object* none() { py::incref(api->None); return api->None; }
py::Object* error(py::Object** type, const char* message) { api->ErrSetString(*type, message); return nullptr; }

bool string_of(py::Object* o, std::string& out) {
    char* p = nullptr;
    int n = 0;
    if (!o || o->type != api->StringType || api->StringAsStringAndSize(o, &p, &n) != 0 || !p) return false;
    out.assign(p, static_cast<std::size_t>(n));
    return true;
}

py::Object* m_take_skill_attempts(py::Object*, py::Object* args) {
    py::Object* arg = nullptr;
    if (!api->ArgParseTuple(args, "O:take_skill_attempts", &arg)) return nullptr;
    std::vector<std::string> classes;
    try {
        std::string text;
        if (arg == api->None) {
        } else if (string_of(arg, text)) {
            classes = split_class_list(text.c_str());
        } else if (arg->type == api->ListType || arg->type == api->TupleType) {
            const bool list = arg->type == api->ListType;
            const int n = list ? api->ListSize(arg) : api->TupleSize(arg);
            for (int i = 0; i < n; ++i) {
                py::Object* item = list ? api->ListGetItem(arg, i) : api->TupleGetItem(arg, i); // borrowed
                std::string name;
                if (!string_of(item, name)) return error(api->ExcTypeError, "take_skill_attempts: class names must be strings");
                classes.push_back(name);
            }
        } else {
            return error(api->ExcTypeError, "take_skill_attempts(classes): a list of class names, 'a, b', '*' or None");
        }
    } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    std::string why;
    bool ok = false;
    try { ok = take_skill_attempts(python_owner, classes, &why); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (!ok && why.find("class name") != std::string::npos) return error(api->ExcValueError, ("take_skill_attempts: " + why).c_str());
    if (!ok && log_fn) log_fn(("skill attempts: take_skill_attempts refused: " + why).c_str());
    return api->IntFromLong(ok ? 1 : 0);
}

py::Object* m_taken_skill_classes(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":taken_skill_classes")) return nullptr;
    py::Object* out = api->ListNew(0);
    if (!out) return nullptr;
    try {
        for (const auto& c : taken_skill_classes(python_owner)) {
            py::Object* s = api->StringFromString(c.c_str());
            if (!s || api->ListAppend(out, s) != 0) { py::decref(s); py::decref(out); return nullptr; }
            py::decref(s);
        }
    } catch (...) { py::decref(out); return error(api->ExcRuntimeError, "out of memory"); }
    return out;
}

bool put_string(py::Object* d, const char* key, const std::string& value) {
    py::Object* v = api->StringFromString(value.c_str());
    const bool ok = v && api->DictSetItemString(d, key, v) == 0;
    py::decref(v);
    return ok;
}
bool put_int(py::Object* d, const char* key, long value) {
    py::Object* v = api->IntFromLong(value);
    const bool ok = v && api->DictSetItemString(d, key, v) == 0;
    py::decref(v);
    return ok;
}

py::Object* m_skill_info(py::Object*, py::Object* args) {
    long ref = 0;
    if (!api->ArgParseTuple(args, "l:skill_info", &ref)) return nullptr;
    SkillInfo i;
    try { if (ref < 0 || !skill_info(static_cast<std::uint32_t>(ref), i)) return none(); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    py::Object* d = api->DictNew();
    if (!d) return nullptr;
    bool ok = false;
    try {
        ok = put_int(d, "entity", static_cast<long>(i.handle)) && put_string(d, "class", i.classname) && put_string(d, "name", i.name) &&
             put_string(d, "model", i.model) && put_int(d, "difficulty", i.difficulty) && put_int(d, "skill", i.skill) &&
             put_int(d, "roll", i.roll) && put_int(d, "attempts", i.attempts) && put_int(d, "locked", i.locked ? 1 : 0) &&
             put_string(d, "key", i.key) && put_int(d, "requires_key", i.requires_key ? 1 : 0) && put_int(d, "has_key", i.has_key ? 1 : 0) &&
             put_int(d, "active", i.active ? 1 : 0) && put_int(d, "taken", i.taken ? 1 : 0) && put_string(d, "taken_by", i.taken_by);
    } catch (...) { ok = false; }
    if (!ok) { py::decref(d); return nullptr; }
    return d;
}

py::Object* m_skill_result(py::Object*, py::Object* args) {
    long ref = 0;
    const char* result = nullptr;
    if (!api->ArgParseTuple(args, "ls:skill_result", &ref, &result)) return nullptr;
    const std::string r = result ? result : "";
    if (r != "success" && r != "fail" && r != "botch" && r != "cancel")
        return error(api->ExcValueError, "skill_result: result must be 'success', 'fail', 'botch' or 'cancel'");
    std::string why;
    int done = 0;
    try { done = ref < 0 ? 0 : skill_result(static_cast<std::uint32_t>(ref), result, &why); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (!done && log_fn) log_fn(("skill attempts: skill_result refused: " + (why.empty() ? std::string("not a lock") : why)).c_str());
    return api->IntFromLong(done ? 1 : 0);
}

py::Object* m_skill_attempts_available(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":skill_attempts_available")) return nullptr;
    return api->IntFromLong(skill_attempts_available() ? 1 : 0);
}

py::MethodDef methods[] = {
    {"take_skill_attempts", m_take_skill_attempts, py::meth_varargs, "take_skill_attempts(classes) -> 1 or 0. While set, the player's lockpicking (and other skill attempts) on these classes is the mod's: the game still checks key and lockpicks and raises its alerts, BLSE sends blse.skill_attempt instead of the game's timed attempt, and the mod ends it with skill_result. classes: a list of class names ('prop_doorknob'), 'a, b', '*' (all), or None to stop."},
    {"taken_skill_classes", m_taken_skill_classes, py::meth_varargs, "taken_skill_classes() -> the class names Python takes."},
    {"skill_info", m_skill_info, py::meth_varargs, "skill_info(entity) -> a lock's state as a dict ('locked', 'difficulty', 'skill', 'key', 'has_key', 'active', 'taken', ...), or None if the entity is not a lock."},
    {"skill_result", m_skill_result, py::meth_varargs, "skill_result(entity, result) -> 1 or 0. 'success' unlocks it, 'fail' and 'botch' run the game's own outcome (its outputs fire); 'cancel' gives none. Each ends the player's attempt on it."},
    {"skill_attempts_available", m_skill_attempts_available, py::meth_varargs, "skill_attempts_available() -> 1 if this game build lets mods take skill attempts."},
    {nullptr, nullptr, 0, nullptr},
};
}

void install_skill_python(const py::Api& a, void (*logf)(const char*)) {
    api = &a;
    log_fn = logf;
    skill_attempts_remove_owner(python_owner); // the previous Python start's rules (scripts take them again)
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf) logf("skill attempts: the blse module is missing; its functions are not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf) logf("skill attempts: a blse function could not be added"); }
        py::decref(fn);
    }
}
}
