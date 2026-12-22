#ifndef BLSE_SIGN_HUD_H
#define BLSE_SIGN_HUD_H
// Tutorial popups & readable signs (CSignUI) + Quest InfoBar notice suppression (CHudInfoBar).
// Allows HUD replacements to read active CSignUI tutorial popups (interface/Pop_Ups/*),
// hide only the vanilla popup graphics while keeping VTMB's native CloseOnLeftClick / MinShowTime
// intact, and suppress vanilla "Quest Log Updated" / "Quest Complete" CHudInfoBar banners.
#include "blse_api.h"
namespace blse {

void init_sign_hud(void (*log)(const char*));
void sign_hud_engine_restart(); // client.dll goes: nothing of the old one is used again
void set_popups_hidden(bool hide);
void set_quest_notices_hidden(bool hide);
void set_status_effects_hidden(bool hide);
void sign_hud_tick();
bool read_sign_state(BLSE_SignState& out);
bool sign_is_open();
bool close_sign();

} // namespace blse
#endif
