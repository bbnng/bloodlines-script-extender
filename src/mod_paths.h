#ifndef BLSE_MOD_PATHS_H
#define BLSE_MOD_PATHS_H
// Mod folders (Bin/loader/blse/mods/<mod>/): game paths, load order and the file index. Pure code
// (no game, no Windows calls), used by mod_files.cpp and tested offline.
//
// A game path is what the game passes to its file system: "vdata/items/Foo.txt", "maps\x.bsp",
// "./sound/a.wav". normalize_game_path turns each spelling into one key: lower case, '/' only,
// no "./", no doubled '/'. Absolute paths, drive letters, ".." and empty names are refused (the
// game then opens them as it always did).
#include "plugin_info.h"
#include <cstddef>
#include <map>
#include <string>
#include <vector>
namespace blse {
constexpr std::size_t max_game_path = 259;

// Writes the key into `out` (at least max_game_path + 1 bytes); its length, or 0 if refused.
std::size_t normalize_game_path(const char* path, char* out);
bool normalize_game_path(const std::string& path, std::string& out);

// The load order of the mod folders present. `order_text` is mods/loadorder.txt: one folder name per
// line, later lines win over earlier ones; "#" starts a comment, "-name" disables a folder.
// Folders not listed come after the listed ones, alphabetically (case-insensitive), and are put in
// `unlisted`. Names compare case-insensitively; listed names without a folder are ignored.
struct ModOrder {
    std::vector<std::string> order;    // enabled folders, lowest priority first
    std::vector<std::string> disabled; // present but disabled ("-name")
    std::vector<std::string> unlisted; // present but not in the file (appended to `order`)
};
ModOrder resolve_mod_order(const std::vector<std::string>& present, const std::string& order_text);

// What a mod folder holds for one game path.
enum class ModFileKind { replace, merge_keyvalues, append, prepend, merge_lines };
struct ModFileSource {
    int mod = -1;        // index into the load order
    ModFileKind kind = ModFileKind::replace;
    std::string file;    // where it is (an absolute path on disk, as the caller gave it)
};
struct ModFileEntry {
    std::string path;                    // the normalized game path
    int winner = -1;                     // index into `sources` of the full replacement that wins, or -1
    std::vector<ModFileSource> sources;  // in load order (lowest first)
    bool needs_build() const;            // merges to apply (a built copy is served)
};
struct ModConflict { std::string path; std::vector<int> mods; }; // mods replacing the same file, lowest first

// The index of every file the enabled mods provide. Build it with add() in any order, then
// finish(); after that it is read-only, so lookups need no lock.
class ModFileIndex {
public:
    // `relative` is the file's path inside the mod's game layout ("vdata/items/x.txt"), or the
    // game path a merge file applies to. False if the path is refused.
    bool add(int mod, const std::string& relative, ModFileKind kind, const std::string& file);
    void finish();
    // `key` must be normalized. Null if no mod has this path.
    const ModFileEntry* find(const char* key) const;
    const std::vector<ModFileEntry>& entries() const { return entries_; }
    const std::vector<ModConflict>& conflicts() const { return conflicts_; }
    std::size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }
    void clear() { entries_.clear(); conflicts_.clear(); finished_ = false; }
private:
    std::vector<ModFileEntry> entries_; // sorted by path after finish()
    std::vector<ModConflict> conflicts_;
    bool finished_ = false;
};

// For merge files: the game path a file under <mod>/blse/merge/ applies to, and how.
// "vdata/system/feats.txt" -> keyvalues merge; "dlg/x.dlg" -> line merge (b0.5.48);
// "dlg/x.dlg.append" -> appended text; ".prepend".
void merge_target(const std::string& relative, std::string& path, ModFileKind& kind);

// .dlg line merge (b0.5.48). A .dlg row is one line starting with "{ number }". Each row of `merge`
// replaces the base's row with the same number (later mods win: merges apply in load order), or
// is added. A row with an empty male text (the second column) is skipped by the game, so it
// removes that line. Lines that are no rows are ignored. `numbers` receives the row numbers
// `merge` sets. False (base unchanged) if `merge` has no row.
bool merge_dlg_lines(std::string& base, const std::string& merge, std::vector<int>* numbers = nullptr);
int dlg_row_number(const std::string& line); // -1 if the line is no row

// mod.ini (b0.5.48), optional, at the top of a mod folder:
//   [mod]
//   name = Guard Talk                     shown in the log and by blse.mod_info (default: the folder)
//   version = 1.0
//   author = ...
//   description = ...
//   requires_blse = b0.5.48               this BLSE or newer
//   requires = blse_sample >= 1.0, other  other mod FOLDERS (and their mod.ini version)
//   split_aware = 1 / 0 / both / world    0.8: whether Python scripts run in both processes of
//                                         Memory Expansion's split mode (default: auto-detect)
enum class SplitAware { auto_detect = 0, world_only = 1, both = 2 };
struct ModManifest {
    bool present = false;
    std::string name, version, author, description, requires_blse, requires_text;
    std::vector<PluginDependency> requires;
    SplitAware split_aware = SplitAware::auto_detect;
    std::string split_aware_text; // "", "world", or "both"
};
// False with `error` for a malformed version or requires line (the mod is then switched off).
// A text file's bytes as UTF-8 without a BOM (Notepad's "Unicode" / "UTF-16 LE" is converted).
std::string text_file_utf8(const std::string& bytes);
bool parse_mod_manifest(const std::string& text, ModManifest& out, std::string& error);
// Which enabled mods (`order`, lowest priority first, `manifests` the same length) must be switched
// off: refused[i] is the reason or "". A mod is off when BLSE is too old, or a required folder is
// missing, switched off, too old or off itself. `warnings`: a required mod that comes later in
// the load order (its files then win over the mod's own).
void check_mod_requirements(const std::vector<std::string>& order, const std::vector<ModManifest>& manifests,
                            const char* blse_version, std::vector<std::string>& refused, std::vector<std::string>& warnings);
// New folders, before they are added to loadorder.txt: required folders first, otherwise alphabetical.
void sort_new_mods(std::vector<std::string>& names, const std::map<std::string, ModManifest>& manifests);

// Text operations used when a merged file is built.
void append_text(std::string& base, const std::string& addition);  // a line break between them if needed
void prepend_text(std::string& base, const std::string& addition);
}
#endif
