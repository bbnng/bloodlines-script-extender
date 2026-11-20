#ifndef BLSE_SKILL_PYTHON_H
#define BLSE_SKILL_PYTHON_H
// Skill attempts' Python side (0.7; functions added to the `blse` module, docs/python/world.md):
//   blse.take_skill_attempts(classes)    -> 1 or 0; classes: a list of class names, 'a, b', '*', or None to stop
//   blse.taken_skill_classes()           -> [classname, ...] Python takes
//   blse.skill_info(entity)              -> dict, or None if not a lock (skill entity)
//   blse.skill_result(entity, result)    -> 1 or 0; result 'success', 'fail', 'botch' or 'cancel'
//   blse.skill_attempts_available()      -> 1 or 0
// Events: blse.skill_attempt, blse.skill_attempt_end (blse_api.h).
#include "python_api.h"
namespace blse {
// At each Python start, before the BLSE scripts run (the previous start's take-over rules go; an
// attempt Python held ends without a result).
void install_skill_python(const py::Api& api, void (*log)(const char*));
}
#endif
