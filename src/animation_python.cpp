// Animation's Python side: see animation_python.h. Kept apart from python_module.cpp: the functions
// are added to the `blse` module after it is installed.
#include "animation_python.h"
#include "animation.h"
#include "game_entities.h"
#include "model_anims.h"
#include "models.h"
#include "python_module.h"
#include <cstdio>
#include <string>
#include <vector>
namespace blse {
namespace {
const py::Api* api = nullptr;

py::Object* none() { py::incref(api->None); return api->None; }
py::Object* error(py::Object** type, const char* message) { api->ErrSetString(*type, message); return nullptr; }
py::Object* integer(long v) { return api->IntFromLong(v); }
bool is_string(py::Object* o) { return o && o->type == api->StringType; }
bool is_int(py::Object* o) { return o && (o->type == api->IntType || o->type == api->LongType); }
// A string argument, or an int written in decimal (sequence and activity numbers).
bool text_of(py::Object* o, std::string& out) {
    if (is_string(o)) {
        char* p = nullptr;
        int n = 0;
        if (api->StringAsStringAndSize(o, &p, &n) != 0) return false;
        out.assign(p, static_cast<std::size_t>(n));
        return out.find('\0') == std::string::npos;
    }
    if (is_int(o)) {
        const long v = o->type == api->IntType ? api->IntAsLong(o) : api->LongAsLong(o);
        if (api->ErrOccurred()) return false;
        char n[24];
        sprintf_s(n, "%ld", v);
        out = n;
        return true;
    }
    return false;
}
py::Object* set_item(py::Object* dict, const char* key, py::Object* value) {
    if (!value) { py::decref(dict); return nullptr; }
    const int r = api->DictSetItemString(dict, key, value);
    py::decref(value);
    if (r != 0) { py::decref(dict); return nullptr; }
    return dict;
}
py::Object* name_or_none(const std::string& s) { return s.empty() ? none() : api->StringFromString(s.c_str()); }

py::Object* m_sequences(py::Object*, py::Object* args) {
    int entity = 0;
    if (!api->ArgParseTuple(args, "i:sequences", &entity)) return nullptr;
    std::vector<SequenceInfo> list;
    try { if (!list_sequences(static_cast<std::uint32_t>(entity), list)) return none(); }
    catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    py::Object* out = api->ListNew(0);
    if (!out) return nullptr;
    for (const auto& s : list) {
        py::Object* item = api->BuildValue("(issfi)", s.index, s.name.c_str(), s.activity_name.c_str(), static_cast<double>(s.duration),
                                           (s.flags & 1) ? 1 : 0);
        if (!item || api->ListAppend(out, item) != 0) { py::decref(item); py::decref(out); return nullptr; }
        py::decref(item);
    }
    return out;
}

py::Object* m_lookup_sequence(py::Object*, py::Object* args) {
    int entity = 0;
    const char* name = nullptr;
    if (!api->ArgParseTuple(args, "is:lookup_sequence", &entity, &name)) return nullptr;
    const int s = lookup_sequence(static_cast<std::uint32_t>(entity), name);
    return s < 0 ? none() : integer(s);
}

py::Object* m_play_animation(py::Object*, py::Object* args) {
    int entity = 0;
    py::Object* sequence = nullptr;
    const char* options = nullptr;
    float rate = 1.0f;
    if (!api->ArgParseTuple(args, "iO|zf:play_animation", &entity, &sequence, &options, &rate)) return nullptr;
    std::string seq;
    if (!text_of(sequence, seq)) return error(api->ExcTypeError, "play_animation: the sequence is a name or a number");
    bool ok = true;
    const unsigned flags = parse_animation_options(options, ok);
    if (!ok) return error(api->ExcValueError, "play_animation: options are 'loop', 'once' and 'still'");
    if (!(rate >= 0.0f && rate <= max_anim_rate)) return error(api->ExcValueError, "play_animation: the rate is 0 to 16");
    return integer(play_animation(static_cast<std::uint32_t>(entity), seq.c_str(), rate, flags) ? 1 : 0);
}

py::Object* m_stop_animation(py::Object*, py::Object* args) {
    int entity = 0;
    if (!api->ArgParseTuple(args, "i:stop_animation", &entity)) return nullptr;
    return integer(stop_animation(static_cast<std::uint32_t>(entity)) ? 1 : 0);
}

py::Object* m_animation(py::Object*, py::Object* args) {
    int entity = 0;
    if (!api->ArgParseTuple(args, "i:animation", &entity)) return nullptr;
    AnimationState a;
    try { if (!animation_state(static_cast<std::uint32_t>(entity), a)) return none(); }
    catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    py::Object* d = api->DictNew();
    if (!d) return nullptr;
    if (!(d = set_item(d, "sequence", integer(a.sequence)))) return nullptr;
    if (!(d = set_item(d, "name", api->StringFromString(a.name.c_str())))) return nullptr;
    if (!(d = set_item(d, "activity", name_or_none(a.activity_name)))) return nullptr;
    if (!(d = set_item(d, "npc_activity", name_or_none(activity_name(a.npc_activity))))) return nullptr;
    if (!(d = set_item(d, "ideal_activity", name_or_none(activity_name(a.ideal_activity))))) return nullptr;
    if (!(d = set_item(d, "cycle", api->FloatFromDouble(a.cycle)))) return nullptr;
    if (!(d = set_item(d, "rate", api->FloatFromDouble(a.rate)))) return nullptr;
    if (!(d = set_item(d, "loops", integer(a.loops ? 1 : 0)))) return nullptr;
    if (!(d = set_item(d, "finished", integer(a.finished ? 1 : 0)))) return nullptr;
    if (!(d = set_item(d, "held", integer(a.held ? 1 : 0)))) return nullptr;
    return d;
}

py::Object* m_set_animation_rule(py::Object*, py::Object* args) {
    py::Object *who_arg = nullptr, *activity_arg = nullptr, *sequences_arg = nullptr;
    if (!api->ArgParseTuple(args, "OOO:set_animation_rule", &who_arg, &activity_arg, &sequences_arg)) return nullptr;
    std::string who, activity, sequences;
    if (is_int(who_arg)) {
        // One entity: by its handle (an index is turned into the entity's handle).
        const long v = who_arg->type == api->IntType ? api->IntAsLong(who_arg) : api->LongAsLong(who_arg);
        if (api->ErrOccurred()) return nullptr;
        const void* e = entity_from_ref(static_cast<std::uint32_t>(v));
        const std::uint32_t h = e ? entity_handle(e) : 0xFFFFFFFFu;
        if (h == 0xFFFFFFFFu) return integer(0);
        char text[24];
        sprintf_s(text, "#%u", static_cast<unsigned>(h));
        who = text;
    } else if (!text_of(who_arg, who)) {
        return error(api->ExcTypeError, "set_animation_rule: who is an entity, '*', a classname, a name, 'model:<path>' or '#<handle>'");
    }
    if (!text_of(activity_arg, activity)) return error(api->ExcTypeError, "set_animation_rule: the activity is a name or a number");
    if (sequences_arg != api->None && !text_of(sequences_arg, sequences))
        return error(api->ExcTypeError, "set_animation_rule: sequences are a string or None");
    return integer(set_animation_rule(python_owner, who.c_str(), activity.c_str(), sequences.c_str()) ? 1 : 0);
}

py::Object* m_animation_rules(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":animation_rules")) return nullptr;
    py::Object* out = api->ListNew(0);
    if (!out) return nullptr;
    try {
        for (const auto& r : animation_rules()) {
            std::string seqs;
            for (const auto& s : r.sequences) { if (!seqs.empty()) seqs += ','; seqs += s; }
            std::string act = activity_name(r.activity);
            if (act.empty()) { char n[16]; sprintf_s(n, "%d", r.activity); act = n; }
            py::Object* item = api->BuildValue("(sss)", r.who.c_str(), act.c_str(), seqs.c_str());
            if (!item || api->ListAppend(out, item) != 0) { py::decref(item); py::decref(out); return nullptr; }
            py::decref(item);
        }
    } catch (...) { py::decref(out); return error(api->ExcRuntimeError, "out of memory"); }
    return out;
}

py::Object* m_activity_id(py::Object*, py::Object* args) {
    const char* name = nullptr;
    if (!api->ArgParseTuple(args, "s:activity_id", &name)) return nullptr;
    const int id = activity_id(name);
    return id < 0 ? none() : integer(id);
}

py::Object* m_activity_name(py::Object*, py::Object* args) {
    int id = 0;
    if (!api->ArgParseTuple(args, "i:activity_name", &id)) return nullptr;
    return name_or_none(activity_name(id));
}

// animation files added to models at load.
py::Object* m_add_model_animations(py::Object*, py::Object* args) {
    const char* target = nullptr;
    const char* file = nullptr;
    int replace = 0;
    if (!api->ArgParseTuple(args, "ss|i:add_model_animations", &target, &file, &replace)) return nullptr;
    int r = 0;
    try { r = add_model_animations(python_owner, target, file, replace ? model_anims_replace : 0, "python"); }
    catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (r == 0) return error(api->ExcValueError, "add_model_animations: the target and the animation file are two different .mdl paths");
    return integer(r > 0 ? 1 : 0);
}

py::Object* m_model_animations(py::Object*, py::Object* args) {
    const char* filter = "";
    if (!api->ArgParseTuple(args, "|s:model_animations", &filter)) return nullptr;
    py::Object* out = api->ListNew(0);
    if (!out) return nullptr;
    try {
        // Which loaded models got each file ("model<TAB>file" lines of the report).
        std::vector<std::pair<std::string, std::string>> applied;
        const std::string report = model_anims_report("");
        std::size_t at = 0;
        while (at < report.size()) {
            const std::size_t end = report.find('\n', at);
            const std::string line = report.substr(at, end - at);
            at = end == std::string::npos ? report.size() : end + 1;
            const std::size_t tab = line.find('\t');
            if (tab == std::string::npos || line.compare(0, 11, "registered\t") == 0 || line[tab + 1] == '-') continue;
            applied.emplace_back(line.substr(0, tab), line.substr(tab + 1));
        }
        std::string f = filter;
        for (auto& c : f) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        for (const auto& r : model_anim_registrations()) {
            if (!f.empty() && r.target.find(f) == std::string::npos && r.file.find(f) == std::string::npos) continue;
            py::Object* models = api->ListNew(0);
            if (!models) { py::decref(out); return nullptr; }
            for (const auto& a : applied) {
                if (a.second != r.file) continue;
                py::Object* m = api->StringFromString(a.first.c_str());
                if (!m || api->ListAppend(models, m) != 0) { py::decref(m); py::decref(models); py::decref(out); return nullptr; }
                py::decref(m);
            }
            py::Object* item = api->BuildValue("(ssssO)", r.target.c_str(), r.file.c_str(), r.replace ? "replace" : "add", r.who.c_str(), models);
            py::decref(models);
            if (!item || api->ListAppend(out, item) != 0) { py::decref(item); py::decref(out); return nullptr; }
            py::decref(item);
        }
    } catch (...) { py::decref(out); return error(api->ExcRuntimeError, "out of memory"); }
    return out;
}

py::MethodDef methods[] = {
    {"sequences", m_sequences, py::meth_varargs, "sequences(entity) -> [(index, name, activity, duration, loops), ...] of its model, or None."},
    {"lookup_sequence", m_lookup_sequence, py::meth_varargs, "lookup_sequence(entity, name) -> the sequence's number, or None."},
    {"play_animation", m_play_animation, py::meth_varargs, "play_animation(entity, sequence[, options[, rate]]) -> 1 or 0. options: 'loop', 'still'; rate 0-16."},
    {"stop_animation", m_stop_animation, py::meth_varargs, "stop_animation(entity) -> 1 or 0: ends a mod's animation; the NPC's own comes back."},
    {"animation", m_animation, py::meth_varargs, "animation(entity) -> {'sequence', 'name', 'activity', 'npc_activity', 'ideal_activity', 'cycle', 'rate', 'loops', 'finished', 'held'} or None."},
    {"set_animation_rule", m_set_animation_rule, py::meth_varargs, "set_animation_rule(who, activity, sequences) -> 1 or 0. who: an entity, '*', a classname, a name or 'model:<path>'; sequences None removes."},
    {"animation_rules", m_animation_rules, py::meth_varargs, "animation_rules() -> [(who, activity, sequences), ...]."},
    {"activity_id", m_activity_id, py::meth_varargs, "activity_id(name) -> the activity's number, or None."},
    {"activity_name", m_activity_name, py::meth_varargs, "activity_name(number) -> the activity's name, or None."},
    {"add_model_animations", m_add_model_animations, py::meth_varargs, "add_model_animations(target, anim_mdl, replace=0) -> 1, or 0 if not available on this build. Adds the animation model's sequences to the target model (or every model including it) at its next load."},
    {"model_animations", m_model_animations, py::meth_varargs, "model_animations([text]) -> [(target, file, 'add' or 'replace', who, [models it was added to]), ...]."},
    {nullptr, nullptr, 0, nullptr},
};
}

void install_animation_python(const py::Api& a, void (*logf)(const char*)) {
    api = &a;
    animation_remove_owner(python_owner); // the previous Python start's rules
    model_anims_remove_owner(python_owner); // and its model animations (scripts register them again)
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf) logf("animation: the blse module is missing; the animation functions are not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf) logf("animation: a blse function could not be added"); }
        py::decref(fn);
    }
}
}
