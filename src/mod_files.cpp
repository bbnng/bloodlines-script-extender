// Mod content folders: see mod_files.h.
#include "mod_files.h"
#include "entity_lump.h"
#include "host_info.h"
#include "inline_hook.h"
#include "keyvalues_merge.h"
#include "log.h"
#include "mod_folders.h"
#include "mod_paths.h"
#include "module_check.h"
#include "patch_registry.h"
#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <memory>
namespace blse {
namespace {
// ---------------------------------------------------------------- filesystem_stdio.dll (F2)
constexpr std::uintptr_t rva_vtable = 0x1D1E8;
struct HookSpec {
    int slot;
    std::uintptr_t rva;
    unsigned char code[13]; // checked
    std::size_t check, relocate; // bytes compared; bytes moved into the trampoline (whole instructions)
};
const HookSpec hook_specs[] = {
    {0, 0x2FA0, {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x2C, 0x53, 0x56, 0x8B, 0x75, 0x0C, 0x57}, 12, 6},       // Open
    {7, 0x3900, {0x53, 0x55, 0x56, 0x8B, 0xF1, 0x33, 0xED, 0x57, 0x8B, 0x46, 0x3C, 0x85, 0xC0}, 13, 5}, // Size(name)
    {9, 0x3990, {0x51, 0x8B, 0x44, 0x24, 0x0C, 0x53, 0x55, 0x56, 0x85, 0xC0, 0x57, 0x8B, 0xF1}, 13, 5}, // FileExists
    {27, 0x4620, {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x34, 0x8B, 0x41, 0x3C, 0x53, 0x56, 0x33, 0xF6}, 13, 6}, // GetLocalPathLen
    {28, 0x4720, {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x30, 0x8B, 0x41, 0x3C, 0x53, 0x56, 0x33, 0xF6}, 13, 6}, // GetLocalPath
};
enum { h_open, h_size_name, h_exists, h_local_len, h_local_path, hook_count };
// Read through the file system itself (merge bases): the functions game_files.cpp checks too.
const unsigned char code_close[15] = {0x83, 0xEC, 0x4C, 0x53, 0x55, 0x56, 0x8B, 0x74, 0x24, 0x5C, 0x57, 0x8B, 0xF9, 0x85, 0xF6};
const unsigned char code_read[11] = {0x56, 0x8B, 0x74, 0x24, 0x10, 0x57, 0x8B, 0xF9, 0x85, 0xF6, 0x75};
const unsigned char code_size[7] = {0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x75};
constexpr int slot_add_search_path = 11;
// The step of Open, Size(name) and FileExists that looks in ONE search path (this, search path, name,
// mode; returns the opened file or null), the function that gives a search path's folder, and the table.
constexpr std::uintptr_t rva_open_in_path = 0x2A50, rva_path_text = 0xCB60;
const unsigned char code_open_in_path[13] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x44, 0x53, 0x8B, 0x5D, 0x08, 0x56, 0x8B, 0x75};
const unsigned char code_path_text[8] = {0x51, 0x8B, 0x09, 0x8B, 0xC4, 0x89, 0x08, 0xE8};
constexpr std::size_t open_in_path_relocate = 6;
constexpr int off_paths = 0x30, off_path_count = 0x3C, path_stride = 76, off_path_is_pack = 13;

typedef void* (__fastcall* OpenFn)(void*, void*, const char*, const char*, const char*);
typedef unsigned (__fastcall* SizeNameFn)(void*, void*, const char*);
typedef bool (__fastcall* ExistsFn)(void*, void*, const char*, const char*);
typedef int (__fastcall* LocalLenFn)(void*, void*, const char*);
typedef char* (__fastcall* LocalPathFn)(void*, void*, const char*, char*);
typedef void (__fastcall* CloseFn)(void*, void*, void*);
typedef int (__fastcall* ReadFn)(void*, void*, void*, int, void*);
typedef unsigned (__fastcall* SizeFn)(void*, void*, void*);
typedef void (__fastcall* AddPathFn)(void*, void*, const char*, const char*);
typedef void* (__fastcall* OpenInPathFn)(void*, void*, const unsigned char*, const char*, const char*);
typedef const char* (__fastcall* PathTextFn)(const unsigned char*, void*);

struct MapPatchFile { int mod; std::wstring file; };
struct FileFilter { Owner owner; std::string pattern; FileFilterFn fn; void* user; };
struct MapFilter { Owner owner; MapFilterFn fn; void* user; };
struct Built { std::string target; unsigned generation = 0; bool exists = false; };

struct MountedMod { std::uint32_t symbol; std::size_t mod; }; // a search path that is a mod folder

struct State {
    bool started = false;
    std::wstring root;
    std::vector<ModInfo> mods;
    std::vector<std::string> disabled, unlisted;
    std::vector<ModOff> refused;           // present, enabled in loadorder.txt, but requirements not met
    std::map<std::string, ModManifest> manifests; // every present folder's valid mod.ini, by lower-case name (mod_info)
    std::vector<std::string> content_conflicts; // lines / keys several mods' merges change (guarded by `lock`)
    ModFileIndex index;
    std::map<std::string, std::vector<MapPatchFile>> map_patches; // map name (lower case)
    std::vector<std::string> pending_log; // lines before the log was open
    bool log_ready = false;
    // file system
    HMODULE fs = nullptr;
    void* fs_object = nullptr; // the file system ("this"), learned from the first hooked call
    void** vtable = nullptr;
    InlineHook hooks[hook_count];
    void* original[hook_count] = {};
    bool hooked = false, hook_failed = false;
    HMODULE examined = nullptr; // the filesystem_stdio.dll install_hooks last looked at (hooked or failed)
    bool reload_seen = false;   // a reload was found since mod_files_reload_seen() last asked
    ModFolders folders;                // which folders the mods have (mod_files_mount_search_paths)
    std::vector<MountedMod> mounted;   // written on the main thread before the hook below, then only read
    InlineHook path_hook;              // rva_open_in_path
    CloseFn fs_close = nullptr;
    ReadFn fs_read = nullptr;
    SizeFn fs_size = nullptr;
    const ModFsFunctions* fake = nullptr;
    // scripts and plugins; guarded by `lock`
    CRITICAL_SECTION lock;
    volatile LONG dynamic = 0; // provided files or filters exist
    unsigned generation = 1;   // bumped by every change; built copies of an older one are rebuilt
    std::map<std::string, std::string> provided;
    std::vector<FileFilter> filters;
    std::vector<MapFilter> map_filters;
    std::map<std::string, Built> built;
    DWORD building_thread = 0; // inside a build: the file system answers as without mods
    DWORD main_thread = 0;
    unsigned off_thread_notes = 0;
    std::string patched_entities;
    std::set<std::string> served_logged; // paths whose first use by the game was logged (guarded by `lock`)
    volatile LONG served_full = 0;       // set to 1 once served_logged hits 300 entries (skips lock)
    // console file_trace: every hooked call whose path contains trace_text (lower case, '/')
    volatile LONG trace_on = 0;
    volatile LONG trace_lines = 0;
    char trace_text[64] = {}; // guarded by `lock`
};
State* st = nullptr;

State& state() {
    if (!st) {
        st = new State(); // never freed: the hooks may run until the process ends
        InitializeCriticalSection(&st->lock);
    }
    return *st;
}

void note(const char* format, ...) {
    char line[1024];
    va_list args;
    va_start(args, format);
    vsnprintf_s(line, sizeof(line), _TRUNCATE, format, args);
    va_end(args);
    State& s = state();
    EnterCriticalSection(&s.lock);
    const bool ready = s.log_ready;
    if (!ready && s.pending_log.size() < 500) { try { s.pending_log.push_back(line); } catch (...) {} }
    LeaveCriticalSection(&s.lock);
    if (ready) log::write(line);
}

struct Lock {
    explicit Lock(State& s) : s_(s) { EnterCriticalSection(&s_.lock); }
    ~Lock() { LeaveCriticalSection(&s_.lock); }
    State& s_;
};

std::string ansi(const std::wstring& w, bool* lossless = nullptr) {
    if (lossless) *lossless = true;
    if (w.empty()) return std::string();
    BOOL used_default = FALSE;
    const int n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.c_str(), -1, nullptr, 0, nullptr, &used_default);
    if (n <= 0) { if (lossless) *lossless = false; return std::string(); }
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.c_str(), -1, &s[0], n, nullptr, &used_default);
    s.resize(static_cast<std::size_t>(n - 1));
    if (used_default && lossless) *lossless = false;
    return s;
}
// A path the game's ANSI file functions can open: the path itself, or its 8.3 short form.
bool ansi_path(const std::wstring& w, std::string& out) {
    bool ok = false;
    out = ansi(w, &ok);
    if (ok) return true;
    wchar_t shorter[MAX_PATH];
    const DWORD n = GetShortPathNameW(w.c_str(), shorter, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    out = ansi(shorter, &ok);
    return ok;
}
std::string utf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    s.resize(static_cast<std::size_t>(n - 1));
    return s;
}
std::wstring wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), -1, nullptr, 0);
    const UINT cp = n > 0 ? CP_UTF8 : CP_ACP;
    const int m = MultiByteToWideChar(cp, 0, s.c_str(), -1, nullptr, 0);
    if (m <= 0) return std::wstring();
    std::wstring w(static_cast<std::size_t>(m), L'\0');
    MultiByteToWideChar(cp, 0, s.c_str(), -1, &w[0], m);
    w.resize(static_cast<std::size_t>(m - 1));
    return w;
}
std::wstring from_ansi(const std::string& s) { // a path ansi_path made (a full file's `file`)
    if (s.empty()) return std::wstring();
    const int m = MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, nullptr, 0);
    if (m <= 0) return std::wstring();
    std::wstring w(static_cast<std::size_t>(m), L'\0');
    MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, &w[0], m);
    w.resize(static_cast<std::size_t>(m - 1));
    return w;
}
bool read_disk(const std::wstring& path, std::string& out, std::size_t limit = 64u << 20) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart >= 0 && static_cast<unsigned long long>(size.QuadPart) <= limit;
    if (ok) {
        try { out.assign(static_cast<std::size_t>(size.QuadPart), '\0'); } catch (...) { ok = false; }
        DWORD n = 0;
        if (ok && !out.empty()) ok = ReadFile(f, &out[0], static_cast<DWORD>(out.size()), &n, nullptr) && n == out.size();
    }
    LARGE_INTEGER after = {};
    ok = ok && GetFileSizeEx(f, &after) && after.QuadPart == size.QuadPart;
    CloseHandle(f);
    if (!ok) out.clear();
    return ok;
}
bool write_disk(const std::wstring& path, const std::string& data) {
    for (std::size_t i = path.find(L'\\', 3); i != std::wstring::npos; i = path.find(L'\\', i + 1))
        CreateDirectoryW(path.substr(0, i).c_str(), nullptr);
    const std::wstring temp = path + L".tmp";
    HANDLE f = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    const bool ok = (data.empty() || WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &n, nullptr)) && n == data.size();
    CloseHandle(f);
    if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(temp.c_str()); return false; }
    return true;
}
bool is_dir(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
std::string lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
std::string to_game(const std::wstring& rel) { // a path relative to a mod folder, as the game spells it
    std::string s = ansi(rel);
    for (char& c : s) if (c == '\\') c = '/';
    return s;
}

// ---------------------------------------------------------------- scanning
unsigned scanned = 0;
constexpr unsigned max_files = 200000;
void scan_tree(const std::wstring& dir, const std::wstring& rel, std::vector<std::wstring>& out, unsigned depth = 0) {
    if (depth > 64) return; // also bound an ordinary, directory-only tree
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (scanned >= max_files) break; // the cap is reached: the rest is not walked either
        const std::wstring name = d.cFileName;
        if (name == L"." || name == L"..") continue;
        // Linked folders and files (junctions, symbolic links: mod managers install mods this way, and
        // modders link their work folders) are followed. A link back to a parent folder cannot loop:
        // the depth limit above ends it.
        if (d.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) continue;
        const std::wstring r = rel.empty() ? name : rel + L"\\" + name;
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) scan_tree(dir + L"\\" + name, r, out, depth + 1);
        else if (scanned < max_files) { out.push_back(r); ++scanned; }
    } while (FindNextFileW(h, &d));
    FindClose(h);
}
bool skipped_game_path(const std::string& key) {
    // Never served from a mod: the player's saves and settings, and the Python folder (Python reads
    // it itself, through sys.path).
    return key.compare(0, 5, "save/") == 0 || key == "cfg/config.cfg" || key.compare(0, 7, "python/") == 0 ||
           key.find('/') == std::string::npos; // files at the top of the mod folder (readme, mod.ini)
}

void scan_mod(State& s, int index) {
    const ModInfo& m = s.mods[static_cast<std::size_t>(index)];
    std::vector<std::wstring> files;
    scan_tree(m.dir, L"", files);
    unsigned game = 0, merges = 0, maps = 0, refused = 0;
    for (const auto& rel : files) {
        std::string key;
        const std::string spelled = to_game(rel);
        const std::wstring full = m.dir + L"\\" + rel;
        const std::string low = lower(spelled);
        if (low.compare(0, 5, "blse/") == 0) {
            if (low.compare(0, 11, "blse/merge/") == 0) {
                std::string path;
                ModFileKind kind;
                merge_target(spelled.substr(11), path, kind);
                // Not into the player's saves and settings either (as for full files).
                if (normalize_game_path(path, key) && skipped_game_path(key)) {
                    note("mods: %s: blse/merge/%s is ignored (saves, cfg/config.cfg, python/ and top-level files are never changed)", m.name.c_str(), key.c_str());
                    continue;
                }
                if (s.index.add(index, path, kind, utf8(full))) ++merges;
                else ++refused;
            } else if (low.compare(0, 10, "blse/maps/") == 0 && low.size() > 14 && low.compare(low.size() - 4, 4, ".txt") == 0 &&
                       low.find('/', 10) == std::string::npos) {
                s.map_patches[low.substr(10, low.size() - 14)].push_back({index, full});
                ++maps;
            }
            continue; // blse/scripts and anything else there: not game files
        }
        if (!normalize_game_path(spelled, key) || skipped_game_path(key)) continue;
        std::string target;
        if (!ansi_path(full, target) || target.size() > max_game_path) { ++refused; continue; }
        if (s.index.add(index, spelled, ModFileKind::replace, target)) ++game;
        else ++refused;
    }
    note("mods: %s: %u game file(s), %u merge file(s), %u map patch file(s)%s", m.name.c_str(), game, merges, maps,
         refused ? " (some files skipped: their paths are too long or cannot be named in the game's code page)" : "");
}

// ---------------------------------------------------------------- answering the file system
bool reading(const char* options) {
    return options && std::strchr(options, 'r') && !std::strchr(options, '+') && !std::strchr(options, 'w') && !std::strchr(options, 'a');
}
bool filter_matches(const State& s, const std::string& key) {
    for (const auto& f : s.filters)
        if (wildcard_match(f.pattern.c_str(), key.c_str())) return true;
    return false;
}

// The base of a built file: what the game would read without this layer's merges.
enum class BaseRead { missing, success, error };
BaseRead read_base(State& s, const std::string& key, const ModFileEntry* e, std::string& out) {
    out.clear();
    // An indexed overlay is required, even if it vanished since the startup scan.
    if (e && e->winner >= 0)
        return read_disk(from_ansi(e->sources[static_cast<std::size_t>(e->winner)].file), out) ? BaseRead::success : BaseRead::error;
    if (!s.fake && (!s.fs_object || !s.original[h_open] || !s.original[h_exists] || !s.fs_read || !s.fs_size || !s.fs_close))
        return BaseRead::error;
    const bool exists = s.fake ? s.fake->exists(key.c_str()) :
        reinterpret_cast<ExistsFn>(s.original[h_exists])(s.fs_object, nullptr, key.c_str(), nullptr);
    void* h = s.fake ? s.fake->open(key.c_str(), "rb") :
        reinterpret_cast<OpenFn>(s.original[h_open])(s.fs_object, nullptr, key.c_str(), "rb", nullptr);
    // The game says it has no such file: missing (a merge then builds a new file). Its search over
    // paths and packs may leave any Windows error code, so that is not consulted.
    if (!h) return !exists ? BaseRead::missing : BaseRead::error;
    auto size = [&]() { return s.fake ? s.fake->size(h) : s.fs_size(s.fs_object, nullptr, h); };
    bool ok = false;
    try {
        const unsigned n = size();
        if (n <= (64u << 20)) {
            out.assign(n, '\0');
            const int got = !n ? 0 : s.fake ? s.fake->read(&out[0], static_cast<int>(n), h) :
                s.fs_read(s.fs_object, nullptr, &out[0], static_cast<int>(n), h);
            ok = got == static_cast<int>(n) && size() == n;
        }
    } catch (...) {} // close the acquired handle even on allocation failure
    if (s.fake) s.fake->close(h); else s.fs_close(s.fs_object, nullptr, h);
    if (!ok) out.clear();
    return ok ? BaseRead::success : BaseRead::error;
}
const char* const stats_key = "vdata/system/stats.txt";

// Builds `key` into the cache (lock held). Null if there is nothing to serve.
const Built* build(State& s, const std::string& key, const ModFileEntry* e) {
    Built& b = s.built[key];
    if (b.generation == s.generation) return b.exists ? &b : nullptr;
    b.generation = s.generation;
    b.exists = false;
    s.building_thread = GetCurrentThreadId();
    std::string data;
    bool have = false;
    try {
        const auto p = s.provided.find(key);
        if (p != s.provided.end()) { data = p->second; have = true; }
        else {
            const BaseRead result = read_base(s, key, e, data);
            if (result == BaseRead::error) {
                note("mods: %s: cannot read merge base; build deferred", key.c_str());
                b.generation = 0; // a transient error must not poison this generation
                s.building_thread = 0;
                return nullptr;
            }
            have = result == BaseRead::success;
        }
        if (e) {
            // Who changed which line or key, for the conflict notes (merges apply in load order, so
            // the later mod wins).
            std::map<std::string, int> changed_by;
            auto claim = [&](const std::string& what, int mod) {
                const auto it = changed_by.find(what);
                if (it != changed_by.end() && it->second != mod) {
                    const std::string line = key + ": " + what + ": " + s.mods[static_cast<std::size_t>(it->second)].name + " < " +
                                             s.mods[static_cast<std::size_t>(mod)].name;
                    if (std::find(s.content_conflicts.begin(), s.content_conflicts.end(), line) == s.content_conflicts.end() &&
                        s.content_conflicts.size() < 1000) {
                        s.content_conflicts.push_back(line);
                        note("mods: conflict: %s (the last one wins)", line.c_str());
                    }
                }
                changed_by[what] = mod;
            };
            for (const auto& src : e->sources) {
                if (src.kind == ModFileKind::replace) continue;
                std::string add;
                if (!read_disk(wide(src.file), add)) {
                    note("mods: %s: cannot read %s; build deferred", key.c_str(), src.file.c_str());
                    b.generation = 0;
                    s.building_thread = 0;
                    return nullptr;
                }
                const char* mod_name = s.mods[static_cast<std::size_t>(src.mod)].name.c_str();
                if (src.kind == ModFileKind::append) { append_text(data, add); have = true; }
                else if (src.kind == ModFileKind::prepend) { prepend_text(data, add); have = true; }
                else if (src.kind == ModFileKind::merge_lines) {
                    std::vector<int> numbers;
                    if (merge_dlg_lines(data, add, &numbers)) {
                        have = true;
                        for (int n : numbers) claim("line " + std::to_string(n), src.mod);
                    } else note("mods: %s: line merge from %s has no rows (\"{ number }{ text }...\" lines); skipped", key.c_str(), mod_name);
                } else {
                    std::string error;
                    std::vector<std::string> skipped;
                    if (merge_keyvalues_text(data, add, &error, &skipped)) {
                        have = true;
                        for (std::size_t i = 0; i < skipped.size() && i < 20; ++i)
                            note("mods: %s: merge from %s: skipped %s", key.c_str(), mod_name, skipped[i].c_str());
                        std::vector<KvNode> nodes;
                        if (parse_keyvalues(add, nodes))
                            for (const auto& path : keyvalues_touched(nodes)) claim("key " + path, src.mod);
                    } else note("mods: %s: merge from %s skipped: %s", key.c_str(), mod_name, error.c_str());
                }
            }
        }
        const bool main = GetCurrentThreadId() == s.main_thread || s.fake;
        for (std::size_t i = 0; i < s.filters.size(); ++i) {
            const FileFilter f = s.filters[i]; // a filter may add filters
            if (!wildcard_match(f.pattern.c_str(), key.c_str())) continue;
            if (!main) {
                if (s.off_thread_notes++ < 20) note("mods: %s was first opened on another thread: built without the filters of scripts and plugins", key.c_str());
                break;
            }
            if (!have) continue; // nothing to filter (a provided file creates one)
            std::string changed = data;
            if (f.fn(f.user, key.c_str(), changed)) data.swap(changed);
        }
        if (have && key == stats_key) {
            const std::string why = stats_file_problem(data);
            if (!why.empty()) {
                note("mods: %s: the mods' version is not used, the game reads its own: %s (each stat group has a fixed size in the "
                     "game's DLLs; a bigger one overwrites other character data)", key.c_str(), why.c_str());
                have = false;
            }
        }
        if (have) {
            std::wstring path = s.root + L"cache\\files\\" + wide(key);
            for (wchar_t& c : path) if (c == L'/') c = L'\\';
            std::string old;
            const bool same = read_disk(path, old) && old == data;
            if (same || write_disk(path, data)) {
                if (b.target.empty() && !ansi_path(path, b.target)) b.target.clear();
                b.exists = !b.target.empty() && b.target.size() <= max_game_path;
            }
            if (!b.exists) note("mods: %s: the built copy cannot be written to blse\\cache (the game reads its own file)", key.c_str());
        }
    } catch (...) {
        b.generation = 0;
        note("mods: %s: out of memory while building it", key.c_str());
    }
    s.building_thread = 0;
    return b.exists ? &b : nullptr;
}

// The name the file system should look up for `name`: a mod's file, a built copy, or null (as is).
// One normalization and one binary search for every file the game opens; the lock only when
// scripts or plugins provide files or filters, or the file has merges.
const char* resolve(const char* name, std::string& scratch, bool* in_index = nullptr) {
    if (in_index) *in_index = false;
    State& s = *st;
    char key[max_game_path + 1];
    if (!name || !normalize_game_path(name, key)) return nullptr;
    const ModFileEntry* e = s.index.find(key);
    if (in_index) *in_index = (e != nullptr);
    const bool dynamic = s.dynamic != 0;
    if (!e && !dynamic) return nullptr;
    const bool checked = !std::strcmp(key, stats_key); // a mod's stats.txt is checked before it is served (stats_file_problem)
    if (e && !dynamic && !e->needs_build() && !checked) return e->winner >= 0 ? e->sources[static_cast<std::size_t>(e->winner)].file.c_str() : nullptr;
    Lock lock(s);
    if (s.building_thread == GetCurrentThreadId()) return nullptr; // reading a base inside a build
    try {
        const std::string k(key);
        const bool wanted = (e && (e->needs_build() || checked)) || (dynamic && (s.provided.count(k) || filter_matches(s, k)));
        if (!wanted) return e && e->winner >= 0 ? e->sources[static_cast<std::size_t>(e->winner)].file.c_str() : nullptr;
        const Built* b = build(s, k, e);
        if (!b) return nullptr;
        scratch = b->target; // a copy: another thread may rebuild while the caller uses it
        return scratch.c_str();
    } catch (...) {
        return nullptr;
    }
}

void learn(void* fs) { if (!st->fs_object) st->fs_object = fs; }

// The first time the game opens a path a mod provides or changes: which file it got (b0.5.48;
// once per path and run, at most 300 lines), so a mod author sees what the game really read.
void note_served(const char* name, const char* options, const char* target, bool opened) {
    State& s = *st;
    if (s.served_full) return;
    char key[max_game_path + 1];
    if (!name || !normalize_game_path(name, key) || !s.index.find(key)) return;
    {
        Lock lock(s);
        if (s.served_logged.size() >= 300) { s.served_full = 1; return; }
        if (!s.served_logged.insert(key).second) return;
        if (s.served_logged.size() >= 300) s.served_full = 1;
    }
    if (!target) note("mods: the game opened %s (\"%s\") as it is: not for reading, or no mod file to serve", key, options ? options : "");
    else if (!opened) note("mods: %s: %s could not be opened; the game's own file is used", key, target);
    else note("mods: the game read %s from %s", key, target);
}

// Console file_trace: one log line per file-system call whose path contains the traced text, so a
// mod author sees what the game asks for, under which name, and what it got (at most 500 lines).
constexpr LONG trace_limit = 500;
void trace(const char* call, const char* name, const char* extra, const char* target, long result) {
    State& s = *st;
    if (!s.trace_on || !name) return;
    char text[sizeof(s.trace_text)];
    {
        Lock lock(s);
        std::memcpy(text, s.trace_text, sizeof(text));
    }
    char low[max_game_path + 1];
    std::size_t n = 0;
    for (; name[n] && n < max_game_path; ++n) {
        const char c = name[n] == '\\' ? '/' : name[n];
        low[n] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    low[n] = 0;
    if (!text[0] || !std::strstr(low, text)) return;
    const LONG line = InterlockedIncrement(&s.trace_lines);
    if (line > trace_limit) {
        if (line == trace_limit + 1) note("files: trace: %ld lines, stopped (file_trace <text> starts again)", trace_limit);
        return;
    }
    note("files: trace: %s(\"%s\"%s%s%s) -> %ld%s%s (thread %lu)", call, name, extra ? ", \"" : "", extra ? extra : "", extra ? "\"" : "",
         result, target ? ", mod file " : "", target ? target : "", GetCurrentThreadId());
}

// The detours call hooks[i].original(): it is set before the jump is written. s.original[i] is
// filled only after install() returns, so another thread could enter a detour before it exists.
void* __fastcall hook_open(void* fs, void* edx, const char* name, const char* options, const char* path_id) {
    auto orig = reinterpret_cast<OpenFn>(st->hooks[h_open].original());
    learn(fs);
    if (!reading(options)) {
        void* w = orig(fs, edx, name, options, path_id);
        try { note_served(name, options, nullptr, w != nullptr); } catch (...) {}
        try { trace("Open", name, options, nullptr, w != nullptr); } catch (...) {}
        return w;
    }
    std::string scratch;
    bool in_index = false;
    const char* target = resolve(name, scratch, &in_index);
    void* h = target ? orig(fs, edx, target, options, path_id) : nullptr;
    if (in_index && !st->served_full) try { note_served(name, options, target, h != nullptr); } catch (...) {}
    void* r = h ? h : orig(fs, edx, name, options, path_id);
    try { trace("Open", name, options, h ? target : nullptr, r != nullptr); } catch (...) {}
    return r;
}
unsigned __fastcall hook_size_name(void* fs, void* edx, const char* name) {
    auto orig = reinterpret_cast<SizeNameFn>(st->hooks[h_size_name].original());
    learn(fs);
    std::string scratch;
    const char* target = resolve(name, scratch);
    if (target) {
        const unsigned n = orig(fs, edx, target);
        // 0 is also "not found": an empty mod file keeps its size (not the game file's).
        if (n || GetFileAttributesA(target) != INVALID_FILE_ATTRIBUTES) {
            try { trace("Size", name, nullptr, target, static_cast<long>(n)); } catch (...) {}
            return n;
        }
    }
    const unsigned n = orig(fs, edx, name);
    try { trace("Size", name, nullptr, nullptr, static_cast<long>(n)); } catch (...) {}
    return n;
}
bool __fastcall hook_exists(void* fs, void* edx, const char* name, const char* path_id) {
    auto orig = reinterpret_cast<ExistsFn>(st->hooks[h_exists].original());
    learn(fs);
    std::string scratch;
    const char* target = resolve(name, scratch);
    const bool mod = target && orig(fs, edx, target, path_id);
    const bool r = mod || orig(fs, edx, name, path_id);
    try { trace("FileExists", name, path_id, mod ? target : nullptr, r); } catch (...) {}
    return r;
}
int __fastcall hook_local_len(void* fs, void* edx, const char* name) {
    learn(fs);
    std::string scratch;
    const char* target = resolve(name, scratch);
    if (target && GetFileAttributesA(target) != INVALID_FILE_ATTRIBUTES) {
        try { trace("GetLocalPathLen", name, nullptr, target, static_cast<long>(std::strlen(target))); } catch (...) {}
        return static_cast<int>(std::strlen(target));
    }
    const int n = reinterpret_cast<LocalLenFn>(st->hooks[h_local_len].original())(fs, edx, name);
    try { trace("GetLocalPathLen", name, nullptr, nullptr, n); } catch (...) {}
    return n;
}
char* __fastcall hook_local_path(void* fs, void* edx, const char* name, char* out) {
    learn(fs);
    std::string scratch;
    const char* target = resolve(name, scratch);
    if (target && out && GetFileAttributesA(target) != INVALID_FILE_ATTRIBUTES) {
        std::size_t i = 0;
        for (; target[i]; ++i) out[i] = target[i] == '\\' ? '/' : target[i]; // as the original writes it
        out[i] = 0;
        try { trace("GetLocalPath", name, nullptr, target, 1); } catch (...) {}
        return out;
    }
    char* r = reinterpret_cast<LocalPathFn>(st->hooks[h_local_path].original())(fs, edx, name, out);
    try { trace("GetLocalPath", name, r, nullptr, r != nullptr); } catch (...) {}
    return r;
}
void* const detours[hook_count] = {reinterpret_cast<void*>(&hook_open), reinterpret_cast<void*>(&hook_size_name),
                                    reinterpret_cast<void*>(&hook_exists), reinterpret_cast<void*>(&hook_local_len),
                                    reinterpret_cast<void*>(&hook_local_path)};

bool code_is(const void* code, const unsigned char* expected, std::size_t size) {
    __try { return code && std::memcmp(code, expected, size) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* read_slot(void** vtable, int i) {
    __try { return vtable[i]; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// A mod folder as a search path: it is there for listings (FindFirst) and for files a mod writes while
// the game runs; the mods' other files are served by the index before the search. Without this, every
// file the game asks for and nobody has costs a failed disk open per mod.
void* __fastcall hook_open_in_path(void* fs, void* edx, const unsigned char* path, const char* name, const char* options) {
    State& s = *st;
    if (path && !path[off_path_is_pack] && reading(options)) {
        std::uint32_t symbol = 0;
        std::memcpy(&symbol, path, sizeof(symbol));
        for (const MountedMod& m : s.mounted)
            if (m.symbol == symbol) {
                if (!s.folders.may_have(m.mod, name)) return nullptr;
                break;
            }
    }
    return reinterpret_cast<OpenInPathFn>(s.path_hook.original())(fs, edx, path, name, options);
}

bool path_row(const unsigned char* row, PathTextFn text, std::uint32_t& symbol, char (&folder)[1024]) {
    __try {
        if (row[off_path_is_pack]) return false;
        std::memcpy(&symbol, row, sizeof(symbol));
        const char* t = text(row, nullptr);
        std::size_t n = 0;
        for (; t && t[n] && n + 1 < sizeof(folder); ++n) {
            const char c = t[n] == '\\' ? '/' : t[n];
            folder[n] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }
        while (n && folder[n - 1] == '/') --n;
        folder[n] = 0;
        return n != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool read_mounted_rows(State& s, const unsigned char* table, int count, PathTextFn text, std::vector<MountedMod>& out) {
    std::vector<std::string> wanted;
    for (const auto& m : s.mods) {
        std::string dir = lower(m.dir_ansi);
        std::replace(dir.begin(), dir.end(), '\\', '/');
        wanted.push_back(dir);
    }
    for (int i = 0; i < count; ++i) {
        std::uint32_t symbol = 0;
        char folder[1024];
        if (!path_row(table + static_cast<std::size_t>(i) * path_stride, text, symbol, folder)) continue;
        for (std::size_t m = 0; m < wanted.size(); ++m)
            if (!wanted[m].empty() && wanted[m] == folder) { out.push_back({symbol, m}); break; }
    }
    return !out.empty();
}

// Finds the mod folders among the file system's search paths.
bool read_mounted(State& s, void* fs, std::vector<MountedMod>& out) {
    const auto text = reinterpret_cast<PathTextFn>(reinterpret_cast<std::uintptr_t>(s.fs) + rva_path_text);
    const unsigned char* table = nullptr;
    int count = 0;
    __try {
        table = *reinterpret_cast<const unsigned char* const*>(static_cast<const unsigned char*>(fs) + off_paths);
        count = *reinterpret_cast<const int*>(static_cast<const unsigned char*>(fs) + off_path_count);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    if (!table || count <= 0 || count > 4096) return false;
    return read_mounted_rows(s, table, count, text, out);
}

// Skips the disk for mods that cannot have a file. Optional: without it every lookup goes to the disk.
void skip_mod_lookups(State& s, void* fs) {
    if (s.path_hook.original()) return; // already there (the launcher set the search paths again)
    auto* target = reinterpret_cast<unsigned char*>(s.fs) + rva_open_in_path;
    if (!code_is(target, code_open_in_path, sizeof(code_open_in_path)) ||
        !code_is(reinterpret_cast<unsigned char*>(s.fs) + rva_path_text, code_path_text, sizeof(code_path_text))) {
        note("mods: files that do not exist are looked up on the disk in every mod folder: the file system's code differs");
        return;
    }
    // Mod Organizer's virtual folders: a folder made in play appears elsewhere, where nothing watches.
    if (GetModuleHandleW(L"usvfs_x86.dll") || GetModuleHandleW(L"usvfs.dll")) return;
    std::vector<MountedMod> mounted;
    if (!read_mounted(s, fs, mounted)) return;
    std::vector<std::wstring> dirs;
    for (const auto& m : s.mods) dirs.push_back(m.dir);
    if (!s.folders.active() && !s.folders.start(s.root + L"mods", dirs)) {
        note("mods: files that do not exist are looked up on the disk in every mod folder: the mods folder cannot be watched (Windows error %lu)", GetLastError());
        return;
    }
    s.mounted.swap(mounted);
    const HookResult r = s.path_hook.install(target, code_open_in_path, open_in_path_relocate, reinterpret_cast<void*>(&hook_open_in_path),
                                             internal_owner, "BLSE: mod folders (missing files)");
    if (r != HookResult::installed && r != HookResult::already_installed)
        note("mods: files that do not exist are looked up on the disk in every mod folder: %s", describe(r));
    else note("mods: %u folder(s) in the mod folders known; a missing file is not searched in mods without its folder",
              static_cast<unsigned>(s.folders.folder_count()));
}

// Checks every slot and its code before changing anything. Main thread.
bool install_hooks(State& s) {
    if (s.hooked || s.fake) return s.hooked || s.fake;
    if (s.hook_failed) return false;
    HMODULE fs = GetModuleHandleW(L"filesystem_stdio.dll");
    if (!fs) return false; // not loaded yet: tried again later
    s.examined = fs;
    const auto base = reinterpret_cast<std::uintptr_t>(fs);
    auto** vtable = reinterpret_cast<void**>(base + rva_vtable);
    const char* why = nullptr;
    void* slots[hook_count] = {};
    for (int i = 0; i < hook_count && !why; ++i) {
        const HookSpec& h = hook_specs[i];
        slots[i] = read_slot(vtable, h.slot);
        if (reinterpret_cast<std::uintptr_t>(slots[i]) != base + h.rva) why = "the file system's table of functions differs";
        else if (!is_module_code(fs, slots[i]) || !code_is(slots[i], h.code, h.check)) why = "the file system's code differs (another build, or another mod patched it)";
    }
    void* close = read_slot(vtable, 1);
    void* read = read_slot(vtable, 2);
    void* size = read_slot(vtable, 6);
    if (!why && (!code_is(close, code_close, sizeof(code_close)) || !code_is(read, code_read, sizeof(code_read)) || !code_is(size, code_size, sizeof(code_size))))
        why = "the file system's read functions differ";
    if (why) {
        s.hook_failed = true;
        note("mods: the mod folders are unavailable: %s", why);
        return false;
    }
    s.fs = fs;
    s.vtable = vtable;
    s.fs_close = reinterpret_cast<CloseFn>(close);
    s.fs_read = reinterpret_cast<ReadFn>(read);
    s.fs_size = reinterpret_cast<SizeFn>(size);
    for (int i = 0; i < hook_count; ++i) {
        const HookSpec& h = hook_specs[i];
        const HookResult r = s.hooks[i].install(slots[i], h.code, h.relocate, detours[i], internal_owner, "BLSE: mod folders");
        if (r != HookResult::installed && r != HookResult::already_installed) {
            for (int j = 0; j < i; ++j) s.hooks[j].uninstall();
            s.hook_failed = true;
            note("mods: the mod folders are unavailable: hooking the file system failed (%s%s%s)", describe(r),
                 r == HookResult::conflict ? ", held by " : "", r == HookResult::conflict ? s.hooks[i].conflict().c_str() : "");
            return false;
        }
        s.original[i] = s.hooks[i].original();
    }
    s.hooked = true;
    return true;
}

// an engine restart can load filesystem_stdio.dll again (the GOG
// Vampire.exe does), at another address or at the same one. The hooks went with the old copy. Their
// state is forgotten without writing to memory (the old module is gone; at the same address the new
// copy has its own original code), the old patch records go, and the hooks are made again on the new
// copy. The mod index, merges, provided files and filters are BLSE's own data and stay. `now` is the
// file system loaded now; `code_back`: the hooked Open has its original bytes again. Main thread.
bool reconnect_file_system(State& s, HMODULE now, bool code_back) {
    if (s.fake && !s.examined) return false;
    if (!mod_files_fs_loaded_again(s.examined, now, code_back)) return false;
    const HMODULE old = s.examined;
    const bool wanted = s.hooked || !s.index.empty() || s.dynamic != 0;
    for (int i = 0; i < hook_count; ++i) {
        if (void* t = s.hooks[i].target()) patch_registry().release(reinterpret_cast<std::uintptr_t>(t), internal_owner);
        s.hooks[i] = InlineHook(); // the old trampolines are leaked, like every hook's
        s.original[i] = nullptr;
    }
    if (void* t = s.path_hook.target()) patch_registry().release(reinterpret_cast<std::uintptr_t>(t), internal_owner);
    s.path_hook = InlineHook();
    s.fs = nullptr;
    s.examined = nullptr;
    s.fs_object = nullptr; // learned again (or found through CreateInterface by mod_files_mount_search_paths)
    s.vtable = nullptr;
    s.fs_close = nullptr;
    s.fs_read = nullptr;
    s.fs_size = nullptr;
    s.hooked = s.hook_failed = false;
    s.reload_seen = true;
    if (!s.fake) patch_registry().forget_moved(); // records of unloaded DLLs could overlap the new copy
    if (!wanted) return true;
    if (install_hooks(s)) note("mods: filesystem_stdio.dll was loaded again (%p -> %p): the mod folders are hooked again", static_cast<void*>(old),
                               static_cast<void*>(now));
    else note("mods: filesystem_stdio.dll was loaded again (%p -> %p): the mod folders are off until the game is started again",
              static_cast<void*>(old), static_cast<void*>(now));
    return true;
}
void reconnect_file_system(State& s) {
    if (s.fake || !s.examined) return;
    HMODULE now = GetModuleHandleW(L"filesystem_stdio.dll");
    const bool back = now && now == s.examined && s.hooked && code_is(s.hooks[h_open].target(), hook_specs[h_open].code, hook_specs[h_open].check);
    reconnect_file_system(s, now, back);
}

void self_root(std::wstring& root) {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&self_root), &self)) return;
    wchar_t buffer[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(self, buffer, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2) return;
    std::wstring path(buffer, n);
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) root = path.substr(0, slash + 1) + L"blse\\";
}

void start(State& s, const std::wstring& root) {
    s.started = true;
    s.root = root;
    s.main_thread = GetCurrentThreadId();
    const std::wstring mods_dir = root + L"mods";
    // The load order lives with the mods (0.6.1): mods\loadorder.txt. One written by 0.6 in config\ is
    // moved there once (its order and switched-off mods are kept).
    const std::wstring order_file = mods_dir + L"\\loadorder.txt";
    const std::wstring old_order_file = root + L"config\\loadorder.txt";
    if (is_dir(mods_dir) && GetFileAttributesW(order_file.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(old_order_file.c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (MoveFileExW(old_order_file.c_str(), order_file.c_str(), MOVEFILE_WRITE_THROUGH)) note("mods: config\\loadorder.txt moved to mods\\loadorder.txt");
        else note("mods: config\\loadorder.txt could not be moved to mods\\loadorder.txt (Windows error %lu); it is still read", GetLastError());
    }
    std::vector<std::string> present;
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((mods_dir + L"\\*").c_str(), &d);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = d.cFileName;
            if (name == L"." || name == L".." || !(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (d.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) continue;
            present.push_back(utf8(name));
        } while (FindNextFileW(h, &d));
        FindClose(h);
    }
    if (present.empty()) return; // nothing to do, nothing hooked
    // mod.ini of each folder (optional): name, version, what it needs.
    std::map<std::string, ModManifest>& manifests = s.manifests; // by lower-case folder name
    std::map<std::string, std::string> bad_manifest;
    for (const auto& name : present) {
        std::string text, error;
        if (!read_disk(mods_dir + L"\\" + wide(name) + L"\\mod.ini", text, 1u << 16)) continue;
        ModManifest m;
        text = text_file_utf8(text);
        if (parse_mod_manifest(text, m, error)) manifests[lower(name)] = m;
        else bad_manifest[lower(name)] = "mod.ini: " + error;
    }
    std::string order_text;
    // the old file only when it could not be moved
    const bool have_new = GetFileAttributesW(order_file.c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool had_file = read_disk(have_new ? order_file : old_order_file, order_text, 1u << 20);
    order_text = text_file_utf8(order_text);
    ModOrder order = resolve_mod_order(present, order_text);
    // New folders go to the end of the order (they win over the ones the player placed), the
    // folders they need first.
    if (!order.unlisted.empty()) {
        sort_new_mods(order.unlisted, manifests);
        order.order.resize(order.order.size() - order.unlisted.size());
        for (const auto& n : order.unlisted) order.order.push_back(n);
    }
    s.disabled = order.disabled;
    s.unlisted = order.unlisted;
    // Requirements (a folder with a broken mod.ini is off, and so are the folders needing it).
    std::vector<std::string> candidates;
    std::vector<ModManifest> candidate_manifests;
    for (const auto& name : order.order) {
        const auto bad = bad_manifest.find(lower(name));
        if (bad != bad_manifest.end()) { s.refused.push_back({name, bad->second}); continue; }
        candidates.push_back(name);
        const auto m = manifests.find(lower(name));
        candidate_manifests.push_back(m != manifests.end() ? m->second : ModManifest());
    }
    std::vector<std::string> refused, warnings;
    check_mod_requirements(candidates, candidate_manifests, runtime_version, refused, warnings);
    for (const auto& w : warnings) note("mods: %s", w.c_str());
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (!refused[i].empty()) { s.refused.push_back({candidates[i], refused[i]}); continue; }
        ModInfo m;
        m.name = candidates[i];
        m.dir = mods_dir + L"\\" + wide(m.name);
        m.manifest = candidate_manifests[i];
        ansi_path(m.dir, m.dir_ansi);
        s.mods.push_back(m);
    }
    for (const auto& r : s.refused) note("mods: %s is off: %s", r.name.c_str(), r.reason.c_str());
    // New folders are added to the end of loadorder.txt, so players see the order and can change it.
    if (!order.unlisted.empty()) {
        std::string text = order_text;
        if (!had_file) text = "# BLSE mod folders (Bin/loader/blse/mods), in load order: a later line wins over an earlier one.\r\n"
                              "# Put a '-' before a name to switch that mod off.\r\n";
        else if (!text.empty() && text.back() != '\n') text += "\r\n";
        for (const auto& name : order.unlisted) text += name + "\r\n";
        if (!write_disk(order_file, text)) note("mods: mods\\loadorder.txt cannot be written");
    }
    scanned = 0;
    for (int i = 0; i < static_cast<int>(s.mods.size()); ++i) scan_mod(s, i);
    if (scanned >= max_files) note("mods: more than %u files in the mod folders; the rest are ignored", max_files);
    s.index.finish();
    if (!s.index.empty()) install_hooks(s);
}
}

// ---------------------------------------------------------------- public
void mod_files_start(const std::wstring& root) {
    State& s = state();
    if (s.started) {
        reconnect_file_system(s); // an engine restart loaded filesystem_stdio.dll again
        if (!s.index.empty() && !s.hooked) install_hooks(s); // filesystem_stdio was not loaded at the first call
        return;
    }
    std::wstring r = root;
    if (r.empty()) self_root(r);
    if (r.empty()) return;
    try { start(s, r); } catch (...) { note("mods: internal error while reading the mod folders"); }
}

bool mod_files_fs_loaded_again(const void* examined, const void* now, bool original_code_back) {
    return examined && (now != examined || original_code_back);
}

void mod_files_filesystem_reloaded() {
    if (!st || !st->started) return;
    try { reconnect_file_system(*st); } catch (...) { note("mods: internal error while hooking the reloaded file system"); }
}

bool mod_files_reload_seen() {
    if (!st) return false;
    const bool seen = st->reload_seen;
    st->reload_seen = false;
    return seen;
}

void mod_files_trace(const char* text, void (*print)(const char*)) {
    State& s = state();
    char low[sizeof(s.trace_text)] = {};
    std::size_t n = 0;
    while (text && (*text == ' ' || *text == '\t')) ++text;
    for (; text && text[n] && n + 1 < sizeof(low); ++n) {
        const char c = text[n] == '\\' ? '/' : text[n];
        low[n] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    while (n && (low[n - 1] == ' ' || low[n - 1] == '\t')) low[--n] = 0;
    const bool stop = !low[0] || !std::strcmp(low, "off");
    {
        Lock lock(s);
        std::memcpy(s.trace_text, stop ? "" : low, stop ? 1 : sizeof(low));
        InterlockedExchange(&s.trace_lines, 0);
        InterlockedExchange(&s.trace_on, stop ? 0 : 1);
    }
    char line[160];
    if (stop) std::snprintf(line, sizeof(line), "file_trace: off");
    else std::snprintf(line, sizeof(line), "file_trace: logging every file the game looks up whose path contains \"%s\" (blse.log, up to %ld lines)",
                       low, trace_limit);
    note("files: %s", line);
    if (print) { print(line); print("\n"); }
}

void mod_files_report(void (*logfn)(const char*)) {
    State& s = state();
    std::vector<std::string> lines;
    {
        Lock lock(s);
        lines.swap(s.pending_log);
        s.log_ready = true;
    }
    for (const auto& l : lines) logfn(l.c_str());
    if (s.mods.empty() && s.disabled.empty() && s.refused.empty()) return;
    char line[512];
    sprintf_s(line, "mods: %u folder(s) in load order, %u disabled; %u game file(s) provided, %u conflict(s)%s",
              static_cast<unsigned>(s.mods.size()), static_cast<unsigned>(s.disabled.size()), static_cast<unsigned>(s.index.size()),
              static_cast<unsigned>(s.index.conflicts().size()), s.hooked ? "" : (s.index.empty() ? "" : " (not active: see above)"));
    logfn(line);
    for (std::size_t i = 0; i < s.mods.size(); ++i) {
        const ModManifest& m = s.mods[i].manifest;
        sprintf_s(line, "  %u. %.120s%s%.60s%s%.120s%s", static_cast<unsigned>(i + 1), s.mods[i].name.c_str(),
                  m.version.empty() ? "" : " ", m.version.c_str(), m.name.empty() ? "" : " (", m.name.c_str(), m.name.empty() ? "" : ")");
        logfn(line);
    }
    for (const auto& n : s.unlisted) { sprintf_s(line, "mods: %.200s was not in mods\\loadorder.txt: added at the end", n.c_str()); logfn(line); }
    for (const auto& n : s.disabled) { sprintf_s(line, "mods: %.200s is switched off in mods\\loadorder.txt", n.c_str()); logfn(line); }
    std::size_t shown = 0;
    const std::vector<std::string> conflicts = mod_conflicts(); // files, then merged lines and keys
    for (const auto& c : conflicts) {
        if (++shown > 200) { sprintf_s(line, "mods: ... %u more conflict(s) (blse.mod_conflicts() lists them)", static_cast<unsigned>(conflicts.size() - 200)); logfn(line); break; }
        const std::string l = "mods: conflict: " + c;
        logfn(l.c_str());
    }
}

void mod_files_mount_search_paths() {
    State& s = state();
    if (s.fake || !s.hooked || s.mods.empty()) return;
    void* fs = s.fs_object;
    if (!fs) {
        // Nothing was opened yet (unusual): find the object through the interface.
        typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
        auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(s.fs, "CreateInterface"));
        int code = 0;
        fs = create ? create("VFileSystem005", &code) : nullptr;
    }
    if (!fs || !module_contains(s.fs, fs)) return;
    void** vtable = *static_cast<void***>(fs);
    void* add = read_slot(vtable, slot_add_search_path);
    if (!add || !is_code(add)) return;
    unsigned n = 0;
    for (const auto& m : s.mods) {
        if (m.dir_ansi.empty()) continue;
        const std::string path = m.dir_ansi + "\\";
        reinterpret_cast<AddPathFn>(add)(fs, nullptr, path.c_str(), "GAME"); // a duplicate is ignored by the file system
        ++n;
    }
    note("mods: %u mod folder(s) added as the last search paths (for directory listings)", n);
    try { skip_mod_lookups(s, fs); } catch (...) {}
}

const std::vector<ModInfo>& mod_list() { return state().mods; }
std::size_t mod_file_count() { return state().index.size(); }
std::size_t mod_conflict_count() { return mod_conflicts().size(); }

std::string stats_file_problem(const std::string& text) {
    std::vector<KvNode> nodes;
    std::string error;
    if (!parse_keyvalues(text, nodes, &error)) return "it is not valid KeyValues (" + error + ")";
    const KvNode* data = nullptr;
    for (const auto& n : nodes) if (n.block && !_stricmp(n.key.c_str(), "StatData")) { data = &n; break; }
    if (!data) return "it has no StatData block";
    static const struct { const char* group; int size; } fixed[] = {{"Attributes", 35}, {"Abilities", 13}, {"Disciplines", 17}, {"ActiveDisciplines", 17}};
    for (const auto& f : fixed) {
        int count = 0;
        for (const auto& g : data->children) {
            if (!g.block || _stricmp(g.key.c_str(), f.group) != 0) continue;
            for (const auto& c : g.children) if (c.block && !_stricmp(c.key.c_str(), "Stat")) ++count;
            break; // the first block of each group
        }
        if (count != f.size) {
            char why[160];
            sprintf_s(why, "%s has %d Stat entries, the game has room for exactly %d", f.group, count, f.size);
            return why;
        }
    }
    return std::string();
}

std::string mod_file_owner(const char* path) {
    State& s = state();
    char key[max_game_path + 1];
    if (!path || !normalize_game_path(path, key)) return std::string();
    {
        Lock lock(s);
        if (s.provided.count(key)) return "(provided)";
    }
    const ModFileEntry* e = s.index.find(key);
    if (!e) return std::string();
    if (e->winner < 0) return "(merged)";
    return s.mods[static_cast<std::size_t>(e->sources[static_cast<std::size_t>(e->winner)].mod)].name;
}

bool mod_info(const char* folder, std::vector<std::pair<std::string, std::string>>& out) {
    out.clear();
    if (!folder) return false;
    State& s = state();
    const std::string want = lower(folder);
    auto add_manifest = [&](const ModManifest& m) {
        out.push_back({"name", m.name});
        out.push_back({"version", m.version});
        out.push_back({"author", m.author});
        out.push_back({"description", m.description});
        out.push_back({"requires", m.requires_text});
        out.push_back({"requires_blse", m.requires_blse});
        out.push_back({"split_aware", m.split_aware_text});
    };
    for (std::size_t i = 0; i < s.mods.size(); ++i) {
        if (lower(s.mods[i].name) != want) continue;
        out.push_back({"folder", s.mods[i].name});
        add_manifest(s.mods[i].manifest);
        out.push_back({"position", std::to_string(i + 1)});
        out.push_back({"loaded", "1"});
        out.push_back({"reason", ""});
        return true;
    }
    for (const auto& off : mods_off()) {
        if (lower(off.name) != want) continue;
        out.push_back({"folder", off.name});
        const auto m = s.manifests.find(want); // its mod.ini, if it was valid (b0.5.49)
        add_manifest(m != s.manifests.end() ? m->second : ModManifest());
        out.push_back({"position", "0"});
        out.push_back({"loaded", "0"});
        out.push_back({"reason", off.reason});
        return true;
    }
    return false;
}

std::vector<ModOff> mods_off() {
    State& s = state();
    std::vector<ModOff> out = s.refused;
    for (const auto& n : s.disabled) out.push_back({n, "switched off in mods\\loadorder.txt"});
    return out;
}

std::vector<std::string> mod_conflicts() {
    State& s = state();
    std::vector<std::string> out;
    for (const auto& c : s.index.conflicts()) {
        std::string line = c.path + ":";
        for (std::size_t i = 0; i < c.mods.size(); ++i) {
            line += i ? " < " : " ";
            line += s.mods[static_cast<std::size_t>(c.mods[i])].name;
        }
        out.push_back(line);
    }
    {
        Lock lock(s);
        for (const auto& c : s.content_conflicts) out.push_back(c);
    }
    return out;
}

std::vector<std::wstring> mod_python_dirs() {
    std::vector<std::wstring> out;
    const auto& mods = state().mods;
    for (std::size_t i = mods.size(); i-- > 0;) {
        const std::wstring py = mods[i].dir + L"\\python";
        if (!is_dir(py)) continue;
        out.push_back(py);
        WIN32_FIND_DATAW d;
        HANDLE h = FindFirstFileW((py + L"\\*").c_str(), &d);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const std::wstring name = d.cFileName;
            if (name != L"." && name != L".." && (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(py + L"\\" + name);
        } while (FindNextFileW(h, &d));
        FindClose(h);
    }
    return out;
}

std::vector<std::wstring> mod_script_dirs() {
    std::vector<std::wstring> out;
    for (const auto& m : state().mods) {
        const std::wstring dir = m.dir + L"\\blse\\scripts";
        if (is_dir(dir)) out.push_back(dir);
    }
    return out;
}

std::vector<ModScriptDir> mod_script_dir_entries() {
    std::vector<ModScriptDir> out;
    for (const auto& m : state().mods) {
        const std::wstring dir = m.dir + L"\\blse\\scripts";
        if (is_dir(dir)) out.push_back({dir, m.name, m.manifest.split_aware});
    }
    return out;
}

std::vector<std::pair<std::wstring, std::string>> mod_plugin_dirs() {
    std::vector<std::pair<std::wstring, std::string>> out;
    for (const auto& m : state().mods) {
        const std::wstring dir = m.dir + L"\\blse\\plugins";
        if (is_dir(dir)) out.push_back({dir, m.name});
    }
    return out;
}

std::size_t mod_files_patched_prefix(const void* code) {
    if (!st || !st->hooked) return 0;
    for (int i = 0; i < hook_count; ++i)
        if (st->hooks[i].target() == code) return hook_specs[i].relocate;
    return 0;
}

bool mod_provide_file(const char* path, const char* data, std::size_t size) {
    State& s = state();
    std::string key;
    if (!path || !normalize_game_path(std::string(path), key) || skipped_game_path(key)) return false;
    if (!s.started) mod_files_start(std::wstring());
    if (!install_hooks(s)) return false;
    Lock lock(s);
    try {
        if (data) s.provided[key].assign(data, size);
        else if (!s.provided.erase(key)) return false;
    } catch (...) { return false; }
    // Only this path is built again, not every merged file. Not erased: a filter running inside
    // this path's build may call this, and build() holds a reference to the entry.
    const auto b = s.built.find(key);
    if (b != s.built.end()) b->second.generation = 0;
    s.dynamic = !s.provided.empty() || !s.filters.empty();
    return true;
}

bool mod_add_file_filter(Owner owner, const char* path, FileFilterFn fn, void* user) {
    State& s = state();
    if (!path || !fn || !*path) return false;
    std::string pattern = path;
    for (char& c : pattern) c = c == '\\' ? '/' : (c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
    if (pattern.find("..") != std::string::npos || pattern.size() > max_game_path) return false;
    if (!s.started) mod_files_start(std::wstring());
    if (!install_hooks(s)) return false;
    Lock lock(s);
    try { s.filters.push_back({owner, pattern, fn, user}); } catch (...) { return false; }
    ++s.generation;
    s.dynamic = 1;
    return true;
}

bool mod_add_map_filter(Owner owner, MapFilterFn fn, void* user) {
    if (!fn) return false;
    State& s = state();
    Lock lock(s);
    try { s.map_filters.push_back({owner, fn, user}); } catch (...) { return false; }
    return true;
}

void mod_remove_filters(Owner owner) {
    State& s = state();
    Lock lock(s);
    const std::size_t before = s.filters.size();
    s.filters.erase(std::remove_if(s.filters.begin(), s.filters.end(), [owner](const FileFilter& f) { return f.owner == owner; }), s.filters.end());
    s.map_filters.erase(std::remove_if(s.map_filters.begin(), s.map_filters.end(), [owner](const MapFilter& f) { return f.owner == owner; }), s.map_filters.end());
    if (s.filters.size() != before) ++s.generation;
    s.dynamic = !s.provided.empty() || !s.filters.empty();
}

const char* mod_patch_map_entities(const char* map, const char* entities) {
    if (!st || !map || !entities) return entities;
    State& s = *st;
    const auto files = s.map_patches.find(lower(map));
    std::vector<MapFilter> filters;
    {
        Lock lock(s);
        filters = s.map_filters;
    }
    if (files == s.map_patches.end() && filters.empty()) return entities; // the usual case: nothing to do
    try {
        std::string text = entities;
        bool changed = false;
        if (files != s.map_patches.end()) {
            std::vector<EntityKeys> list;
            std::string error;
            if (!parse_entity_text(text, list, &error)) {
                note("map entities: %s: the map's own entity text does not parse (%s); its patch files are not applied", map, error.c_str());
            } else {
                EntityPatchCount total;
                for (const auto& f : files->second) {
                    std::string patch_text;
                    std::vector<EntityPatch> patches;
                    const char* mod = s.mods[static_cast<std::size_t>(f.mod)].name.c_str();
                    if (!read_disk(f.file, patch_text, 16u << 20)) { note("map entities: %s: %s's patch file cannot be read", map, mod); continue; }
                    if (!parse_entity_patches(patch_text, patches, &error)) { note("map entities: %s: %s's patch file is not applied: %s", map, mod, error.c_str()); continue; }
                    const EntityPatchCount n = apply_entity_patches(list, patches);
                    note("map entities: %s: %s: %u removed, %u added, %u changed", map, mod, n.removed, n.added, n.modified);
                    total.removed += n.removed; total.added += n.added; total.modified += n.modified;
                }
                if (total.removed || total.added || total.modified) { text = format_entity_text(list); changed = true; }
            }
        }
        for (const auto& f : filters) {
            std::string copy = text;
            if (f.fn(f.user, map, copy)) { text.swap(copy); changed = true; }
        }
        if (!changed) return entities;
        s.patched_entities.swap(text);
        return s.patched_entities.c_str();
    } catch (...) {
        note("map entities: %s: out of memory; the map's own entities are used", map);
        return entities;
    }
}

void mod_files_test_start(const std::wstring& root, const ModFsFunctions* fake) {
    mod_files_test_reset();
    State& s = state();
    s.fake = fake;
    s.log_ready = true;
    start(s, root);
    s.main_thread = GetCurrentThreadId();
}

std::string mod_files_test_resolve(const char* name) {
    if (!st) return name ? name : "";
    std::string scratch;
    const char* t = resolve(name, scratch);
    return t ? std::string(t) : std::string(name ? name : "");
}

bool mod_files_test_reload(const void* examined, const void* now, bool original_code_back, bool* cleared) {
    if (cleared) *cleared = false;
    if (!st || !st->fake) return false;
    State& s = *st;
    // What install_hooks leaves on the real file system (dummy pointers: never called in tests).
    static int dummy = 0;
    s.examined = s.fs = static_cast<HMODULE>(const_cast<void*>(examined));
    s.fs_object = &dummy;
    s.vtable = reinterpret_cast<void**>(&dummy);
    for (auto& o : s.original) o = &dummy;
    s.hooked = true;
    const bool forgot = reconnect_file_system(s, static_cast<HMODULE>(const_cast<void*>(now)), original_code_back);
    bool none = !s.fs && !s.examined && !s.fs_object && !s.vtable && !s.fs_close && !s.fs_read && !s.fs_size && !s.hooked && !s.hook_failed;
    for (const auto* o : s.original) none = none && !o;
    if (cleared) *cleared = none;
    s.examined = s.fs = nullptr; // back to the plain fake layer
    s.fs_object = nullptr;
    s.vtable = nullptr;
    for (auto& o : s.original) o = nullptr;
    s.hooked = false;
    return forgot;
}

void mod_files_test_reset() {
    if (!st) return;
    if (st->hooked) return; // never in tests
    DeleteCriticalSection(&st->lock);
    delete st;
    st = nullptr;
}
}

// The loader calls this right after filesystem_stdio.dll is loaded, before the engine exists and
// reads any file (Vampire.exe names it among its callbacks). If it is never
// called, runtime.cpp starts the layer at loaded_vampire instead (files read before that, e.g.
// the main menu's, then come from the game).
extern "C" __declspec(dllexport) void __cdecl loaded_filesystem_stdio() {
    try { blse::mod_files_start(std::wstring()); } catch (...) {}
}
