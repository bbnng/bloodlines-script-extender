#ifndef BLSE_FX_PYTHON_H
#define BLSE_FX_PYTHON_H
// Particle effects and screen overlays, the Python side (functions added to the `blse` module;
// docs/python/effects.md):
//   blse.fx_start(id, definition, place[, options]) -> 1 or 0
//       place: ('world', x, y, z[, pitch, yaw, roll]) | ('entity', entity, kind[, name]) | ('screen'[, kind])
//       options: {'rate', 'size', 'alpha', 'color': '#RRGGBB', 'third_person', 'life'}
//   blse.fx_move(id, place), fx_options(id, options), fx_stop(id[, now]) -> 1 or 0
//   blse.fx_list() -> [ids]; fx_state(id) -> {...} or None
//   blse.fx_available([kind]) -> 1 or 0; fx_status([kind]) -> '' or why not
//   blse.precache_particle(definition) -> 1 or 0; blse.view_model([index]) -> handle or None
//   blse.screen_effect(id, material[, alpha[, options]]) -> 1 or 0 (material None removes)
//       options: {'blur': radius 0-0.05, 'expand': 0-1, 'color': '#RRGGBB', 'frame': 'full'/'delay'/'none',
//                 'order': -100..100}
//   blse.screen_effect_alpha(id, alpha), screen_effects(), screen_effect_status()
#include "python_api.h"
namespace blse {
// At each Python start, before the BLSE scripts run.
void install_fx_python(const py::Api& api, void (*log)(const char*));
}
#endif
