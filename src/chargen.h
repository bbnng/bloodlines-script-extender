#ifndef BLSE_CHARGEN_H
#define BLSE_CHARGEN_H
// Character creation events (b0.5.47).
//
// New Game loads sp_genesisdevice_1, whose trigger runs the client command `createplayer`: it
// marks the character sheet (CharEditPanel, client.dll [rva 0x5fb14c]) as creating a character
// (+0x274 = 1) and opens it with the questionnaire wizard. Every choice reaches the server as a
// console command (vgender_int, vclan, vhistory, vstats buy|sell, vautolvl, vplayername) and Accept
// ends with `init_hotkeys`, sent only there; the player then walks into the level change to
// sp_theatre. Cancel closes the sheet with `disconnect`.
//
// client.dll hooks (inline, again after an engine restart): CharEditPanel open rva 0x173350
// (started, when +0x274 is set), the wizard's DisplayPopUp rva 0x1750a0 (a screen; the pop-up's
// name at +4) and ProcessPopUp rva 0x175b90 (a button), CharEditPanel close rva 0x1733d0 (cancel when
// its argument is 1). vampire.dll: the callbacks of those console commands (ConCommand +0x1c) and
// ChangeClan rva 0x206aa0 (thiscall(manager, clan, player); the clan table at rva 0x738d10: +4
// count, +8 entries, an entry's name at +8).
#include "message_bus.h"
#include <windows.h>
#include <string>
#include <vector>
namespace blse {
class ConsoleEngine;
struct ChargenResult { bool installed; const char* reason; };
ChargenResult install_chargen_server(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DWORD main_thread);
ChargenResult install_chargen_client(HMODULE client_dll, const char* build_profile);
void set_chargen_console(ConsoleEngine* engine); // the arguments of the command being run
void chargen_tick();           // every safe point: the finish is published a few frames after Accept
void chargen_level_shutdown(); // a creation still open ends (cancelled; or finished if Accept came)
bool chargen_active();
// At level_init: restored, a save was loaded; transition, a level change (it has a
// landmark). The sheet keeps its creating mode (+0x274) after Cancel, so a sheet opened later in a game
// loaded from a save would look like a new character: no creation starts in such a game.
void chargen_level_init(bool restored, bool transition);
// Exposed for tests: whether a game is one loaded from a save after this level_init.
bool chargen_game_from_save(bool was_from_save, bool restored, bool transition);
// Exposed for tests: whether the sheet opened in `mode` starts a creation.
bool chargen_may_start(int mode, bool active, bool loaded_game);

// Clan rules and filters while a character is made (b0.5.49), in the ChangeClan hook: every
// way the clan is set (questionnaire, the sheet's clan list, the console) goes through them. A rule
// turns one clan into another or blocks it; the later rule for the same clan wins. Filters run after
// the rules, in order. Blocked: the game keeps the current clan, and its `vclan` command still answers,
// so the sheet shows the server's clan. Only while a character is being made.
// replacement: a clan name, nullptr to block, "" to remove the rule. Clan names are matched without
// regard to case when the clan is picked (the clan table is only read then), as the game names them
// ("Player_Brujah") or without the prefix ("Brujah"). A blocked clan stepped to with the sheet's arrows
// (or one a rule turns into the current clan) is skipped (the next clan that way that rules and
// filters leave as it is), so the arrows never get stuck on it; filters are asked about those clans too.
bool set_chargen_clan_rule(Owner owner, const char* clan, const char* replacement);
// Returns the clan to apply (a clan table index), or -1 to keep the current one.
typedef int (*ChargenClanFilter)(void* user, int clan, const char* clan_name, int old_clan);
bool add_chargen_clan_filter(Owner owner, ChargenClanFilter filter, void* user);
void chargen_remove_owner(Owner owner);
// Exposed for tests: the clan rules and filters set now.
std::size_t chargen_rule_count();
std::size_t chargen_filter_count();
// Exposed for tests: how many clan rules and filters are set (every owner).
std::size_t chargen_clan_entries();
// Exposed for tests: whether a rule's clan names the game's clan ("Brujah" or "Player_Brujah").
bool clan_name_matches(const std::string& rule, const std::string& game_name);
// Exposed for tests: the arrows' direction from `old_clan` to `clan` among `count` clans (1, -1, 0).
// The hook counts in the ring of clans with the picked clan's prefix (positions in it, its size).
int clan_step(int clan, int old_clan, int count);
// Exposed for tests: the clan a rule list gives `name` ("" none; "-" blocked).
struct ChargenClanRule { Owner owner = 0; std::string clan, replacement; bool block = false; };
std::string apply_chargen_clan_rules(const std::vector<ChargenClanRule>& rules, const std::string& name);

// Exposed for tests: the fields of blse.chargen_finished, NUL-separated.
struct ChargenSession {
    bool active = false;
    int mode = 0;             // CharEditPanel +0x274: 1 New Game (createplayer), 2 team choice
    std::string path = "manual"; // "questionnaire", "hunter" (the Unofficial Patch's option) or "manual"
    int clan = -1;
    std::string clan_name, gender, name, history;
};
std::string chargen_finished_payload(const ChargenSession& s);
// Exposed for tests: a questionnaire screen's name as the events give it (lower case: the game keeps
// the case that any file used first), and the way of creation it means.
std::string chargen_popup_name(std::string name);
void chargen_note_popup(ChargenSession& s, const std::string& popup);
// Exposed for tests: the fields still empty at the finish (the player kept the default, for which the
// game sends no command). clan_number -1 and male -1: not known.
void chargen_fill_kept(ChargenSession& s, const std::string& clan, int clan_number, int male);

// 0.7.2: split bridge codec and test helpers.
enum ChargenLinkOp : std::uint8_t {
    chargen_op_started = 0,
    chargen_op_step = 1,
    chargen_op_answer = 2,
    chargen_op_cancelled = 3,
    chargen_op_gender = 4,
    chargen_op_clan = 5,
    chargen_op_history = 6,
    chargen_op_points = 7,
    chargen_op_autolevel = 8,
    chargen_op_finished = 9,
};
struct ChargenLinkMessage {
    std::uint8_t op = chargen_op_started;
    std::string a;
    std::string b;
};
std::string encode_chargen_link(const ChargenLinkMessage& m);
bool decode_chargen_link(const void* data, std::size_t size, ChargenLinkMessage& out);
#ifdef BLSE_OFFLINE_TESTS
void chargen_test_bind(MessageBus& bus, DWORD main_thread);
void chargen_test_start(int mode);
#endif
}
#endif
