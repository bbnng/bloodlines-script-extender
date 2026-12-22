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

// 0.8: Split-mode script execution policy (for BLSE_SPLIT_SCREEN).
// - run_all: run every valid .py script (single player, world process, or split-aware mod folder).
// - split_aware_only: only run scripts that explicitly reference split APIs (loose blse/scripts/).
// - skip_all: skip all scripts in the folder (non-split-aware mod folder in BLSE_SPLIT_SCREEN).
enum class ScriptSplitPolicy { run_all = 0, split_aware_only = 1, skip_all = 2 };

// File names must be identifiers ([A-Za-z_][A-Za-z0-9_]*), up to 64 characters, before ".py".
bool valid_script_name(const std::wstring& stem);

// 0.8: True if Python source explicitly references split-mode APIs (split_role, split_linked,
// split_send identifiers outside comments/strings, or the string literal "blse.split_link").
bool script_is_split_aware(const std::string& source);

// 0.8: True if any valid .py script in `directory` is explicitly split-aware.
bool directory_has_split_aware_script(const std::wstring& directory);

// Must be called on the main thread with the interpreter initialized.
ScriptRun run_scripts(const py::Api& api, const std::wstring& directory, void (*log)(const char*),
                      ScriptSplitPolicy policy = ScriptSplitPolicy::run_all);

// Turns raw file bytes into source Python 2.1 compiles: strips a UTF-8 BOM, converts CRLF/CR line
// ends to LF and ends with a newline. Returns false for embedded NUL bytes.
bool normalize_source(std::string& source);
}
#endif
