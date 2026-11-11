// New item classes' Python side: see item_classes_python.h.
#include "item_classes_python.h"
#include "item_classes.h"
#include "python_module.h"
#include <cstdlib>
#include <string>
namespace blse {
namespace {
const py::Api* api = nullptr;

py::Object* none() { py::incref(api->None); return api->None; }
py::Object* error(py::Object** type, const char* message) { api->ErrSetString(*type, message); return nullptr; }

py::Object* m_add_item_class(py::Object*, py::Object* args) {
    const char* classname = nullptr;
    const char* tmpl = nullptr;
    if (!api->ArgParseTuple(args, "ss:add_item_class", &classname, &tmpl)) return nullptr;
    int r = 0;
    std::string why;
    try { r = add_item_class(python_owner, classname, tmpl, "python", &why); }
    catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (r == 0) return error(api->ExcValueError, ("add_item_class: " + why).c_str());
    return api->IntFromLong(r > 0 ? 1 : 0);
}

py::Object* m_item_class_template(py::Object*, py::Object* args) {
    const char* classname = nullptr;
    if (!api->ArgParseTuple(args, "s:item_class_template", &classname)) return nullptr;
    std::string t;
    try { t = item_class_template(classname); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    return t.empty() ? none() : api->StringFromString(t.c_str());
}

py::Object* m_added_item_classes(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":added_item_classes")) return nullptr;
    py::Object* out = api->ListNew(0);
    if (!out) return nullptr;
    try {
        // "classname<TAB>template<TAB>who<TAB>created" lines.
        const std::string report = item_classes_report();
        std::size_t at = 0;
        while (at < report.size()) {
            const std::size_t end = report.find('\n', at);
            const std::string line = report.substr(at, end - at);
            at = end == std::string::npos ? report.size() : end + 1;
            std::string f[4];
            std::size_t from = 0;
            for (int i = 0; i < 4; ++i) {
                const std::size_t tab = i < 3 ? line.find('\t', from) : std::string::npos;
                f[i] = line.substr(from, tab == std::string::npos ? std::string::npos : tab - from);
                if (tab == std::string::npos) break;
                from = tab + 1;
            }
            py::Object* item = api->BuildValue("(sssi)", f[0].c_str(), f[1].c_str(), f[2].c_str(), std::atoi(f[3].c_str()));
            if (!item || api->ListAppend(out, item) != 0) { py::decref(item); py::decref(out); return nullptr; }
            py::decref(item);
        }
    } catch (...) { py::decref(out); return error(api->ExcRuntimeError, "out of memory"); }
    return out;
}

py::MethodDef methods[] = {
    {"add_item_class", m_add_item_class, py::meth_varargs, "add_item_class(classname, template) -> 1, or 0 if not available on this build. A new item class that behaves like the template item and reads vdata/items/<classname>.txt."},
    {"item_class_template", m_item_class_template, py::meth_varargs, "item_class_template(classname) -> the template of a class added with add_item_class, or None."},
    {"added_item_classes", m_added_item_classes, py::meth_varargs, "added_item_classes() -> [(classname, template, who, created), ...]."},
    {nullptr, nullptr, 0, nullptr},
};
}

void install_item_classes_python(const py::Api& a, void (*logf)(const char*)) {
    api = &a;
    item_classes_remove_owner(python_owner); // the previous Python start's classes (scripts register them again)
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf) logf("item classes: the blse module is missing; its functions are not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf) logf("item classes: a blse function could not be added"); }
        py::decref(fn);
    }
}
}
