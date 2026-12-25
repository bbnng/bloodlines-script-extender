// In-game computer terminals' Python side: see terminal_python.h.
#include "terminal_python.h"
#include "terminal.h"
#include "input.h"
#include "python_module.h"
#include "split_link.h"
#include <string>
#include <vector>

namespace blse {
namespace {
const py::Api* api = nullptr;

py::Object* none() { py::incref(api->None); return api->None; }
py::Object* error(py::Object** type, const char* message) { api->ErrSetString(*type, message); return nullptr; }

bool put_string(py::Object* d, const char* key, const char* value) {
    py::Object* v = api->StringFromString(value ? value : "");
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

py::Object* m_terminal_state(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":terminal_state")) return nullptr;
    BLSE_TerminalState st = {};
    st.struct_size = sizeof(st);
    bool ok = false;
    try { ok = read_terminal_state(st); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (!ok) return none();
    py::Object* d = api->DictNew();
    if (!d) return nullptr;
    bool built = false;
    try {
        built = put_int(d, "open", st.open) &&
                put_int(d, "awaiting_input", st.awaiting_input) &&
                put_string(d, "input", st.input) &&
                put_int(d, "caret", st.caret) &&
                put_int(d, "max_input", st.max_input) &&
                put_int(d, "columns", st.columns) &&
                put_int(d, "rows", st.rows) &&
                put_int(d, "cursor_col", st.cursor_col) &&
                put_int(d, "cursor_row", st.cursor_row) &&
                put_int(d, "prompt_col", st.prompt_col) &&
                put_int(d, "hack_flags", static_cast<long>(st.hack_flags)) &&
                put_int(d, "allow_dir_keys", st.allow_dir_keys) &&
                put_string(d, "mode", st.mode) &&
                put_string(d, "subdir", st.subdir) &&
                put_int(d, "entity", st.entity_handle == BLSE_NO_ENTITY ? -1L : static_cast<long>(st.entity_handle)) &&
                put_string(d, "entity_name", st.entity_name);
    } catch (...) { built = false; }
    if (!built) { py::decref(d); return nullptr; }
    return d;
}

py::Object* m_terminal_input(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":terminal_input")) return nullptr;
    BLSE_TerminalState st = {};
    st.struct_size = sizeof(st);
    bool ok = false;
    try { ok = read_terminal_state(st); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (!ok || !st.open) return none();
    return api->StringFromString(st.input);
}

py::Object* m_terminal_set_input(py::Object*, py::Object* args) {
    const char* text = nullptr;
    int caret = -1;
    if (!api->ArgParseTuple(args, "s|i:terminal_set_input", &text, &caret)) return nullptr;
    bool ok = false;
    try { ok = set_terminal_input(text, caret); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    return api->IntFromLong(ok ? 1 : 0);
}

py::Object* m_terminal_screen(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":terminal_screen")) return nullptr;
    std::vector<std::string> lines;
    bool ok = false;
    try { ok = read_terminal_screen(lines); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (!ok) return none();
    py::Object* list = api->ListNew(0);
    if (!list) return nullptr;
    try {
        for (const auto& line : lines) {
            py::Object* s = api->StringFromStringAndSize(line.data(), static_cast<int>(line.size()));
            const bool appended = s && api->ListAppend(list, s) == 0;
            py::decref(s);
            if (!appended) { py::decref(list); return nullptr; }
        }
    } catch (...) { py::decref(list); return error(api->ExcRuntimeError, "out of memory"); }
    return list;
}

py::Object* m_terminal_commands(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":terminal_commands")) return nullptr;
    std::vector<TerminalCommand> cmds;
    bool ok = false;
    try { ok = read_terminal_commands(cmds); } catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    if (!ok) return none();
    py::Object* list = api->ListNew(0);
    if (!list) return nullptr;
    try {
        for (const auto& c : cmds) {
            py::Object* tup = api->BuildValue("(sss)", c.command.c_str(), c.kind.c_str(), c.label.c_str());
            const bool appended = tup && api->ListAppend(list, tup) == 0;
            py::decref(tup);
            if (!appended) { py::decref(list); return nullptr; }
        }
    } catch (...) { py::decref(list); return error(api->ExcRuntimeError, "out of memory"); }
    return list;
}

py::Object* m_terminal_block_key(py::Object*, py::Object* args) {
    const char* name = nullptr;
    int blocked = 1;
    if (!api->ArgParseTuple(args, "s|i:terminal_block_key", &name, &blocked)) return nullptr;
    if (split_role() != split_world && !input_available() && !input_pending()) return error(api->ExcRuntimeError, "input hooks are not available on this build");
    const int key = key_from_name(name);
    if (key < 0) return error(api->ExcValueError, "unknown key name");
    try { terminal_key_blocks().set(python_owner, key, blocked != 0); }
    catch (...) { return error(api->ExcRuntimeError, "out of memory"); }
    input_bridge_block_key(1, key, blocked != 0);
    return api->IntFromLong(1);
}

py::MethodDef methods[] = {
    {"terminal_state", m_terminal_state, py::meth_varargs,
     "terminal_state() -> dict with the active computer terminal's state ('open', 'awaiting_input', 'input', 'caret', 'max_input', 'columns', 'rows', 'cursor_col', 'cursor_row', 'prompt_col', 'hack_flags', 'allow_dir_keys', 'mode', 'subdir', 'entity', 'entity_name'), or None if unavailable."},
    {"terminal_input", m_terminal_input, py::meth_varargs,
     "terminal_input() -> the current input line of the open computer terminal (str), or None if no terminal is open."},
    {"terminal_set_input", m_terminal_set_input, py::meth_varargs,
     "terminal_set_input(text[, caret]) -> 1 or 0. Replaces the open computer terminal's input line (clamped to max_input) and places the caret (-1 = end)."},
    {"terminal_screen", m_terminal_screen, py::meth_varargs,
     "terminal_screen() -> list of visible text rows of the open computer terminal, or None if no terminal is open."},
    {"terminal_commands", m_terminal_commands, py::meth_varargs,
     "terminal_commands() -> [(command, kind, label), ...] currently accepted by the open computer terminal (never exposes passwords), or None if no terminal is open."},
    {"terminal_block_key", m_terminal_block_key, py::meth_varargs,
     "terminal_block_key(key[, blocked]) -> 1 or 0. While blocked, pressing key in an open computer terminal does not reach the terminal (blse.key_down still fires with where='menu'). Does not affect gameplay, console or other menus."},
    {nullptr, nullptr, 0, nullptr},
};
} // namespace

void install_terminal_python(const py::Api& a, void (*logf)(const char*)) {
    api = &a;
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf) logf("terminal: the blse module is missing; its functions are not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) {
            a.ErrClear();
            if (logf) logf("terminal: a blse function could not be added");
        }
        py::decref(fn);
    }
}
} // namespace blse
