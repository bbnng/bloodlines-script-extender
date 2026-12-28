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
// Method found for the Lock Mod (Lock Mod/plugin/blse_locks.cpp, tested in game 2026-11-18).
//
// Each owner (Python, each plugin) asks or lets go; the HUD comes back when the last request goes. Only the
// parts and panels BLSE hid are shown again, and the two console variables get their values from before
// the first request. Requests end with their owner (a plugin unloads or crashes, Python starts again) and
// at every level end (also loading a save).
//
// 0.8: a request may name parts instead (their CHudManager flags, BLSE_HUD_PART_*): only those parts are
// switched off and the console variables stay. That is for HUD replacements that stay up during play: the
// full hide sets cl_drawhud 0 (CViewRender::Render then skips CHLClient::HudRedraw) and hidehud bit 4
// (IsHudHidden, client 0x100F10D0, is then true for every CHudElement and for C_BaseViewModel::DrawModel),
// so the inventory (VBarterUI), character sheet, quest log and weapon selection never draw and the
// first-person hands and weapon vanish. The full hide wins while any owner asks for it.
#include "message_bus.h"
#include "python_api.h"
#include <windows.h>
#include <string>
#include <vector>
namespace blse {

// Every CHudManager part flag (IManagedHudElement::GetHudFlags) of the known client.dll.
// 0.8: plus BLSE_HUD_PART_WEAPON_LIST (0x400000), which is not a CHudManager part (weapon_select.h).
// 0.8: plus BLSE_HUD_PART_SUBTITLES (0x800000), BLSE_HUD_PART_POPUP (0x1000000),
//        BLSE_HUD_PART_QUEST_NOTICE (0x2000000), BLSE_HUD_PART_BARTER (0x4000000),
//        BLSE_HUD_PART_USE_LOOT (0x8000000), BLSE_HUD_PART_USE_TALK (0x10000000),
//        BLSE_HUD_PART_USE_GRAB (0x20000000), BLSE_HUD_PART_STATUS_EFFECTS (0x40000000).
constexpr int hud_parts_known = 0x7FFFFFFF;
// The full hide's parts: all but the dialogue (0x100), signs (0x40000, 0x80000) and the credits (0x200000).
constexpr int hud_parts_full = 0x13FEFF;
constexpr int hud_request_full = -1; // a request for the full hide
// 0.8: BLSE_HUD_PART_DIALOG. Its part is never switched off: switching it off hides CHudDialog's panel,
// which the game also uses as the "dialog" screen (menu events); its paint is skipped instead (dialog_hud.h).
constexpr int hud_part_dialog = 0x100;
constexpr int hud_part_subtitles = 0x800000;
constexpr int hud_part_popup = 0x1000000;
constexpr int hud_part_quest_notice = 0x2000000;
constexpr int hud_part_barter = 0x4000000;
constexpr int hud_part_use_loot = 0x8000000;
constexpr int hud_part_use_talk = 0x10000000;
constexpr int hud_part_use_grab = 0x20000000;
constexpr int hud_part_status_effects = 0x40000000;

// The requests. Pure, for tests.
class HudHides {
public:
    // true if something changed. hide true = the full hide.
    bool set(Owner owner, bool hide) { return set_request(owner, hide ? hud_request_full : 0); }
    // request: hud_request_full, a part mask (only parts), or 0 to withdraw. true if something changed.
    bool set_request(Owner owner, int request);
    void remove_owner(Owner owner) { set_request(owner, 0); }
    void clear() { entries_.clear(); }
    bool active() const { return !entries_.empty(); }
    bool of(Owner owner) const;
    std::size_t count() const { return entries_.size(); }
    // Some owner asks for the full hide.
    bool full() const;
    // The parts to switch off: the full hide's with any full request, plus every owner's own.
    int parts() const;
private:
    struct Entry { Owner owner; int request; };
    std::vector<Entry> entries_;
};
// hidehud's value while the HUD is hidden: the player's own with bit 4 (hide all) set. Exposed for tests.
int hidehud_while_hidden(int saved);
// 0.7.2: effective hidden state combining local requests and the world process's remote flag.
bool game_hud_effective_hidden(const HudHides& hides, bool remote_hidden);
// 0.8: a part mask as asked by a mod, limited to the known parts (0 = none).
int game_hud_parts_request(long long parts);
// 0.8.6+: CProgBar (BLSE_HUD_PART_PROGRESS) may only be re-enabled if the server still reports an active
// state that populates Paint's label buffer; otherwise Paint reads uninitialized stack text and hangs.
bool game_hud_progress_can_restore(unsigned flags);

// Once per engine start: watches level ends; requests from before are dropped.
void init_game_hud(MessageBus& bus, DWORD main_thread, void (*log)(const char*));
// Clears cached client.dll module/panel pointers across an engine restart.
void game_hud_engine_restart();
// Main thread only. False (and `why`) if refused. hide false withdraws the owner's request.
bool set_game_hud_hidden(Owner owner, bool hide, std::string* why = nullptr);
// 0.8: request as in HudHides::set_request (hud_request_full, a part mask, 0 withdraws).
bool set_game_hud_request(Owner owner, int request, std::string* why = nullptr);
// Some mod asks for the HUD to be hidden.
bool game_hud_hidden();
bool game_hud_hidden_by(Owner owner);
// 0.8: non-zero while the game itself suppresses the HUD (cutscene camera override, HIDEHUD_ALL,
// cinematic letterbox bars, or v_hidevgui). Bitmask: 1=camera_override, 2=hidehud_all, 4=cinematic_bars, 8=v_hidevgui.
int game_hud_suppressed();
// 0.8: find a CHudManager-owned panel pointer (IManagedHudElement* - 0x170) by its BLSE_HUD_PART_* flag.
void* game_hud_find_part_panel(int part_flag);
// 0.8.6+: last 3D world aim point passed to DrawThirdPersonTarget (if active within the last 100 ms).
bool game_hud_tp_target(float out_pos[3]);
// Each painted frame (main thread): hides again the parts that switched themselves on.
void game_hud_tick();
void game_hud_remove_owner(Owner owner);

// Python: blse.hide_game_hud([on[, parts]]). At each Python start; Python's previous request goes.
void install_game_hud_python(const py::Api& api, void (*log)(const char*));
}
#endif
