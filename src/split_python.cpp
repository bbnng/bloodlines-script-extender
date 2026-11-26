// Memory Expansion's process split for Python: see split_python.h.
#include "split_python.h"
#include "message_bus.h"
#include "split_link.h"
#include <string>
namespace blse {
namespace {
const py::Api* api = nullptr;

py::Object* m_split_role(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":split_role")) return nullptr;
    return api->IntFromLong(split_role());
}

py::Object* m_split_linked(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":split_linked")) return nullptr;
    return api->IntFromLong(split_linked() ? 1 : 0);
}

py::Object* m_split_send(py::Object*, py::Object* args) {
    const char* topic = nullptr;
    char* data = nullptr;
    int size = 0;
    if (!api->ArgParseTuple(args, "s|s#:split_send", &topic, &data, &size)) return nullptr;
    if (!valid_topic(topic) || reserved_topic(topic)) {
        api->ErrSetString(*api->ExcValueError, "split_send: the topic must be 1 to 128 characters and not start with 'blse.'");
        return nullptr;
    }
    bool sent = false;
    try { sent = split_send(topic, data, data && size > 0 ? static_cast<std::size_t>(size) : 0); } catch (...) {}
    return api->IntFromLong(sent ? 1 : 0);
}

py::MethodDef methods[] = {
    {"split_role", m_split_role, py::meth_varargs, "split_role() -> 0 one process (single player), 1 the world's process of Memory Expansion's process split, 2 the game window's process."},
    {"split_linked", m_split_linked, py::meth_varargs, "split_linked() -> 1 while the other process of the split is connected."},
    {"split_send", m_split_send, py::meth_varargs, "split_send(topic[, data]) -> 1 or 0. Sends data (a string) to the other process of the split: its blse.subscribe(topic, ...) handlers get it at its next frame. 0 when not linked."},
    {nullptr, nullptr, 0, nullptr},
};
}

void install_split_python(const py::Api& a, void (*logf)(const char*)) {
    api = &a;
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf) logf("split link: the blse module is missing; split_role, split_linked and split_send are not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf) logf("split link: a blse function could not be added"); }
        py::decref(fn);
    }
}
}
