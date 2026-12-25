#ifndef BLSE_OUTFITS_H
#define BLSE_OUTFITS_H
// Player outfits and the player model override.
//
// The game picks the player's model from the clan table (rva 0x738d10: an entry's +0x40 six male
// and +0x58 six female models) by gender (stat 11) and armor level (stat 19), in UpdatePlayerModel
// (rva 0x207c70), every time an item is wielded or put away (armor, any weapon: first / third
// person follow the weapon), the gender or the clan changes. A script's SetModel therefore lasts
// until the next weapon change.
//
// BLSE holds one player model slot: empty (the game's model), an outfit (registered by id) or a
// raw model. While it is filled an inline hook on CBasePlayer::SetModel (rva 0x16ba60) sets the
// slot's model whenever the game asks for one of the clan table's player models (and for the name
// the Protean beast form restores for BLSE's model); every other model (scripts, cutscenes) and
// everything during the beast form passes unchanged. The hook is installed the first time the slot
// is filled; registering outfits installs nothing. Emptying the slot calls UpdatePlayerModel.
//
// Main thread for everything that touches the game; registrations from any thread.
#include "message_bus.h"
#include <windows.h>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
namespace blse {
constexpr unsigned outfit_keep = 8; // the same bit as look_keep / scale_keep ("keep")

struct OutfitDef {
    std::string id;           // 1-63 of a-z 0-9 _ (lower case)
    std::string name;         // for stores; BLSE does not use it
    std::string male, female; // model paths ("models/....mdl", '/' separators)
    std::vector<std::pair<std::string, std::string>> clan_male, clan_female; // clan -> model
    int skin = -1;                                                            // -1: not set
    std::vector<std::pair<std::string, int>> body;                           // group -> value
    std::vector<std::pair<std::string, std::string>> materials;              // original -> replacement ("" hides)
    Owner owner = 0;
    std::string who; // "mod <folder>", "python", the plugin's name
};

// ---- runtime wiring
// vampire.dll's functions checked on the supported build; nothing is installed.
bool init_outfits(HMODULE vampire_dll, const char* build_profile, DWORD main_thread, void (*log)(const char*));
void set_outfits_bus(MessageBus* bus);
class SaveStore;
void set_outfits_store(SaveStore* store);
void outfits_tick();          // after every server frame
void outfits_level_changed(); // at level_init: the slot is read from the save again
// Around the game writing a save or a level's state (models.cpp's SaveGameState guard): the
// player's model name and index hold the game's own clan model meanwhile (and, where the outfit
// changes them, the skin and body groups hold the values from before), so saves never name a
// mod's model (they load without the mod or BLSE; the record brings the outfit back).
void outfits_before_save();
void outfits_after_save();
bool outfits_available();
// The player's clan (its table name, e.g. "Player_Tremere") and gender now; false if not known.
bool player_clan_and_gender(std::string& clan, bool& male);
// Reads <mod>/blse/outfits.txt of every enabled mod folder, in load order (once).
void outfits_read_mod_files(void (*log)(const char*));

// ---- registrations
// 1 registered, 0 refused (`error` says why), -1 not available on this build. The same id again:
// the later registration wins (logged).
int register_outfit(Owner owner, const OutfitDef& def, std::string* error = nullptr);
// Fields as "key=value" lines (the plugin API's form): parsed with parse_outfit_field.
int register_outfit_text(Owner owner, const char* id, const char* fields, const char* who, std::string* error = nullptr);
void outfits_remove_owner(Owner owner); // a worn outfit of that owner is taken off
void outfits_forget_owner(Owner owner); // its registrations only (they are registered again)
std::vector<OutfitDef> outfit_registrations();
bool find_outfit(const char* id, OutfitDef& out);

// ---- the slot
// 1 worn (or waiting for the level / the beast form to end), 0 refused (`error`), -1 unavailable.
int wear_outfit(const char* id, std::string* error = nullptr);
// Empties the slot: the game's own model again. False if it was empty.
bool take_off_outfit();
std::string worn_outfit(); // the id, "" if none (also "" while a raw model is set)
// A raw model in the slot (null or "" empties it). outfit_keep: kept in the save. 1 / 0 / -1.
int set_player_model(const char* model, unsigned options, std::string* error = nullptr);
std::string player_model_override(); // the slot's raw model, "" if none
std::string player_model();          // the model the player has now (m_ModelName), "" if unknown
unsigned parse_outfit_options(const char* text, bool& ok); // "keep"
// "id<TAB>who<TAB>name<TAB>male<TAB>female" lines.
std::string outfits_report();
void outfits_console(void (*print)(const char*));

// ---- pure parts (tests)
bool valid_outfit_id(const char* id, std::string& lowered);
// "models/x/y.mdl" with '/' separators, lower case kept as given; "x/y.mdl" gets "models/". At most
// 127 characters, no "..", tabs or line breaks.
bool outfit_model_path(const std::string& in, std::string& out);
// Compares model names the way the game does (case ignored, '\' = '/', "models/" optional).
bool same_model(const std::string& a, const std::string& b);
// One field; false with `error` for a bad one. Keys: name, male, female, male.<clan>, female.<clan>,
// skin, body.<group>, material.<original>.
bool parse_outfit_field(OutfitDef& def, const std::string& key, const std::string& value, std::string& error);
// Complete enough to wear (a model) and valid.
bool outfit_is_complete(const OutfitDef& def, std::string& error);
// blse/outfits.txt: an INI file, one [id] section per outfit. Bad sections and keys go to errors.
std::vector<OutfitDef> parse_outfit_file(const std::string& text, std::vector<std::string>& errors);
// The outfit's model for a clan (its table name, e.g. "Player_Nosferatu") and gender; "" if none.
std::string outfit_model_for(const OutfitDef& def, const std::string& clan, bool male);
// The clan table's player models (as read from the game).
struct ClanModels { std::string clan; std::string male[6], female[6]; };
// The clan whose table holds `model` (-1 none); `male`: in that clan's male list.
int match_clan_model(const std::vector<ClanModels>& clans, const std::string& model, bool& male);
// As match_clan_model, but the clan named `own` (the player's, any case) first when its lists hold
// `model`: the table (330 entries with the Unofficial Patch, NPC clans included) may list a model
// under more than one clan, and a clan-specific outfit must see the player's own.
int match_clan_model_for(const std::vector<ClanModels>& clans, const std::string& model, const std::string& own, bool& male);
// The clan model a save names while an outfit is shown: `recorded` (the model the game last chose)
// if it is one of `list` (the player's clan and gender, armor 0-5), else the first model in `list`
// (armor 0; the game picks the armor's model again at the next weapon change), else "".
std::string clan_model_for_save(const std::string (&list)[6], const std::string& recorded);
// The save record ("blse.outfit"): "outfit<TAB>id" or "model<TAB>path", then "<TAB>skin<TAB>body"
// (the player's values before, -1 unknown).
struct OutfitRecord { std::string kind, value; int skin_before = -1, body_before = -1; };
std::string format_outfit_record(const OutfitRecord& r);
bool parse_outfit_record(const std::string& text, OutfitRecord& out);
}
#endif
