#ifndef BLSE_DIALOG_CONTENT_H
#define BLSE_DIALOG_CONTENT_H
// Conversations from mods (dialogue content), without replacing .dlg files.
//
// The game parses an NPC's .dlg anew at every conversation start: CDialog::load (vampire.dll rva
// 0xe5410) allocates the file data and calls CDialog::read_dialog_data (rva 0xe5f10) from one call
// site (rva 0xe558b). BLSE points that call at itself: for a real file it runs the game's reader
// and then appends the rows mods added; for a virtual name a mod registered it builds every row
// itself. Rows go into the game's own array through the game's own helpers (drealloc, line_dup),
// so the game frees them as usual. Nothing is done for files no mod touches.
//
// Mods give rows in the .dlg format (13 `{ }` columns per row: number, male text, female text,
// next ('#' = an NPC line), condition, action, then 7 more text columns; the last is the
// Malkavian text). For an NPC line column 4 is the action the game runs when the line is shown
// (CDialog::CallEventScript); for a reply 4 is its condition and 5 its action. Columns 6-12 are
// clan variants (CDialog::clan_offset picks one by the player's clan; empty: the normal text). Three ways to add content:
//   define(name, rows)          a whole conversation under a virtual dialogue name
//   extend(file, rows)          whole nodes added to a conversation (numbers >= 10000)
//   add_reply(file, line, row)  a reply offered under an existing NPC line (BLSE numbers it)
// The reply links are offered by dialog.cpp's get_pc_responses hook (offer_replies below).
#include "message_bus.h"
#include <string>
#include <vector>
namespace blse {
constexpr int dialog_columns = 13;
constexpr int min_extension_line = 10000; // the shipped .dlg files end at line 1968
constexpr int max_dialog_line = 999999;   // voice file names are "line<N>_col_<c>"
constexpr std::size_t max_dialog_rows = 5000;
constexpr std::size_t max_dialog_field = 2000; // the game reads each column into 2048 bytes
constexpr std::size_t max_dialog_code = 255;   // conditions and actions: the game copies 256 bytes

struct DialogRow {
    int line = 0;
    int next = 0;                 // -1: an NPC line ('#')
    std::string text[dialog_columns]; // [0] unused (number), [1] male, [2] female, [3] unused (next), [4] condition, [5] action, [6..12]
};

// Parses .dlg text. Rows with an empty male text are skipped (as the game does). False with `error`
// on a malformed row, a bad number, a duplicate number or a too long field.
bool parse_dlg_rows(const std::string& text, std::vector<DialogRow>& out, std::string& error, bool any_number = false);
// "dlg/Chinatown/Ox.dlg" -> "dlg/chinatown/ox.dlg" (lowercase, '\' -> '/', trimmed): how the game
// stores the name it loads (CDialog::get_dialog_filename lowercases the NPC's dialogname).
std::string normalized_dialog_name(const char* name);
// A virtual name: 1-200 bytes of [a-z0-9_ ./-] after normalizing, ends in ".dlg", no "..".
bool valid_virtual_dialog_name(const std::string& normalized);

// What one load of `file` gets.
struct DialogBuild {
    bool is_virtual = false;          // no file: every row comes from mods
    std::vector<DialogRow> rows;      // rows to add (sorted by number)
    struct Offer { int npc_line; int reply_line; bool first; };
    std::vector<Offer> offers;        // reply links, in the order they are offered
    std::vector<std::string> notes;   // problems to log (clashes)
};

class DialogContent {
public:
    bool define(Owner owner, const char* name, const char* rows, std::string& error);
    bool extend(Owner owner, const char* file, const char* rows, std::string& error);
    // `row`: one .dlg row whose number is ignored (BLSE numbers reply links itself); its next line
    // must be given (a reply leads somewhere: a line of the file, a mod's node, or 0 to end).
    bool add_reply(Owner owner, const char* file, int npc_line, const char* row, bool first, std::string& error);
    bool remove_dialog(Owner owner, const char* name); // a define of this owner
    void clear(Owner owner);
    bool empty() const { return defines_.empty() && extensions_.empty() && replies_.empty(); }
    bool is_virtual(const std::string& normalized) const;
    // Rows for one load. `existing`: the numbers the game read from the file (empty for a virtual one).
    DialogBuild build(const char* path, const std::vector<int>& existing) const;
    std::vector<std::string> virtual_names() const;
private:
    struct Define { Owner owner; std::string name; std::vector<DialogRow> rows; };
    struct Extension { Owner owner; std::string file; std::vector<DialogRow> rows; };
    struct Reply { Owner owner; std::string file; int npc_line; DialogRow row; bool first; };
    std::vector<Define> defines_;
    std::vector<Extension> extensions_;
    std::vector<Reply> replies_;
};
DialogContent& dialog_content();

// Hooks (main thread). `get_responses_original`-style helpers used by dialog.cpp.
struct DialogContentResult { bool installed; const char* reason; };
DialogContentResult install_dialog_content(void* vampire_dll, const char* build_profile, unsigned long main_thread, void (*log)(const char*));
// Called by dialog.cpp's get_pc_responses hook after the game listed `count` replies of the
// current NPC line in `lines` (room for 4): adds the mods' reply links whose condition passes.
int offer_replies(void* dialog, int* lines, int count);
}
#endif
