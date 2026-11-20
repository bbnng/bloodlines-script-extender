#include <set>
#include <string>
#include "game_files.h"
#include "module_check.h"
#include "mod_files.h"
#include "log.h"
#include <cstring>
namespace blse {
namespace {
constexpr int fs_open = 0, fs_close = 1, fs_read = 2, fs_size = 6, fs_find_first = 22, fs_find_next = 23, fs_find_close = 25;
const unsigned char code_open[12] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x2C, 0x53, 0x56, 0x8B, 0x75, 0x0C, 0x57};
const unsigned char code_close[15] = {0x83, 0xEC, 0x4C, 0x53, 0x55, 0x56, 0x8B, 0x74, 0x24, 0x5C, 0x57, 0x8B, 0xF9, 0x85, 0xF6};
const unsigned char code_read[11] = {0x56, 0x8B, 0x74, 0x24, 0x10, 0x57, 0x8B, 0xF9, 0x85, 0xF6, 0x75};
const unsigned char code_size[7] = {0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x75};
// FindFirst: mov edx,[esp+8]; mov eax,[ecx]; push 0; push edx; mov edx,[esp+0Ch]; push edx; call [eax+0B8h]; ret 8
const unsigned char code_find_first[23] = {0x8B, 0x54, 0x24, 0x08, 0x8B, 0x01, 0x6A, 0x00, 0x52, 0x8B, 0x54, 0x24,
                                           0x0C, 0x52, 0xFF, 0x90, 0xB8, 0x00, 0x00, 0x00, 0xC2, 0x08, 0x00};
const unsigned char code_find_next[12] = {0x8B, 0x44, 0x24, 0x04, 0x53, 0x56, 0x57, 0x8B, 0xF9, 0x8D, 0x0C, 0x80};
const unsigned char code_find_close[12] = {0x8B, 0x44, 0x24, 0x04, 0x53, 0x8B, 0xD9, 0x55, 0x8D, 0x0C, 0x80, 0x56};

typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
typedef void* (__fastcall* OpenFn)(void*, void*, const char*, const char*, const char*);
typedef void (__fastcall* CloseFn)(void*, void*, void*);
typedef int (__fastcall* ReadFn)(void*, void*, void*, int, void*);
typedef unsigned (__fastcall* SizeFn)(void*, void*, void*);
typedef const char* (__fastcall* FindFirstFn)(void*, void*, const char*, int*);
typedef const char* (__fastcall* FindNextFn)(void*, void*, int);
typedef void (__fastcall* FindCloseFn)(void*, void*, int);

void* file_system = nullptr;
void* fn[26] = {};
bool find_ok = false; // the find functions matched too
bool tried = false;
HMODULE bound_fs = nullptr; // the filesystem_stdio.dll the pointers above come from
DWORD files_thread = 0;
const GameFileFunctions* test_fns = nullptr;

void* slot(void** vtable, int i) {
    __try { return vtable[i]; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool code_is(const void* code, const unsigned char* expected, std::size_t size) {
    __try { return code && std::memcmp(code, expected, size) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The mod folders hook Open (mod_files.cpp): the bytes after its jump are still checked.
bool code_or_hooked(const void* code, const unsigned char* expected, std::size_t size) {
    if (code_is(code, expected, size)) return true;
    const std::size_t prefix = mod_files_patched_prefix(code);
    return prefix && prefix < size && code_is(static_cast<const unsigned char*>(code) + prefix, expected + prefix, size - prefix);
}
void* vtable_of(void* o) {
    __try { return *static_cast<void**>(o); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool bind() {
    if (test_fns) return true;
    HMODULE fs = GetModuleHandleW(L"filesystem_stdio.dll");
    // Some launchers (Vampire.exe e195b0a6...) unload and reload filesystem_stdio.dll on an engine
    // restart, often at another address: everything taken from the old copy is gone.
    if ((file_system || tried) && fs != bound_fs) {
        if (file_system) log::write("game files: the file system was loaded again (engine restart); connecting to the new one");
        file_system = nullptr;
        tried = false;
        find_ok = false;
        std::memset(fn, 0, sizeof(fn));
    }
    if (file_system) return GetCurrentThreadId() == files_thread;
    if (tried) return false;
    if (!fs) return false; // not loaded yet: tried again later
    tried = true;
    bound_fs = fs;
    auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(fs, "CreateInterface"));
    int code = 0;
    void* iface = create ? create("VBaseFileSystem002", &code) : nullptr;
    auto** vtable = iface ? static_cast<void**>(vtable_of(iface)) : nullptr;
    if (!vtable || !module_contains(fs, vtable)) return false;
    const struct { int slot; const unsigned char* code; std::size_t size; } basic[] = {
        {fs_open, code_open, sizeof(code_open)}, {fs_close, code_close, sizeof(code_close)},
        {fs_read, code_read, sizeof(code_read)}, {fs_size, code_size, sizeof(code_size)}};
    for (const auto& c : basic) {
        void* f = slot(vtable, c.slot);
        if (is_module_code(fs, f)) {
            if (!code_or_hooked(f, c.code, c.size)) return false; // not the function BLSE knows
        } else if (is_code(f)) {
            // Another mod replaced the table entry (Engine Fixes does for Open, Close and Read): its
            // function takes the same arguments and passes the call on, so BLSE calls it like the game.
            char who[MAX_PATH] = "";
            if (!GetModuleFileNameA(module_of(f), who, MAX_PATH)) who[0] = 0;
            const char* name = std::strrchr(who, '\\');
            log::writef("game files: the file system's function %d is replaced by %s; BLSE calls through it", c.slot, name ? name + 1 : who);
        } else {
            return false;
        }
        fn[c.slot] = f;
    }
    const struct { int slot; const unsigned char* code; std::size_t size; } finds[] = {
        {fs_find_first, code_find_first, sizeof(code_find_first)}, {fs_find_next, code_find_next, sizeof(code_find_next)},
        {fs_find_close, code_find_close, sizeof(code_find_close)}};
    find_ok = true;
    for (const auto& c : finds) {
        void* f = slot(vtable, c.slot);
        if (!is_module_code(fs, f) || !code_is(f, c.code, c.size)) { find_ok = false; break; }
        fn[c.slot] = f;
    }
    file_system = iface;
    files_thread = GetCurrentThreadId();
    return true;
}

// No C++ objects in these (SEH).
int read_start_raw(const char* path, unsigned char* out, int size, unsigned& total) {
    __try {
        void* h = test_fns ? test_fns->open(path) : reinterpret_cast<OpenFn>(fn[fs_open])(file_system, nullptr, path, "rb", nullptr);
        if (!h) return -1;
        total = test_fns ? test_fns->size(h) : reinterpret_cast<SizeFn>(fn[fs_size])(file_system, nullptr, h);
        const int n = size <= 0 ? 0 : test_fns ? test_fns->read(out, size, h) : reinterpret_cast<ReadFn>(fn[fs_read])(file_system, nullptr, out, size, h);
        if (test_fns) test_fns->close(h);
        else reinterpret_cast<CloseFn>(fn[fs_close])(file_system, nullptr, h);
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
const char* find_first_raw(const char* wildcard, int* handle) {
    __try {
        return test_fns ? test_fns->find_first(wildcard, handle)
                        : reinterpret_cast<FindFirstFn>(fn[fs_find_first])(file_system, nullptr, wildcard, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
const char* find_next_raw(int handle) {
    __try { return test_fns ? test_fns->find_next(handle) : reinterpret_cast<FindNextFn>(fn[fs_find_next])(file_system, nullptr, handle); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void find_close_raw(int handle) {
    __try {
        if (test_fns) test_fns->find_close(handle);
        else reinterpret_cast<FindCloseFn>(fn[fs_find_close])(file_system, nullptr, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
// Copies a name the file system returned (up to 259 characters).
void copy_name(const char* s, char (&out)[260]) {
    out[0] = 0;
    __try {
        std::size_t i = 0;
        for (; s && i + 1 < sizeof(out) && s[i]; ++i) out[i] = s[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}
bool valid_path(const char* path) { return path && *path && std::strlen(path) < 260; }
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
// '*' and '?' wildcard match, case-insensitive (Windows file names). As in Windows, a pattern
// ending in ".*" also matches a name without that dot: "*.*" is every name, "readme.*" finds
// "readme" (the game's own search returns names without an extension for such a pattern).
bool wildcard_match(const char* pattern, const char* name) {
    const char* star = nullptr;
    const char* resume = nullptr;
    while (*name) {
        if (*pattern == '*') { star = pattern++; resume = name; continue; }
        if (*pattern && (*pattern == '?' || lower(*pattern) == lower(*name))) { ++pattern; ++name; continue; }
        if (!star) return false;
        pattern = star + 1;
        name = ++resume;
    }
    if (pattern[0] == '.' && pattern[1] == '*') pattern += 2;
    while (*pattern == '*') ++pattern;
    return !*pattern;
}
// A name Windows allows: no control characters (the game's FindNext returned "\x02" in game).
bool plain_name(const char* name) {
    for (const char* p = name; *p; ++p) if (static_cast<unsigned char>(*p) < 0x20) return false;
    return true;
}
// The name part of a wildcard ("vdata/items/*.txt" -> "*.txt").
const char* name_part(const char* path) {
    const char* last = path;
    for (const char* p = path; *p; ++p) if (*p == '/' || *p == '\\') last = p + 1;
    return last;
}
}

bool game_files_available() { return bind(); }

int read_game_file_start(const char* path, unsigned char* out, int size, unsigned& total) {
    total = 0;
    if (!valid_path(path) || size < 0 || (size > 0 && !out) || !bind() || (!test_fns && GetCurrentThreadId() != files_thread)) return -1;
    return read_start_raw(path, out, size, total);
}

bool read_game_file(const char* path, std::string& out, std::size_t limit) {
    out.clear();
    unsigned total = 0;
    if (read_game_file_start(path, nullptr, 0, total) < 0 || total > limit || total > 0x7fffffffu) return false;
    std::string buffer(total, '\0');
    unsigned again = 0;
    const int n = total ? read_game_file_start(path, reinterpret_cast<unsigned char*>(&buffer[0]), static_cast<int>(total), again) : 0;
    // A failed/short read or a file changing between the two opens is not a whole file.
    if (total && (n != static_cast<int>(total) || again != total)) return false;
    out.swap(buffer);
    return true;
}

bool find_game_files(const char* wildcard, std::vector<std::string>& out) {
    out.clear();
    if (!valid_path(wildcard) || !bind() || (!test_fns && (!find_ok || GetCurrentThreadId() != files_thread))) return false;
    int handle = -1;
    char name[260];
    const char* pattern = name_part(wildcard);
    copy_name(find_first_raw(wildcard, &handle), name);
    bool any = name[0] != 0;
    std::set<std::string> seen; // lower-cased names already listed
    for (int i = 0; any && i < 65536 && out.size() < 8192; ++i) {
        // The game's FindNext also returns leftover names that do not match (seen in game: a .txt
        // and a control character after the .mdl asked for), so each name is checked here.
        if (std::strcmp(name, ".") && std::strcmp(name, "..") && plain_name(name) && wildcard_match(pattern, name)) {
            std::string key = name;
            for (char& c : key) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (seen.insert(key).second) out.push_back(name);
        }
        copy_name(find_next_raw(handle), name);
        any = name[0] != 0;
    }
    if (handle != -1) find_close_raw(handle);
    return true;
}

void set_game_file_functions(const GameFileFunctions* functions, unsigned long thread) {
    test_fns = functions;
    files_thread = thread;
}
}
