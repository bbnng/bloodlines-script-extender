#ifndef BLSE_BARTER_HUD_H
#define BLSE_BARTER_HUD_H
// Shop and container (loot) UI state, action dispatch, and vanilla VBarterUI/VItemInfoUI visual suppression.
#include "blse_api.h"
namespace blse {

void init_barter_hud(void (*log)(const char*));
void barter_hud_engine_restart(); // client.dll goes: nothing of the old one is used again
void set_barter_hidden(bool hide);
bool barter_overlay_active();
bool barter_suppresses_inventory_cover();
void barter_hud_tick();
bool read_barter_state(BLSE_BarterState& out);
bool run_barter_action(int action, int entity_index);
bool read_hud_live_state(BLSE_HudLiveState& out);

} // namespace blse
#endif
