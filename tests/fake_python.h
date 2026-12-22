// A tiny fake of the Python 2.1 C API, sufficient for PythonModule. It tracks every object it
// creates so tests can detect leaked or over-released references.
#ifndef BLSE_FAKE_PYTHON_H
#define BLSE_FAKE_PYTHON_H
#include "python_api.h"
#include <cstdarg>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace fake {
using blse::py::Object;
enum Kind { k_none, k_str, k_int, k_tuple, k_func, k_module, k_exc, k_dict, k_g, k_float };
struct Obj : Object {
    Kind kind;
    std::string s;
    long i = 0;
    double f = 0.0;
    std::vector<Object*> items;
    std::map<std::string, Object*> dict; // k_dict values / k_g attributes (owned references)
    std::function<Object*(Object* args)> fn;
};
inline int live = 0;
inline int deallocs = 0;
inline void __cdecl dealloc(Object* o) {
    auto* f = static_cast<Obj*>(o);
    for (auto* item : f->items) blse::py::decref(item);
    for (auto& entry : f->dict) blse::py::decref(entry.second);
    ++deallocs; --live; delete f;
}
inline blse::py::Type type = {{1, nullptr}, 0, "fake", 0, 0, dealloc};
inline blse::py::Type dict_type = {{1, nullptr}, 0, "dict", 0, 0, dealloc};
inline blse::py::Type str_type = {{1, nullptr}, 0, "str", 0, 0, dealloc};
inline blse::py::Type int_type = {{1, nullptr}, 0, "int", 0, 0, dealloc};
inline blse::py::Type float_type = {{1, nullptr}, 0, "float", 0, 0, dealloc};
inline blse::py::Type long_type = {{1, nullptr}, 0, "long", 0, 0, dealloc};
inline blse::py::Type list_type = {{1, nullptr}, 0, "list", 0, 0, dealloc};
inline blse::py::Type tuple_type = {{1, nullptr}, 0, "tuple", 0, 0, dealloc};
inline Obj none_obj = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_none; return o; }();
inline Obj exc_type_error = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_exc; o.s = "TypeError"; return o; }();
inline Obj exc_value_error = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_exc; o.s = "ValueError"; return o; }();
inline Obj exc_runtime_error = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_exc; o.s = "RuntimeError"; return o; }();
inline Obj exc_system_exit = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_exc; o.s = "SystemExit"; return o; }();
inline Obj module_obj = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_module; return o; }();
inline Object* p_type_error = &exc_type_error;
inline Object* p_value_error = &exc_value_error;
inline Object* p_runtime_error = &exc_runtime_error;
inline Object* p_system_exit = &exc_system_exit;

inline Obj* make(Kind kind) { auto* o = new Obj; o->refcnt = 1; o->type = &type; o->kind = kind; ++live; return o; }
inline Object* str(const std::string& s) { auto* o = make(k_str); o->type = &str_type; o->s = s; return o; }
inline Obj* new_dict() { auto* o = make(k_dict); o->type = &dict_type; return o; }
inline Object* integer(long v) { auto* o = make(k_int); o->type = &int_type; o->i = v; return o; }
inline Object* real(double v) { auto* o = make(k_float); o->type = &float_type; o->f = v; return o; }
// A Python long: `i` holds its value; `f` = 1 makes LongAsLong overflow.
inline Object* long_int(long v, bool overflow = false) { auto* o = make(k_int); o->type = &long_type; o->i = v; o->f = overflow ? 1 : 0; return o; }
inline Object* tuple(std::vector<Object*> items) { auto* o = make(k_tuple); o->type = &tuple_type; o->items = std::move(items); return o; } // steals refs
inline Object* list(std::vector<Object*> items) { auto* o = make(k_tuple); o->type = &list_type; o->s = "list"; o->items = std::move(items); return o; } // steals refs
inline Object* func(std::function<Object*(Object*)> fn) { auto* o = make(k_func); o->fn = std::move(fn); return o; }
inline Obj* as(Object* o) { return static_cast<Obj*>(o); }

// Interpreter state
inline int initialized = 1;
inline Object* error = nullptr;
inline std::string error_message;
inline int printed = 0;
inline std::map<std::string, Object*> modules;
inline blse::py::MethodDef* methods = nullptr;
inline int fail_init = 0;

inline int __cdecl IsInitialized() { return initialized; }
inline const char* __cdecl GetVersion() { return "2.1.2 (fake)"; }
inline Object* __cdecl InitModule4(const char* name, blse::py::MethodDef* m, const char*, Object*, int api) {
    if (api != 1010) return nullptr;
    modules[name] = &module_obj;
    if (fail_init) { error = p_runtime_error; return nullptr; }
    methods = m;
    return &module_obj;
}
inline Obj modules_dict = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_module; return o; }();
inline Object* __cdecl ImportGetModuleDict() { return &modules_dict; }
inline Object* __cdecl DictGetItemString(Object* d, const char* k) {
    if (d == &modules_dict) { auto it = modules.find(k); return it == modules.end() ? nullptr : it->second; }
    auto& m = as(d)->dict; auto it = m.find(k); return it == m.end() ? nullptr : it->second;
}
inline Object* __cdecl DictGetItem(Object* d, Object* k) {
    if (!k || as(k)->kind != k_str) return nullptr;
    return DictGetItemString(d, as(k)->s.c_str());
}
inline int __cdecl DictDelItemString(Object* d, const char* k) {
    if (d == &modules_dict) return modules.erase(k) ? 0 : -1;
    auto& m = as(d)->dict; auto it = m.find(k);
    if (it == m.end()) return -1;
    Object* v = it->second; m.erase(it); blse::py::decref(v); return 0;
}
inline int __cdecl DictSetItemString(Object* d, const char* k, Object* v) {
    auto& slot = as(d)->dict[k]; blse::py::incref(v); blse::py::decref(slot); slot = v; return 0;
}
inline Object* __cdecl DictNew() { return new_dict(); }
inline Object* __cdecl ErrOccurred() { return error; }
inline void __cdecl ErrClear() { error = nullptr; error_message.clear(); }
inline void __cdecl ErrPrint() { ++printed; ErrClear(); }
inline void __cdecl ErrSetString(Object* t, const char* m) { error = t; error_message = m; }
inline int __cdecl ErrExceptionMatches(Object* t) { return error == t; }
inline int __cdecl CallableCheck(Object* o) { return as(o)->kind == k_func; }
inline Object* __cdecl Call(Object* f, Object* args, Object*) { return as(f)->fn(args); }
inline Object* __cdecl StringFromString(const char* s) { return str(s); }
inline Object* __cdecl StringFromStringAndSize(const char* s, int n) { return str(std::string(s, static_cast<std::size_t>(n))); }
inline int __cdecl StringAsStringAndSize(Object* o, char** s, int* n) { *s = &as(o)->s[0]; *n = static_cast<int>(as(o)->s.size()); return 0; }
inline int __cdecl ObjectIsTrue(Object* o) {
    auto* f = as(o);
    switch (f->kind) { case k_none: return 0; case k_int: return f->i != 0; case k_str: return !f->s.empty(); case k_dict: return !f->dict.empty(); default: return 1; }
}

// __main__ and the game's G object. Unknown G attributes behave like `g_unknown`.
enum Unknown { raise_error, answer_none, answer_zero };
inline Obj main_obj = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_module; return o; }();
inline Obj g_obj = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_g; return o; }();
inline Obj exc_attribute_error = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_exc; o.s = "AttributeError"; return o; }();
inline bool g_exists = true;
inline bool fail_setattr = false;
inline Unknown g_unknown = raise_error;
// Modules created with ImportAddModule: owned here (items[0] is the module dict), listed in `modules`.
inline std::map<std::string, Obj*> created_modules;
inline Object* __cdecl ImportAddModule(const char* name) {
    if (!std::strcmp(name, "__main__")) return &main_obj;
    auto it = modules.find(name);
    if (it != modules.end()) return it->second;
    Obj*& m = created_modules[name];
    if (!m) { m = make(k_module); m->s = name; m->items.push_back(new_dict()); }
    modules[name] = m;
    return m;
}
inline Obj main_dict = [] { Obj o; o.refcnt = 1000000; o.type = &dict_type; o.kind = k_dict; return o; }();
inline Object* __cdecl ModuleGetDict(Object* m) {
    if (m == &main_obj) return &main_dict;
    return as(m)->kind == k_module && !as(m)->items.empty() ? as(m)->items[0] : nullptr;
}
inline Obj builtin_module = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_module; o.s = "__builtin__"; return o; }();
inline Object* __cdecl ImportImportModule(const char* name) {
    if (std::strcmp(name, "__builtin__")) { ErrSetString(p_runtime_error, "no module"); return nullptr; }
    blse::py::incref(&builtin_module); return &builtin_module;
}
// "Compiles" source: `syntax error` in it fails. Running: `raise SystemExit` / `raise` fail; otherwise
// the script's __file__ is recorded and every `name = value` line sets a str global.
inline std::vector<std::string> compiled_files, executed;
inline Object* __cdecl CompileString(const char* source, const char* filename, int start) {
    if (start != 257) return nullptr;
    compiled_files.push_back(filename);
    if (std::strstr(source, "syntax error")) { ErrSetString(p_value_error, "SyntaxError"); return nullptr; }
    auto* code = make(k_str); code->s = source; return code;
}
inline Object* __cdecl EvalCode(Object* code, Object* globals, Object*) {
    const std::string& src = as(code)->s;
    if (src.find("raise SystemExit") != std::string::npos) { ErrSetString(p_system_exit, ""); return nullptr; }
    if (src.find("raise") != std::string::npos) { ErrSetString(p_value_error, "script error"); return nullptr; }
    auto file = as(globals)->dict.find("__file__");
    executed.push_back(file == as(globals)->dict.end() ? "?" : as(file->second)->s);
    std::size_t start = 0;
    while (start < src.size()) {
        const std::size_t end = src.find('\n', start);
        const std::string line = src.substr(start, end - start);
        const std::size_t eq = line.find(" = ");
        if (eq != std::string::npos) { Object* v = str(line.substr(eq + 3)); DictSetItemString(globals, line.substr(0, eq).c_str(), v); blse::py::decref(v); }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    blse::py::incref(&none_obj); return &none_obj;
}
// PyRun_String: file input runs like EvalCode (globals `name = value`, `raise`); eval input returns
// the global of that name, or the expression text itself as a str.
inline std::vector<std::string> ran_code;
inline Object* __cdecl RunString(const char* source, int start, Object* globals, Object*) {
    ran_code.push_back(source);
    if (start == 258) {
        if (std::strstr(source, "raise")) { ErrSetString(p_value_error, "eval error"); return nullptr; }
        auto it = as(globals)->dict.find(source);
        if (it != as(globals)->dict.end()) { blse::py::incref(it->second); return it->second; }
        return str(source);
    }
    Obj* code = make(k_str); code->s = source;
    Object* r = EvalCode(code, globals, globals);
    blse::py::decref(code);
    return r;
}
inline Object* __cdecl ObjectStr(Object* o) {
    if (as(o)->kind == k_str) { blse::py::incref(o); return o; }
    if (as(o)->kind == k_int) return str(std::to_string(as(o)->i));
    return str("<object>");
}
inline void clear_created_modules() {
    for (auto& m : created_modules) { modules.erase(m.first); blse::py::decref(m.second); }
    created_modules.clear(); compiled_files.clear(); executed.clear(); ran_code.clear();
    for (auto& e : main_dict.dict) blse::py::decref(e.second);
    main_dict.dict.clear();
}
inline Object* __cdecl ObjectGetAttrString(Object* o, const char* name) {
    if (o == &main_obj && !std::strcmp(name, "G") && g_exists) { blse::py::incref(&g_obj); return &g_obj; }
    if (o == &g_obj) {
        auto it = g_obj.dict.find(name);
        if (it != g_obj.dict.end()) { blse::py::incref(it->second); return it->second; }
        if (g_unknown == answer_none) { blse::py::incref(&none_obj); return &none_obj; }
        if (g_unknown == answer_zero) return integer(0);
    }
    ErrSetString(&exc_attribute_error, name);
    return nullptr;
}
inline int __cdecl ObjectSetAttrString(Object* o, const char* name, Object* v) {
    if (o != &g_obj || fail_setattr) { ErrSetString(&exc_attribute_error, name); return -1; }
    return DictSetItemString(o, name, v);
}
inline void clear_g() { for (auto& e : g_obj.dict) blse::py::decref(e.second); g_obj.dict.clear(); }

// Supports the formats PythonModule uses: [s][O][i][f][|s#] followed by ":name".
inline int __cdecl ArgParseTuple(Object* args, const char* format, ...) {
    va_list ap; va_start(ap, format);
    auto& items = as(args)->items;
    std::size_t index = 0; bool optional = false; int ok = 1;
    for (const char* f = format; *f && *f != ':'; ++f) {
        if (*f == '|') { optional = true; continue; }
        if (index >= items.size()) { if (!optional) ok = 0; break; }
        Obj* item = as(items[index++]);
        if (*f == 's' && f[1] == '#') {
            ++f;
            if (item->kind != k_str) { ok = 0; break; }
            *va_arg(ap, const char**) = item->s.data();
            *va_arg(ap, int*) = static_cast<int>(item->s.size());
        } else if (*f == 's') {
            if (item->kind != k_str || std::strlen(item->s.c_str()) != item->s.size()) { ok = 0; break; }
            *va_arg(ap, const char**) = item->s.c_str();
        } else if (*f == 'z') {
            if (item == &none_obj) { *va_arg(ap, const char**) = nullptr; continue; }
            if (item->kind != k_str || std::strlen(item->s.c_str()) != item->s.size()) { ok = 0; break; }
            *va_arg(ap, const char**) = item->s.c_str();
        } else if (*f == 'O') {
            *va_arg(ap, Object**) = item;
        } else if (*f == 'i') {
            if (item->kind != k_int) { ok = 0; break; }
            *va_arg(ap, int*) = static_cast<int>(item->i);
        } else if (*f == 'f') { // ints and floats; strings are not accepted
            if (item->kind == k_float) *va_arg(ap, float*) = static_cast<float>(item->f);
            else if (item->kind == k_int) *va_arg(ap, float*) = static_cast<float>(item->i);
            else { ok = 0; break; }
        }
    }
    if (ok && index < items.size()) ok = 0; // too many arguments
    va_end(ap);
    if (!ok) ErrSetString(p_type_error, "bad arguments");
    return ok;
}

inline Object* __cdecl BuildValue(const char* format, ...) {
    va_list ap; va_start(ap, format);
    Object* result = nullptr;
    if (!std::strcmp(format, "i")) result = integer(va_arg(ap, int));
    else if (!std::strcmp(format, "(ssi)")) {
        const char* a = va_arg(ap, const char*);
        const char* b = va_arg(ap, const char*);
        const int c = va_arg(ap, int);
        result = tuple({str(a), str(b), integer(c)});
    }
    else if (!std::strcmp(format, "(ss)")) {
        const char* a = va_arg(ap, const char*);
        const char* b = va_arg(ap, const char*);
        result = tuple({str(a), str(b)});
    }
    else if (!std::strcmp(format, "(ii)")) {
        const int a = va_arg(ap, int);
        const int b = va_arg(ap, int);
        result = tuple({integer(a), integer(b)});
    }
    else if (!std::strcmp(format, "(dd)")) {
        const double a = va_arg(ap, double);
        const double b = va_arg(ap, double);
        result = tuple({real(a), real(b)});
    }
    else if (!std::strcmp(format, "(ss#)")) {
        const char* a = va_arg(ap, const char*);
        const char* b = va_arg(ap, const char*);
        int n = va_arg(ap, int);
        result = tuple({str(a), str(std::string(b, static_cast<std::size_t>(n)))});
    }
    else if (format[0] == '(') { // any other tuple of s, i and d
        std::vector<Object*> parts;
        for (const char* f = format + 1; *f && *f != ')'; ++f) {
            if (*f == 's') parts.push_back(str(va_arg(ap, const char*)));
            else if (*f == 'i') parts.push_back(integer(va_arg(ap, int)));
            else if (*f == 'd') parts.push_back(real(va_arg(ap, double)));
            else if (*f == 'z') { const char* z = va_arg(ap, const char*); parts.push_back(z ? str(z) : (blse::py::incref(&none_obj), &none_obj)); }
        }
        result = tuple(parts);
    }
    va_end(ap);
    return result;
}

// Native functions: PyCFunction objects call method(self, args); they own a reference to self.
inline Obj exc_overflow_error = [] { Obj o; o.refcnt = 1000000; o.type = &type; o.kind = k_exc; o.s = "OverflowError"; return o; }();
inline Object* __cdecl CFunctionNew(blse::py::MethodDef* def, Object* self) {
    blse::py::incref(self);
    Obj* o = make(k_func);
    o->items.push_back(self);
    o->s = def->name;
    o->fn = [def, self](Object* args) { return def->method(self, args); };
    return o;
}
inline Object* __cdecl ListNew(int n) { auto* o = make(k_tuple); o->type = &list_type; o->s = "list"; for (int i = 0; i < n; ++i) { blse::py::incref(&none_obj); o->items.push_back(&none_obj); } return o; }
inline int __cdecl ListAppend(Object* l, Object* v) { blse::py::incref(v); as(l)->items.push_back(v); return 0; }
inline int __cdecl ListSize(Object* l) { return static_cast<int>(as(l)->items.size()); }
inline Object* __cdecl ListGetItem(Object* l, int i) { return i >= 0 && i < ListSize(l) ? as(l)->items[static_cast<std::size_t>(i)] : nullptr; }
// Dicts: std::map order (the real one's order is arbitrary too).
inline int __cdecl DictNext(Object* d, int* pos, Object** key, Object** value) {
    auto& m = as(d)->dict;
    if (*pos < 0 || *pos >= static_cast<int>(m.size())) return 0;
    auto it = m.begin();
    std::advance(it, *pos);
    static std::vector<Object*> keys; // the fake's dict keys are std::strings: give out string objects kept here
    keys.push_back(str(it->first));
    *key = keys.back();
    *value = it->second;
    ++*pos;
    return 1;
}
inline int __cdecl TupleSize(Object* t) { return static_cast<int>(as(t)->items.size()); }
inline Object* __cdecl TupleGetItem(Object* t, int i) { return i >= 0 && i < TupleSize(t) ? as(t)->items[static_cast<std::size_t>(i)] : nullptr; }
inline long __cdecl IntAsLong(Object* o) { return as(o)->i; }
inline Object* __cdecl IntFromLong(long v) { return integer(v); }
inline double __cdecl FloatAsDouble(Object* o) { return as(o)->f; }
inline Object* __cdecl FloatFromDouble(double v) { return real(v); }
inline long __cdecl LongAsLong(Object* o) { if (as(o)->f != 0) { ErrSetString(&exc_overflow_error, "long too big"); return -1; } return as(o)->i; }

inline blse::py::Api api() {
    blse::py::Api a = {};
    a.IsInitialized = IsInitialized; a.GetVersion = GetVersion; a.InitModule4 = InitModule4;
    a.ImportGetModuleDict = ImportGetModuleDict; a.DictGetItemString = DictGetItemString;
    a.DictDelItemString = DictDelItemString; a.ErrOccurred = ErrOccurred; a.ErrClear = ErrClear;
    a.ErrPrint = ErrPrint; a.ErrSetString = ErrSetString; a.ErrExceptionMatches = ErrExceptionMatches;
    a.ArgParseTuple = ArgParseTuple; a.BuildValue = BuildValue; a.StringFromString = StringFromString;
    a.CallableCheck = CallableCheck; a.CallObjectWithKeywords = Call;
    a.ImportAddModule = ImportAddModule; a.ObjectGetAttrString = ObjectGetAttrString;
    a.ObjectSetAttrString = ObjectSetAttrString; a.ObjectIsTrue = ObjectIsTrue; a.DictNew = DictNew;
    a.DictSetItemString = DictSetItemString; a.StringFromStringAndSize = StringFromStringAndSize;
    a.StringAsStringAndSize = StringAsStringAndSize; a.DictType = &dict_type; a.StringType = &str_type;
    a.ModuleGetDict = ModuleGetDict; a.CompileString = CompileString; a.EvalCode = EvalCode;
    a.ImportImportModule = ImportImportModule; a.RunString = RunString; a.ObjectStr = ObjectStr;
    a.ExcTypeError = &p_type_error; a.ExcValueError = &p_value_error; a.ExcRuntimeError = &p_runtime_error;
    a.ExcSystemExit = &p_system_exit; a.None = &none_obj;
    a.CFunctionNew = CFunctionNew; a.TupleSize = TupleSize; a.TupleGetItem = TupleGetItem;
    a.IntAsLong = IntAsLong; a.IntFromLong = IntFromLong; a.FloatAsDouble = FloatAsDouble;
    a.FloatFromDouble = FloatFromDouble; a.LongAsLong = LongAsLong; a.ListNew = ListNew; a.ListAppend = ListAppend;
    a.IntType = &int_type; a.FloatType = &float_type; a.LongType = &long_type;
    a.ListSize = ListSize; a.ListGetItem = ListGetItem; a.DictNext = DictNext; a.ListType = &list_type; a.TupleType = &tuple_type;
    return a;
}

// Calls blse.<name>(*args); takes ownership of args.
inline Object* call(const char* name, std::vector<Object*> args) {
    Object* t = tuple(std::move(args));
    Object* result = nullptr;
    for (auto* m = methods; m && m->name; ++m)
        if (!std::strcmp(m->name, name)) { result = m->method(nullptr, t); break; }
    blse::py::decref(t);
    return result;
}

inline void reset() { clear_g(); clear_created_modules(); g_exists = true; fail_setattr = false; g_unknown = raise_error; error = nullptr; error_message.clear(); printed = 0; modules.clear(); methods = nullptr; fail_init = 0; initialized = 1; }
}
#endif
