// Player outfits and the player model override: see outfits.h.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "outfits.h"
#include "appearance.h"
#include "chargen.h"
#include "game_entities.h"
#include "game_events.h"
#include "game_files.h"
#include "ini_files.h"
#include "inline_hook.h"
#include "mod_files.h"
#include "models.h"
#include "module_check.h"
#include "save_store.h"
#include "split_link.h"
#include "blse_api.h"
#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>

namespace blse {
// ---------------------------------------------------------------- pure parts
namespace {
std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
// The part of a model name that is compared: lower case, '/' separators, without "models/".
std::string model_key(const std::string& name) {
    std::string s = lower(name);
    std::replace(s.begin(), s.end(), '\\', '/');
    while (!s.empty() && s[0] == '/') s.erase(0, 1);
    if (s.compare(0, 7, "models/") == 0) s.erase(0, 7);
    return s;
}
bool valid_text(const std::string& s, std::size_t max) {
    if (s.size() > max) return false;
    for (char c : s)
        if (c == '\t' || c == '\n' || c == '\r' || c == 0) return false;
    return true;
}
void set_pair(std::vector<std::pair<std::string, std::string>>& v, const std::string& key, const std::string& value) {
    for (auto& p : v)
        if (_stricmp(p.first.c_str(), key.c_str()) == 0) { p.second = value; return; }
    v.emplace_back(key, value);
}
}

bool valid_outfit_id(const char* id, std::string& lowered) {
    lowered.clear();
    if (!id) return false;
    const std::size_t n = std::strlen(id);
    if (n < 1 || n > 63) return false;
    for (std::size_t i = 0; i < n; ++i) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(id[i])));
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) { lowered.clear(); return false; }
        lowered += c;
    }
    return true;
}

bool outfit_model_path(const std::string& in, std::string& out) {
    out.clear();
    std::string s = trim(in);
    std::replace(s.begin(), s.end(), '\\', '/');
    while (!s.empty() && s[0] == '/') s.erase(0, 1);
    if (s.empty() || !valid_text(s, 127) || s.find("..") != std::string::npos || s.find(':') != std::string::npos) return false;
    if (lower(s).compare(0, 7, "models/") != 0) s = "models/" + s;
    if (s.size() > 127 || s.size() < 12) return false;
    if (lower(s.substr(s.size() - 4)) != ".mdl") return false;
    out = s;
    return true;
}

bool same_model(const std::string& a, const std::string& b) {
    const std::string x = model_key(a), y = model_key(b);
    return !x.empty() && x == y;
}

bool parse_outfit_field(OutfitDef& def, const std::string& raw_key, const std::string& raw_value, std::string& error) {
    const std::string key = trim(raw_key), value = trim(raw_value);
    const std::string k = lower(key);
    const std::size_t dot = k.find('.');
    const std::string head = dot == std::string::npos ? k : k.substr(0, dot);
    const std::string tail = dot == std::string::npos ? std::string() : trim(key.substr(dot + 1));
    if (head == "name" && dot == std::string::npos) {
        if (!valid_text(value, 127)) { error = "name: at most 127 characters on one line"; return false; }
        def.name = value;
        return true;
    }
    if (head == "male" || head == "female") {
        std::string path;
        if (!outfit_model_path(value, path)) { error = key + ": not a model path (models/....mdl, at most 127 characters)"; return false; }
        const bool male = head == "male";
        if (dot == std::string::npos) (male ? def.male : def.female) = path;
        else {
            if (tail.empty() || !valid_text(tail, 63)) { error = key + ": the clan name is missing or too long"; return false; }
            set_pair(male ? def.clan_male : def.clan_female, tail, path);
        }
        return true;
    }
    if (head == "skin" && dot == std::string::npos) {
        char* end = nullptr;
        const long n = std::strtol(value.c_str(), &end, 10);
        if (value.empty() || *end || n < 0 || n > 1023) { error = "skin: a number 0-1023"; return false; }
        def.skin = static_cast<int>(n);
        return true;
    }
    if (head == "body" && dot != std::string::npos) {
        char* end = nullptr;
        const long n = std::strtol(value.c_str(), &end, 10);
        if (tail.empty() || !valid_text(tail, 63)) { error = key + ": the body group's name is missing or too long"; return false; }
        if (value.empty() || *end || n < 0 || n > 255) { error = key + ": a number 0-255"; return false; }
        for (auto& b : def.body)
            if (_stricmp(b.first.c_str(), tail.c_str()) == 0) { b.second = static_cast<int>(n); return true; }
        def.body.emplace_back(tail, static_cast<int>(n));
        return true;
    }
    if (head == "material" && dot != std::string::npos) {
        if (tail.empty() || !valid_text(tail, 127) || !valid_text(value, 127)) { error = key + ": material names are at most 127 characters"; return false; }
        set_pair(def.materials, tail, value);
        return true;
    }
    error = "unknown key '" + key + "' (name, male, female, male.<clan>, female.<clan>, skin, body.<group>, material.<original>)";
    return false;
}

bool outfit_is_complete(const OutfitDef& def, std::string& error) {
    std::string id;
    if (!valid_outfit_id(def.id.c_str(), id)) { error = "the id must be 1-63 characters of a-z 0-9 _"; return false; }
    if (def.male.empty() && def.female.empty() && def.clan_male.empty() && def.clan_female.empty()) {
        error = "it has no model (male, female, male.<clan> or female.<clan>)";
        return false;
    }
    return true;
}

std::vector<OutfitDef> parse_outfit_file(const std::string& text, std::vector<std::string>& errors) {
    std::vector<OutfitDef> out;
    if (!ini_key_names(text, "").empty()) errors.push_back("keys before the first [outfit] section are ignored");
    for (const std::string& section : ini_section_names(text)) {
        if (section.empty()) continue;
        OutfitDef d;
        std::string id;
        if (!valid_outfit_id(section.c_str(), id)) { errors.push_back("[" + section + "]: the id must be 1-63 characters of a-z 0-9 _"); continue; }
        d.id = id;
        bool bad = false;
        for (const std::string& key : ini_key_names(text, section.c_str())) {
            std::string value, why;
            ini_lookup(text, section.c_str(), key.c_str(), value);
            if (!parse_outfit_field(d, key, value, why)) { errors.push_back("[" + section + "]: " + why); bad = true; }
        }
        std::string why;
        if (!outfit_is_complete(d, why)) { errors.push_back("[" + section + "]: " + why); continue; }
        if (bad) errors.push_back("[" + section + "]: registered without the bad keys");
        out.push_back(d);
    }
    return out;
}

std::string outfit_model_for(const OutfitDef& def, const std::string& clan, bool male) {
    const auto& list = male ? def.clan_male : def.clan_female;
    for (const auto& p : list)
        if (clan_name_matches(p.first, clan)) return p.second;
    return male ? def.male : def.female;
}

int match_clan_model(const std::vector<ClanModels>& clans, const std::string& model, bool& male) {
    const std::string key = model_key(model);
    if (key.empty()) return -1;
    for (std::size_t c = 0; c < clans.size(); ++c)
        for (int i = 0; i < 6; ++i) {
            if (!clans[c].male[i].empty() && model_key(clans[c].male[i]) == key) { male = true; return static_cast<int>(c); }
            if (!clans[c].female[i].empty() && model_key(clans[c].female[i]) == key) { male = false; return static_cast<int>(c); }
        }
    return -1;
}

int match_clan_model_for(const std::vector<ClanModels>& clans, const std::string& model, const std::string& own, bool& male) {
    if (!own.empty()) {
        const std::string key = model_key(model);
        for (std::size_t c = 0; c < clans.size() && !key.empty(); ++c) {
            if (_stricmp(clans[c].clan.c_str(), own.c_str()) != 0) continue;
            for (int i = 0; i < 6; ++i) {
                if (!clans[c].male[i].empty() && model_key(clans[c].male[i]) == key) { male = true; return static_cast<int>(c); }
                if (!clans[c].female[i].empty() && model_key(clans[c].female[i]) == key) { male = false; return static_cast<int>(c); }
            }
            break; // the player's clan does not list it: the first clan that does
        }
    }
    return match_clan_model(clans, model, male);
}

std::string clan_model_for_save(const std::string (&list)[6], const std::string& recorded) {
    std::string first;
    for (int i = 0; i < 6; ++i) {
        if (list[i].empty()) continue;
        if (!recorded.empty() && same_model(list[i], recorded)) return recorded;
        if (first.empty()) first = list[i];
    }
    return first;
}

std::string format_outfit_record(const OutfitRecord& r) {
    if (r.kind.empty() || r.value.empty()) return std::string();
    char tail[40];
    sprintf_s(tail, "\t%d\t%d", r.skin_before, r.body_before);
    return r.kind + "\t" + r.value + tail;
}

bool parse_outfit_record(const std::string& text, OutfitRecord& out) {
    out = OutfitRecord();
    std::vector<std::string> f;
    std::size_t at = 0;
    while (true) {
        const std::size_t tab = text.find('\t', at);
        f.push_back(text.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
        if (tab == std::string::npos) break;
        at = tab + 1;
    }
    if (f.size() < 2 || (f[0] != "outfit" && f[0] != "model") || f[1].empty()) return false;
    out.kind = f[0];
    out.value = f[1];
    if (f.size() >= 4) { out.skin_before = std::atoi(f[2].c_str()); out.body_before = std::atoi(f[3].c_str()); }
    return true;
}

unsigned parse_outfit_options(const char* text, bool& ok) {
    ok = true;
    unsigned o = 0;
    if (!text) return 0;
    std::string word;
    const std::string s = std::string(text) + " ";
    for (char c : s) {
        if (c == ' ' || c == ',' || c == '\t') {
            if (word.empty()) continue;
            if (lower(word) == "keep") o |= outfit_keep;
            else ok = false;
            word.clear();
        } else word += c;
    }
    return o;
}

// ---------------------------------------------------------------- runtime
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uintptr_t image_base = 0x10000000;
// CBasePlayer::SetModel: sub esp,18h; push esi; mov esi,[esp+20h] | push edi; mov edi,ecx;
// cmp dword [edi+168h],1Eh. The first 8 bytes (whole instructions) are taken by the hook.
constexpr std::uint32_t rva_player_set_model = 0x16ba60;
const unsigned char set_model_code[18] = {0x83, 0xEC, 0x18, 0x56, 0x8B, 0x74, 0x24, 0x20, 0x57,
                                          0x8B, 0xF9, 0x83, 0xBF, 0x68, 0x01, 0x00, 0x00, 0x1E};
// UpdatePlayerModel(player, bool): push ebx; push edi; mov edi,[esp+0Ch]; mov eax,[edi+168h]; cmp eax,1Fh; jz
constexpr std::uint32_t rva_update_player_model = 0x207c70;
const unsigned char update_model_code[17] = {0x53, 0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x8B, 0x87, 0x68,
                                             0x01, 0x00, 0x00, 0x83, 0xF8, 0x1F, 0x0F, 0x84};
// CBaseCombatCharacter::IsMale: the scope-trace prologue, and at +0x6b the stat lists' loop.
constexpr std::uint32_t rva_is_male = 0x336920;
const unsigned char is_male_code[15] = {0x85, 0xC9, 0x74, 0x11, 0x8B, 0x91, 0x6C, 0x02, 0x00, 0x00, 0x85, 0xD2, 0x75, 0x0C, 0xBA};
const unsigned char is_male_code2[18] = {0x8B, 0x91, 0xBC, 0x13, 0x00, 0x00, 0x33, 0xC0, 0x85, 0xD2, 0x7E, 0x19, 0x8B, 0x89, 0xC0, 0x13, 0x00, 0x00};
// GetClanEntry(table, player): push esi; mov esi,ecx; mov ecx,[esp+8]; call rel32 | test eax,eax; ...
constexpr std::uint32_t rva_clan_entry = 0x1d5f10;
const unsigned char clan_entry_code[8] = {0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24, 0x08, 0xE8};
const unsigned char clan_entry_code2[12] = {0x85, 0xC0, 0x7C, 0x0F, 0x3B, 0x46, 0x04, 0x7D, 0x0A, 0x8B, 0x4E, 0x08};
// AllocPooledString: mov eax,[esp+8]; cmp byte [eax],0; jz; push eax; mov ecx, <pool>
constexpr std::uint32_t rva_pool_string = 0x203ed0;
const unsigned char pool_code[11] = {0x8B, 0x44, 0x24, 0x08, 0x80, 0x38, 0x00, 0x74, 0x1A, 0x50, 0xB9};
// The game's Python SetModel: mov ecx,[engine]; push 0; push eax; mov edx,[ecx]; call [edx+34h]; cmp eax,1
constexpr std::uint32_t rva_python_precache = 0x197816, rva_engine_server = 0x70b22c;
const unsigned char python_precache_code[17] = {0x8B, 0x0D, 0x2C, 0xB2, 0x70, 0x10, 0x6A, 0x00, 0x50,
                                                0x8B, 0x11, 0xFF, 0x52, 0x34, 0x83, 0xF8, 0x01};
constexpr std::uint32_t rva_clans = 0x738d10;
constexpr int max_clans = 4096;
constexpr std::size_t clan_entry_name = 8, clan_male = 0x40, clan_female = 0x58;
constexpr std::size_t form_value = 0x168, form_flag = 0x1edc, form_state = 0x10d8, gender_at = 0x13cc, model_name_at = 0x388;
constexpr std::size_t skin_at = 0x670, skin_from_at = 0x674, body_at = 0x67c, hdr_name = 12;
// CBaseEntity's datamap (filled at 0x100a2e7d): m_ModelName (string_t, +0x388, saved by name) and
// m_nModelIndex (+0x1a4, saved as a plain number, as m_fEffects is).
constexpr std::size_t model_index_at = 0x1a4;
constexpr char record_key[] = "blse.outfit";

typedef void(__fastcall* SetModelFn)(void* self, void* edx, const char* model);
typedef char(__stdcall* UpdateModelFn)(void* player, int also_weapon);
typedef char(__fastcall* IsMaleFn)(void* self, void* edx);
typedef void*(__fastcall* ClanEntryFn)(void* table, void* edx, const void* player);
typedef const char**(__cdecl* PoolFn)(const char** out, const char* text);
typedef int(__fastcall* PrecacheFn)(void* engine, void* edx, const char* name, int preload);

enum class Kind { none, outfit, model };
struct Slot { Kind kind = Kind::none; std::string id, model; bool keep = false; };

struct Regs {
    std::recursive_mutex lock;
    std::vector<OutfitDef> list;
};
Regs& regs() { static Regs r; return r; }

HMODULE vampire = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
MessageBus* bus = nullptr;
SaveStore* store = nullptr;
bool checked = false, available = false, mods_read = false, hooked = false, hook_failed = false;
InlineHook* hook = nullptr;         // never freed: the game may be inside its trampoline
InlineHook* retired_hook = nullptr; // a hook from before an engine restart (see item_classes.cpp)

Slot slot;                        // main thread
volatile LONG slot_filled = 0;    // the hook's quick test
volatile LONG restore_guard = 0;  // emptied while the beast form may still restore BLSE's model
bool in_hook = false;             // BLSE's own SetModel calls pass through
bool apply_pending = false, restore_pending = false, extras_pending = false, reload_pending = false;
std::string reason_pending;       // the event reason for a pending apply
std::string before_pending;       // and the slot it replaced (the event's second field)
int skin_before = -1, body_before = -1;
std::string applied_model, restore_name; // the path BLSE set, and "models/" + its studiohdr name
std::vector<std::string> applied_materials;
std::set<std::string> refused;          // "<model>|m" / "<model>|f": the model's gender differs
std::set<std::string> logged;
// The clan model the game last asked for (the player's own model under the outfit). While the game
// writes a save or a level's state, the player's m_ModelName and m_nModelIndex hold this model, so
// saves never name a mod's model: they load without the mod or without BLSE (the record
// "blse.outfit" brings the outfit back).
std::string game_model;
void* swapped_player = nullptr;
int swapped_name = 0, swapped_index = 0;
// The outfit's skin and body groups are saved too (m_nSkin, m_nBody: datamap flags 0x0e / 0x06, see
// appearance.cpp), so they are swapped with the model name.
bool swapped_skin = false, swapped_body = false;
int swapped_skin_value = 0, swapped_skin_from = 0, swapped_body_value = 0;

void logf(const char* format, ...) {
    if (!log_fn) return;
    char line[700];
    va_list a;
    va_start(a, format);
    vsnprintf_s(line, _TRUNCATE, format, a);
    va_end(a);
    log_fn(line);
}
void log_once(const std::string& key, const char* text) {
    if (logged.insert(key).second) logf("%s", text);
}
bool on_main() { return GetCurrentThreadId() == main_thread; }
bool copy_bytes(void* to, const void* from, std::size_t n) {
    __try { std::memcpy(to, from, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool code_matches(const void* code, const unsigned char* expected, std::size_t n) {
    unsigned char have[32];
    return n <= sizeof(have) && copy_bytes(have, code, n) && std::memcmp(have, expected, n) == 0;
}
unsigned char* at(std::uint32_t rva) { return reinterpret_cast<unsigned char*>(vampire) + rva; }
int read_int(const void* p, std::size_t off) {
    int v = 0;
    copy_bytes(&v, static_cast<const unsigned char*>(p) + off, 4);
    return v;
}
bool write_int(void* p, std::size_t off, int v) {
    __try { *reinterpret_cast<int*>(static_cast<unsigned char*>(p) + off) = v; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void read_chars(const void* p, std::size_t max, char (&b)[260]) {
    b[0] = 0;
    if (!p) return;
    __try {
        std::size_t i = 0;
        for (; i < max && i < sizeof(b) - 1 && static_cast<const char*>(p)[i]; ++i) b[i] = static_cast<const char*>(p)[i];
        b[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { b[0] = 0; }
}
std::string read_text(const void* p, std::size_t max) {
    char b[260];
    read_chars(p, max, b);
    return b;
}
const void* read_ptr(const void* p, std::size_t off) {
    const void* v = nullptr;
    copy_bytes(&v, static_cast<const unsigned char*>(p) + off, sizeof(v));
    return v;
}

void* player() { return const_cast<void*>(entity_by_index(1)); }
bool in_beast_form(const void* p) {
    const int v = read_int(p, form_value);
    unsigned char flag = 0;
    copy_bytes(&flag, static_cast<const unsigned char*>(p) + form_flag, 1);
    return v == 30 || v == 31 || flag != 0 || read_int(p, form_state) == 5;
}
bool is_male(void* p) {
    __try { return reinterpret_cast<IsMaleFn>(at(rva_is_male))(p, nullptr) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return read_int(p, gender_at) == 1; }
}
const void* clan_entry_of(void* p) {
    __try { return reinterpret_cast<ClanEntryFn>(at(rva_clan_entry))(at(rva_clans), nullptr, p); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
std::string clan_of(void* p) {
    const void* entry = clan_entry_of(p);
    return entry ? read_text(read_ptr(entry, clan_entry_name), 63) : std::string();
}
// The clan table holds every clan the game knows, NPC clans included (330 entries with the
// Unofficial Patch), so the limit is only a sanity check. It is read once and kept while the
// table stays the same (its entries are set up when the game loads its data).
std::vector<ClanModels> read_clans_now(const void* entries, int count) {
    std::vector<ClanModels> out;
    if (count <= 0 || count > max_clans || !entries) return out;
    for (int c = 0; c < count; ++c) {
        const void* e = read_ptr(entries, static_cast<std::size_t>(c) * 4);
        ClanModels m;
        if (e) {
            m.clan = read_text(read_ptr(e, clan_entry_name), 63);
            for (int i = 0; i < 6; ++i) {
                m.male[i] = read_text(read_ptr(e, clan_male + 4 * i), 259);
                m.female[i] = read_text(read_ptr(e, clan_female + 4 * i), 259);
            }
        }
        out.push_back(m);
    }
    return out;
}
std::vector<ClanModels> read_clans() {
    static std::vector<ClanModels> cached;
    static const void* cached_entries = nullptr;
    static int cached_count = -1;
    const unsigned char* table = at(rva_clans);
    const int count = read_int(table, 4);
    const void* entries = read_ptr(table, 8);
    if (entries != cached_entries || count != cached_count || cached.empty()) {
        cached = read_clans_now(entries, count);
        cached_entries = entries;
        cached_count = count;
    }
    return cached;
}
std::string current_model(const void* p) { return p ? read_text(read_ptr(p, model_name_at), 259) : std::string(); }

SetModelFn original() {
    if (hook && hook->original()) return reinterpret_cast<SetModelFn>(hook->original());
    return retired_hook && retired_hook->original() ? reinterpret_cast<SetModelFn>(retired_hook->original()) : nullptr;
}
// Calls the game's own CBasePlayer::SetModel (no BLSE substitution). False on a fault.
bool call_set_model(void* p, const char* model) {
    const SetModelFn f = original();
    if (!f) return false;
    const bool was = in_hook;
    in_hook = true;
    bool ok = true;
    __try { f(p, nullptr, model); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    in_hook = was;
    return ok;
}
void call_update_model(void* p) {
    const bool was = in_hook;
    in_hook = true;
    __try { reinterpret_cast<UpdateModelFn>(at(rva_update_player_model))(p, 0); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    in_hook = was;
}

bool model_file_exists(const std::string& path) {
    if (!game_files_available()) return true; // cannot tell; PrecacheModel decides
    unsigned char b[4];
    unsigned total = 0;
    return read_game_file_start(path.c_str(), b, sizeof(b), total) >= 0;
}
// Whether the model file is made for a woman: its header's flag 0x100 at 0xe4, which
// CBaseCombatCharacter::SetModel turns into the player's gender (checked on the game's 129 loose
// character models: every "female" model has it). 1 woman, 0 man, -1 unknown (no file, not a model).
int model_file_female(const std::string& path) {
    if (!game_files_available()) return -1;
    unsigned char b[0xe8];
    unsigned total = 0;
    if (read_game_file_start(path.c_str(), b, sizeof(b), total) < static_cast<int>(sizeof(b)) || std::memcmp(b, "IDST", 4) != 0) return -1;
    std::uint32_t flags = 0;
    std::memcpy(&flags, b + 0xe4, sizeof(flags));
    return (flags & 0x100u) ? 1 : 0;
}
bool other_gender_file(const std::string& path, bool male) {
    const int female = model_file_female(path);
    return female >= 0 && (female == 1) == male;
}
// Precaches the model and returns the game's pooled copy of its name (null on failure); `index`:
// the model's index the precache returned.
const char* precache_and_pool(const std::string& path, int* index = nullptr) {
    const char* pooled = nullptr;
    __try {
        void* engine = *reinterpret_cast<void**>(at(rva_engine_server));
        if (!engine) return nullptr;
        const auto precache = reinterpret_cast<PrecacheFn>((*static_cast<void***>(engine))[0x34 / 4]);
        const int i = precache(engine, nullptr, path.c_str(), 0);
        if (i <= 1) return nullptr;
        if (index) *index = i;
        reinterpret_cast<PoolFn>(at(rva_pool_string))(&pooled, path.c_str());
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
    return pooled;
}
// Remembers `name` as the player's own model if it is one of the clan table's.
void note_game_model(const std::string& name) {
    bool male = true;
    if (!name.empty() && match_clan_model(read_clans(), name, male) >= 0) game_model = name;
}

std::string model_for_slot(const Slot& s, const std::string& clan, bool male) {
    if (s.kind == Kind::model) return s.model;
    if (s.kind != Kind::outfit) return std::string();
    OutfitDef d;
    return find_outfit(s.id.c_str(), d) ? outfit_model_for(d, clan, male) : std::string();
}
std::string slot_model_for(const std::string& clan, bool male) { return model_for_slot(slot, clan, male); }
std::string refused_key(const std::string& model, bool male) { return lower(model) + (male ? "|m" : "|f"); }

// The checks apply_now makes before it changes the player, for a slot not filled yet: a refusal
// leaves the outfit worn now as it is (taking it off and on again would make the model flicker).
// True when the slot cannot be put on now (`error` says why).
bool refuse_before_fill(const Slot& s, std::string& error) {
    void* p = player();
    if (!p || !world_level_running() || in_beast_form(p)) return false; // applied later; checked then
    const bool male = is_male(p);
    const std::string target = model_for_slot(s, clan_of(p), male);
    if (target.empty()) { error = male ? "it has no male model for this clan" : "it has no female model for this clan"; return true; }
    if (refused.count(refused_key(target, male))) { error = target + " is made for the other gender"; return true; }
    if (!model_file_exists(target)) { error = target + " is missing (the mod must ship it)"; return true; }
    if (other_gender_file(target, male)) {
        refused.insert(refused_key(target, male));
        error = target + " is made for the other gender (its model flag would change the player's gender)";
        logf("outfits: %s", error.c_str());
        return true;
    }
    return false;
}

void publish(const std::string& now, const std::string& before, const std::string& model, const char* reason) {
    if (!bus) return;
    std::string p = now;
    p += '\0'; p += before;
    p += '\0'; p += model;
    p += '\0'; p += reason;
    try { bus->publish(BLSE_MSG_OUTFIT_CHANGED, p.data(), p.size()); } catch (...) {}
}
std::string slot_name(const Slot& s) { return s.kind == Kind::outfit ? s.id : s.kind == Kind::model ? std::string("*") : std::string(); }

void write_record() {
    if (!store) return;
    OutfitRecord r;
    if (slot.kind == Kind::outfit) { r.kind = "outfit"; r.value = slot.id; }
    else if (slot.kind == Kind::model && slot.keep) { r.kind = "model"; r.value = slot.model; }
    r.skin_before = skin_before;
    r.body_before = body_before;
    const std::string text = format_outfit_record(r);
    store->set_reserved(record_key, text.empty() ? nullptr : text.data(), text.size());
}

void __fastcall hook_entry(void* self, void* edx, const char* model);
void install_hook_now() {
    if (hooked || hook_failed || !available || !on_main()) return;
    if (!hook) hook = new InlineHook();
    const HookResult r = hook->install(at(rva_player_set_model), set_model_code, 8, reinterpret_cast<void*>(&hook_entry),
                                       internal_owner, "BLSE: player outfits");
    if (r == HookResult::installed || r == HookResult::already_installed) {
        hooked = true;
        logf("outfits: hook installed (CBasePlayer::SetModel)");
    } else {
        hook_failed = true;
        logf("outfits: not available (%s)", describe(r));
    }
}

// Applies the outfit's skin, body groups and materials to the player.
void apply_extras() {
    if (slot.kind != Kind::outfit) return;
    OutfitDef d;
    if (!find_outfit(slot.id.c_str(), d)) return;
    if (d.skin >= 0 && !set_entity_skin(1, d.skin, 0)) log_once("skin|" + d.id, ("outfits: " + d.id + ": its skin does not exist on the model").c_str());
    for (const auto& b : d.body)
        if (!set_body_group(1, b.first.c_str(), b.second, 0))
            log_once("body|" + d.id + "|" + b.first, ("outfits: " + d.id + ": body group " + b.first + " could not be set").c_str());
    for (const auto& m : d.materials) {
        if (set_entity_material(1, m.first.c_str(), m.second.c_str(), 0)) {
            if (std::find(applied_materials.begin(), applied_materials.end(), m.first) == applied_materials.end()) applied_materials.push_back(m.first);
        } else log_once("mat|" + d.id + "|" + m.first, ("outfits: " + d.id + ": material " + m.first + " could not be replaced").c_str());
    }
}
// The player's skin, body and BLSE's materials as before the slot was filled.
void undo_extras(void* p) {
    for (const auto& m : applied_materials) remove_entity_material(1, m.c_str());
    applied_materials.clear();
    if (!p) return;
    if (skin_before >= 0) { write_int(p, skin_from_at, skin_before); write_int(p, skin_at, skin_before); }
    if (body_before >= 0) write_int(p, body_at, body_before);
}

// After BLSE's model is in place: names for the beast form's restore, extras next frame.
void model_applied(void* p, const std::string& path) {
    applied_model = path;
    const void* hdr = model_header(p);
    restore_name = hdr ? "models/" + read_text(static_cast<const unsigned char*>(hdr) + hdr_name, 63) : std::string();
    extras_pending = true;
}

// Sets the slot's model on the player now. False with `error` (the slot is left as it is).
bool apply_now(std::string& error) {
    if (split_refuse_world_feature("outfits", "kept by the world process of the split; cannot be changed here")) {
        error = "outfits belong to the world process of the split";
        return false;
    }
    void* p = player();
    if (!p || !world_level_running()) { apply_pending = true; return true; }
    if (in_beast_form(p)) { apply_pending = true; return true; }
    const bool male = is_male(p);
    const std::string target = slot_model_for(clan_of(p), male);
    if (target.empty()) { error = male ? "it has no male model for this clan" : "it has no female model for this clan"; return false; }
    if (refused.count(refused_key(target, male))) { error = target + " is made for the other gender"; return false; }
    if (!model_file_exists(target)) { error = target + " is missing (the mod must ship it)"; return false; }
    if (other_gender_file(target, male)) {
        // Refused before the player wears it: putting it on would change the player's gender.
        refused.insert(refused_key(target, male));
        error = target + " is made for the other gender (its model flag would change the player's gender)";
        logf("outfits: %s", error.c_str());
        return false;
    }
    const char* pooled = precache_and_pool(target);
    if (!pooled) { error = target + " could not be loaded"; return false; }
    note_game_model(current_model(p)); // the clan model under the outfit (kept from before if another outfit is on)
    // The model shown now (a pooled name, as SetModel needs): put back if the new one is refused.
    const char* shown = static_cast<const char*>(read_ptr(p, model_name_at));
    if (!call_set_model(p, pooled)) { error = "the game's SetModel failed"; return false; }
    if ((read_int(p, gender_at) == 1) != male) {
        refused.insert(refused_key(target, male));
        // SetModel took the player's gender from the refused model. The model shown before puts the
        // gender back (asking the game for its model first would give the other gender's clan
        // model, and the hook the outfit's other-gender model).
        if (!shown || !*shown || !call_set_model(p, shown) || (read_int(p, gender_at) == 1) != male) call_update_model(p);
        error = target + " is made for the other gender (its model flag would change the player's gender)";
        logf("outfits: %s", error.c_str());
        return false;
    }
    model_applied(p, target);
    return true;
}

// The game's own model again (the slot must already be empty).
void restore_game_model() {
    void* p = player();
    if (!p || !world_level_running() || in_beast_form(p)) {
        restore_pending = true;
        InterlockedExchange(&restore_guard, restore_name.empty() ? 0 : 1); // see hook_body
        return;
    }
    restore_pending = false;
    call_update_model(p);
    undo_extras(p);
    applied_model.clear();
    restore_name.clear();
    InterlockedExchange(&restore_guard, 0);
    skin_before = body_before = -1;
}

void set_slot(const Slot& s) {
    slot = s;
    InterlockedExchange(&slot_filled, s.kind == Kind::none ? 0 : 1);
}

// Fills the slot (the hook first), remembering the player's skin / body the first time.
int fill(const Slot& s, const char* reason, std::string* error) {
    auto fail = [error](const std::string& why) { if (error) *error = why; return 0; };
    if (checked && !available) { if (error) *error = "not available for this game build"; return -1; }
    if (!on_main()) return fail("call it on the game's main thread");
    if (!available) return fail("not ready yet (vampire.dll is not loaded)");
    install_hook_now();
    if (!hooked) { if (error) *error = "the player's SetModel could not be hooked"; return -1; }
    {
        std::string why;
        if (refuse_before_fill(s, why)) return fail(why);
    }
    const Slot before = slot;
    if (before.kind == Kind::none) {
        void* p = player();
        if (p) {
            skin_before = read_int(p, skin_at);
            body_before = read_int(p, body_at);
        }
    } else {
        undo_extras(player()); // the previous outfit's materials, skin and body
    }
    set_slot(s);
    restore_pending = false;
    std::string why;
    if (!apply_now(why)) {
        set_slot(before);
        if (before.kind != Kind::none) { std::string ignored; apply_now(ignored); }
        return fail(why);
    }
    write_record();
    if (apply_pending) {
        if (reason_pending.empty()) before_pending = slot_name(before); // else the first pending one's
        reason_pending = reason;
    }
    else publish(slot_name(slot), slot_name(before), applied_model, reason);
    return 1;
}

void empty_slot(const char* reason) {
    const Slot before = slot;
    if (before.kind == Kind::none) return;
    set_slot(Slot());
    apply_pending = extras_pending = false;
    reason_pending.clear(); // a pending apply's event is not sent any more
    restore_game_model();
    write_record();
    publish("", slot_name(before), "", reason);
}

// ---- the hook
void hook_body(void* self, void* edx, const char* model, bool& done) {
    void* p = player();
    if (self != p || in_beast_form(self)) return;
    const SetModelFn f = original();
    if (slot.kind == Kind::none) {
        // Emptied during the beast form: its end asks for "models/" + the studiohdr name of BLSE's
        // model, which need not be a file (UTIL_SetModel's "no precache" error would end the game).
        // BLSE's model is set instead; the game's own follows at the next frame (restore_pending).
        if (restore_name.empty() || !same_model(model, restore_name) || applied_model.empty()) return;
        const char* pooled = precache_and_pool(applied_model);
        if (!pooled) return;
        in_hook = true;
        f(self, edx, pooled);
        in_hook = false;
        done = true;
        restore_pending = true;
        return;
    }
    bool male = true;
    std::string clan;
    const std::vector<ClanModels> clans = read_clans();
    const int c = match_clan_model_for(clans, model, clan_of(self), male);
    if (c >= 0) {
        clan = clans[static_cast<std::size_t>(c)].clan;
        game_model = model; // the game's own choice, for saves
    } else if (!restore_name.empty() && (same_model(model, restore_name) || same_model(model, applied_model))) {
        male = is_male(self);
        clan = clan_of(self);
    } else return; // a script's or cutscene's model: the game's
    const std::string target = slot_model_for(clan, male);
    if (target.empty() || refused.count(refused_key(target, male)) || !model_file_exists(target)) return;
    if (other_gender_file(target, male)) {
        refused.insert(refused_key(target, male));
        logf("outfits: %s is made for the other gender: the game's model is kept", target.c_str());
        return;
    }
    const char* pooled = precache_and_pool(target);
    if (!pooled) return;
    in_hook = true;
    f(self, edx, pooled);
    in_hook = false;
    done = true;
    if ((read_int(self, gender_at) == 1) != male) {
        refused.insert(refused_key(target, male));
        logf("outfits: %s is made for the other gender: the game's model is kept", target.c_str());
        in_hook = true;
        f(self, edx, model);
        in_hook = false;
        return;
    }
    model_applied(self, target);
}
}

namespace {
void __fastcall hook_entry(void* self, void* edx, const char* model) {
    const SetModelFn f = original();
    if (!f) return;
    if ((slot_filled || restore_guard) && !in_hook && model && *model && on_main()) {
        bool done = false;
        try { hook_body(self, edx, model, done); } catch (...) { in_hook = false; }
        if (done) return;
    }
    f(self, edx, model);
}
}

bool init_outfits(HMODULE vampire_dll, const char* profile, DWORD thread, void (*log)(const char*)) {
    if (log) log_fn = log;
    main_thread = thread;
    if (checked && (vampire_dll != vampire || (hooked && !jumps_to(at(rva_player_set_model), reinterpret_cast<const void*>(&hook_entry))))) {
        checked = hooked = hook_failed = false; // loaded again (engine restart)
        // The old trampoline jumps back into the vampire.dll it was made for: kept only while that
        // DLL is still the loaded one (another tool hooked over BLSE's jump). After a reload at
        // another address it would jump into whatever is mapped there now, and BLSE calls the
        // original outside its hook too (call_set_model), so it is dropped.
        if (vampire_dll != vampire) retired_hook = nullptr;
        else if (hook && hook->original()) retired_hook = hook;
        hook = nullptr;
    }
    if (!checked) {
        checked = true;
        vampire = vampire_dll;
        bool ok = profile && !std::strcmp(profile, supported_profile) && vampire_dll && is_module_code(vampire_dll, at(rva_player_set_model));
        if (ok) {
            unsigned char precache[sizeof(python_precache_code)];
            std::memcpy(precache, python_precache_code, sizeof(precache));
            std::uint32_t abs = 0;
            std::memcpy(&abs, precache + 2, 4);
            abs += static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(vampire_dll) - image_base);
            std::memcpy(precache + 2, &abs, 4);
            ok = (code_matches(at(rva_player_set_model), set_model_code, sizeof(set_model_code)) ||
                  code_matches(at(rva_player_set_model) + 8, set_model_code + 8, sizeof(set_model_code) - 8)) &&
                 code_matches(at(rva_update_player_model), update_model_code, sizeof(update_model_code)) &&
                 code_matches(at(rva_is_male), is_male_code, sizeof(is_male_code)) &&
                 code_matches(at(rva_is_male) + 0x6b, is_male_code2, sizeof(is_male_code2)) &&
                 code_matches(at(rva_clan_entry), clan_entry_code, sizeof(clan_entry_code)) &&
                 code_matches(at(rva_clan_entry) + 12, clan_entry_code2, sizeof(clan_entry_code2)) &&
                 code_matches(at(rva_pool_string), pool_code, sizeof(pool_code)) &&
                 code_matches(at(rva_python_precache), precache, sizeof(precache));
        }
        available = ok;
        if (!available) {
            std::lock_guard<std::recursive_mutex> guard(regs().lock);
            if (!regs().list.empty()) logf("outfits: %u outfit(s) registered, but outfits are not available for this game build", static_cast<unsigned>(regs().list.size()));
            return false;
        }
    }
    outfits_read_mod_files(log);
    if (slot_filled) install_hook_now(); // an outfit worn before the restart
    return available;
}

void set_outfits_bus(MessageBus* b) { bus = b; }
void set_outfits_store(SaveStore* s) { store = s; }
bool outfits_available() { return available; }
bool player_clan_and_gender(std::string& clan, bool& male) {
    if (!available || !on_main()) return false;
    void* p = player();
    if (!p) return false;
    clan = clan_of(p);
    male = is_male(p);
    return true;
}

void outfits_tick() {
    if (!available || !on_main() || !world_level_running()) return;
    try {
        if (reload_pending) {
            reload_pending = false;
            OutfitRecord r;
            std::string text;
            const bool has = store && store->get_reserved(record_key, text) && parse_outfit_record(text, r);
            const Slot before = slot;
            if (!has) {
                // A raw model without keep ends with the level; anything else the save does not hold
                // was from another game (a load): the save's own model stays.
                const bool ending = before.kind == Kind::model && !before.keep;
                set_slot(Slot());
                apply_pending = extras_pending = false;
                reason_pending.clear();
                // BLSE's model still on the player: a raw model ending with the level, or the outfit
                // of the game before the load (the hook may have put it on while the save was
                // restored). The game's own model back; a loaded save's skin and body are its own.
                void* pl = player();
                const bool shown = pl && ((!applied_model.empty() && same_model(current_model(pl), applied_model)) ||
                                          (ending && same_model(current_model(pl), before.model)));
                if (shown) {
                    if (!ending) skin_before = body_before = -1;
                    restore_game_model();
                } else {
                    applied_materials.clear();
                    applied_model.clear();
                    restore_name.clear();
                    InterlockedExchange(&restore_guard, 0);
                    skin_before = body_before = -1;
                }
                if (before.kind != Kind::none) publish("", slot_name(before), "", ending ? "level" : "load");
            } else {
                skin_before = r.skin_before;
                body_before = r.body_before;
                Slot s;
                std::string missing;
                if (r.kind == "outfit") {
                    OutfitDef d;
                    if (find_outfit(r.value.c_str(), d)) { s.kind = Kind::outfit; s.id = d.id; }
                    else missing = "outfit " + r.value + " is not registered by any mod now";
                } else {
                    std::string path;
                    if (outfit_model_path(r.value, path) && model_file_exists(path)) { s.kind = Kind::model; s.model = path; s.keep = true; }
                    else missing = "model " + r.value + " is missing";
                }
                if (s.kind == Kind::none) {
                    logf("outfits: the save's %s: the game's model is used", missing.c_str());
                    set_slot(Slot());
                    write_record();
                    bool male_list = true;
                    if (match_clan_model(read_clans(), current_model(player()), male_list) < 0) restore_game_model();
                    publish("", r.kind == "outfit" ? r.value : "*", "", "missing");
                } else {
                    install_hook_now();
                    if (!hooked) { set_slot(Slot()); }
                    else {
                        set_slot(s);
                        std::string why;
                        if (!apply_now(why)) {
                            logf("outfits: the save's outfit cannot be worn: %s", why.c_str());
                            set_slot(Slot());
                            write_record();
                            restore_game_model();
                            publish("", slot_name(s), "", "missing");
                        } else {
                            // Only a change is an event: the same outfit after a level change is not.
                            const bool changed = slot_name(s) != slot_name(before);
                            if (apply_pending) {
                                reason_pending = changed ? "load" : "";
                                before_pending = slot_name(before);
                            }
                            else if (changed) publish(slot_name(s), slot_name(before), applied_model, "load");
                        }
                    }
                }
            }
        }
        void* p = player();
        if (restore_pending && slot.kind == Kind::none && p && !in_beast_form(p)) restore_game_model();
        if (apply_pending && slot.kind != Kind::none && p && !in_beast_form(p)) {
            apply_pending = false;
            std::string why;
            if (apply_now(why)) {
                if (!apply_pending && !reason_pending.empty()) publish(slot_name(slot), before_pending, applied_model, reason_pending.c_str());
                if (!apply_pending) reason_pending.clear();
            } else {
                logf("outfits: %s cannot be worn: %s", slot_name(slot).c_str(), why.c_str());
                empty_slot("missing");
            }
        }
        if (extras_pending && slot.kind != Kind::none && p) {
            extras_pending = false;
            apply_extras();
        }
    } catch (...) {}
}

void outfits_before_save() {
    swapped_player = nullptr;
    swapped_skin = swapped_body = false;
    if (!available || !on_main() || slot.kind == Kind::none || applied_model.empty()) return;
    try {
        void* p = player();
        if (!p || !same_model(current_model(p), applied_model)) return;
        // The model the save names: the player's own clan and gender (the clan table), the armor's
        // one when the game's last choice is known; `game_model` alone may be empty (never seen) or
        // a model of a character played earlier in the session.
        std::string save_model = game_model;
        if (const void* entry = clan_entry_of(p)) {
            std::string list[6];
            const std::size_t at = is_male(p) ? clan_male : clan_female;
            for (int i = 0; i < 6; ++i) list[i] = read_text(read_ptr(entry, at + 4 * static_cast<std::size_t>(i)), 259);
            const std::string own = clan_model_for_save(list, game_model);
            if (!own.empty()) save_model = own;
        }
        if (save_model.empty()) {
            log_once("save|nomodel", "outfits: the player's clan model is unknown: this save names the outfit's model");
            return;
        }
        int index = 0;
        const char* pooled = precache_and_pool(save_model, &index);
        if (!pooled || index <= 1) return;
        const int name = read_int(p, model_name_at), old_index = read_int(p, model_index_at);
        if (!write_int(p, model_name_at, static_cast<int>(reinterpret_cast<std::uintptr_t>(pooled)))) return;
        swapped_player = p;
        swapped_name = name;
        swapped_index = old_index;
        // The low 16 bits only: the same value whether the game keeps the index as a short or an int.
        write_int(p, model_index_at, static_cast<int>((static_cast<unsigned>(old_index) & 0xffff0000u) | (static_cast<unsigned>(index) & 0xffffu)));
        // The player's own skin and body groups too, where the outfit changes them: a save loaded
        // without the mod or without BLSE must not show the outfit's skin or body group values on
        // the clan model.
        OutfitDef d;
        if (slot.kind == Kind::outfit && find_outfit(slot.id.c_str(), d)) {
            if (d.skin >= 0 && skin_before >= 0) {
                swapped_skin_value = read_int(p, skin_at);
                swapped_skin_from = read_int(p, skin_from_at);
                swapped_skin = write_int(p, skin_at, skin_before);
                write_int(p, skin_from_at, skin_before);
            }
            if (!d.body.empty() && body_before >= 0) {
                swapped_body_value = read_int(p, body_at);
                swapped_body = write_int(p, body_at, body_before);
            }
        }
    } catch (...) {}
}

void outfits_after_save() {
    if (!swapped_player) return;
    write_int(swapped_player, model_name_at, swapped_name);
    write_int(swapped_player, model_index_at, swapped_index);
    if (swapped_skin) {
        write_int(swapped_player, skin_at, swapped_skin_value);
        write_int(swapped_player, skin_from_at, swapped_skin_from);
    }
    if (swapped_body) write_int(swapped_player, body_at, swapped_body_value);
    swapped_player = nullptr;
    swapped_skin = swapped_body = false;
}

void outfits_level_changed() {
    apply_pending = extras_pending = restore_pending = false;
    applied_materials.clear(); // material entries end with the level
    reload_pending = available;
}

void outfits_read_mod_files(void (*log)(const char*)) {
    if (log) log_fn = log;
    if (mods_read) return;
    mods_read = true;
    for (const auto& m : mod_list()) {
        const std::wstring path = m.dir + L"\\blse\\outfits.txt";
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
        if (!read) { logf("outfits: %s: blse/outfits.txt could not be read (1 MB at most)", m.name.c_str()); continue; }
        std::vector<std::string> errors;
        const auto defs = parse_outfit_file(text, errors);
        for (const auto& e : errors) logf("outfits: %s: blse/outfits.txt: %s", m.name.c_str(), e.c_str());
        unsigned ok = 0;
        for (auto d : defs) {
            d.who = "mod " + m.name;
            std::string why;
            if (register_outfit(internal_owner, d, &why) > 0) ++ok;
            else logf("outfits: %s: blse/outfits.txt: [%s]: %s", m.name.c_str(), d.id.c_str(), why.c_str());
        }
        logf("outfits: %s: %u outfit(s) from blse/outfits.txt", m.name.c_str(), ok);
    }
}

int register_outfit(Owner owner, const OutfitDef& def, std::string* error) {
    if (checked && !available) { if (error) *error = "not available for this game build"; return -1; }
    OutfitDef d = def;
    std::string why;
    if (!valid_outfit_id(def.id.c_str(), d.id) || !outfit_is_complete(d, why)) {
        if (error) *error = why.empty() ? "the id must be 1-63 characters of a-z 0-9 _" : why;
        return 0;
    }
    d.owner = owner;
    if (d.who.empty()) d.who = owner == internal_owner ? "BLSE" : "a plugin";
    bool worn = false;
    {
        Regs& r = regs();
        std::lock_guard<std::recursive_mutex> guard(r.lock);
        for (auto& x : r.list) {
            if (x.id != d.id) continue;
            logf("outfits: %s from %s replaces the one from %s", d.id.c_str(), d.who.c_str(), x.who.c_str());
            // An outfit from a mod folder stays BLSE's (its saves must keep loading), as item classes do.
            if (x.owner == internal_owner) d.owner = internal_owner;
            x = d;
            worn = true;
            break;
        }
        if (!worn) {
            r.list.push_back(d);
            logf("outfits: %s registered (%s)", d.id.c_str(), d.who.c_str());
        }
    }
    // A changed definition of the worn outfit is shown at once.
    if (worn && on_main() && slot.kind == Kind::outfit && slot.id == d.id && world_level_running()) {
        for (const auto& m : applied_materials) remove_entity_material(1, m.c_str());
        applied_materials.clear();
        std::string ignored;
        if (!apply_now(ignored)) logf("outfits: %s changed and cannot be worn now: %s", d.id.c_str(), ignored.c_str());
    }
    return 1;
}

int register_outfit_text(Owner owner, const char* id, const char* fields, const char* who, std::string* error) {
    OutfitDef d;
    if (!valid_outfit_id(id, d.id)) { if (error) *error = "the id must be 1-63 characters of a-z 0-9 _"; return 0; }
    const std::string text = fields ? fields : "";
    std::size_t at_ = 0;
    while (at_ <= text.size()) {
        std::size_t end = text.find('\n', at_);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at_, end - at_);
        at_ = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (trim(line).empty()) { if (end == text.size()) break; continue; }
        const std::size_t eq = line.find('=');
        std::string why;
        if (eq == std::string::npos) { if (error) *error = "'" + line + "': key=value expected"; return 0; }
        if (!parse_outfit_field(d, line.substr(0, eq), line.substr(eq + 1), why)) { if (error) *error = why; return 0; }
        if (end == text.size()) break;
    }
    d.who = who ? who : "";
    return register_outfit(owner, d, error);
}

void outfits_remove_owner(Owner owner) {
    std::string gone_worn;
    {
        Regs& r = regs();
        std::lock_guard<std::recursive_mutex> guard(r.lock);
        for (auto it = r.list.begin(); it != r.list.end();) {
            if (it->owner == owner) {
                if (slot.kind == Kind::outfit && slot.id == it->id) gone_worn = it->id;
                it = r.list.erase(it);
            } else ++it;
        }
    }
    if (!gone_worn.empty() && on_main()) {
        logf("outfits: %s is no longer registered: taken off", gone_worn.c_str());
        empty_slot("unregistered");
    }
}

void outfits_forget_owner(Owner owner) {
    Regs& r = regs();
    std::lock_guard<std::recursive_mutex> guard(r.lock);
    r.list.erase(std::remove_if(r.list.begin(), r.list.end(), [owner](const OutfitDef& d) { return d.owner == owner; }), r.list.end());
}

std::vector<OutfitDef> outfit_registrations() {
    Regs& r = regs();
    std::lock_guard<std::recursive_mutex> guard(r.lock);
    return r.list;
}

bool find_outfit(const char* id, OutfitDef& out) {
    std::string key;
    if (!valid_outfit_id(id, key)) return false;
    Regs& r = regs();
    std::lock_guard<std::recursive_mutex> guard(r.lock);
    for (const auto& d : r.list)
        if (d.id == key) { out = d; return true; }
    return false;
}

int wear_outfit(const char* id, std::string* error) {
    if (split_refuse_world_feature("outfits", "kept by the world process of the split; cannot be changed here")) {
        if (error) *error = "outfits belong to the world process of the split";
        return 0;
    }
    OutfitDef d;
    if (!find_outfit(id, d)) {
        if (checked && !available) { if (error) *error = "not available for this game build"; return -1; }
        if (error) *error = std::string("no outfit '") + (id ? id : "") + "' is registered";
        return 0;
    }
    if (slot.kind == Kind::outfit && slot.id == d.id) {
        // Already worn: put it on again if the player does not show it (e.g. something set another
        // model past the hook), else nothing to do.
        void* p = on_main() && world_level_running() ? player() : nullptr;
        if (!p || in_beast_form(p) || (!applied_model.empty() && same_model(current_model(p), applied_model))) return 1;
        std::string why;
        if (apply_now(why)) return 1;
        if (error) *error = why;
        return 0;
    }
    Slot s;
    s.kind = Kind::outfit;
    s.id = d.id;
    return fill(s, "wear", error);
}

bool take_off_outfit() {
    if (split_refuse_world_feature("outfits", "kept by the world process of the split; cannot be changed here")) return false;
    if (!on_main() || slot.kind == Kind::none) return false;
    empty_slot("remove");
    return true;
}

std::string worn_outfit() { return slot.kind == Kind::outfit ? slot.id : std::string(); }

int set_player_model(const char* model, unsigned options, std::string* error) {
    if (split_refuse_world_feature("outfits", "kept by the world process of the split; cannot be changed here")) {
        if (error) *error = "outfits belong to the world process of the split";
        return 0;
    }
    if (!model || !*model) {
        if (checked && !available) { if (error) *error = "not available for this game build"; return -1; }
        if (slot.kind != Kind::model) return 1;
        if (!on_main()) { if (error) *error = "call it on the game's main thread"; return 0; }
        empty_slot("remove");
        return 1;
    }
    if (options & ~outfit_keep) { if (error) *error = "unknown option"; return 0; }
    Slot s;
    s.kind = Kind::model;
    s.keep = (options & outfit_keep) != 0;
    if (!outfit_model_path(model, s.model)) { if (error) *error = "not a model path (models/....mdl, at most 127 characters)"; return 0; }
    if (slot.kind == Kind::model && same_model(slot.model, s.model) && slot.keep == s.keep) return 1;
    return fill(s, "wear", error);
}

std::string player_model_override() { return slot.kind == Kind::model ? slot.model : std::string(); }

std::string player_model() {
    if (!available || !on_main()) return std::string();
    return current_model(player());
}

std::string outfits_report() {
    std::string out;
    for (const auto& d : outfit_registrations()) out += d.id + "\t" + d.who + "\t" + d.name + "\t" + d.male + "\t" + d.female + "\n";
    return out;
}

void outfits_console(void (*print)(const char*)) {
    if (!print) return;
    const auto list = outfit_registrations();
    for (const auto& d : list) {
        char line[600];
        sprintf_s(line, "  %s (%s)%s: male %s, female %s%s\n", d.id.c_str(), d.who.c_str(), d.id == worn_outfit() ? " [worn]" : "",
                  d.male.empty() ? "-" : d.male.c_str(), d.female.empty() ? "-" : d.female.c_str(),
                  d.clan_male.empty() && d.clan_female.empty() ? "" : " (+ clan models)");
        print(line);
    }
    char summary[400];
    sprintf_s(summary, "%u outfit(s)%s; player model override: %s; player model now: %s\n", static_cast<unsigned>(list.size()),
              !available ? (checked ? " (not available for this game build)" : "") : hooked ? "" : " (hook not installed yet)",
              slot.kind == Kind::model ? slot.model.c_str() : "none", player_model().empty() ? "?" : player_model().c_str());
    print(summary);
}
}
