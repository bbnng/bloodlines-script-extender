#include "dialog_content.h"
#include "dialog_control.h"
#include "module_check.h"
#include "patch_registry.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <set>
namespace blse {
// ------------------------------------------------------------------ pure part (unit-tested)
namespace {
void (*log_fn)(const char*) = nullptr; // set by install_dialog_content
std::string trimmed(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool parse_int(const std::string& s, int& out) {
    if (s.empty() || s.size() > 9) return false;
    int v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    out = v;
    return true;
}

// One row from the `{ }` fields of a text line. 0: no row on this line, 1: a row, -1: error.
int parse_row(const std::string& line, DialogRow& row, std::string& error, bool any_number) {
    std::vector<std::string> fields;
    std::size_t at = 0;
    for (;;) {
        const std::size_t open = line.find('{', at);
        if (open == std::string::npos) break;
        const std::size_t close = line.find('}', open + 1);
        if (close == std::string::npos) { error = "a '{' without '}'"; return -1; }
        const std::string f = line.substr(open + 1, close - open - 1);
        if (f.find('{') != std::string::npos) { error = "a '{' inside a column"; return -1; }
        fields.push_back(trimmed(f));
        at = close + 1;
    }
    if (fields.empty()) return 0;
    if (fields.size() < 6) { error = "a row needs at least 6 columns (number, male, female, next, condition, action)"; return -1; }
    if (any_number) row.line = 1;
    else if (!parse_int(fields[0], row.line) || row.line <= 0 || row.line > max_dialog_line) { error = "bad line number '" + fields[0] + "'"; return -1; }
    if (fields[3] == "#") row.next = -1;
    else if (fields[3].empty()) row.next = 0;
    else if (!parse_int(fields[3], row.next) || row.next > max_dialog_line) { error = "bad next line '" + fields[3] + "' on line " + fields[0]; return -1; }
    for (int c = 0; c < dialog_columns; ++c) row.text[c] = c < static_cast<int>(fields.size()) && c != 0 && c != 3 ? fields[c] : std::string();
    for (int c = 1; c < dialog_columns; ++c) {
        if (row.text[c].size() > max_dialog_field) { error = "a column is too long on line " + fields[0]; return -1; }
    }
    if (row.text[4].size() > max_dialog_code || row.text[5].size() > max_dialog_code) {
        error = "a condition or action is longer than 255 bytes on line " + fields[0] + " (the game cuts it)";
        return -1;
    }
    return 1;
}

bool has_number(const std::vector<int>& sorted, int n) { return std::binary_search(sorted.begin(), sorted.end(), n); }
bool same_row(const DialogRow& a, const DialogRow& b) {
    if (a.line != b.line || a.next != b.next) return false;
    for (int c = 0; c < dialog_columns; ++c) if (a.text[c] != b.text[c]) return false;
    return true;
}
bool same_rows(const std::vector<DialogRow>& a, const std::vector<DialogRow>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) if (!same_row(a[i], b[i])) return false;
    return true;
}
}

bool parse_dlg_rows(const std::string& text, std::vector<DialogRow>& out, std::string& error, bool any_number) {
    out.clear();
    std::size_t at = 0;
    int line_no = 0;
    std::vector<int> seen;
    while (at <= text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        ++line_no;
        DialogRow row;
        std::string why;
        const int r = parse_row(text.substr(at, end - at), row, why, any_number);
        if (r < 0) { error = "text line " + std::to_string(line_no) + ": " + why; return false; }
        if (r > 0 && !row.text[1].empty()) { // the game skips rows without text
            if (!any_number && std::find(seen.begin(), seen.end(), row.line) != seen.end()) { error = "line " + std::to_string(row.line) + " is given twice"; return false; }
            seen.push_back(row.line);
            out.push_back(std::move(row));
            if (out.size() > max_dialog_rows) { error = "too many rows"; return false; }
        }
        if (end == text.size()) break;
        at = end + 1;
    }
    std::sort(out.begin(), out.end(), [](const DialogRow& a, const DialogRow& b) { return a.line < b.line; });
    return true;
}

std::string normalized_dialog_name(const char* name) {
    std::string s = trimmed(name ? name : "");
    for (char& c : s) {
        if (c == '\\') c = '/';
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool valid_virtual_dialog_name(const std::string& n) {
    if (n.size() < 5 || n.size() > 200 || n.compare(n.size() - 4, 4, ".dlg") != 0) return false;
    if (n.find("..") != std::string::npos || n[0] == '/') return false;
    for (char c : n)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == ' ' || c == '.' || c == '/' || c == '-')) return false;
    return true;
}

bool DialogContent::define(Owner owner, const char* name, const char* rows, std::string& error) {
    const std::string key = normalized_dialog_name(name);
    if (!valid_virtual_dialog_name(key)) { error = "a dialogue name is 1-200 characters of a-z 0-9 _ . / - and space, ending in .dlg"; return false; }
    std::vector<DialogRow> parsed;
    if (!parse_dlg_rows(rows ? rows : "", parsed, error)) return false;
    if (parsed.empty()) { error = "no rows"; return false; }
    for (auto& d : defines_) {
        if (d.name != key) continue;
        // Registered again (by the same mod, or another one): the later registration wins, as
        // everywhere in mod loading (scripts run in mod load order; b0.5.48).
        if (d.owner != owner && log_fn) log_fn(("dialog content: " + key + " is defined by two mods; the later one wins").c_str());
        d.owner = owner;
        d.rows = std::move(parsed);
        return true;
    }
    defines_.push_back({owner, key, std::move(parsed)});
    return true;
}

bool DialogContent::extend(Owner owner, const char* file, const char* rows, std::string& error) {
    const std::string key = normalized_dialog_name(file);
    if (key.empty() || key.size() > 259 || key == "*") { error = "bad dialogue file"; return false; }
    std::vector<DialogRow> parsed;
    if (!parse_dlg_rows(rows ? rows : "", parsed, error)) return false;
    if (parsed.empty()) { error = "no rows"; return false; }
    for (const auto& r : parsed)
        if (r.line < min_extension_line) { error = "rows added to a conversation need numbers from 10000 on (line " + std::to_string(r.line) + ")"; return false; }
    // The same rows again from the same mod (a script registering at every level load): kept once.
    for (const auto& e : extensions_)
        if (e.owner == owner && e.file == key && same_rows(e.rows, parsed)) return true;
    extensions_.push_back({owner, key, std::move(parsed)});
    return true;
}

bool DialogContent::add_reply(Owner owner, const char* file, int npc_line, const char* row, bool first, std::string& error) {
    const std::string key = normalized_dialog_name(file);
    if (key.empty() || key.size() > 259 || key == "*") { error = "bad dialogue file"; return false; }
    if (npc_line <= 0 || npc_line > max_dialog_line) { error = "bad NPC line"; return false; }
    std::vector<DialogRow> parsed;
    if (!parse_dlg_rows(row ? row : "", parsed, error, true)) return false; // BLSE numbers it
    if (parsed.size() != 1) { error = "a reply is exactly one row"; return false; }
    if (parsed[0].next < 0) { error = "a reply leads to a line ('#' is for NPC lines)"; return false; }
    // The same reply again from the same mod: offered once, not twice.
    for (const auto& r : replies_)
        if (r.owner == owner && r.file == key && r.npc_line == npc_line && r.first == first && same_row(r.row, parsed[0])) return true;
    replies_.push_back({owner, key, npc_line, std::move(parsed[0]), first});
    return true;
}

bool DialogContent::remove_dialog(Owner owner, const char* name) {
    const std::string key = normalized_dialog_name(name);
    for (auto it = defines_.begin(); it != defines_.end(); ++it)
        if (it->owner == owner && it->name == key) { defines_.erase(it); return true; }
    return false;
}

void DialogContent::clear(Owner owner) {
    defines_.erase(std::remove_if(defines_.begin(), defines_.end(), [owner](const Define& d) { return d.owner == owner; }), defines_.end());
    extensions_.erase(std::remove_if(extensions_.begin(), extensions_.end(), [owner](const Extension& e) { return e.owner == owner; }), extensions_.end());
    replies_.erase(std::remove_if(replies_.begin(), replies_.end(), [owner](const Reply& r) { return r.owner == owner; }), replies_.end());
}

bool DialogContent::is_virtual(const std::string& normalized) const {
    for (const auto& d : defines_) if (d.name == normalized) return true;
    return false;
}

std::vector<std::string> DialogContent::virtual_names() const {
    std::vector<std::string> out;
    for (const auto& d : defines_) out.push_back(d.name);
    return out;
}

DialogBuild DialogContent::build(const char* path, const std::vector<int>& existing) const {
    DialogBuild b;
    const std::string key = normalized_dialog_name(path);
    std::vector<int> used = existing;
    for (const auto& d : defines_) {
        if (d.name != key) continue;
        b.is_virtual = true;
        b.rows = d.rows;
        break;
    }
    for (const auto& r : b.rows) used.push_back(r.line);
    std::sort(used.begin(), used.end());
    // Whole nodes (numbers >= 10000), in registration order (scripts run in mod load order). A
    // number added twice: the later registration wins (b0.5.48), as everywhere in mod loading.
    for (const auto& e : extensions_) {
        if (!dialog_file_matches(e.file, key.c_str())) continue;
        for (const auto& r : e.rows) {
            if (has_number(used, r.line)) {
                bool replaced = false;
                for (auto& mine : b.rows) if (mine.line == r.line) { mine = r; replaced = true; break; }
                b.notes.push_back("line " + std::to_string(r.line) + " of " + key + " is added by two mods (or is in the file)" +
                                  (replaced ? "; the later one wins" : "; the file's row stays"));
                continue;
            }
            used.insert(std::upper_bound(used.begin(), used.end(), r.line), r.line);
            b.rows.push_back(r);
        }
    }
    // Reply links: behind a barrier NPC row after the last row below 10000, numbered by BLSE.
    std::vector<const Reply*> links;
    for (const auto& r : replies_) if (dialog_file_matches(r.file, key.c_str())) links.push_back(&r);
    std::stable_sort(links.begin(), links.end(), [](const Reply* a, const Reply* c) { return a->first && !c->first; });
    if (!links.empty()) {
        int last = 0;
        for (int n : used) if (n < min_extension_line && n > last) last = n;
        const int barrier = last + 1;
        if (barrier + static_cast<int>(links.size()) >= min_extension_line) b.notes.push_back("no room for reply links in " + key);
        else {
            DialogRow wall;
            wall.line = barrier;
            wall.next = -1;
            wall.text[1] = wall.text[2] = "(BLSE)";
            b.rows.push_back(wall);
            int n = barrier;
            for (const Reply* r : links) {
                DialogRow row = r->row;
                row.line = ++n;
                b.rows.push_back(row);
                b.offers.push_back({r->npc_line, row.line, r->first});
            }
        }
    }
    std::sort(b.rows.begin(), b.rows.end(), [](const DialogRow& a, const DialogRow& c) { return a.line < c.line; });
    return b;
}

DialogContent& dialog_content() {
    static DialogContent instance;
    return instance;
}

// ------------------------------------------------------------------ game part (vampire.dll)
namespace {
constexpr std::uintptr_t preferred_base = 0x10000000;
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
// Profile vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd:
constexpr std::uint32_t rva_read_call = 0xe558b; // in CDialog::load: mov ecx,esi ; call thunk(read_dialog_data)
constexpr std::uint32_t rva_read_thunk = 0xf1a5; // jmp CDialog::read_dialog_data (rva 0xe5f10)
constexpr std::uint32_t rva_drealloc = 0xe76d0;  // void* __stdcall drealloc(void* old, int old_size, int new_size)
constexpr std::uint32_t rva_line_dup = 0xe7890;  // void __stdcall line_dup(entry* dest, const entry* src)
constexpr std::uint32_t rva_passes = 0xe8980;    // char __thiscall pc_passes_dependency(CDialog*, char* condition, char* action)
// mov eax,[g_ScopeTraceStackDepth] ; mov edx,[g_ScopeTraceStack] (absolute: relocated)
const unsigned char scope_prologue[11] = {0xA1, 0x80, 0x36, 0x9F, 0x10, 0x8B, 0x15, 0x20, 0x36, 0x9F, 0x10};
// push ecx ; mov eax,[g_ScopeTraceStackDepth] ; mov edx,ecx
const unsigned char line_dup_prologue[9] = {0x51, 0xA1, 0x80, 0x36, 0x9F, 0x10, 0x8B, 0xD1, 0x53};
constexpr std::size_t off_data = 8, off_line = 0x2830;
constexpr std::size_t data_count = 0x104, data_capacity = 0x108, data_entries = 0x10c, entry_size = 0x34;

typedef char (__fastcall* ReadFn)(void* dialog, void* edx);
typedef void* (__stdcall* DreallocFn)(void*, int, int);
typedef void (__stdcall* LineDupFn)(void*, const void*);
typedef char (__fastcall* PassesFn)(void* dialog, void* edx, char* condition, char* action);

unsigned char* base = nullptr;
DWORD main_thread = 0;
ReadFn read_original = nullptr;
std::map<const void*, std::vector<DialogBuild::Offer>> offers; // by the CDialog's file data
std::set<std::string> logged;

bool matches(const unsigned char* at, const unsigned char* expected, std::size_t size, std::uintptr_t delta, std::initializer_list<std::size_t> absolute) {
    unsigned char want[16];
    std::memcpy(want, expected, size);
    for (std::size_t o : absolute) {
        std::uint32_t v;
        std::memcpy(&v, want + o, 4);
        v += static_cast<std::uint32_t>(delta);
        std::memcpy(want + o, &v, 4);
    }
    __try { return std::memcmp(at, want, size) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

struct Entry { int line; char* t1; char* t2; int next; char* t[9]; };
static_assert(sizeof(Entry) == entry_size, "a .dlg entry is 0x34 bytes");
char empty_text[1] = {0};

int __cdecl compare_entries(const void* a, const void* b) {
    const int x = *static_cast<const int*>(a), y = *static_cast<const int*>(b);
    return x < y ? -1 : (x > y ? 1 : 0);
}

bool read_numbers(unsigned char* data, std::vector<int>& out) {
    __try {
        const int count = *reinterpret_cast<int*>(data + data_count);
        const unsigned char* entries = *reinterpret_cast<unsigned char**>(data + data_entries);
        if (count < 0 || count > 100000 || (count && !entries)) return false;
        out.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) out.push_back(*reinterpret_cast<const int*>(entries + entry_size * i));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

char* text_of(DialogRow& row, int column) { return row.text[column].empty() ? empty_text : &row.text[column][0]; }

// Appends `rows` to the file data with the game's own allocator; sorts the array again.
bool append_rows(unsigned char* data, std::vector<DialogRow>& rows) {
    const auto drealloc = reinterpret_cast<DreallocFn>(base + rva_drealloc);
    const auto line_dup = reinterpret_cast<LineDupFn>(base + rva_line_dup);
    __try {
        const int count = *reinterpret_cast<int*>(data + data_count);
        void* old = *reinterpret_cast<void**>(data + data_entries);
        const int total = count + static_cast<int>(rows.size());
        auto* entries = static_cast<unsigned char*>(drealloc(old, static_cast<int>(entry_size) * count, static_cast<int>(entry_size) * total));
        if (!entries) return false;
        *reinterpret_cast<void**>(data + data_entries) = entries;
        *reinterpret_cast<int*>(data + data_capacity) = total;
        int n = count;
        for (auto& r : rows) {
            Entry e = {};
            e.line = r.line;
            e.t1 = text_of(r, 1);
            e.t2 = text_of(r, 2);
            e.next = r.next;
            for (int c = 4; c < dialog_columns; ++c) e.t[c - 4] = text_of(r, c);
            line_dup(entries + entry_size * n, &e);
            *reinterpret_cast<int*>(data + data_count) = ++n; // counted as soon as it is complete
        }
        std::qsort(entries, static_cast<std::size_t>(n), entry_size, compare_entries);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void note(const std::string& key, const std::string& text) {
    if (!log_fn || !logged.insert(key + "|" + text).second || logged.size() > 500) return;
    log_fn(("dialog content: " + text).c_str());
}

// The CDialog's file data (its name in the first 260 bytes), or null.
unsigned char* dialog_data(void* dialog, char (&name)[261]) {
    unsigned char* data = nullptr;
    __try {
        data = *reinterpret_cast<unsigned char**>(static_cast<unsigned char*>(dialog) + off_data);
        if (data) for (std::size_t k = 0; k < 260 && data[k]; ++k) name[k] = static_cast<char>(data[k]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        data = nullptr;
    }
    return data;
}

char __fastcall hook_read(void* dialog, void* edx) {
    DialogContent& content = dialog_content();
    if (GetCurrentThreadId() != main_thread) return read_original(dialog, edx);
    if (content.empty()) {
        // No mod content (any more): reply links of earlier loads must not be offered in a
        // conversation that a later load puts at the same address.
        offers.clear();
        return read_original(dialog, edx);
    }
    char name[261] = {};
    unsigned char* data = dialog_data(dialog, name);
    if (!data) return read_original(dialog, edx);
    offers.erase(data); // a new load at an address an earlier one used
    char result = 1;
    try {
        const std::string key = normalized_dialog_name(name);
        const bool is_virtual = content.is_virtual(key);
        if (!is_virtual) result = read_original(dialog, edx);
        std::vector<int> existing;
        if (!read_numbers(data, existing)) return result;
        DialogBuild b = content.build(name, existing);
        for (const auto& n : b.notes) note(key, n);
        if (b.rows.empty()) return result;
        if (!append_rows(data, b.rows)) { note(key, "could not add rows to " + key); return result; }
        if (!b.offers.empty()) {
            // Entries of conversations that ended stay until a load reuses their address. The cap is
            // high (review): if the game loads several NPCs' conversations at once (a level start),
            // clearing early would drop the reply links of conversations that are still loaded.
            if (offers.size() >= 1024) offers.clear();
            offers[data] = std::move(b.offers);
        }
    } catch (...) {
        note("", "internal error while adding rows");
    }
    return result;
}

const Entry* find_entry(unsigned char* data, int line) {
    __try {
        const int count = *reinterpret_cast<int*>(data + data_count);
        const auto* entries = *reinterpret_cast<const Entry* const*>(data + data_entries);
        if (!entries || count <= 0) return nullptr;
        const int key = line;
        return static_cast<const Entry*>(std::bsearch(&key, entries, static_cast<std::size_t>(count), entry_size, compare_entries));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool passes(void* dialog, const Entry* e) {
    char* condition = nullptr;
    char* action = nullptr;
    __try {
        condition = e->t[0];
        action = e->t[1];
        if (!condition || !*condition) return true;
        return reinterpret_cast<PassesFn>(base + rva_passes)(dialog, nullptr, condition, action) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
}

int offer_replies(void* dialog, int* lines, int count) {
    if (offers.empty() || !dialog || !lines || count < 0 || count > 4 || GetCurrentThreadId() != main_thread) return count;
    unsigned char* data = nullptr;
    int npc_line = 0;
    __try {
        data = *reinterpret_cast<unsigned char**>(static_cast<unsigned char*>(dialog) + off_data);
        npc_line = *reinterpret_cast<int*>(static_cast<unsigned char*>(dialog) + off_line);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return count;
    }
    const auto it = offers.find(data);
    if (it == offers.end()) return count;
    int front = 0; // replies put first so far
    for (const auto& o : it->second) {
        if (o.npc_line != npc_line) continue;
        if (count >= 4 && !o.first) continue;
        const Entry* e = find_entry(data, o.reply_line);
        if (!e || !passes(dialog, e)) continue;
        if (o.first) {
            if (front >= 4) continue;
            const int keep = count < 4 ? count : 3;
            for (int i = keep; i > front; --i) lines[i] = lines[i - 1];
            lines[front++] = o.reply_line;
            count = keep + 1;
        } else {
            lines[count++] = o.reply_line;
        }
    }
    return count;
}

DialogContentResult install_dialog_content(void* vampire_dll, const char* profile, unsigned long thread, void (*log)(const char*)) {
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire_dll) return {false, "vampire.dll is not loaded"};
    auto* b = static_cast<unsigned char*>(vampire_dll);
    const std::uintptr_t delta = reinterpret_cast<std::uintptr_t>(b) - preferred_base;
    const auto module = static_cast<HMODULE>(vampire_dll);
    if (!is_module_code(module, b + rva_read_call) || !is_module_code(module, b + rva_drealloc) || !is_module_code(module, b + rva_line_dup) ||
        !is_module_code(module, b + rva_passes))
        return {false, "a dialogue function address is not code"};
    if (!matches(b + rva_drealloc, scope_prologue, sizeof(scope_prologue), delta, {1, 7}) ||
        !matches(b + rva_passes, scope_prologue, sizeof(scope_prologue), delta, {1, 7}) ||
        !matches(b + rva_line_dup, line_dup_prologue, sizeof(line_dup_prologue), delta, {2}))
        return {false, "a dialogue helper differs from the analyzed build"};
    // The thunk: jmp rel32 to read_dialog_data (rva 0xe5f10).
    unsigned char* thunk = b + rva_read_thunk;
    std::int32_t rel = 0;
    __try {
        if (thunk[0] != 0xE9) return {false, "the dialogue reader thunk differs"};
        std::memcpy(&rel, thunk + 1, 4);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return {false, "the dialogue reader thunk is unreadable"};
    }
    if (thunk + 5 + rel != b + 0xe5f10) return {false, "the dialogue reader thunk points elsewhere"};
    unsigned char* call = b + rva_read_call;
    const std::int32_t to_hook = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(&hook_read) - reinterpret_cast<std::intptr_t>(call + 5));
    const std::int32_t to_thunk = static_cast<std::int32_t>(thunk - (call + 5));
    unsigned char expected[7] = {0x8B, 0xCE, 0xE8, 0, 0, 0, 0};
    std::memcpy(expected + 3, &to_thunk, 4);
    unsigned char hooked[7] = {0x8B, 0xCE, 0xE8, 0, 0, 0, 0};
    std::memcpy(hooked + 3, &to_hook, 4);
    bool in_place = false;
    __try {
        in_place = std::memcmp(call - 2, hooked, sizeof(hooked)) == 0;
        if (!in_place && std::memcmp(call - 2, expected, sizeof(expected)) != 0) return {false, "the dialogue loader differs (another mod may have patched it)"};
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return {false, "the dialogue loader is unreadable"};
    }
    if (const Patch* p = patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(call), 5); p && p->owner != internal_owner)
        return {false, "the dialogue loader is patched by another mod"};
    base = b;
    main_thread = thread;
    log_fn = log;
    read_original = reinterpret_cast<ReadFn>(thunk);
    offers.clear();
    if (!in_place) {
        if (!write_protected(call, hooked + 2, 5)) return {false, "could not patch the dialogue loader"};
        claim_internal_patch(call, 5, PatchKind::call, "dialogue content");
    }
    return {true, "installed"};
}
}
