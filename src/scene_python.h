#ifndef BLSE_SCENE_PYTHON_H
#define BLSE_SCENE_PYTHON_H
// 3D scenes' Python side (functions added to the `blse` module; docs/python/scenes.md):
//   blse.scene_set(id, x, y, w, h[, options]) -> 1 or 0
//       options (dict): 'fov', 'ortho', 'near', 'far', 'camera': (x, y, z, pitch, yaw, roll) or None,
//       'ambient': '#RRGGBB', 'clear': '#RRGGBB[AA]' or None, 'tint': '#RRGGBB[AA]',
//       'world_light': 'player', an entity, (x, y, z) or None, 'world_mix': 0..1
//   blse.scene_camera(id, x, y, z[, pitch, yaw, roll[, fov]]) / scene_camera(id, None) -> 1 or 0
//   blse.scene_projection(id, fov[, ortho[, near[, far]]]) -> 1 or 0
//   blse.scene_light(id, n, x, y, z[, color[, range[, intensity]]]) / scene_light(id, n, None)
//   blse.scene_ambient(id, color), scene_clear(id, color or None), scene_tint(id, color)
//   blse.scene_model(id, obj, model[, x, y, z[, pitch, yaw, roll[, scale]]]) -> 1 or 0 (model None: move)
//   blse.scene_animate(id, obj, sequence[, rate[, cycle[, mode]]]) -> 1 or 0 (mode 'model', 'loop', 'hold')
//   blse.scene_cycle(id, obj[, cycle]) -> the cycle (float) or None
//   blse.scene_state(id, obj) -> {...} or None
//   blse.scene_skin(id, obj, skin[, body]), scene_bodygroup(id, obj, group, value) -> 1 or 0
//   blse.scene_visible(id, on[, obj]) -> 1 or 0
//   blse.scene_remove(id[, obj]) -> 1 or 0
//   blse.scene_sequences(model) -> [(index, name, duration, loops), ...] or None
//   blse.scene_bodygroups(model) -> ([(name, count), ...], skins) or None
//   blse.scene_available() -> 1 or 0; blse.scene_status() -> '' or why scenes are unavailable
//   blse.scene_world_light(id, source[, mix[, scale[, rate[, turn]]]]) -> 1 or 0: light from the
//       world (source 'player', an entity, (x, y, z) or None); also scene_set options
//       'world_light' and 'world_mix'
//   blse.scene_world_light_state(id) -> {'source', 'active', 'cube', 'lights', 'brightness', 'point',
//       'mix', 'scale', 'rate', 'turn', 'status'} or None
#include "python_api.h"
namespace blse {
// At each Python start, before the BLSE scripts run.
void install_scene_python(const py::Api& api, void (*log)(const char*));
}
#endif
