#ifndef BLSE_SPLIT_PYTHON_H
#define BLSE_SPLIT_PYTHON_H
// Memory Expansion's process split for Python (0.7.1; docs/python/process-split.md). Under the split each
// process runs every script, so a script that has a world part and a screen part asks which process it is
// in and sends the other copy messages:
//   blse.split_role()               -> 0 single player, 1 the world's process, 2 the game window's process
//   blse.split_linked()             -> 1 while the other process is connected
//   blse.split_send(topic, data)    -> 1 or 0; `data` (a string, may hold NULs) reaches the other process's
//                                      subscribers of `topic` (blse.subscribe) at its next frame
#include "python_api.h"
namespace blse {
void install_split_python(const py::Api& api, void (*log)(const char*));
}
#endif
