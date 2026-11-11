// Animations attached to models at run time: see model_anims.h.
#include "model_anims.h"
#include "game_events.h"
#include "game_files.h"
#include "inline_hook.h"
#include "mod_files.h"
#include "mod_paths.h"
#include "module_check.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
namespace blse {
namespace {
// ---------------------------------------------------------------- the studio file (version 2531)
constexpr std::size_t hdr_length = 0x8c, hdr_bones = 0xf0, hdr_seqs = 0x110, hdr_seq_index = 0x114, hdr_includes = 0x194,
                      hdr_include_index = 0x198, header_size = 0x19c;
constexpr std::size_t include_size = 0x74, bone_map_size = 0x38, seqdesc_size = 0x2fc;
constexpr int studio_version = 2531;
constexpr std::uint32_t studio_id = 0x54534449; // "IDST"
constexpr int max_includes = 256, max_bones = 1024, max_seqs = 8192;
constexpr std::size_t max_file = 256u << 20;
const char* const orig_suffix = "@orig";

int i32(const unsigned char* p, std::size_t o) { int v; std::memcpy(&v, p + o, 4); return v; }
void put32(unsigned char* p, std::size_t o, int v) { std::memcpy(p + o, &v, 4); }
std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
// A NUL-terminated string at `at` inside the file, or false.
bool string_at(const unsigned char* file, std::size_t size, long long at, std::string& out) {
    if (at < 0 || static_cast<unsigned long long>(at) >= size) return false;
    const auto* s = reinterpret_cast<const char*>(file + at);
    const void* end = std::memchr(s, 0, size - static_cast<std::size_t>(at));
    if (!end) return false;
    out.assign(s, static_cast<const char*>(end));
    return true;
}
// The checked header: false if it is no version 2531 model or its tables lie outside the file.
bool header_ok(const unsigned char* file, std::size_t size, std::string* error) {
    auto fail = [error](const char* why) { if (error) *error = why; return false; };
    if (!file || size < header_size) return fail("too short for a studio model");
    std::uint32_t id;
    std::memcpy(&id, file, 4);
    if (id != studio_id || i32(file, 4) != studio_version) return fail("not a version 2531 studio model");
    const int length = i32(file, hdr_length);
    if (length < static_cast<int>(header_size) || static_cast<std::size_t>(length) > size) return fail("its length field is wrong");
    const int includes = i32(file, hdr_includes), include_at = i32(file, hdr_include_index);
    if (includes < 0 || includes > max_includes) return fail("bad include count");
    if (includes && (include_at < static_cast<int>(header_size) ||
                     static_cast<long long>(include_at) + static_cast<long long>(includes) * include_size > length))
        return fail("the include table lies outside the file");
    const int bones = i32(file, hdr_bones);
    if (bones < 0 || bones > max_bones) return fail("bad bone count");
    const int seqs = i32(file, hdr_seqs), seq_at = i32(file, hdr_seq_index);
    if (seqs < 0 || seqs > max_seqs) return fail("bad sequence count");
    if (seqs && (seq_at < static_cast<int>(header_size) || static_cast<long long>(seq_at) + static_cast<long long>(seqs) * seqdesc_size > length))
        return fail("the sequence table lies outside the file");
    return true;
}
std::size_t align4(std::size_t n) { return (n + 3) & ~static_cast<std::size_t>(3); }
}

// ---------------------------------------------------------------- pure parts
bool normalize_model_path(const char* path, std::string& out) {
    out.clear();
    if (!path || !*path) return false;
    std::string key;
    if (!normalize_game_path(std::string(path), key)) return false;
    if (key.compare(0, 7, "models/") != 0) key = "models/" + key;
    if (key.size() < 12 || key.compare(key.size() - 4, 4, ".mdl") != 0 || key.size() > max_game_path) return false;
    out = key;
    return true;
}

bool is_shared_folder(const std::string& normalized) { return normalized.compare(0, 24, "models/character/shared/") == 0; }

bool studio_includes(const unsigned char* file, std::size_t size, std::vector<std::string>& out) {
    out.clear();
    if (!header_ok(file, size, nullptr)) return false;
    const std::size_t length = static_cast<std::size_t>(i32(file, hdr_length));
    const int n = i32(file, hdr_includes), at = i32(file, hdr_include_index);
    for (int k = 0; k < n; ++k) {
        const std::size_t e = static_cast<std::size_t>(at) + static_cast<std::size_t>(k) * include_size;
        std::string path, key;
        if (string_at(file, length, static_cast<long long>(e) + i32(file, e), path) && normalize_model_path(path.c_str(), key)) out.push_back(key);
    }
    return true;
}

bool studio_sequence_names(const unsigned char* file, std::size_t size, std::vector<std::string>& out) {
    out.clear();
    if (!header_ok(file, size, nullptr)) return false;
    const std::size_t length = static_cast<std::size_t>(i32(file, hdr_length));
    const int n = i32(file, hdr_seqs), at = i32(file, hdr_seq_index);
    for (int k = 0; k < n; ++k) {
        const std::size_t d = static_cast<std::size_t>(at) + static_cast<std::size_t>(k) * seqdesc_size;
        std::string name;
        if (string_at(file, length, static_cast<long long>(d) + i32(file, d), name)) out.push_back(name);
    }
    return true;
}

bool rewrite_studio_file(const unsigned char* file, std::size_t size, const std::vector<std::string>& add, const std::set<std::string>& hide,
                         std::vector<unsigned char>& out, std::vector<std::string>* hidden, std::string* error) {
    out.clear();
    if (hidden) hidden->clear();
    if (!header_ok(file, size, error)) return false;
    const std::size_t length = static_cast<std::size_t>(i32(file, hdr_length));
    const int old_count = i32(file, hdr_includes), old_at = i32(file, hdr_include_index), bones = i32(file, hdr_bones);
    if (old_count + static_cast<long long>(add.size()) > max_includes) { if (error) *error = "too many includes"; return false; }
    // Which own sequences are hidden, and their new names.
    struct Hide { std::size_t seqdesc; std::string name; };
    std::vector<Hide> hides;
    if (!hide.empty()) {
        const int n = i32(file, hdr_seqs), at = i32(file, hdr_seq_index);
        for (int k = 0; k < n; ++k) {
            const std::size_t d = static_cast<std::size_t>(at) + static_cast<std::size_t>(k) * seqdesc_size;
            std::string name;
            if (!string_at(file, length, static_cast<long long>(d) + i32(file, d), name)) continue;
            if (hide.count(lower(name))) hides.push_back({d, name});
        }
    }
    if (add.empty() && hides.empty()) return false; // nothing to do: the caller uses the original
    // Layout of the grown file: the original, then the new include array, the new bone tables,
    // then the strings.
    std::size_t at = align4(length);
    std::size_t array_at = 0;
    if (!add.empty()) {
        array_at = at;
        at += (static_cast<std::size_t>(old_count) + add.size()) * include_size;
    }
    const std::size_t tables_at = at;
    at += add.size() * static_cast<std::size_t>(bones) * bone_map_size;
    const std::size_t strings_at = at;
    std::size_t strings = 1; // the empty string first
    for (const auto& p : add) strings += p.size() + 1;
    for (const auto& h : hides) strings += h.name.size() + std::strlen(orig_suffix) + 1;
    const std::size_t total = align4(strings_at + strings);
    if (total > max_file) { if (error) *error = "the grown file is too large"; return false; }
    out.assign(total, 0);
    std::memcpy(out.data(), file, length);
    unsigned char* o = out.data();
    std::size_t s = strings_at + 1; // out[strings_at] is the empty string
    auto add_string = [&](const std::string& text) {
        const std::size_t where = s;
        std::memcpy(o + s, text.data(), text.size());
        s += text.size() + 1; // the NUL is already there
        return where;
    };
    if (!add.empty()) {
        // The model's own entries, moved: their offsets are relative to the entry.
        for (int k = 0; k < old_count; ++k) {
            const std::size_t from = static_cast<std::size_t>(old_at) + static_cast<std::size_t>(k) * include_size;
            const std::size_t to = array_at + static_cast<std::size_t>(k) * include_size;
            std::memcpy(o + to, file + from, include_size);
            const long long delta = static_cast<long long>(from) - static_cast<long long>(to);
            put32(o, to + 0x00, static_cast<int>(i32(file, from + 0x00) + delta));
            put32(o, to + 0x10, static_cast<int>(i32(file, from + 0x10) + delta));
        }
        for (std::size_t k = 0; k < add.size(); ++k) {
            const std::size_t e = array_at + (static_cast<std::size_t>(old_count) + k) * include_size;
            const std::size_t table = tables_at + k * static_cast<std::size_t>(bones) * bone_map_size;
            const std::size_t name = add_string(add[k]);
            put32(o, e + 0x00, static_cast<int>(name - e));
            put32(o, e + 0x04, 0);
            put32(o, e + 0x08, 0x7fffffff);
            put32(o, e + 0x0c, 0);
            put32(o, e + 0x10, static_cast<int>(table - e));
            std::memset(o + e + 0x14, 0xff, include_size - 0x14);
            for (int b = 0; b < bones; ++b) {
                unsigned char* r = o + table + static_cast<std::size_t>(b) * bone_map_size;
                r[0] = r[1] = 0xff;        // +0 the included model's bone: none yet
                r[4] = r[5] = r[6] = r[7] = 0xff;
            }
        }
        put32(o, hdr_includes, old_count + static_cast<int>(add.size()));
        put32(o, hdr_include_index, static_cast<int>(array_at));
    }
    for (const auto& h : hides) {
        const std::size_t name = add_string(h.name + orig_suffix);
        put32(o, h.seqdesc + 0x00, static_cast<int>(name - h.seqdesc));
        put32(o, h.seqdesc + 0x04, static_cast<int>(strings_at - h.seqdesc)); // "": no activity
        put32(o, h.seqdesc + 0x0c, -1);                                    // activity number
        put32(o, h.seqdesc + 0x10, 0);                                     // activity weight
        if (hidden) hidden->push_back(h.name);
    }
    put32(o, hdr_length, static_cast<int>(total));
    return true;
}

std::vector<const ModelAnimRegistration*> plan_model_includes(const std::string& model, const std::vector<std::string>& includes, bool model_is_include,
                                                                const std::vector<ModelAnimRegistration>& regs, const std::set<unsigned>& also) {
    std::vector<const ModelAnimRegistration*> replacers, adders, out;
    if (model_is_include) return out; // never into a file other models include: their numbers would shift
    for (const auto& r : regs) {
        const bool exact = r.target == model;
        const bool shared = std::find(includes.begin(), includes.end(), r.target) != includes.end();
        if (!exact && !shared && !also.count(r.order)) continue;
        if (r.file == model || std::find(includes.begin(), includes.end(), r.file) != includes.end()) continue;
        (r.replace ? replacers : adders).push_back(&r);
    }
    std::stable_sort(replacers.begin(), replacers.end(), [](const ModelAnimRegistration* a, const ModelAnimRegistration* b) { return a->order > b->order; });
    std::stable_sort(adders.begin(), adders.end(), [](const ModelAnimRegistration* a, const ModelAnimRegistration* b) { return a->order < b->order; });
    for (auto* list : {&replacers, &adders})
        for (const auto* r : *list) {
            bool dup = false;
            for (const auto* o : out) dup = dup || o->file == r->file;
            if (!dup) out.push_back(r);
        }
    return out;
}

std::set<std::string> include_closure(const std::vector<std::string>& roots, const IncludesOf& includes_of, std::size_t limit) {
    std::set<std::string> seen;
    std::vector<std::string> todo(roots.rbegin(), roots.rend());
    while (!todo.empty() && seen.size() < limit) {
        const std::string m = todo.back();
        todo.pop_back();
        if (!seen.insert(m).second) continue;
        if (const std::vector<std::string>* next = includes_of(m))
            for (auto it = next->rbegin(); it != next->rend(); ++it) todo.push_back(*it);
    }
    return seen;
}

std::vector<AnimationLine> parse_animation_list(const std::string& text, std::vector<std::string>& errors) {
    std::vector<AnimationLine> out;
    std::size_t at = 0;
    int number = 0;
    while (at <= text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        ++number;
        if (number == 1 && line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3); // a UTF-8 byte order mark
        std::vector<std::string> words;
        std::size_t i = 0;
        bool bad = false;
        while (i < line.size()) {
            const char c = line[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == ',' ) { ++i; continue; }
            if (c == '#' || (c == '/' && i + 1 < line.size() && line[i + 1] == '/')) break;
            if (c == '"') {
                const std::size_t close = line.find('"', i + 1);
                if (close == std::string::npos) { bad = true; break; }
                words.push_back(line.substr(i + 1, close - i - 1));
                i = close + 1;
                continue;
            }
            std::size_t j = i;
            while (j < line.size() && line[j] != ' ' && line[j] != '\t' && line[j] != '\r' && line[j] != ',') ++j;
            words.push_back(line.substr(i, j - i));
            i = j;
        }
        char why[160] = "";
        if (bad) sprintf_s(why, "line %d: a quote is not closed", number);
        else if (words.empty()) continue;
        else if (words.size() < 2 || words.size() > 3) sprintf_s(why, "line %d: expected <target model> <animation model> [replace]", number);
        else if (words.size() == 3 && lower(words[2]) != "replace" && lower(words[2]) != "add") sprintf_s(why, "line %d: '%.40s' is neither replace nor add", number, words[2].c_str());
        if (*why) { errors.push_back(why); continue; }
        AnimationLine l;
        l.target = words[0];
        l.file = words[1];
        l.replace = words.size() == 3 && lower(words[2]) == "replace";
        out.push_back(l);
    }
    return out;
}

// ---------------------------------------------------------------- runtime
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t rva_load_studio = 0xa3c90;
// sub esp,8; push ebx; push ebp | mov ebp,[esp+14h]; push esi; mov esi,[esp+1Ch]; mov eax,[esi+4];
// cmp eax,9E3h (the version, 2531). The first 5 bytes are taken by the hook.
const unsigned char load_studio_code[22] = {0x83, 0xEC, 0x08, 0x53, 0x55, 0x8B, 0x6C, 0x24, 0x14, 0x56, 0x8B,
                                            0x74, 0x24, 0x1C, 0x8B, 0x46, 0x04, 0x3D, 0xE3, 0x09, 0x00, 0x00};
constexpr std::size_t model_name = 0, model_flags = 0x84; // model_t: the path asked for; +0x84 bit 0x80 = the error model
constexpr unsigned error_model_flag = 0x80;
typedef bool(__cdecl* LoadStudioFn)(void* model, void* buffer, bool flag);

struct Applied { std::vector<std::string> files, hidden; };
// A model file as read through the game's file system (main thread): its direct includes and own
// sequence names. Read once per session.
struct FileInfo { bool read = false, ok = false; std::vector<std::string> includes, names; };
// A replacer's reach: the models where its names are hidden (members) and those of them that
// define one of its names (hidden_files).
struct ReplaceScope { bool shared = false; std::set<std::string> members, hidden_files; };
struct State {
    // Recursive: reading a file inside a model load can reach mods' file filters, which may call
    // back into these functions. Code under the lock works on copies of the registrations.
    std::recursive_mutex lock;
    std::vector<ModelAnimRegistration> regs;
    unsigned next_order = 0;
    std::map<std::string, std::set<std::string>> parents; // include -> the models that include it
    std::set<std::string> loaded;                        // models that went through the hook
    std::map<std::string, Applied> applied;
    std::map<std::string, FileInfo> files;
    std::map<unsigned, ReplaceScope> scopes;             // by registration order
    std::set<std::string> logged;                        // one-time notes
};
State& st() { static State s; return s; }

HMODULE engine = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
bool checked = false, available = false, hooked = false, hook_failed = false, mods_read = false;
InlineHook* load_hook = nullptr; // never freed: the engine may be inside its trampoline
// The hook before init_model_anims dropped it: when BLSE's jump is gone because another
// tool hooked the function after BLSE, that tool's trampoline still jumps to hook_load_studio, which
// then needs this trampoline (a new hook object failed to install and has none).
InlineHook* retired_hook = nullptr;

void logf(const char* format, ...) {
    if (!log_fn) return;
    char line[600];
    va_list a;
    va_start(a, format);
    vsnprintf_s(line, _TRUNCATE, format, a);
    va_end(a);
    log_fn(line);
}
bool code_is(const void* code, const unsigned char* expected, std::size_t n) {
    __try { return std::memcmp(code, expected, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// --- reading the game's memory (faults contained; no C++ objects in these)
bool read_model(const void* model, char (&name)[260], unsigned& flags) {
    name[0] = 0;
    __try {
        const char* p = static_cast<const char*>(model) + model_name;
        std::size_t i = 0;
        for (; i < 127 && p[i]; ++i) name[i] = p[i];
        name[i] = 0;
        flags = *reinterpret_cast<const unsigned*>(static_cast<const unsigned char*>(model) + model_flags);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The file's length (+0x8c) if it is a version 2531 studio model, else 0.
std::size_t studio_length(const void* buffer) {
    __try {
        const auto* p = static_cast<const unsigned char*>(buffer);
        if (*reinterpret_cast<const std::uint32_t*>(p) != studio_id || *reinterpret_cast<const int*>(p + 4) != studio_version) return 0;
        const int n = *reinterpret_cast<const int*>(p + hdr_length);
        return n >= static_cast<int>(header_size) && static_cast<std::size_t>(n) <= max_file ? static_cast<std::size_t>(n) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool copy_bytes(void* to, const void* from, std::size_t n) {
    __try { std::memcpy(to, from, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The include table and own sequence names read in place: copies only what is needed, so models
// without registrations cost a few small reads.
bool read_includes(const unsigned char* buffer, std::size_t length, std::vector<std::string>& out) {
    out.clear();
    unsigned char head[header_size];
    if (!copy_bytes(head, buffer, header_size)) return false;
    const int n = i32(head, hdr_includes), at = i32(head, hdr_include_index);
    if (n < 0 || n > max_includes || (n && (at < static_cast<int>(header_size) || static_cast<long long>(at) + static_cast<long long>(n) * include_size > static_cast<long long>(length))))
        return false;
    for (int k = 0; k < n; ++k) {
        const std::size_t e = static_cast<std::size_t>(at) + static_cast<std::size_t>(k) * include_size;
        int rel = 0;
        if (!copy_bytes(&rel, buffer + e, 4)) return false;
        const long long s = static_cast<long long>(e) + rel;
        if (s < 0 || static_cast<unsigned long long>(s) >= length) continue;
        char path[260];
        const std::size_t room = std::min<std::size_t>(sizeof(path) - 1, length - static_cast<std::size_t>(s));
        if (!copy_bytes(path, buffer + s, room)) continue;
        path[room] = 0;
        std::string key;
        if (normalize_model_path(path, key)) out.push_back(key);
    }
    return true;
}

bool is_include(const State& s, const std::string& model) { return s.parents.count(model) || is_shared_folder(model); }

// A model file's includes and names (read once; null off the main thread before it was read).
const FileInfo* file_info(State& s, const std::string& path) {
    FileInfo& f = s.files[path];
    if (f.read) return &f;
    if (GetCurrentThreadId() != main_thread) return nullptr; // read on the main thread later
    f.read = true;
    std::string data;
    if (!read_game_file(path.c_str(), data, max_file)) return &f;
    const auto* p = reinterpret_cast<const unsigned char*>(data.data());
    f.ok = studio_includes(p, data.size(), f.includes) && studio_sequence_names(p, data.size(), f.names);
    return &f;
}
IncludesOf includes_of(State& s) {
    return [&s](const std::string& m) -> const std::vector<std::string>* {
        const FileInfo* f = file_info(s, m);
        return f && f->ok ? &f->includes : nullptr;
    };
}
std::set<std::string> lower_names(const std::vector<std::string>& names) {
    std::set<std::string> out;
    for (const auto& n : names) out.insert(lower(n));
    return out;
}
// Where a replacer hides its names: an exact target itself; a shared target and its whole tree.
ReplaceScope scope_of(State& s, const ModelAnimRegistration& r) {
    const bool shared = is_include(s, r.target);
    auto it = s.scopes.find(r.order);
    if (it != s.scopes.end() && it->second.shared == shared) return it->second;
    ReplaceScope sc; // built apart: reading files may change s.scopes
    sc.shared = shared;
    sc.members = shared ? include_closure({r.target}, includes_of(s)) : std::set<std::string>{r.target};
    const std::vector<ModelAnimRegistration> regs = s.regs;
    for (const auto& other : regs) sc.members.erase(other.file); // never in an animation file
    const FileInfo* mine = file_info(s, r.file);
    const std::set<std::string> names = mine ? lower_names(mine->names) : std::set<std::string>();
    for (const auto& m : sc.members) {
        const FileInfo* f = file_info(s, m);
        if (!f) continue;
        for (const auto& n : f->names)
            if (names.count(lower(n))) { sc.hidden_files.insert(m); break; }
    }
    // Off the main thread files are not read, so the scope may lack some: used for this load only.
    if (GetCurrentThreadId() == main_thread) s.scopes[r.order] = sc;
    return sc;
}

// What happens to one model's file; empty `grown` = load the original unchanged.
void prepare(void* model, void* buffer, std::vector<unsigned char>& grown) {
    char raw_name[260];
    unsigned flags = 0;
    if (!model || !buffer || !read_model(model, raw_name, flags) || (flags & error_model_flag)) return;
    std::string name;
    if (!normalize_model_path(raw_name, name)) return;
    const std::size_t length = studio_length(buffer);
    if (!length) return;
    const auto* bytes = static_cast<const unsigned char*>(buffer);
    std::vector<std::string> includes;
    if (!read_includes(bytes, length, includes)) return;
    State& s = st();
    std::vector<std::string> add, add_who;
    std::set<std::string> hide;
    {
        std::lock_guard<std::recursive_mutex> guard(s.lock);
        s.loaded.insert(name);
        for (const auto& inc : includes) s.parents[inc].insert(name);
        s.applied.erase(name);
        if (s.regs.empty()) return;
        const std::vector<ModelAnimRegistration> regs = s.regs;
        const bool include = is_include(s, name);
        bool is_anim_file = false;
        for (const auto& r : regs) is_anim_file = is_anim_file || r.file == name;
        // Replacers: hide their names here if this model is in their reach; and a top-level model
        // whose tree uses a file where they hide names gets them too (it must not lose the names).
        std::set<unsigned> also;
        std::set<std::string> tree;
        bool tree_known = false;
        for (const auto& r : regs) {
            if (!r.replace) continue;
            const ReplaceScope sc = scope_of(s, r);
            if (!is_anim_file && sc.members.count(name)) {
                const FileInfo* f = file_info(s, r.file);
                if (f) for (const auto& n : f->names) hide.insert(lower(n));
            }
            if (include || !sc.shared || sc.hidden_files.empty() || r.target == name ||
                std::find(includes.begin(), includes.end(), r.target) != includes.end())
                continue;
            if (!tree_known) { tree = include_closure(includes, includes_of(s)); tree_known = true; }
            for (const auto& h : sc.hidden_files)
                if (tree.count(h)) {
                    also.insert(r.order);
                    if (s.logged.insert(name + "|also|" + r.file).second)
                        logf("model animations: %s does not include %s but uses %s, where %s replaces sequences: it gets %s too", name.c_str(),
                             r.target.c_str(), h.c_str(), r.file.c_str(), r.file.c_str());
                    break;
                }
        }
        const auto plan = plan_model_includes(name, includes, include, regs, also);
        std::map<std::string, std::string> first; // a sequence name -> the planned file that gives it first
        for (const auto* r : plan) {
            add.push_back(r->file);
            add_who.push_back(r->who);
            const FileInfo* f = file_info(s, r->file);
            if (f && f->read && !f->ok && s.logged.insert(r->file + "|unreadable").second)
                logf("model animations: %s cannot be read as a version 2531 model (missing?); the engine skips it", r->file.c_str());
            if (!f) continue;
            for (const auto& n : f->names) {
                const auto it = first.emplace(lower(n), r->file);
                if (!it.second && it.first->second != r->file) {
                    const std::string note = name + "|" + n + "|" + r->file;
                    if (s.logged.insert(note).second)
                        logf("model animations: %s: '%s' comes from %s and %s: %s is found (%s)", name.c_str(), n.c_str(), it.first->second.c_str(),
                             r->file.c_str(), it.first->second.c_str(), r->replace ? "the later replacer wins" : "the first in load order");
                }
            }
        }
    }
    if (add.empty() && hide.empty()) return;
    std::vector<unsigned char> file(length);
    if (!copy_bytes(file.data(), bytes, length)) return;
    std::vector<std::string> hidden;
    std::string why;
    if (!rewrite_studio_file(file.data(), file.size(), add, hide, grown, &hidden, &why)) {
        grown.clear();
        if (!why.empty()) logf("model animations: %s is loaded unchanged: %s", name.c_str(), why.c_str());
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> guard(s.lock);
        Applied& a = s.applied[name];
        a.files = add;
        a.hidden = hidden;
    }
    for (std::size_t k = 0; k < add.size(); ++k) logf("model animations: %s: + %s (%s)", name.c_str(), add[k].c_str(), add_who[k].c_str());
    if (!hidden.empty()) {
        std::string list;
        for (const auto& h : hidden) list += (list.empty() ? "" : ", ") + h;
        logf("model animations: %s: %u sequence(s) replaced, the originals renamed <name>@orig: %s", name.c_str(),
             static_cast<unsigned>(hidden.size()), list.c_str());
    }
}

// The trampoline of the hook that is in place: the current one, else the one dropped at a reset.
LoadStudioFn load_original() {
    if (load_hook && load_hook->original()) return reinterpret_cast<LoadStudioFn>(load_hook->original());
    return retired_hook ? reinterpret_cast<LoadStudioFn>(retired_hook->original()) : nullptr;
}
bool __cdecl hook_load_studio(void* model, void* buffer, bool flag) {
    const LoadStudioFn original = load_original();
    if (!original) return false; // unreachable: the detour is only reached through an installed hook
    std::vector<unsigned char> grown;
    try { prepare(model, buffer, grown); } catch (...) { grown.clear(); }
    if (grown.empty()) return original(model, buffer, flag);
    return original(model, grown.data(), flag); // the engine copies it into its model cache
}

void ensure_hook() {
    if (!available || hooked || hook_failed) return;
    {
        std::lock_guard<std::recursive_mutex> guard(st().lock);
        if (st().regs.empty()) return;
    }
    if (GetCurrentThreadId() != main_thread) return; // installed at the next registration or start on the main thread
    if (!load_hook) load_hook = new InlineHook();
    const HookResult r = load_hook->install(reinterpret_cast<unsigned char*>(engine) + rva_load_studio, load_studio_code, 5,
                                           reinterpret_cast<void*>(&hook_load_studio), internal_owner, "BLSE: model animations");
    if (r == HookResult::installed || r == HookResult::already_installed) {
        hooked = true;
        logf("model animations: hook installed (engine Mod_LoadStudioModel)%s",
             level_running() ? "; models already loaded get their animations at their next load" : "");
    } else {
        hook_failed = true;
        available = false; // later registrations return -1
        logf("model animations: not available (%s)", describe(r));
    }
}

bool jumps_to_detour() {
    const unsigned char* code = reinterpret_cast<const unsigned char*>(engine) + rva_load_studio;
    unsigned char head[5];
    if (!copy_bytes(head, code, 5) || head[0] != 0xE9) return false;
    std::int32_t rel = 0;
    std::memcpy(&rel, head + 1, 4);
    return code + 5 + rel == reinterpret_cast<const unsigned char*>(&hook_load_studio);
}

std::string who_text(Owner owner, const char* who) { return who && *who ? who : owner == internal_owner ? "BLSE" : "a plugin"; }
}

bool init_model_anims(HMODULE engine_dll, const char* profile, DWORD thread, void (*log)(const char*)) {
    log_fn = log;
    main_thread = thread;
    // engine.dll normally stays loaded across engine restarts (the hook stays); if it was loaded
    // again, everything is checked and installed again.
    if (checked && (engine_dll != engine || (hooked && !jumps_to_detour()))) {
        checked = hooked = hook_failed = false;
        if (load_hook && load_hook->original()) retired_hook = load_hook; // may still be reached (see retired_hook)
        load_hook = nullptr;
    }
    if (!checked) {
        checked = true;
        available = profile && !std::strcmp(profile, supported_profile) && engine_dll &&
                    is_module_code(engine_dll, reinterpret_cast<unsigned char*>(engine_dll) + rva_load_studio) &&
                    (code_is(reinterpret_cast<unsigned char*>(engine_dll) + rva_load_studio, load_studio_code, sizeof(load_studio_code)) ||
                     code_is(reinterpret_cast<unsigned char*>(engine_dll) + rva_load_studio + 5, load_studio_code + 5, sizeof(load_studio_code) - 5));
        engine = engine_dll;
        if (!available) {
            std::lock_guard<std::recursive_mutex> guard(st().lock);
            if (!st().regs.empty()) logf("model animations: %u registration(s) ignored: not available for this game build", static_cast<unsigned>(st().regs.size()));
        }
    }
    model_anims_read_mod_files(log);
    ensure_hook();
    return available;
}

bool model_anims_available() { return available; }

void model_anims_read_mod_files(void (*log)(const char*)) {
    if (log) log_fn = log;
    if (mods_read) return;
    mods_read = true;
    for (const auto& m : mod_list()) {
        const std::wstring path = m.dir + L"\\blse\\animations.txt";
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        std::string text;
        LARGE_INTEGER size = {};
        bool read = false;
        if (GetFileSizeEx(h, &size) && size.QuadPart < (1 << 20)) {
            text.resize(static_cast<std::size_t>(size.QuadPart));
            DWORD got = 0;
            read = text.empty() || ReadFile(h, &text[0], static_cast<DWORD>(text.size()), &got, nullptr);
            text.resize(read ? got : 0);
        }
        CloseHandle(h);
        if (!read) { // said, not taken as an empty list
            logf("model animations: %s: blse/animations.txt could not be read (1 MB at most)", m.name.c_str());
            continue;
        }
        std::vector<std::string> errors;
        const auto lines = parse_animation_list(text, errors);
        for (const auto& e : errors) logf("model animations: %s: blse/animations.txt: %s", m.name.c_str(), e.c_str());
        const std::string who = "mod " + m.name;
        unsigned ok = 0;
        for (const auto& l : lines) {
            if (add_model_animations(internal_owner, l.target.c_str(), l.file.c_str(), l.replace ? model_anims_replace : 0, who.c_str()) > 0) ++ok;
            else logf("model animations: %s: blse/animations.txt: '%s' -> '%s' is not a model path", m.name.c_str(), l.target.c_str(), l.file.c_str());
        }
        logf("model animations: %s: %u registration(s) from blse/animations.txt", m.name.c_str(), ok);
    }
}

int add_model_animations(Owner owner, const char* target, const char* anim_file, unsigned flags, const char* who) {
    if (checked && !available) return -1;
    ModelAnimRegistration r;
    if (!normalize_model_path(target, r.target) || !normalize_model_path(anim_file, r.file) || r.target == r.file) return 0;
    r.owner = owner;
    r.replace = (flags & model_anims_replace) != 0;
    r.who = who_text(owner, who);
    State& s = st();
    bool loaded = false;
    {
        std::lock_guard<std::recursive_mutex> guard(s.lock);
        // The same owner registering the same pair again changes only the mode.
        for (auto& e : s.regs)
            if (e.owner == owner && e.target == r.target && e.file == r.file) { e.replace = r.replace; e.who = r.who; s.scopes.erase(e.order); return 1; }
        r.order = ++s.next_order;
        s.regs.push_back(r);
        s.scopes.clear(); // a new animation file is never a place to hide names in
        loaded = s.loaded.count(r.target) != 0;
        for (const auto& p : s.parents) loaded = loaded || (p.first == r.target && !p.second.empty());
    }
    logf("model animations: %s %s to %s (%s)", r.replace ? "replace with" : "add", r.file.c_str(), r.target.c_str(), r.who.c_str());
    if (loaded) logf("model animations: %s is already loaded: it gets %s at its next load", r.target.c_str(), r.file.c_str());
    ensure_hook();
    return 1;
}

void model_anims_remove_owner(Owner owner) {
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    s.regs.erase(std::remove_if(s.regs.begin(), s.regs.end(), [owner](const ModelAnimRegistration& r) { return r.owner == owner; }), s.regs.end());
    s.scopes.clear();
}

std::vector<ModelAnimRegistration> model_anim_registrations() {
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    return s.regs;
}

void model_anims_counts(std::size_t& models_seen, std::size_t& files_read) {
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    models_seen = s.loaded.size();
    files_read = s.files.size();
}

std::string model_anims_report(const char* filter) {
    const std::string f = lower(filter ? filter : "");
    State& s = st();
    std::lock_guard<std::recursive_mutex> guard(s.lock);
    std::string out;
    for (const auto& r : s.regs) {
        if (!f.empty() && r.target.find(f) == std::string::npos && r.file.find(f) == std::string::npos) continue;
        out += "registered\t" + r.target + "\t" + r.file + "\t" + (r.replace ? "replace" : "add") + "\t" + r.who + "\n";
    }
    for (const auto& a : s.applied) {
        if (!f.empty() && a.first.find(f) == std::string::npos) continue;
        for (const auto& file : a.second.files) out += a.first + "\t" + file + "\n";
        for (const auto& h : a.second.hidden) out += a.first + "\t-" + h + "\n";
    }
    return out;
}

void model_anims_console(void (*print)(const char*), const char* filter) {
    if (!print) return;
    const std::string text = model_anims_report(filter);
    std::size_t regs = 0, models = 0;
    std::string last;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t end = text.find('\n', at);
        std::string line = text.substr(at, end - at);
        at = end == std::string::npos ? text.size() : end + 1;
        std::string shown;
        if (line.compare(0, 11, "registered\t") == 0) {
            ++regs;
            for (auto& c : line) if (c == '\t') c = ' ';
            shown = "  " + line.substr(11) + "\n";
        } else {
            const std::size_t tab = line.find('\t');
            const std::string model = line.substr(0, tab), what = line.substr(tab + 1);
            if (model != last) { ++models; shown = model + ":\n"; last = model; }
            shown += what[0] == '-' ? "    hidden " + what.substr(1) + " (now " + what.substr(1) + "@orig)\n" : "    + " + what + "\n";
        }
        print(shown.c_str());
    }
    char summary[200];
    sprintf_s(summary, "%u registration(s), %u loaded model(s) changed%s\n", static_cast<unsigned>(regs), static_cast<unsigned>(models),
              !available ? (checked ? " (not available for this game build)" : "") : hooked ? "" : " (hook not installed)");
    print(summary);
}
}
