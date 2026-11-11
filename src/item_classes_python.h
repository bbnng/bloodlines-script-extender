#ifndef BLSE_ITEM_CLASSES_PYTHON_H
#define BLSE_ITEM_CLASSES_PYTHON_H
// New item classes' Python side (functions added to the `blse` module; docs/python/items.md):
//   blse.add_item_class(classname, template) -> 1, or 0 if not available on this build
//                                               (ValueError says why a registration is refused)
//   blse.item_class_template(classname) -> the template, or None
//   blse.added_item_classes() -> [(classname, template, who, created), ...]
#include "python_api.h"
namespace blse {
// At each Python start, before the BLSE scripts run (the previous start's classes are removed).
void install_item_classes_python(const py::Api& api, void (*log)(const char*));
}
#endif
