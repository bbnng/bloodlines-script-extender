// The mod file layer's Python side: see mod_files_python.h. Kept apart from python_module.cpp: the
// functions are added to the `blse` module after it is installed.
#include "mod_files_python.h"
#include "mod_files.h"
#include "python_module.h"
#include "script_loader.h"
#include "split_link.h"
#include <windows.h>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
namespace blse {
namespace {
constexpr int py_file_input = 257;
const py::Api* api = nullptr;
void (*log_fn)(const char*) = nullptr;

// Python callables given to the filters. Never released: after an engine restart they belong to the
// discarded Python state (as python_module.cpp does with its subscriptions).
struct Callable { py::Object* fn; };
std::vector<std::unique_ptr<Callable>> callables;

std::string ansi(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    s.resize(static_cast<std::size_t>(n - 1));
    return s;
}
py::Object* none() { py::incref(api->None); return api->None; }
py::Object* fail(const char* message) { api->ErrSetString(*api->ExcRuntimeError, message); return nullptr; }
py::Object* type_error(const char* message) { api->ErrSetString(*api->ExcTypeError, message); return nullptr; }
py::Object* str(const std::string& s) { return api->StringFromStringAndSize(s.data(), static_cast<int>(s.size())); }
py::Object* append(py::Object* list, py::Object* item) {
    if (!item) { py::decref(list); return nullptr; }
    const int r = api->ListAppend(list, item);
    py::decref(item);
    if (r != 0) { py::decref(list); return nullptr; }
    return list;
}
bool is_string(py::Object* o) { return o && o->type == api->StringType; }
bool string_of(py::Object* o, std::string& out) {
    char* p = nullptr;
    int n = 0;
    if (!is_string(o) || api->StringAsStringAndSize(o, &p, &n) != 0) return false;
    out.assign(p, static_cast<std::size_t>(n));
    return true;
}
// Calls fn(a, data); a string result replaces `data`. Errors print their traceback and change nothing.
bool call_filter(py::Object* fn, const char* a, std::string& data) {
    if (!api || !fn) return false;
    py::Object* args = api->BuildValue("(ss#)", a, data.data(), static_cast<int>(data.size()));
    if (!args) { api->ErrPrint(); return false; }
    py::Object* r = api->CallObjectWithKeywords(fn, args, nullptr);
    py::decref(args);
    if (!r) { api->ErrPrint(); return false; }
    std::string out;
    const bool changed = r != api->None && string_of(r, out);
    if (r != api->None && !changed && log_fn) log_fn("[python] a file or map filter returned something other than a string or None (ignored)");
    py::decref(r);
    if (changed) data.swap(out);
    return changed;
}
bool file_filter(void* user, const char* path, std::string& data) { return call_filter(static_cast<Callable*>(user)->fn, path, data); }
bool map_filter(void* user, const char* map, std::string& entities) { return call_filter(static_cast<Callable*>(user)->fn, map, entities); }
Callable* keep(py::Object* fn) {
    auto c = std::make_unique<Callable>(Callable{fn});
    Callable* raw = c.get();
    callables.push_back(std::move(c));
    py::incref(fn);
    return raw;
}
// The last keep() when the filter was not added after all: the reference is given back.
void unkeep(Callable* c) {
    if (callables.empty() || callables.back().get() != c) return;
    py::decref(c->fn);
    callables.pop_back();
}

py::Object* m_mods(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":mods")) return nullptr;
    py::Object* list = api->ListNew(0);
    for (const auto& m : mod_list()) {
        const std::string dir = m.dir_ansi.empty() ? ansi(m.dir) : m.dir_ansi;
        if (!list || !(list = append(list, api->BuildValue("(s#s#)", m.name.data(), static_cast<int>(m.name.size()), dir.data(), static_cast<int>(dir.size()))))) return nullptr;
    }
    return list;
}
py::Object* m_mod_file(py::Object*, py::Object* args) {
    const char* path = nullptr;
    if (!api->ArgParseTuple(args, "s:mod_file", &path)) return nullptr;
    const std::string owner = mod_file_owner(path);
    return owner.empty() ? none() : str(owner);
}
py::Object* m_mod_conflicts(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":mod_conflicts")) return nullptr;
    py::Object* list = api->ListNew(0);
    for (const auto& c : mod_conflicts())
        if (!list || !(list = append(list, str(c)))) return nullptr;
    return list;
}
py::Object* m_mod_info(py::Object*, py::Object* args) {
    const char* folder = nullptr;
    if (!api->ArgParseTuple(args, "s:mod_info", &folder)) return nullptr;
    std::vector<std::pair<std::string, std::string>> fields;
    if (!mod_info(folder, fields)) return none();
    py::Object* d = api->DictNew();
    if (!d) return nullptr;
    for (const auto& f : fields) {
        py::Object* v = (f.first == "position" || f.first == "loaded") ? api->IntFromLong(std::atol(f.second.c_str())) : str(f.second);
        if (!v || api->DictSetItemString(d, f.first.c_str(), v) != 0) { py::decref(v); py::decref(d); return nullptr; }
        py::decref(v);
    }
    return d;
}
py::Object* m_provide_file(py::Object*, py::Object* args) {
    const char* path = nullptr;
    py::Object* data = nullptr;
    if (!api->ArgParseTuple(args, "sO:provide_file", &path, &data)) return nullptr;
    if (data == api->None) {
        mod_provide_file(path, nullptr, 0);
        return api->IntFromLong(1);
    }
    std::string bytes;
    if (!string_of(data, bytes)) return type_error("provide_file(path, data): data must be a string or None");
    if (!mod_provide_file(path, bytes.data(), bytes.size()))
        return fail("provide_file: the path is not a game path (relative, no '..', not under save/ or python/), or the file system cannot be hooked in this game build");
    return api->IntFromLong(1);
}
py::Object* m_add_file_filter(py::Object*, py::Object* args) {
    const char* path = nullptr;
    py::Object* fn = nullptr;
    if (!api->ArgParseTuple(args, "sO:add_file_filter", &path, &fn)) return nullptr;
    if (!api->CallableCheck(fn)) return type_error("add_file_filter(path, function): function must be callable");
    Callable* c = keep(fn);
    if (!mod_add_file_filter(python_owner, path, file_filter, c)) {
        unkeep(c);
        return fail("add_file_filter: the path is not a game path, or the file system cannot be hooked in this game build");
    }
    return api->IntFromLong(1);
}
py::Object* m_add_map_filter(py::Object*, py::Object* args) {
    py::Object* fn = nullptr;
    if (!api->ArgParseTuple(args, "O:add_map_filter", &fn)) return nullptr;
    if (!api->CallableCheck(fn)) return type_error("add_map_filter(function): function must be callable");
    Callable* c = keep(fn);
    if (!mod_add_map_filter(python_owner, map_filter, c)) { unkeep(c); return fail("add_map_filter: out of memory"); }
    return api->IntFromLong(1);
}
py::MethodDef methods[] = {
    {"mods", m_mods, py::meth_varargs, "mods() -> [(name, folder), ...]: the mod folders in load order (a later one wins)."},
    {"mod_file", m_mod_file, py::meth_varargs, "mod_file(path) -> the name of the mod providing this game file, '(merged)', '(provided)' or None."},
    {"mod_conflicts", m_mod_conflicts, py::meth_varargs, "mod_conflicts() -> ['path: modA < modB', ...]: files, dlg lines and merge keys several mods change (the last one wins)."},
    {"mod_info", m_mod_info, py::meth_varargs, "mod_info(folder) -> {'name', 'version', 'author', 'description', 'requires', 'requires_blse', 'position', 'loaded', 'reason', 'folder'} or None."},
    {"provide_file", m_provide_file, py::meth_varargs, "provide_file(path, data) -> 1. The game reads data as this file from now on (None removes it)."},
    {"add_file_filter", m_add_file_filter, py::meth_varargs, "add_file_filter(path, function) -> 1. function(path, data) returns the changed data or None; path may contain * and ?."},
    {"add_map_filter", m_add_map_filter, py::meth_varargs, "add_map_filter(function) -> 1. function(map, entities) returns the changed entity text or None (fresh map loads only)."},
    {nullptr, nullptr, 0, nullptr},
};

std::string python_literal(const std::string& s) {
    std::string r = "'";
    for (char c : s) {
        if (c == '\\') r += '/';
        else if (c == '\'') r += "\\'";
        else r += c;
    }
    return r + "'";
}
void run(py::Object* globals, const std::string& code, const char* what) {
    py::Object* r = api->RunString(code.c_str(), py_file_input, globals, globals);
    if (r) { py::decref(r); return; }
    api->ErrPrint();
    if (log_fn) { std::string l = std::string("mods: ") + what + " failed (see the console)"; log_fn(l.c_str()); }
}
}

void install_mod_files_python(const py::Api& a, void (*logf)(const char*)) {
    api = &a;
    log_fn = logf;
    mod_remove_filters(python_owner); // the previous Python start's filters
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf) logf("mods: the blse module is missing; the mod functions are not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf) logf("mods: a blse function could not be added"); }
        py::decref(fn);
    }
    const std::vector<std::wstring> dirs = mod_python_dirs(); // highest priority first
    if (!dirs.empty()) {
        // Inserted at the front, lowest priority first, so the highest ends up first. The loader's
        // "Delete Paths" trims sys.path from the end, so these stay across level changes.
        // Run in __main__ (the blse module's dict has no __builtins__, so `import` fails there),
        // inside a function so that no name is left behind.
        py::Object* main = a.ImportAddModule("__main__"); // borrowed
        py::Object* main_globals = main ? a.ModuleGetDict(main) : nullptr;
        std::string code = "def _blse_mod_paths(dirs):\n    import sys\n    for d in dirs:\n        if d in sys.path:\n"
                           "            sys.path.remove(d)\n        sys.path.insert(0, d)\n_blse_mod_paths([";
        for (std::size_t i = dirs.size(); i-- > 0;) { code += python_literal(ansi(dirs[i])); code += ", "; }
        code += "])\ndel _blse_mod_paths\n";
        if (main_globals) run(main_globals, code, "putting the mods' python folders on sys.path");
        else a.ErrClear();
        if (logf) { char line[96]; sprintf_s(line, "mods: %u python folder(s) of mods put first on sys.path", static_cast<unsigned>(dirs.size())); logf(line); }
    }
}

void run_mod_scripts(const py::Api& a, void (*logf)(const char*)) {
    const bool screen_proc = split_role() == split_screen;
    for (const auto& entry : mod_script_dir_entries()) {
        ScriptSplitPolicy policy = ScriptSplitPolicy::run_all;
        const char* split_note = nullptr;
        if (screen_proc) {
            if (entry.split_aware == SplitAware::both) {
                policy = ScriptSplitPolicy::run_all;
                split_note = "split_aware = both";
            } else if (entry.split_aware == SplitAware::world_only) {
                policy = ScriptSplitPolicy::skip_all;
                split_note = "split_aware = world";
            } else if (directory_has_split_aware_script(entry.dir)) {
                policy = ScriptSplitPolicy::run_all;
                split_note = "split-aware script detected";
            } else {
                policy = ScriptSplitPolicy::skip_all;
                split_note = "runs in the world process; set split_aware = 1 in mod.ini to run in both";
            }
        }
        const ScriptRun r = run_scripts(a, entry.dir, logf, policy);
        if (logf && (r.run || r.failed || r.skipped)) {
            char line[680];
            if (policy == ScriptSplitPolicy::skip_all) {
                sprintf_s(line, "mods: %.80s: %u script(s) skipped in the game window's process (%s)",
                          entry.mod.c_str(), r.skipped, split_note ? split_note : "");
            } else if (split_note) {
                sprintf_s(line, "mods: %.400ls: %u script(s) run, %u failed, %u skipped (%s)",
                          entry.dir.c_str(), r.run, r.failed, r.skipped, split_note);
            } else {
                sprintf_s(line, "mods: %.400ls: %u script(s) run, %u failed, %u skipped",
                          entry.dir.c_str(), r.run, r.failed, r.skipped);
            }
            logf(line);
        }
    }
}
}
