#ifndef BLSE_KEYVALUES_MERGE_H
#define BLSE_KEYVALUES_MERGE_H
// KeyValues text (vdata/*.txt, scripts/*.txt, resource/*.res) and merging mods' additions into it.
// Pure code, tested offline.
//
// Parsing: `key value` and `key { ... }`, keys and values quoted or bare, `//` comments. A quoted
// token is kept exactly as written (Bloodlines' files have line breaks inside values and no escape
// sequences). Keys repeat freely (lists: Quest, Tip, Feat, HistoryData ...). Comments are dropped.
//
// A merge file has the same syntax; each entry says what to do at its level:
//   "key" "value"      sets the first `key` here (case-insensitive), or adds it if there is none
//   "+key" "value"     adds another `key` (lists)
//   "-key" ""          removes every `key` here; "-key" "value" removes those with that value
//   Name { ... }       merges into the first block `Name` here (or adds it if there is none)
//   +Name { ... }      adds a new block, copied as written (inside it keys repeat as in the game's
//                      files: a quest's CompletionState blocks need no '+')
//   -Name { "@match" "Path=Value" }  removes the blocks `Name` that match
//   Name { "@match" "Path=Value" ... } merges into the block `Name` that matches (added if none)
// "@match" "Path=Value": Path is a key in the block or "Sub/Key" inside sub-blocks; several
// @match entries must all match; keys and values compare case-insensitively.
#include <string>
#include <vector>
namespace blse {
struct KvNode {
    std::string key;
    std::string value;            // for a value entry
    bool block = false;
    std::vector<KvNode> children; // for a block
};

// False with a message in `error` (line number) if the text is not valid KeyValues.
bool parse_keyvalues(const std::string& text, std::vector<KvNode>& out, std::string* error = nullptr);
// Tabs for indentation, every token quoted, CRLF line ends.
std::string format_keyvalues(const std::vector<KvNode>& nodes);
// Applies `merge` to `base` (see above). Unknown or ill-formed instructions are skipped and named
// in `notes` (if given).
void merge_keyvalues(std::vector<KvNode>& base, const std::vector<KvNode>& merge, std::vector<std::string>* notes = nullptr);
// Parses both, merges and formats. False (and `text` unchanged) if either does not parse.
// `notes`: the instructions that were skipped (as merge_keyvalues).
bool merge_keyvalues_text(std::string& text, const std::string& merge, std::string* error = nullptr, std::vector<std::string>* notes = nullptr);
// (b0.5.48) What a merge changes rather than adds: the paths of the keys it sets or removes and of
// the blocks it removes ("MapNames/sm_apartment_1", "QuestTable/Quest[title=sm_pawnshop]/DisplayName";
// lower case). Two mods touching the same path conflict: the later one wins. Additions (+key,
// +Block) are not listed: they never conflict.
std::vector<std::string> keyvalues_touched(const std::vector<KvNode>& merge);
}
#endif
