#include "chargen.h"
#include "outfits.h"
#include "dialog_hud.h"
#include "blse_api.h"
#include "console.h"
#include "game_entities.h"
#include "inline_hook.h"
#include "patch_registry.h"
#include "log.h"
#include "split_bridge.h"
#include "split_link.h"
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <vector>

namespace blse {
namespace {
constexpr char analyzed_profile[] = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";

MessageBus* bus = nullptr;
DWORD main_thread = 0;
ConsoleEngine* console = nullptr;
ChargenSession session;
std::string last_popup;    // the wizard screen shown last
int finish_frames = -1;    // frames left until blse.chargen_finished (-1: none pending)
bool from_save = false;    // this game was loaded from a save: no character is made in it
bool on_main() { return GetCurrentThreadId() == main_thread; }

void publish(const char* topic, const std::string& payload) {
    if (!bus || !on_main()) return;
    // Right away, Python too, as menu events: the hooks run in the sheet's interface code and in
    // console commands, not inside entity updates; and the game is paused while a character is
    // made, so a deferred message would wait for Accept.
    try { bus->publish(topic, payload.data(), payload.size()); } catch (...) {}
}
void publish_mirrored(const char* topic, const std::string& payload) {
    if (!bus || !on_main()) return;
    MirroredScope mirrored;
    publish(topic, payload);
}
bool chargen_split_wired = false;
void write_chargen_link(LinkWriter& w, const ChargenLinkMessage& m) {
    w.u8(m.op);
    w.str(m.a);
    w.str(m.b);
}
bool read_chargen_link(LinkReader& r, ChargenLinkMessage& out) {
    out = ChargenLinkMessage();
    out.op = r.u8();
    out.a = r.str();
    out.b = r.str();
    return out.op <= chargen_op_finished && r.at_end();
}
void send_chargen(std::uint8_t op, const std::string& a, const std::string& b = std::string()) {
    if (split_role() == split_none || !split_linked()) return;
    LinkWriter w;
    write_chargen_link(w, {op, a, b});
    split_bridge_send("chargen", w);
}
std::string join(std::initializer_list<std::string> fields) {
    std::string s;
    bool first = true;
    for (const auto& f : fields) {
        if (!first) s.push_back('\0');
        s += f;
        first = false;
    }
    return s;
}

// ---------------------------------------------------------------- client.dll
// CharEditPanel (the character sheet): the "creating a character" mode at +0x274 (CharEditPanel
// is in that mode while client rva 0x1713e0 returns true: [0x5fb14c] && [+0x274]).
constexpr std::uint32_t rva_panel_open = 0x173350, rva_panel_close = 0x1733d0, rva_show_popup = 0x1750a0, rva_process_popup = 0x175b90;
constexpr std::uint32_t rva_panel = 0x5fb14c, rva_open_operand = 0x288318;
constexpr std::size_t panel_mode = 0x274, popup_name = 4;
InlineHook open_hook, close_hook, show_hook, process_hook;
unsigned char* client_base = nullptr;

int read_int(const void* base, std::size_t offset) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(base) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
const void* read_pointer(const void* base, std::size_t offset) {
    __try { return *reinterpret_cast<const void* const*>(static_cast<const unsigned char*>(base) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void copy_name(const char* text, char (&buffer)[128]) {
    __try {
        if (text)
            for (int i = 0; i < 127 && text[i]; ++i) buffer[i] = text[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        buffer[0] = 0;
    }
}
// A name of at most 127 characters, or "".
std::string read_name(const char* text) {
    char buffer[128] = {};
    copy_name(text, buffer);
    return buffer;
}

void start(int mode) {
    session = ChargenSession();
    session.active = true;
    session.mode = mode;
    last_popup.clear();
    finish_frames = -1;
    const std::string text = std::to_string(mode);
    publish(BLSE_MSG_CHARGEN_STARTED, text);
    if (split_role() == split_screen) send_chargen(chargen_op_started, text);
}

typedef void(__fastcall* PanelOpenFn)(void*, void*);
void __fastcall hook_panel_open(void* panel, void* edx) {
    if (on_main()) {
        // The sheet keeps its creating mode after Cancel (b0.5.49 test): opened later in a game loaded
        // from a save, it is the plain sheet, not a new character.
        const int mode = read_int(panel, panel_mode);
        if (chargen_may_start(mode, session.active, from_save)) try { start(mode); } catch (...) {}
    }
    reinterpret_cast<PanelOpenFn>(open_hook.original())(panel, edx);
}
typedef void(__fastcall* PanelCloseFn)(void*, void*, int);
void __fastcall hook_panel_close(void* panel, void* edx, int disconnect) {
    // Accept closes with 0 (the finish follows from the server's init_hotkeys); Cancel with 1.
    if (on_main() && (disconnect & 0xff) && read_int(panel, panel_mode) != 0 && session.active) {
        session.active = false;
        finish_frames = -1;
        try {
            publish(BLSE_MSG_CHARGEN_CANCELLED, "cancel");
            if (split_role() == split_screen) send_chargen(chargen_op_cancelled, "cancel");
        } catch (...) {}
    }
    reinterpret_cast<PanelCloseFn>(close_hook.original())(panel, edx, disconnect);
}
typedef void(__fastcall* ShowPopupFn)(void*, void*, void*);
void __fastcall hook_show_popup(void* wizard, void* edx, void* popup) {
    if (on_main() && popup) {
        try {
            last_popup = chargen_popup_name(read_name(static_cast<const char*>(read_pointer(popup, popup_name))));
            if (session.active) {
                chargen_note_popup(session, last_popup);
                publish(BLSE_MSG_CHARGEN_STEP, last_popup);
                if (split_role() == split_screen) send_chargen(chargen_op_step, last_popup);
            }
        } catch (...) {}
    }
    reinterpret_cast<ShowPopupFn>(show_hook.original())(wizard, edx, popup);
}
typedef void(__fastcall* ProcessPopupFn)(void*, void*, unsigned);
void __fastcall hook_process_popup(void* wizard, void* edx, unsigned button) {
    if (on_main() && session.active && button < 4) // before the game shows the next screen
        try {
            const std::string b = std::to_string(button + 1);
            publish(BLSE_MSG_CHARGEN_ANSWER, join({last_popup, b}));
            if (split_role() == split_screen) send_chargen(chargen_op_answer, last_popup, b);
        } catch (...) {}
    reinterpret_cast<ProcessPopupFn>(process_hook.original())(wizard, edx, button);
}

// ---------------------------------------------------------------- vampire.dll
// Console commands: ConCommand +0x10 name, +0x1c callback (void __cdecl(void)); the registrars
// pass an incremental-link thunk (jmp to the callback).
typedef void(__cdecl* CommandFn)();
struct CommandHook {
    const char* name;
    std::uint32_t object, name_rva, thunk, callback;
    unsigned char head[4]; // the callback's first bytes (before its first relative call)
    std::size_t head_size;
    CommandFn wrapper;
    CommandFn original;
};
std::vector<std::string> args() {
    std::vector<std::string> out;
    if (!console) return out;
    std::vector<const char*> argv;
    const char* line = nullptr;
    console->arguments(argv, line);
    for (const char* a : argv) out.emplace_back(a ? a : "");
    return out;
}
// Not the sheet's creating mode: it stays set after Cancel, so commands in a later game (XP spent on
// the sheet: vstats buy) would be reported as character creation.
bool active() { return session.active; }

void __cdecl on_gender();
void __cdecl on_history();
void __cdecl on_stats();
void __cdecl on_autolevel();
void __cdecl on_player_name();
void __cdecl on_init_hotkeys();
CommandHook commands[] = {
    {"vgender_int", 0x6e7da0, 0x5605f8, 0x167c, 0xda040, {0x53, 0x56, 0x57}, 3, on_gender, nullptr},
    {"vhistory", 0x6e79c8, 0x55fa54, 0x15abe, 0xd6d40, {0x81, 0xEC, 0xA0, 0x00}, 4, on_history, nullptr},
    {"vstats", 0x6e7a40, 0x55f1e8, 0x459d, 0xd4240, {0x83, 0xEC, 0x10, 0x53}, 4, on_stats, nullptr},
    {"vautolvl", 0x738e00, 0x5a11b8, 0xfc40, 0x1d77d0, {0x83, 0xEC, 0x08, 0x53}, 4, on_autolevel, nullptr},
    {"vplayername", 0x6e7368, 0x55fffc, 0xee62, 0xd8120, {0x56}, 1, on_player_name, nullptr},
    {"init_hotkeys", 0x6e72c8, 0x55fc1c, 0x39a9, 0xd7340, {0xE8}, 1, on_init_hotkeys, nullptr},
};
enum { c_gender, c_history, c_stats, c_autolevel, c_name, c_hotkeys };

// Runs the game's command; `after` with its arguments when a character is being created.
template <typename After>
void run(int which, After after) {
    std::vector<std::string> a;
    const bool watch = on_main() && active();
    if (watch) try { a = args(); } catch (...) {}
    commands[which].original();
    if (watch) try { after(a); } catch (...) {}
}
void __cdecl on_gender() {
    run(c_gender, [](const std::vector<std::string>& a) {
        if (a.size() < 2) return;
        std::string g = a[1];
        for (char& c : g) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        session.gender = g; // "Male"/"Female" from the sheet, "male"/"female" from the questionnaire
        publish(BLSE_MSG_CHARGEN_GENDER, g);
        if (split_role() == split_world) send_chargen(chargen_op_gender, g);
    });
}
void __cdecl on_history() {
    run(c_history, [](const std::vector<std::string>& a) {
        if (a.size() < 2) return;
        session.history = a[1];
        publish(BLSE_MSG_CHARGEN_HISTORY, a[1]);
        if (split_role() == split_world) send_chargen(chargen_op_history, a[1]);
    });
}
void __cdecl on_stats() {
    run(c_stats, [](const std::vector<std::string>& a) {
        if (a.size() < 3 || (_stricmp(a[1].c_str(), "buy") != 0 && _stricmp(a[1].c_str(), "sell") != 0)) return;
        const std::string payload = join({a[1], a[2], a.size() > 3 ? a[3] : "1"});
        publish(BLSE_MSG_CHARGEN_POINTS, payload);
        if (split_role() == split_world) send_chargen(chargen_op_points, payload);
    });
}
void __cdecl on_autolevel() {
    run(c_autolevel, [](const std::vector<std::string>& a) {
        std::string t;
        for (std::size_t i = 1; i < a.size(); ++i) { if (i > 1) t += ' '; t += a[i]; }
        publish(BLSE_MSG_CHARGEN_AUTOLEVEL, t);
        if (split_role() == split_world) send_chargen(chargen_op_autolevel, t);
    });
}
void __cdecl on_player_name() {
    run(c_name, [](const std::vector<std::string>& a) {
        if (a.size() >= 2) session.name = a[1];
    });
}
void __cdecl on_init_hotkeys() {
    // Sent only by Accept: published a few frames later, after the commands sent with it (the name
    // goes another way and may come after this one).
    run(c_hotkeys, [](const std::vector<std::string>&) {
        if (session.active && finish_frames < 0) finish_frames = 3;
    });
}

// ChangeClan(manager, clan, player): thiscall, ret 8; sub esp,20h; push ebx; mov ebx,[esp+28h].
constexpr std::uint32_t rva_change_clan = 0x206aa0, rva_clans = 0x738d10;
constexpr int max_clans = 4096; // a sanity limit: the table has 330 clans with the Unofficial Patch
const unsigned char change_clan_code[8] = {0x83, 0xEC, 0x20, 0x53, 0x8B, 0x5C, 0x24, 0x28};
InlineHook clan_hook;
unsigned char* server_base = nullptr;
std::string clan_name(int clan) {
    if (!server_base || clan < 0) return "";
    const unsigned char* table = server_base + rva_clans;
    if (clan >= read_int(table, 4)) return "";
    const void* entries = read_pointer(table, 8);
    const void* entry = entries ? read_pointer(entries, static_cast<std::size_t>(clan) * 4) : nullptr;
    return entry ? read_name(static_cast<const char*>(read_pointer(entry, 8))) : "";
}
int clan_count() { return server_base ? read_int(server_base + rva_clans, 4) : 0; }
std::string prefix_of(const std::string& name) {
    const std::size_t u = name.find('_');
    return u == std::string::npos ? std::string() : name.substr(0, u + 1);
}
// A clan by a rule's name: the exact name first, else one with the same prefix as `like` ("Player_").
int clan_index(const std::string& name, const std::string& like) {
    if (!server_base || name.empty()) return -1;
    const int count = clan_count();
    int fallback = -1;
    for (int k = 0; k < count && k < max_clans; ++k) {
        const std::string n = clan_name(k);
        if (_stricmp(n.c_str(), name.c_str()) == 0) return k;
        if (clan_name_matches(name, n)) {
            if (_stricmp(prefix_of(n).c_str(), prefix_of(like).c_str()) == 0) return k;
            if (fallback < 0) fallback = k;
        }
    }
    return fallback;
}

std::vector<ChargenClanRule> clan_rules;
struct ClanFilter { Owner owner; ChargenClanFilter fn; void* user; };
std::vector<ClanFilter> clan_filters;

// The clan to apply instead of `clan` (-1: keep the current one).
int filtered_clan(int clan) {
    const std::string name = clan_name(clan);
    if (name.empty()) return clan; // out of range: the game changes nothing anyway
    int result = clan;
    const std::string ruled = apply_chargen_clan_rules(clan_rules, name);
    if (ruled == "-") result = -1;
    else if (!ruled.empty()) {
        const int k = clan_index(ruled, name);
        if (k >= 0) result = k;
        else {
            char line[200];
            sprintf_s(line, "chargen: a clan rule names an unknown clan '%.60s'; %s is kept", ruled.c_str(), name.c_str());
            log::write(line);
        }
    }
    const std::vector<ClanFilter> filters = clan_filters; // a filter may add or remove filters
    for (const ClanFilter& f : filters) {
        if (result < 0) break;
        const int r = f.fn(f.user, result, clan_name(result).c_str(), session.clan);
        result = (r < 0 || !clan_name(r).empty()) ? r : result; // an unknown number is ignored
    }
    return result;
}

typedef void(__fastcall* ChangeClanFn)(void*, void*, int, void*);
void __fastcall hook_change_clan(void* manager, void* edx, int clan, void* player) {
    const auto original = reinterpret_cast<ChangeClanFn>(clan_hook.original());
    // Only the player's clan while a character is made: the game also gives NPCs their clans (stat
    // templates) with this function, and the sheet keeps its creating mode after Cancel (b0.5.49 test).
    const bool making = on_main() && session.active && player && player == entity_by_index(1);
    if (making && (!clan_rules.empty() || !clan_filters.empty())) {
        int applied = clan;
        try {
            applied = filtered_clan(clan);
            // The sheet's arrows step one clan at a time among the clans of the same kind ("Player_"):
            // a blocked one (or one a rule turns into the current clan) is skipped that way, else the
            // arrows would stay on the clan before it. Steps are counted in that ring, so the wrap
            // from the last player clan to the first counts as one step too.
            if (applied < 0 || (applied == session.clan && clan != session.clan)) {
                const std::string prefix = prefix_of(clan_name(clan));
                std::vector<int> ring; // the clans with that prefix, in table order
                for (int k = 0, count = clan_count(); k < count && k < max_clans; ++k)
                    if (_stricmp(prefix_of(clan_name(k)).c_str(), prefix.c_str()) == 0) ring.push_back(k);
                const int n = static_cast<int>(ring.size());
                const int at = static_cast<int>(std::find(ring.begin(), ring.end(), clan) - ring.begin());
                const int was = static_cast<int>(std::find(ring.begin(), ring.end(), session.clan) - ring.begin());
                const int step = at < n && was < n ? clan_step(at, was, n) : 0;
                // 0.7.2: a pick from the sheet's list (a jump, no step) goes on to the clans after the picked
                // one, past the current clan: keeping the current clan changes nothing, so nothing refreshes
                // the list, which goes on showing the refused name (always so in the window of a split).
                const int dir = step ? step : 1;
                for (int k = 1; at < n && k < n; ++k) {
                    const int c = ring[static_cast<std::size_t>(((at + dir * k) % n + n) % n)];
                    if (c == session.clan) {
                        if (step) break; // arrows: everything that way is refused, the current clan stays
                        continue;
                    }
                    if (filtered_clan(c) == c) { applied = c; break; }
                }
            }
        } catch (...) {}
        if (applied != clan) {
            char line[200];
            sprintf_s(line, "chargen: clan %s %s by a mod%s%s", clan_name(clan).c_str(), applied < 0 ? "blocked" : "changed",
                      applied < 0 ? "" : " to ", applied < 0 ? "" : clan_name(applied).c_str());
            log::write(line);
        }
        if (applied < 0) return; // the current clan stays (the same as the game's own "already that clan")
        clan = applied;
    }
    original(manager, edx, clan, player);
    if (!making || clan == session.clan) return;
    try {
        const std::string name = clan_name(clan);
        if (name.empty()) return; // out of range: the game changed nothing
        session.clan = clan;
        session.clan_name = name;
        const std::string cnum = std::to_string(clan);
        publish(BLSE_MSG_CHARGEN_CLAN, join({cnum, name}));
        if (split_role() == split_world) send_chargen(chargen_op_clan, cnum, name);
    } catch (...) {}
}

bool code_is(const void* at, const unsigned char* bytes, std::size_t n) {
    __try { return std::memcmp(at, bytes, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Points the command's callback at BLSE's wrapper (checked: its name, the thunk and the callback).
bool swap(unsigned char* base, CommandHook& h) {
    unsigned char* object = base + h.object;
    void** slot = reinterpret_cast<void**>(object + 0x1c);
    const void* name = read_pointer(object, 0x10);
    const void* now = read_pointer(object, 0x1c);
    if (now == reinterpret_cast<void*>(h.wrapper)) return true; // in place
    if (name != base + h.name_rva || now != base + h.thunk) return false;
    const unsigned char* thunk = base + h.thunk;
    std::int32_t rel = 0;
    const unsigned char jmp = 0xE9;
    if (!code_is(thunk, &jmp, 1)) return false;
    std::memcpy(&rel, thunk + 1, 4);
    if (thunk + 5 + rel != base + h.callback || !code_is(base + h.callback, h.head, h.head_size)) return false;
    h.original = reinterpret_cast<CommandFn>(base + h.thunk);
    void* replacement = reinterpret_cast<void*>(h.wrapper);
    if (!write_protected(slot, &replacement, sizeof(replacement))) return false;
    claim_internal_patch(slot, sizeof(void*), PatchKind::pointer, "character creation events", &now);
    return true;
}
// Puts the first `count` commands' callbacks back (their thunks), as `swap` found them.
void unswap(unsigned char* base, std::size_t count) {
    for (std::size_t i = 0; i < count && i < sizeof(commands) / sizeof(commands[0]); ++i) {
        void** slot = reinterpret_cast<void**>(base + commands[i].object + 0x1c);
        void* thunk = base + commands[i].thunk;
        if (read_pointer(base + commands[i].object, 0x1c) != reinterpret_cast<void*>(commands[i].wrapper)) continue;
        if (write_protected(slot, &thunk, sizeof(thunk))) patch_registry().release(reinterpret_cast<std::uintptr_t>(slot), internal_owner);
    }
}
void on_chargen_msg(LinkReader& r) {
    ChargenLinkMessage m;
    if (!read_chargen_link(r, m)) return;
    if (split_role() == split_world) {
        switch (m.op) {
        case chargen_op_started: {
            const int mode = std::atoi(m.a.c_str());
            if (!chargen_may_start(mode, session.active, from_save)) return;
            session = ChargenSession();
            session.active = true;
            session.mode = mode;
            last_popup.clear();
            finish_frames = -1;
            publish_mirrored(BLSE_MSG_CHARGEN_STARTED, std::to_string(mode));
            break;
        }
        case chargen_op_step:
            if (!session.active) return;
            last_popup = m.a;
            chargen_note_popup(session, last_popup);
            publish_mirrored(BLSE_MSG_CHARGEN_STEP, m.a);
            break;
        case chargen_op_answer:
            if (!session.active) return;
            publish_mirrored(BLSE_MSG_CHARGEN_ANSWER, join({m.a, m.b}));
            break;
        case chargen_op_cancelled:
            if (!session.active) return;
            session.active = false;
            finish_frames = -1;
            publish_mirrored(BLSE_MSG_CHARGEN_CANCELLED, m.a);
            break;
        default: break;
        }
        return;
    }
    if (split_role() == split_screen) {
        switch (m.op) {
        case chargen_op_gender:
            session.gender = m.a;
            publish_mirrored(BLSE_MSG_CHARGEN_GENDER, m.a);
            break;
        case chargen_op_clan:
            session.clan = std::atoi(m.a.c_str());
            session.clan_name = m.b;
            publish_mirrored(BLSE_MSG_CHARGEN_CLAN, join({m.a, m.b}));
            break;
        case chargen_op_history:
            session.history = m.a;
            publish_mirrored(BLSE_MSG_CHARGEN_HISTORY, m.a);
            break;
        case chargen_op_points:
            publish_mirrored(BLSE_MSG_CHARGEN_POINTS, m.a);
            break;
        case chargen_op_autolevel:
            publish_mirrored(BLSE_MSG_CHARGEN_AUTOLEVEL, m.a);
            break;
        case chargen_op_finished:
            session.active = false;
            finish_frames = -1;
            publish_mirrored(BLSE_MSG_CHARGEN_FINISHED, m.a);
            break;
        default: break;
        }
    }
}

void on_chargen_drop() {
    if (split_role() == split_screen) {
        session.active = false;
        finish_frames = -1;
    }
}

void ensure_chargen_split() {
    if (chargen_split_wired) return;
    chargen_split_wired = true;
    split_bridge_on("chargen", on_chargen_msg);
    split_bridge_on_drop(on_chargen_drop);
}
}

std::string encode_chargen_link(const ChargenLinkMessage& m) {
    LinkWriter w;
    write_chargen_link(w, m);
    return w.data();
}

bool decode_chargen_link(const void* data, std::size_t size, ChargenLinkMessage& out) {
    LinkReader r(data, size);
    return read_chargen_link(r, out);
}

bool clan_name_matches(const std::string& rule, const std::string& game_name) {
    if (rule.empty()) return false;
    if (_stricmp(rule.c_str(), game_name.c_str()) == 0) return true;
    const std::size_t u = game_name.find('_');
    return u != std::string::npos && _stricmp(rule.c_str(), game_name.c_str() + u + 1) == 0;
}

bool chargen_may_start(int mode, bool active, bool loaded_game) { return mode != 0 && !active && !loaded_game; }

bool chargen_game_from_save(bool was_from_save, bool restored, bool transition) {
    if (restored) return true;      // a save was loaded
    if (!transition) return false;  // a map started fresh: New Game, the menu's background, `map`
    return was_from_save;           // a level change keeps the game it is in
}

void chargen_level_init(bool restored, bool transition) {
    if (main_thread && !on_main()) return;
    from_save = chargen_game_from_save(from_save, restored, transition);
}

int clan_step(int clan, int old_clan, int count) {
    if (count < 3 || old_clan < 0 || clan < 0 || old_clan >= count || clan >= count) return 0;
    if (clan == (old_clan + 1) % count) return 1;
    if (clan == (old_clan + count - 1) % count) return -1;
    return 0;
}

std::string apply_chargen_clan_rules(const std::vector<ChargenClanRule>& rules, const std::string& name) {
    for (auto it = rules.rbegin(); it != rules.rend(); ++it) // the later rule wins
        if (clan_name_matches(it->clan, name)) return it->block ? "-" : it->replacement;
    return "";
}

bool set_chargen_clan_rule(Owner owner, const char* clan, const char* replacement) {
    if (!clan || !*clan || std::strlen(clan) > 63 || (replacement && std::strlen(replacement) > 63)) return false;
    if (main_thread && !on_main()) return false;
    for (std::size_t k = 0; k < clan_rules.size();) {
        if (clan_rules[k].owner == owner && _stricmp(clan_rules[k].clan.c_str(), clan) == 0) clan_rules.erase(clan_rules.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
    if (replacement && !*replacement) return true; // removed
    try {
        ChargenClanRule r;
        r.owner = owner;
        r.clan = clan;
        r.block = replacement == nullptr;
        if (replacement) r.replacement = replacement;
        clan_rules.push_back(std::move(r));
        return true;
    } catch (...) { return false; }
}

bool add_chargen_clan_filter(Owner owner, ChargenClanFilter filter, void* user) {
    if (!filter || (main_thread && !on_main())) return false;
    try { clan_filters.push_back(ClanFilter{owner, filter, user}); return true; } catch (...) { return false; }
}

void chargen_remove_owner(Owner owner) {
    for (std::size_t k = 0; k < clan_rules.size();) {
        if (clan_rules[k].owner == owner) clan_rules.erase(clan_rules.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
    for (std::size_t k = 0; k < clan_filters.size();) {
        if (clan_filters[k].owner == owner) clan_filters.erase(clan_filters.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
}

std::size_t chargen_rule_count() { return clan_rules.size(); }
std::size_t chargen_filter_count() { return clan_filters.size(); }
std::size_t chargen_clan_entries() { return clan_rules.size() + clan_filters.size(); }

std::string chargen_popup_name(std::string name) {
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return name;
}
void chargen_note_popup(ChargenSession& s, const std::string& popup) {
    if (_stricmp(popup.c_str(), "trait_male_vs_female") == 0) s.path = "questionnaire";
    else if (_stricmp(popup.c_str(), "hunter_selection") == 0) s.path = "hunter";
}
void chargen_fill_kept(ChargenSession& s, const std::string& clan, int clan_number, int male) {
    if (s.gender.empty() && male >= 0) s.gender = male ? "male" : "female";
    if (s.clan < 0 && clan_number >= 0) { s.clan = clan_number; s.clan_name = clan; }
    if (s.history.empty()) s.history = "-1";
}

std::string chargen_finished_payload(const ChargenSession& s) {
    return join({std::to_string(s.clan), s.clan_name, s.gender, game_text_utf8(s.name), s.history, s.path, std::to_string(s.mode)});
}

ChargenResult install_chargen_server(HMODULE vampire, const char* profile, MessageBus& b, DWORD thread) {
    bus = &b;
    main_thread = thread;
    session = ChargenSession();
    finish_frames = -1;
    server_base = nullptr;
    ensure_chargen_split();
    if (!vampire || !profile || std::strcmp(profile, analyzed_profile) != 0) return {false, "not the analyzed build"};
    auto* base = reinterpret_cast<unsigned char*>(vampire);
    for (const CommandHook& h : commands)
        if (read_pointer(base + h.object, 0x1c) != reinterpret_cast<void*>(h.wrapper) &&
            (read_pointer(base + h.object, 0x10) != base + h.name_rva || read_pointer(base + h.object, 0x1c) != base + h.thunk))
            return {false, "the game's character commands differ from the analyzed ones"};
    // All or nothing: a command swapped before a later part fails is put back.
    std::size_t swapped = 0;
    for (CommandHook& h : commands) {
        if (!swap(base, h)) { unswap(base, swapped); return {false, "a character command could not be hooked"}; }
        ++swapped;
    }
    const HookResult r = clan_hook.install(base + rva_change_clan, change_clan_code, sizeof(change_clan_code),
                                           reinterpret_cast<void*>(&hook_change_clan), internal_owner, "BLSE: character creation clan");
    if (r != HookResult::installed && r != HookResult::already_installed) {
        unswap(base, swapped);
        return {false, "the game's clan change differs from the analyzed one"};
    }
    server_base = base;
    return {true, "commands and the clan change hooked"};
}

ChargenResult install_chargen_client(HMODULE client, const char* profile) {
    client_base = nullptr;
    ensure_chargen_split();
    if (!client || !profile || std::strcmp(profile, analyzed_profile) != 0) return {false, "not the analyzed build"};
    auto* base = reinterpret_cast<unsigned char*>(client);
    unsigned char open_code[9] = {0x56, 0x8B, 0xF1, 0x8B, 0x0D, 0, 0, 0, 0}; // push esi; mov esi,ecx; mov ecx,[rva 0x288318]
    const std::uint32_t operand = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(base + rva_open_operand));
    std::memcpy(open_code + 5, &operand, 4);
    const unsigned char close_code[10] = {0x56, 0x8B, 0xF1, 0x57, 0x8A, 0x86, 0xF9, 0x0C, 0x00, 0x00}; // push esi; mov esi,ecx; push edi; mov al,[esi+0CF9h]
    const unsigned char show_code[8] = {0x81, 0xEC, 0x94, 0x00, 0x00, 0x00, 0x56, 0x57};               // sub esp,94h; push esi; push edi
    const unsigned char process_code[9] = {0x83, 0xEC, 0x08, 0x53, 0x56, 0x8B, 0x74, 0x24, 0x14};       // sub esp,8; push ebx; push esi; mov esi,[esp+14h]
    struct { InlineHook* hook; std::uint32_t rva; const unsigned char* code; std::size_t size; void* detour; } hooks[] = {
        {&open_hook, rva_panel_open, open_code, sizeof(open_code), reinterpret_cast<void*>(&hook_panel_open)},
        {&close_hook, rva_panel_close, close_code, sizeof(close_code), reinterpret_cast<void*>(&hook_panel_close)},
        {&show_hook, rva_show_popup, show_code, sizeof(show_code), reinterpret_cast<void*>(&hook_show_popup)},
        {&process_hook, rva_process_popup, process_code, sizeof(process_code), reinterpret_cast<void*>(&hook_process_popup)},
    };
    for (std::size_t i = 0; i < sizeof(hooks) / sizeof(hooks[0]); ++i) {
        const HookResult r = hooks[i].hook->install(base + hooks[i].rva, hooks[i].code, hooks[i].size, hooks[i].detour, internal_owner, "BLSE: character creation screens");
        if (r != HookResult::installed && r != HookResult::already_installed) {
            for (std::size_t j = 0; j < i; ++j) hooks[j].hook->uninstall(); // all or nothing
            return {false, "the character sheet differs from the analyzed one"};
        }
    }
    client_base = base;
    return {true, "the character sheet and the questionnaire hooked"};
}

void set_chargen_console(ConsoleEngine* engine) { console = engine; }

bool chargen_active() { return session.active; }

namespace {
// What the player kept as it was: the game sends no command for it, so it is read from the character.
void fill_kept() {
    std::string clan;
    bool male = false;
    const bool known = player_clan_and_gender(clan, male);
    chargen_fill_kept(session, clan, known ? clan_index(clan, clan) : -1, known ? male : -1);
}
}

void chargen_tick() {
    if (finish_frames < 0 || !on_main()) return;
    if (finish_frames > 0) { --finish_frames; return; }
    finish_frames = -1;
    if (!session.active) return;
    session.active = false;
    fill_kept();
    const std::string payload = chargen_finished_payload(session);
    publish(BLSE_MSG_CHARGEN_FINISHED, payload);
    if (split_role() == split_world) send_chargen(chargen_op_finished, payload);
}

void chargen_level_shutdown() {
    if (!session.active || !on_main()) return;
    session.active = false;
    if (finish_frames >= 0) { // Accept came: the level change to the game's start
        finish_frames = -1;
        fill_kept();
        const std::string payload = chargen_finished_payload(session);
        publish(BLSE_MSG_CHARGEN_FINISHED, payload);
        if (split_role() == split_world) send_chargen(chargen_op_finished, payload);
    } else {
        publish(BLSE_MSG_CHARGEN_CANCELLED, "level_shutdown");
        if (split_role() == split_screen) send_chargen(chargen_op_cancelled, "level_shutdown");
    }
}
#ifdef BLSE_OFFLINE_TESTS
void chargen_test_bind(MessageBus& b, DWORD thread) {
    bus = &b;
    main_thread = thread;
    session = ChargenSession();
    finish_frames = -1;
    from_save = false;
    ensure_chargen_split();
}
void chargen_test_start(int mode) { start(mode); }
#endif
}
