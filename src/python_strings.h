#ifndef BLSE_PYTHON_STRINGS_H
#define BLSE_PYTHON_STRINGS_H
// Which game code failed (b0.5.44). The game runs much of its Python as strings (map entity
// outputs that name Python, dialogue conditions) through PyRun_String; a failure prints a traceback
// that names only "<string>", line 1. BLSE replaces PyRun_String in vampire.dll's import table and,
// when it fails, logs the code it ran and where it was called from.
//
// Found that way: "SystemError: error return without exception set" 1.5 s after every map load is
// the maps' leftover "cubemaps_builder" entity (OnMapLoad -> ccmd.wc_create, a developer step for
// building cubemaps); the character creation map calls ccmd.createplayer the same way, two maps
// ccmd.god. Map outputs naming Python are run as "__main__.<target>" and the result called, but
// reading an attribute of the game's `ccmd` object (it only runs a console command when one is
// assigned) fails without setting an exception, so these never did anything. They are harmless
// and not logged (nothing but "__main__.ccmd.<name>"); the game still prints its SystemError.
// (b0.5.44-b0.5.48 silenced them as the fix "quiet_ccmd_calls": game fixes left BLSE in b0.5.49.)
#include "python_api.h"
#include <cstddef>
#include <string>
namespace blse {
// True if PyRun_String is replaced.
bool install_string_error_notes(void* vampire_dll, const py::Api& api, void (*log)(const char*));
// Exposed for tests: the code as one log line (line breaks shown as " | ", at most `limit` bytes).
std::string code_for_log(const char* code, std::size_t limit);
// Exposed for tests: "__main__.ccmd.<name>" and nothing else.
bool is_ccmd_read(const char* code);
}
#endif
