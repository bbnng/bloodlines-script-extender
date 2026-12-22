#ifndef BLSE_TERMINAL_PYTHON_H
#define BLSE_TERMINAL_PYTHON_H
// In-game computer terminals' Python bindings (0.8): adds terminal_state, terminal_input,
// terminal_set_input, terminal_screen, terminal_commands and terminal_block_key to the `blse` module.
#include "python_api.h"
namespace blse {
void install_terminal_python(const py::Api& api, void (*log)(const char*));
}
#endif
