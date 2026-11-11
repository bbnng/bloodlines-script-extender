#ifndef BLSE_ANIMATION_PYTHON_H
#define BLSE_ANIMATION_PYTHON_H
// Animation's Python side (functions added to the `blse` module, b0.5.49; see docs/python/animation.md):
//   blse.sequences(entity) -> [(index, name, activity, duration, loops), ...] or None
//   blse.lookup_sequence(entity, name) -> index or None
//   blse.play_animation(entity, sequence[, options[, rate]]) -> 1 or 0 (options: 'loop', 'still')
//   blse.stop_animation(entity) -> 1 or 0
//   blse.animation(entity) -> {'sequence', 'name', 'activity', 'npc_activity', 'ideal_activity',
//                              'cycle', 'rate', 'loops', 'finished', 'held'} or None
//   blse.set_animation_rule(who, activity, sequences) -> 1 or 0 (sequences None removes)
//   blse.animation_rules() -> [(who, activity, 'seq1,seq2'), ...]
//   blse.activity_id(name) -> number or None; blse.activity_name(number) -> name or None
//   blse.add_model_animations(target, anim_mdl, replace=0) -> 1 or 0 (model_anims.h)
//   blse.model_animations([text]) -> [(target, file, 'add'|'replace', who, [models]), ...]
#include "python_api.h"
namespace blse {
// At each Python start, before the BLSE scripts run (the previous start's rules are removed).
void install_animation_python(const py::Api& api, void (*log)(const char*));
}
#endif
