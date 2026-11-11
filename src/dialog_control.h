#ifndef BLSE_DIALOG_CONTROL_H
#define BLSE_DIALOG_CONTROL_H
// Dialogue control: hiding the player's replies and replacing the text the player sees.
//
// The game builds each dialogue step in CDialog::fill_packet: process_npc_line copies the NPC's
// text, get_pc_responses lists the replies whose .dlg conditions pass (up to 4), and
// process_pc_line copies each reply's text. dialog.cpp hooks those three; this file holds the
// rules (from Python) and the filters (from native plugins) they consult.
#include "blse_api.h"
#include "message_bus.h"
#include <string>
#include <vector>
namespace blse {
// "dlg/main characters/jack_tutorial.dlg" matches the key "jack_tutorial.dlg", "main
// characters/jack_tutorial.dlg", the full path and "*" (case-insensitive, '\' = '/').
bool dialog_file_matches(const std::string& key, const char* path);

constexpr std::size_t max_dialog_text = 1000; // bytes; the game's buffers hold 2048 per text

class DialogControl {
public:
    // Hides (or shows again) reply `line` of `file`. False for an invalid file key or line <= 0.
    bool hide(Owner owner, const char* file, int line, bool hidden);
    // Replaces the shown text of `line` (an NPC line or a reply); null or "" removes the
    // replacement. False for an invalid key, line <= 0 or text longer than max_dialog_text.
    bool set_text(Owner owner, const char* file, int line, const char* text);
    void clear(Owner owner);  // rules
    bool has_rules() const { return !rules_.empty(); }

    bool add_filter(Owner owner, BLSE_DialogFilterFn filter, void* user);
    void remove_owner(Owner owner); // filters and rules
    bool has_filters() const { return !filters_.empty(); }
    bool active() const { return has_rules() || has_filters(); }

    // Decides one line: rules first (any hide rule hides; the earliest text rule wins), then
    // filters in order. `visible` applies to replies only. `text` receives a replacement, if any.
    void decide(BLSE_DialogLine& line, bool& visible, std::string& text) const;
private:
    struct Rule { Owner owner; std::string file; int line; bool hide; std::string text; };
    struct Filter { Owner owner; BLSE_DialogFilterFn fn; void* user; };
    Rule* find(Owner owner, const char* file, int line);
    void prune();
    std::vector<Rule> rules_;
    std::vector<Filter> filters_;
};

// A reply's text in the game's packet is an optional skill prefix (N x 0x7f, then two spaces; the
// dots shown before a reply that needs a skill) followed by the .dlg text. Returns the prefix length.
std::size_t reply_prefix_length(const char* shown);
}
#endif
