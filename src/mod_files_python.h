#ifndef BLSE_MOD_FILES_PYTHON_H
#define BLSE_MOD_FILES_PYTHON_H
// The mod file layer's Python side (functions added to the `blse` module):
//   blse.mods() -> [(name, folder), ...] in load order (the last one wins)
//   blse.mod_file(path) -> the mod providing a game file, '(merged)', '(provided)' or None
//   blse.mod_conflicts() -> ['path: modA < modB', ...]
//   blse.provide_file(path, data) -> 1; provide_file(path, None) removes it
//   blse.add_file_filter(path, function) -> 1; function(path, data) returns new data or None
//   blse.add_map_filter(function) -> 1; function(map, entities) returns new entity text or None
//     `module` is imported (now, if it already is, and each time it is imported anew)
// and, at each Python start, the mods' python folders at the front of sys.path and the mods'
// blse/scripts after Bin/loader/blse/scripts.
#include "python_api.h"
namespace blse {
// Before the BLSE scripts run, at each Python start (game start and engine restarts).
void install_mod_files_python(const py::Api& api, void (*log)(const char*));
// After the BLSE scripts: the mods' own scripts, in load order.
void run_mod_scripts(const py::Api& api, void (*log)(const char*));
}
#endif
