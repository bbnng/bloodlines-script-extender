#ifndef BLSE_OUTFITS_PYTHON_H
#define BLSE_OUTFITS_PYTHON_H
// Player outfits' Python side (functions added to the `blse` module; docs/python/appearance.md):
//   blse.add_outfit(id, fields)      -> 1, or 0 if not available on this build (ValueError: refused)
//   blse.outfits()                   -> [id, ...]
//   blse.outfit_info(id)             -> {key: value} as registered, or None
//   blse.wear_outfit(id)             -> 1 or 0 (the reason goes to blse.log)
//   blse.take_off_outfit()           -> 1, or 0 if nothing was worn
//   blse.worn_outfit()               -> the id, or None
//   blse.set_player_model(model[, options]) -> 1 or 0; model None or '' removes it; options 'keep'
//   blse.player_model_override()     -> the raw model in the slot, or None
//   blse.player_model()              -> the model the player has now, or None
#include "python_api.h"
namespace blse {
// At each Python start, before the BLSE scripts run (the previous start's outfits are forgotten;
// a worn one stays worn: the scripts register it again).
void install_outfits_python(const py::Api& api, void (*log)(const char*));
}
#endif
