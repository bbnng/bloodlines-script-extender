#ifndef BLSE_SCRIPT_HOST_H
#define BLSE_SCRIPT_HOST_H
// Lets native plugins use the game's Python (and through it the game's whole scripting API:
// __main__.FindPlayer(), entities, G, ...), and add functions to it. Implemented by PythonModule;
// tests use fakes.
#include "message_bus.h"
#include <string>
#include <vector>
namespace blse {
enum class ExecResult { ran, queued, failed };

// A value passed between Python and native functions.
struct ScriptValue {
    enum Type { none, integer, real, string } type = none;
    long i = 0;
    double f = 0.0;
    std::string s; // may contain NUL bytes
};
// A native function callable from Python. Returns false to raise RuntimeError(`error`).
using NativeFunction = bool (*)(void* user, const std::vector<ScriptValue>& args, ScriptValue& result, std::string& error);
enum class AddFunction { ok, invalid_name, owned_by_other, unavailable };
const char* describe(AddFunction result);
// 1-63 characters, a Python identifier ([A-Za-z_][A-Za-z0-9_]*), not starting with "__".
bool valid_function_name(const char* name);

class ScriptHost {
public:
    virtual ~ScriptHost() = default;
    // Runs Python statements in __main__. Called from inside game internals (e.g. an entity_output
    // handler) the code is queued and runs at the next safe point instead.
    virtual ExecResult exec(const char* code) = 0;
    // Evaluates a Python expression in __main__ and returns str(result). Fails inside game
    // internals (it cannot wait) and when the expression raises.
    virtual bool eval(const char* expression, std::string& out) = 0;
    // Adds blse_native.<name> for Python (replacing the owner's earlier function of that name).
    virtual AddFunction add_function(Owner, const char*, const char*, NativeFunction, void*) { return AddFunction::unavailable; }
    // Removes every function of `owner`; calls to them then raise RuntimeError.
    virtual void remove_functions(Owner) {}
    // After a plugin crashed while Python ran (b0.5.37): clears a pending Python error; true if there was one.
    virtual bool clear_pending_error() { return false; }
};
}
#endif
