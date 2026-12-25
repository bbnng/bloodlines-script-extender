#ifndef BLSE_DIALOG_HUD_H
#define BLSE_DIALOG_HUD_H
// The game's dialogue box, for HUD replacements that draw their own (0.8; docs/plugins/interface.md
// "The dialogue box"). The conversation itself runs in vampire.dll (dialog.h); this is what the game
// window shows of it.
//
// client.dll (Unofficial Patch, e88beae0...): CHudDialog. One instance, in a global that the IsActive
// wrapper (0x10052ED0: mov ecx,[global]; test ecx,ecx; jnz; xor al,al; ret; mov eax,[ecx]; jmp [eax+0x1D0])
// reads. Its DialogControl (the "DialogCtrl" user message, 0x100553F0) fills a pending NPC line and
// replies, and the commit (0x10054860) copies them into what Paint draws:
//   +0x1B1 replies shown (SetResponsesEnabled), +0x1B2 the history is up (mouse wheel), +0x1B3 the picked
//   reply is shown instead of the replies (SetDrawLastPickEnabled; after a pick, until the NPC's next
//   line; a pick then sends "dialogpick -2", which skips the NPC's line), +0x1B4 active (vtable slot 116,
//   0x10054B50: mov al,[ecx+0x1B4]; ret),
//   +0x1BC the picked reply's index, +0x1C0 its text (2048 bytes), +0x9C0 / +0x9C4 its flags / dependency,
//   +0x9CC the DlgBase font, +0x9D0 the replies' font (DlgMalk for a Malkavian player, else DlgBase),
//   +0xA28 the NPC's line (2048), +0x1228 the number of replies (0-4), +0x122C + 0x800 * i reply i
//   (a skill check's text starts with N x 0x7F and two spaces: N = the level it needs, drawn as dots;
//   replies that end the conversation or link on read "...."), +0x322C + 4 * i reply i's flags (bit 1 a
//   skill check, bit 0 a Discipline), +0x323C + 4 * i its dependency (skill: 7 Persuasion, 6 Intimidation,
//   8 Seduction; Discipline: 6 Dominate, else Dementation: GetFontForFlagsDependency, 0x10053F10),
//   +0x5A80 the time of the last pick (picks within 0.5 s of it are ignored unless forced).
// Paint (vtable slot 98, 0x100534D0, thiscall, no arguments) draws the box. Pick(index, force)
// (0x100549F0, thiscall, ret 8) sends "dialogpick <index>": what keys 1-4 do (Key_Event, slot 114).
// Both start with the scope-trace prologue naming them ("CHudDialog::Paint", "CHudDialog::Pick"), which is
// checked.
//
// Hiding (BLSE_HUD_PART_DIALOG): Paint is hooked and does nothing. The panel stays visible to VGUI, so
// the "dialog" screen stays open for menu events, and the keys keep working.
#include "blse_api.h"
#include <cstddef>
#include <string>
namespace blse {

// Pure, for tests: the reply's kind (BLSE_DIALOG_REPLY_*) from its flags and dependency, as the game
// chooses its font.
int dialog_reply_kind(int flags, int dependency);
// Pure, for tests: the skill dots at the start of a reply's text. Returns where the text starts and sets
// `level` to the number of dots (0 none).
const char* dialog_reply_text(const char* shown, int& level);
// Pure, for tests: copies the game's 8-bit text (the system code page) into `out` as UTF-8, cut at a
// character boundary to fit `capacity` (NUL-terminated).
void dialog_text_utf8(const char* in, char* out, std::size_t capacity);
// The same without a limit.
std::string game_text_utf8(const std::string& text);
// How many bytes of a UTF-8 text fit into `capacity` with its NUL, without cutting a character.
std::size_t utf8_fit(const std::string& text, std::size_t capacity);
void copy_utf8(const std::string& text, char* out, std::size_t capacity);

void init_dialog_hud(void (*log)(const char*));
// 0.8: process-split dialogue box bridge (mirrored state + pick forward).
void init_dialog_hud_split();
void dialog_hud_tick();
void dialog_hud_level_shutdown();
void dialog_hud_engine_restart();
// From game_hud: the game's dialogue box stops drawing while `hide` (installs the hook the first time).
void set_dialog_box_hidden(bool hide);
bool dialog_box_hidden();
// Main thread, window (or single) process. False if unavailable (no level, unknown client.dll, a fault).
bool read_dialog_state(BLSE_DialogState& out);
// Picks reply `index` (0-3) as keys 1-4 do, or -2 to skip the NPC's current line (as Space does). False if unavailable or no conversation runs.
bool pick_dialog_reply(int index);
// Exposed for tests: false for a reply number past the replies on screen (the game ignores it). While the
// picked reply is shown any number skips the NPC's line.
bool dialog_reply_exists(int index, bool picked_shown, int reply_count);
// Exposed for tests: the history panel shows older lines. `back`: lines scrolled back; the game keeps that
// number for the next conversation, where nothing is above the lines shown (`shown` of `lines`) at first.
bool dialog_history_scrolled(int back, int lines, int shown);
}
#endif
