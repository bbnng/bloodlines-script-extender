// Python functions for mods' conversations (dialog_content.h).
// The low-level functions take .dlg text; a small Python helper (installed with the module) adds
// the friendly forms: rows as tuples, conditions and actions as Python callables.
#include "dialog_content.h"
#include "game_entities.h"
#include "python_module.h"
#include <cstring>
namespace blse {
namespace {
// Python 2.1: no nested scopes (default arguments instead), no True/False, no generators.
const char content_helper[] =
    "def _blse_content_install():\n"
    "    import blse, __main__\n"
    "    fns = []\n"
    "    def call(n, fns=fns):\n"
    "        import __main__\n"
    "        d = __main__.__dict__\n"
    "        if fns[n](d.get('pc'), d.get('npc')):\n"
    "            return 1\n"
    "        return 0\n"
    "    __main__.__dict__['_blse_dlg'] = call\n"
    "    def code(x, fns=fns):\n"
    "        if x is None:\n"
    "            return ''\n"
    "        if callable(x):\n"
    "            for i in range(len(fns)):\n" // the same function registered again (e.g. at every level load): one entry
    "                if fns[i] is x:\n"
    "                    return '_blse_dlg(%d)' % i\n"
    "            fns.append(x)\n"
    "            return '_blse_dlg(%d)' % (len(fns) - 1)\n"
    "        return str(x)\n"
    "    def col(t):\n" // string methods: the `string` module is not on sys.path when scripts run
    "        t = str(t).replace('{', '(').replace('}', ')')\n"
    "        return t.replace('\\r', ' ').replace('\\n', ' ')\n"
    "    def row(r, number=None, code=code, col=col):\n"
    "        r = tuple(r)\n"
    "        if number is None:\n"
    "            number, r = r[0], r[1:]\n"
    "        text, nxt = r[0], r[1]\n"
    "        cond = code(len(r) > 2 and r[2] or None)\n"
    "        act = code(len(r) > 3 and r[3] or None)\n"
    "        female = len(r) > 4 and r[4] or text\n"
    "        if nxt == '#' or nxt is None:\n"
    "            nxt, malk, cond, act = '#', '', act, ''\n" // an NPC line: the game runs column 4 when it is shown
    "        else:\n"
    "            nxt, malk = str(int(nxt)), len(r) > 5 and r[5] or text\n"
    "        return '{ %d }{ %s }{ %s }{ %s }{ %s }{ %s }{ }{ }{ }{ }{ }{ }{ %s }' % (int(number), col(text), col(female), nxt, col(cond), col(act), col(malk))\n"
    "    def rows(lines, row=row):\n"
    "        if type(lines) == type(''):\n"
    "            return lines\n"
    "        out = []\n"
    "        for r in lines:\n"
    "            out.append(row(r))\n"
    "        return '\\n'.join(out)\n"
    "    def add_dialog(name, lines, rows=rows):\n"
    "        'add_dialog(name, rows) -> 1. A whole conversation under a new name (mymod/guard.dlg). rows: a list of (line, text, next[, condition[, action[, female_text[, malkavian_text]]]]), or .dlg text.'\n"
    "        import blse\n"
    "        return blse._add_dialog(name, rows(lines))\n"
    "    def extend_dialog(name, lines, rows=rows):\n"
    "        'extend_dialog(file, rows) -> 1. Adds rows, numbered from 10000 on, to an existing conversation. rows: as in add_dialog.'\n"
    "        import blse\n"
    "        return blse._extend_dialog(name, rows(lines))\n"
    "    def add_dialog_reply(name, npc_line, reply, first=0, row=row):\n"
    "        'add_dialog_reply(file, npc_line, reply[, first]) -> 1. A reply (text, next[, condition[, action[, female_text[, malkavian_text]]]]) offered under an NPC line; first=1 puts it first.'\n"
    "        import blse\n"
    "        if type(reply) != type(''):\n"
    "            reply = row(reply, 1)\n"
    "        return blse._add_dialog_reply(name, npc_line, reply, first)\n"
    "    blse.add_dialog = add_dialog\n"
    "    blse.extend_dialog = extend_dialog\n"
    "    blse.add_dialog_reply = add_dialog_reply\n"
    "_blse_content_install()\n"
    "del _blse_content_install\n";

}

void PythonModule::install_content_helper() {
    if (!run_exec(content_helper)) log_("Python: blse.add_dialog / extend_dialog / add_dialog_reply are unavailable");
}

py::Object* PythonModule::m_add_dialog(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *name = nullptr, *rows = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss:add_dialog", &name, &rows)) return nullptr;
    try {
        std::string error;
        if (!dialog_content().define(python_owner, name, rows, error)) return self->fail(self->api_.ExcValueError, error.c_str());
        return self->integer(1);
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_extend_dialog(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *file = nullptr, *rows = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss:extend_dialog", &file, &rows)) return nullptr;
    try {
        std::string error;
        if (!dialog_content().extend(python_owner, file, rows, error)) return self->fail(self->api_.ExcValueError, error.c_str());
        return self->integer(1);
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_add_dialog_reply(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *file = nullptr, *row = nullptr;
    int line = 0, first = 0;
    if (!self || !self->api_.ArgParseTuple(args, "sis|i:add_dialog_reply", &file, &line, &row, &first)) return nullptr;
    try {
        std::string error;
        if (!dialog_content().add_reply(python_owner, file, line, row, first != 0, error)) return self->fail(self->api_.ExcValueError, error.c_str());
        return self->integer(1);
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_remove_dialog(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:remove_dialog", &name)) return nullptr;
    return self->integer(dialog_content().remove_dialog(python_owner, name) ? 1 : 0);
}
}
