#ifndef BLSE_GAME_HUD_H
#define BLSE_GAME_HUD_H
// Hiding the game's own HUD (0.7; docs/python/interface.md "Hiding the game's HUD",
// docs/plugins/interface.md): for full-screen interfaces, photo modes and cut scenes, shared by mods.
//
// What is hidden: every part client.dll's CHudManager keeps (health ankh, blood bar, stealth meter,
// Disciplines, the use icon, info texts, timers, ...) except the dialogue, signs and the credits; the
// subtitles at the top left (CHudChat, hidden while hidehud has bit 4); cl_drawhud is set to 0 too.
// Parts are switched off and their panels hidden at once (switching off alone fades over 2 s), again each
// frame (some parts switch themselves on). BLSE's own HUD overlay, scenes and effects stay.
//
// Each owner (Python, each plugin) asks or lets go; the HUD comes back when the last request goes. Only the
// parts and panels BLSE hid are shown again, and the two console variables get their values from before
// the first request. Requests end with their owner (a plugin unloads or crashes, Python starts again) and
// at every level end (also loading a save).
#include "message_bus.h"
#include "python_api.h"
#include <windows.h>
#include <string>
#include <vector>
namespace blse {

// The requests. Pure, for tests.
class HudHides {
public:
    // true if something changed
    bool set(Owner owner, bool hide);
    void remove_owner(Owner owner) { set(owner, false); }
    void clear() { owners_.clear(); }
    bool active() const { return !owners_.empty(); }
    bool of(Owner owner) const;
    std::size_t count() const { return owners_.size(); }
private:
    std::vector<Owner> owners_;
};
// hidehud's value while the HUD is hidden: the player's own with bit 4 (hide all) set. Exposed for tests.
int hidehud_while_hidden(int saved);
// 0.7.2: effective hidden state combining local requests and the world process's remote flag.
bool game_hud_effective_hidden(const HudHides& hides, bool remote_hidden);

// Once per engine start: watches level ends; requests from before are dropped.
void init_game_hud(MessageBus& bus, DWORD main_thread, void (*log)(const char*));
// Main thread only. False (and `why`) if refused. hide false withdraws the owner's request.
bool set_game_hud_hidden(Owner owner, bool hide, std::string* why = nullptr);
// Some mod asks for the HUD to be hidden.
bool game_hud_hidden();
bool game_hud_hidden_by(Owner owner);
// Each painted frame (main thread): hides again the parts that switched themselves on.
void game_hud_tick();
void game_hud_remove_owner(Owner owner);

// Python: blse.hide_game_hud([on]). At each Python start; Python's previous request goes.
void install_game_hud_python(const py::Api& api, void (*log)(const char*));
}
#endif
