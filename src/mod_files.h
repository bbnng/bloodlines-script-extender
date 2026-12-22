#ifndef BLSE_MOD_FILES_H
#define BLSE_MOD_FILES_H
// Mod content folders (b0.5.48): Bin/loader/blse/mods/<mod>/ hold loose files in
// the game's layout that the game finds as if they were in its own folders, without copying
// anything into the game. Several mods can also add to the same data file (merge files) and change
// the same map's entities (entity patches). See docs/python/mod-folders.md.
//
// How: filesystem_stdio.dll's name lookups (Open, Size, FileExists, GetLocalPathLen, GetLocalPath)
// are hooked. A path a mod provides is answered with the mod's file (an absolute path, which the
// file system opens directly); a path with merges is built once into blse\cache\files\ and that
// copy is served. Everything else goes on untouched after one binary search. Without mod folders
// nothing is hooked until a mod registers a file or a filter. Each mod folder is also added as the
// last search path, so the game's directory listings (FindFirst) and IsDirectory see its files.
//
// Layout of a mod folder:
//   <mod>/materials/..., models/..., sound/..., maps/..., vdata/..., dlg/..., resource/...  game files
//   <mod>/python/...            the game's Python modules (put first on sys.path)
//   <mod>/blse/scripts/*.py     the mod's BLSE Python scripts (run after blse/scripts)
//   <mod>/blse/merge/<path>     KeyValues merged into the game file <path>; <path>.append, .prepend
//   <mod>/blse/maps/<map>.txt   entity patches for <map> (Stripper:Source format, entity_lump.h)
//   <mod>/blse/animations.txt   animation files added to models (model_anims.h, read there)
// Load order: mods/loadorder.txt (later lines win); folders not listed come last, alphabetically.
#include "message_bus.h"
#include "mod_paths.h"
#include <cstddef>
#include <string>
#include <utility>
#include <vector>
namespace blse {
struct ModInfo { std::string name; std::wstring dir; std::string dir_ansi; ModManifest manifest; };
// A mod folder that is present but not loaded (b0.5.48): switched off in loadorder.txt, or its mod.ini
// requirements are not met (the reason).
struct ModOff { std::string name, reason; };

// Scans <root>mods\, reads <root>mods\loadorder.txt, builds the index and hooks the file system.
// Once per process; later calls do nothing. `root` is Bin\loader\blse\ (with the backslash).
void mod_files_start(const std::wstring& root);
// Writes what happened before the log was open, and a summary. Call once the log is open.
void mod_files_report(void (*log)(const char*));
// Console file_trace: logs every file-system call (Open, Size, FileExists, GetLocalPath) whose
// path contains `text` (case and slashes ignored), up to 500 lines; empty or "off" stops. Prints
// what it did through `print`.
void mod_files_trace(const char* text, void (*print)(const char*));
// After each engine start (the launcher sets the search paths again): every mod folder as a last
// search path, for directory listings. Main thread.
void mod_files_mount_search_paths();
// an engine restart of the GOG Vampire.exe loads filesystem_stdio.dll
// again, at another address or the same one, and the hooks go with the old copy. This checks it
// (the module handle, and whether Open has its original bytes back) and then forgets the old hook
// state without writing to memory and hooks the new copy; mod files, merges, provided files and
// filters are served again. Does nothing when the hooks are still in place. Main thread; called by
// loaded_filesystem_stdio (through mod_files_start) and by the engine restart before
// mod_files_mount_search_paths.
void mod_files_filesystem_reloaded();
// True once after the layer found a reloaded filesystem_stdio.dll (for the engine restart's log line).
bool mod_files_reload_seen();
// The check itself (tests): the hooks were made for (or failed on) `examined`; `now` is the module
// loaded now. True if it was loaded again (another handle, null included, or the original code back).
bool mod_files_fs_loaded_again(const void* examined, const void* now, bool original_code_back);

const std::vector<ModInfo>& mod_list();      // enabled mods, lowest priority first
std::vector<ModOff> mods_off();              // present but not loaded, with the reason
// (b0.5.48) One mod folder, loaded or not: folder, name, version, author, description, requires,
// requires_blse (from its mod.ini), position (1 = lowest priority; 0 if not loaded), loaded (1/0),
// reason (why not). False if no such folder.
bool mod_info(const char* folder, std::vector<std::pair<std::string, std::string>>& out);
// The conflicts in what merges change (b0.5.48), found when the game first reads a merged file:
// "path: line 11: modA < modB" / "path: key a/b: modA < modB" (the last one wins).
std::size_t mod_file_count();                // game paths the mods provide
std::size_t mod_conflict_count();
// Which mod provides `path` ("" if none; "(merged)" if only merge files; "(provided)" if a script
// or plugin provides it).
std::string mod_file_owner(const char* path);
// The conflicts as lines "path: modA < modB" (the last one wins): files several mods replace,
// then lines and keys several mods' merges change (b0.5.48; known once the game read the file).
std::vector<std::string> mod_conflicts();
std::vector<std::wstring> mod_python_dirs(); // <mod>\python and its subfolders, highest priority first
std::vector<std::wstring> mod_script_dirs(); // <mod>\blse\scripts that exist, in load order
// 0.8: <mod>\blse\scripts with the mod folder name and mod.ini split_aware setting.
struct ModScriptDir { std::wstring dir; std::string mod; SplitAware split_aware = SplitAware::auto_detect; };
std::vector<ModScriptDir> mod_script_dir_entries();
// <mod>\blse\plugins that exist, in load order, with the mod's folder name.
std::vector<std::pair<std::wstring, std::string>> mod_plugin_dirs();

// vdata/system/stats.txt as mods changed it (merge, replacement, provided file or filter): the
// game's DLLs keep each stat group in a fixed array per character (Attributes 35, Abilities 13,
// Disciplines 17, ActiveDisciplines 17), and a different count
// only prints a developer warning before an extra entry writes over other character data. A built
// stats.txt with other counts is not served (the game reads its own; logged). "" if `text` fits,
// else why ("Disciplines has 18 Stat entries, the game has room for 17").
std::string stats_file_problem(const std::string& text);

// For game_files.cpp: how many bytes at `code` this layer replaced with a jump (0 if not hooked).
std::size_t mod_files_patched_prefix(const void* code);

// Scripts and plugins (main thread). A provided file replaces the game's and every mod's file
// (merges still apply); data null removes it. Filters change a file's bytes when it is built:
// `path` may contain '*' and '?'. They run on the main thread only (a file first opened on another
// thread is built without them, and the log says so). The game keeps many files it read; a change
// reaches only files it opens later.
typedef bool (*FileFilterFn)(void* user, const char* path, std::string& data); // true: changed
typedef bool (*MapFilterFn)(void* user, const char* map, std::string& entities);
bool mod_provide_file(const char* path, const char* data, std::size_t size);
bool mod_add_file_filter(Owner owner, const char* path, FileFilterFn fn, void* user);
bool mod_add_map_filter(Owner owner, MapFilterFn fn, void* user);
void mod_remove_filters(Owner owner);

// From LevelInit (main thread): the entity text the server should parse, `entities` itself when
// nothing changes it. A changed text stays valid until the next call.
const char* mod_patch_map_entities(const char* map, const char* entities);

// Tests: binds the layer to a fake file system (Open/Size/Exists/LocalPath/Read/Close) instead of
// filesystem_stdio, with `root` as Bin\loader\blse\.
struct ModFsFunctions {
    void* (*open)(const char* name, const char* options);
    unsigned (*size_name)(const char* name);
    bool (*exists)(const char* name);
    unsigned (*size)(void* handle);
    int (*read)(void* buffer, int size, void* handle);
    void (*close)(void* handle);
};
void mod_files_test_start(const std::wstring& root, const ModFsFunctions* fake);
// Tests: what the hooks would do. Returns the name the file system is given for `name` (an
// absolute path when redirected, else `name`).
std::string mod_files_test_resolve(const char* name);
void mod_files_test_reset();
// Tests (fake file system only): as if the hooks were made in `examined`, runs the engine restart's
// check with the module `now` and whether Open's original code is back. True if the hook state was
// forgotten and made again; `cleared` then tells that no pointer of the old copy is left.
bool mod_files_test_reload(const void* examined, const void* now, bool original_code_back, bool* cleared = nullptr);
}
#endif
