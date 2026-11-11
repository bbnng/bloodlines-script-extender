#ifndef BLSE_SCRIPT_LOADER_H
#define BLSE_SCRIPT_LOADER_H
// Runs Python mods from Bin/loader/blse/scripts/.
//
// Each <name>.py runs once per engine start as its own module, registered in sys.modules as
// "blsemod_<name>" (so scripts can import each other and never collide with game modules). Name
// order, case-insensitive. A failing script prints its traceback to the game console, is
// removed from sys.modules like a failed import, and does not stop the others.
#include "python_api.h"
#include <string>
namespace blse {
constexpr std::size_t max_script_size = 4u << 20;
constexpr const char* script_module_prefix = "blsemod_";

struct ScriptRun { unsigned run = 0, failed = 0, skipped = 0; };

// File names must be identifiers ([A-Za-z_][A-Za-z0-9_]*), up to 64 characters, before ".py".
bool valid_script_name(const std::wstring& stem);

// Must be called on the main thread with the interpreter initialized.
ScriptRun run_scripts(const py::Api& api, const std::wstring& directory, void (*log)(const char*));

// Turns raw file bytes into source Python 2.1 compiles: strips a UTF-8 BOM, converts CRLF/CR line
// ends to LF and ends with a newline. Returns false for embedded NUL bytes.
bool normalize_source(std::string& source);
}
#endif
