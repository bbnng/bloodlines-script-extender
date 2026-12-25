// The game's dialogue box: see dialog_hud.h.
#include "dialog_hud.h"
#include "game_events.h"
#include "inline_hook.h"
#include "signature.h"
#include "split_bridge.h"
#include "split_link.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
namespace blse {

int dialog_reply_kind(int flags, int dependency) {
    if (flags & 2) {
        if (dependency == 7) return BLSE_DIALOG_REPLY_PERSUASION;
        if (dependency == 6) return BLSE_DIALOG_REPLY_INTIMIDATION;
        if (dependency == 8) return BLSE_DIALOG_REPLY_SEDUCTION;
        return BLSE_DIALOG_REPLY_SKILL;
    }
    if (flags & 1) {
        // Disciplines table order in vdata/system/stats.txt (0-based):
        // 5=Dementation, 6=Dominate, 10=Presence
        if (dependency == 6) return BLSE_DIALOG_REPLY_DOMINATE;
        if (dependency == 5) return BLSE_DIALOG_REPLY_DEMENTATION;
        if (dependency == 10) return BLSE_DIALOG_REPLY_PRESENCE;
        return BLSE_DIALOG_REPLY_SKILL;
    }
    return BLSE_DIALOG_REPLY_NORMAL;
}

const char* dialog_reply_text(const char* shown, int& level) {
    level = 0;
    if (!shown) return "";
    int n = 0;
    while (shown[n] == '\x7f') ++n;
    if (!n) return shown;
    level = n;
    const char* text = shown + n;
    while (*text == ' ') ++text;
    return text;
}

std::string game_text_utf8(const std::string& text) {
    if (std::all_of(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; })) return text;
    const int len = static_cast<int>(text.size());
    const int wide = MultiByteToWideChar(CP_ACP, 0, text.data(), len, nullptr, 0);
    if (wide <= 0) return text;
    std::wstring w(static_cast<std::size_t>(wide), L'\0');
    MultiByteToWideChar(CP_ACP, 0, text.data(), len, &w[0], wide);
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, w.data(), wide, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return text;
    std::string utf8(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), wide, &utf8[0], bytes, nullptr, nullptr);
    return utf8;
}

void dialog_text_utf8(const char* in, char* out, std::size_t capacity) {
    if (!out || !capacity) return;
    out[0] = 0;
    if (!in || !*in) return;
    copy_utf8(game_text_utf8(in), out, capacity);
}

std::size_t utf8_fit(const std::string& text, std::size_t capacity) {
    if (!capacity) return 0;
    std::size_t n = text.size();
    if (n > capacity - 1) {
        n = capacity - 1;
        while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80) --n;
    }
    return n;
}
void copy_utf8(const std::string& text, char* out, std::size_t capacity) {
    if (!out || !capacity) return;
    const std::size_t n = utf8_fit(text, capacity);
    std::memcpy(out, text.data(), n);
    out[n] = 0;
}

namespace {
void (*log_fn)(const char*) = nullptr;
void logf(const char* line) { if (log_fn) log_fn(line); }

// CHudDialog's IsActive wrapper (the instance's global at +2), its Paint and its Pick (the name of each
// in the scope trace at the given offset).
const char* const global_pattern = "8B 0D ?? ?? ?? ?? 85 C9 75 03 32 C0 C3 8B 01 FF A0 D0 01 00 00";
const char* const paint_pattern = "A1 ?? ?? ?? ?? 8B 15 ?? ?? ?? ?? 83 EC 18 8B 00 56 8B F1 8D 0C 40 C7 04 8A";
const char* const pick_pattern = "83 EC 20 A1 ?? ?? ?? ?? 8B 15 ?? ?? ?? ?? 56 8B F1 8B 00 57 6A 01 8D 0C 40 C7 04 8A";
constexpr std::size_t paint_name_at = 25, pick_name_at = 28;
const unsigned char is_active_code[7] = {0x8A, 0x81, 0xB4, 0x01, 0x00, 0x00, 0xC3}; // mov al,[ecx+0x1B4]; ret
constexpr int slot_paint = 98, slot_is_active = 116;

constexpr std::size_t off_replies_shown = 0x1B1, off_history_shown = 0x1B2, off_picked_shown = 0x1B3, off_active = 0x1B4;
// The history panel is on during every conversation (it draws the current line too); how many lines the
// player scrolled back in it tells whether they read the history (ScrollUp 0x10054D80, ScrollDn 0x10054D10).
// Its lines are pairs (kind, text) at +0x178, their number at +0x184; kind 0 is what is said now
// (GetDisplayedLines 0x10055650 counts those, PaintHistory 0x10053770 ends that many lines before the end).
constexpr std::size_t off_history_back = 0x18C, off_history_lines = 0x178, off_history_count = 0x184;
constexpr std::size_t off_picked = 0x1BC, off_picked_text = 0x1C0, off_picked_flags = 0x9C0, off_picked_dep = 0x9C4;
constexpr std::size_t off_font_base = 0x9CC, off_font_replies = 0x9D0;
constexpr std::size_t off_npc_text = 0xA28, off_reply_count = 0x1228, off_reply_text = 0x122C, reply_stride = 0x800;
constexpr std::size_t off_reply_flags = 0x322C, off_reply_dep = 0x323C;
constexpr std::size_t game_text = 2048;

typedef void(__fastcall* PaintFn)(void*, void*);
typedef int(__fastcall* PickFn)(void*, void*, unsigned, int);

HMODULE client = nullptr;
std::uintptr_t client_end = 0;
bool looked = false;
void** instance_global = nullptr;
unsigned char* paint = nullptr;
PickFn pick = nullptr;
bool layout_checked = false, layout_ok = false;
InlineHook paint_hook;
HMODULE hooked_in = nullptr;
bool hide_box = false;

std::uintptr_t image_end(HMODULE m) {
    __try {
        auto* base = reinterpret_cast<const unsigned char*>(m);
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        return reinterpret_cast<std::uintptr_t>(base) + nt->OptionalHeader.SizeOfImage;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool in_client(const void* p, std::size_t n) {
    const auto at = reinterpret_cast<std::uintptr_t>(p), lo = reinterpret_cast<std::uintptr_t>(client), hi = client_end;
    return client && hi > lo && at >= lo && at < hi && n <= hi - at;
}
int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
unsigned char* scan_sections(HMODULE m, const std::uint8_t* bytes, const std::uint8_t* mask, std::size_t n) {
    unsigned char* found = nullptr;
    __try {
        auto* base = reinterpret_cast<unsigned char*>(m);
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s) {
            if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            const Match r = find_unique(base + s->VirtualAddress, s->Misc.VirtualSize, bytes, mask, n);
            if (r.status == MatchStatus::ambiguous || (r.status == MatchStatus::unique && found)) return nullptr;
            if (r.status == MatchStatus::unique) found = base + s->VirtualAddress + r.offset;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
    return found;
}
// The pattern's one match in the module's executable sections, or null (none or several).
unsigned char* find_code(HMODULE m, const char* pattern) {
    std::vector<std::uint8_t> bytes, mask;
    for (const char* p = pattern; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (p[0] == '?' && p[1] == '?') { bytes.push_back(0); mask.push_back(0); p += 2; continue; }
        const int hi = hex_digit(p[0]), lo = hi < 0 ? -1 : hex_digit(p[1]);
        if (hi < 0 || lo < 0) return nullptr;
        bytes.push_back(static_cast<std::uint8_t>(hi * 16 + lo));
        mask.push_back(0xFF);
        p += 2;
    }
    return bytes.empty() ? nullptr : scan_sections(m, bytes.data(), mask.data(), bytes.size());
}
// The function at `code` names itself `name` in its scope trace (a pointer at `at`).
bool names_itself(const unsigned char* code, std::size_t at, const char* name) {
    if (!code) return false;
    __try {
        const char* text = nullptr;
        std::memcpy(&text, code + at, 4);
        const std::size_t n = std::strlen(name) + 1;
        return in_client(text, n) && std::memcmp(text, name, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Finds the code in the current client.dll (again after an engine restart). False: unavailable.
bool find_client() {
    // Cached per engine start (dialog_hud_engine_restart clears client / looked).
    if (looked && client) return instance_global && paint && pick;
    HMODULE m = GetModuleHandleW(L"client.dll");
    if (!m) return false;
    if (m != client || !looked) {
        client = m;
        client_end = image_end(m);
        looked = true;
        layout_checked = layout_ok = false;
        const unsigned char* g = find_code(m, global_pattern);
        instance_global = nullptr;
        if (g) std::memcpy(&instance_global, g + 2, 4);
        if (!in_client(instance_global, 4)) instance_global = nullptr;
        paint = find_code(m, paint_pattern);
        if (!names_itself(paint, paint_name_at, "CHudDialog::Paint")) paint = nullptr;
        unsigned char* p = find_code(m, pick_pattern);
        pick = names_itself(p, pick_name_at, "CHudDialog::Pick") ? reinterpret_cast<PickFn>(p) : nullptr;
        if (!instance_global || !paint || !pick)
            logf("dialogue box: client.dll's CHudDialog was not found (another client.dll?): dialog_state, dialog_pick and "
                 "hiding the dialogue box (BLSE_HUD_PART_DIALOG) are unavailable");
    }
    return instance_global && paint && pick;
}

// The instance, once its vtable is the one analyzed (Paint at slot 98, IsActive reading +0x1B4 at slot 116).
unsigned char* instance() {
    __try {
        auto* self = static_cast<unsigned char*>(*instance_global);
        if (!self) return nullptr;
        if (!layout_checked) {
            void** vtable = *reinterpret_cast<void***>(self);
            if (!in_client(vtable, (slot_is_active + 1) * sizeof(void*))) return nullptr;
            const auto* is_active = static_cast<const unsigned char*>(vtable[slot_is_active]);
            layout_checked = true;
            layout_ok = vtable[slot_paint] == paint && in_client(is_active, sizeof(is_active_code)) &&
                        std::memcmp(is_active, is_active_code, sizeof(is_active_code)) == 0;
            if (!layout_ok) logf("dialogue box: CHudDialog's methods are not the analyzed ones: dialog_state and dialog_pick are unavailable");
        }
        return layout_ok ? self : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

void __fastcall hook_paint(void* self, void* edx) {
    if (hide_box && level_running()) return;
    reinterpret_cast<PaintFn>(paint_hook.original())(self, edx);
}

bool install_paint_hook() {
    if (!find_client()) return false;
    if (paint_hook.original() && hooked_in == client) return true;
    if (paint_hook.original() && jumps_to(paint, reinterpret_cast<void*>(&hook_paint))) { hooked_in = client; return true; }
    unsigned char expected[5];
    std::memcpy(expected, paint, sizeof(expected)); // mov eax,[g_ScopeTraceStackDepth] (checked by the pattern)
    const HookResult r = paint_hook.install(paint, expected, sizeof(expected), reinterpret_cast<void*>(&hook_paint),
                                            internal_owner, "BLSE: dialogue box");
    const bool ok = r == HookResult::installed || r == HookResult::already_installed;
    if (ok) hooked_in = client;
    else {
        char line[160];
        sprintf_s(line, "dialogue box: the game's dialogue box could not be hooked (%s): it stays shown", describe(r));
        logf(line);
    }
    return ok;
}

std::uint32_t fnv(std::uint32_t h, const void* data, std::size_t n) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; }
    return h;
}
// A game text field: NUL-terminated within its buffer.
std::size_t field_len(const char* s) {
    std::size_t n = 0;
    while (n < game_text - 1 && s[n]) ++n;
    return n;
}

// Called inside read_state's __try.
bool history_scrolled(const unsigned char* self) {
    const int back = *reinterpret_cast<const int*>(self + off_history_back);
    const int lines = *reinterpret_cast<const int*>(self + off_history_count);
    const int* line = *reinterpret_cast<const int* const*>(self + off_history_lines);
    if (back <= 0 || lines <= 0 || lines > 100000 || !line) return false;
    int shown = 0;
    for (int i = 0; i < lines; ++i) if (line[2 * i] == 0) ++shown;
    return dialog_history_scrolled(back, lines, shown);
}

bool read_state(const unsigned char* self, BLSE_DialogState& out) {
    __try {
        out.active = self[off_active] ? 1 : 0;
        if (!out.active) {
            out.picked = -1;
            out.serial = 0;
            return true;
        }
        out.replies_shown = self[off_replies_shown] ? 1 : 0;
        out.history_shown = self[off_history_shown] && history_scrolled(self) ? 1 : 0;
        out.picked_shown = self[off_picked_shown] ? 1 : 0;
        out.malkavian = *reinterpret_cast<const int*>(self + off_font_replies) != *reinterpret_cast<const int*>(self + off_font_base) ? 1 : 0;
        int count = *reinterpret_cast<const int*>(self + off_reply_count);
        if (count < 0 || count > 4) count = 0;
        out.reply_count = count;
        char line[game_text];
        const char* npc = reinterpret_cast<const char*>(self + off_npc_text);
        std::size_t n = field_len(npc);
        std::memcpy(line, npc, n);
        line[n] = 0;
        std::uint32_t h = fnv(2166136261u, line, n);
        dialog_text_utf8(line, out.npc_text, sizeof(out.npc_text));
        for (int i = 0; i < count; ++i) {
            const char* shown = reinterpret_cast<const char*>(self + off_reply_text + reply_stride * static_cast<std::size_t>(i));
            n = field_len(shown);
            std::memcpy(line, shown, n);
            line[n] = 0;
            h = fnv(h, line, n + 1);
            int level = 0;
            dialog_text_utf8(dialog_reply_text(line, level), out.replies[i], sizeof(out.replies[i]));
            out.reply_level[i] = level;
            const int flags = *reinterpret_cast<const int*>(self + off_reply_flags + 4 * static_cast<std::size_t>(i));
            const int dep = *reinterpret_cast<const int*>(self + off_reply_dep + 4 * static_cast<std::size_t>(i));
            out.reply_kind[i] = dialog_reply_kind(flags, dep);
            h = fnv(h, &flags, 4);
            h = fnv(h, &dep, 4);
        }
        out.picked = -1;
        if (out.picked_shown) {
            const int picked = *reinterpret_cast<const int*>(self + off_picked);
            if (picked >= 0 && picked < 4) {
                out.picked = picked;
                const char* shown = reinterpret_cast<const char*>(self + off_picked_text);
                n = field_len(shown);
                std::memcpy(line, shown, n);
                line[n] = 0;
                h = fnv(h, line, n + 1);
                int level = 0;
                dialog_text_utf8(dialog_reply_text(line, level), out.picked_text, sizeof(out.picked_text));
                out.picked_level = level;
                out.picked_kind = dialog_reply_kind(*reinterpret_cast<const int*>(self + off_picked_flags),
                                                    *reinterpret_cast<const int*>(self + off_picked_dep));
            }
        }
        const std::uint32_t flags = static_cast<std::uint32_t>(
            out.active | (out.replies_shown << 1) | (out.picked_shown << 2) |
            (out.history_shown << 3) | (out.malkavian << 4) | ((out.picked + 1) << 5));
        out.serial = fnv(h, &flags, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool call_pick(void* self, int index) {
    __try {
        pick(self, nullptr, static_cast<unsigned>(index), 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ================================================================ 0.8: split-link dialogue bridge
bool dialog_split_wired = false;
bool world_dialog_watch_wanted = false;
bool world_dialog_watch_sent = false;
bool screen_dialog_watch = false;
bool has_mirrored_dialog = false;
BLSE_DialogState mirrored_dialog = {};
bool last_sent_dialog_valid = false;
int last_sent_dialog_active = -1;
std::uint32_t last_sent_dialog_serial = 0;

enum : std::uint8_t {
    dlg_op_watch = 1,
    dlg_op_state = 2,
    dlg_op_pick = 3,
};

void copy_cstr(const std::string& src, char* dst, std::size_t cap) {
    if (!dst || !cap) return;
    const std::size_t n = src.size() < cap - 1 ? src.size() : cap - 1;
    if (n) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

void send_dialog_state_to_world(const BLSE_DialogState& st) {
    LinkWriter w;
    w.u8(dlg_op_state);
    w.u8(st.active ? 1u : 0u);
    w.u32(st.serial);
    w.str(st.npc_text);
    const int rc = st.reply_count < 0 ? 0 : (st.reply_count > 4 ? 4 : st.reply_count);
    w.u8(static_cast<std::uint8_t>(rc));
    for (int i = 0; i < rc; ++i) {
        w.str(st.replies[i]);
        w.i32(st.reply_kind[i]);
        w.i32(st.reply_level[i]);
    }
    const std::uint8_t flags = (st.replies_shown ? 1u : 0u) | (st.picked_shown ? 2u : 0u) |
                               (st.history_shown ? 4u : 0u) | (st.malkavian ? 8u : 0u);
    w.u8(flags);
    w.i32(st.picked);
    w.str(st.picked_text);
    w.i32(st.picked_kind);
    w.i32(st.picked_level);
    if (split_bridge_send("dialog", w)) {
        last_sent_dialog_valid = true;
        last_sent_dialog_active = st.active;
        last_sent_dialog_serial = st.serial;
    }
}

void on_dialog_link_msg(LinkReader& r) {
    const std::uint8_t op = r.u8();
    if (!r.ok()) return;
    if (split_role() == split_screen) {
        if (op == dlg_op_watch) {
            if (!r.at_end()) return;
            screen_dialog_watch = true;
            last_sent_dialog_valid = false;
            dialog_hud_tick();
        } else if (op == dlg_op_pick) {
            const int idx = r.i32();
            if (!r.at_end()) return;
            pick_dialog_reply(idx);
        }
    } else if (split_role() == split_world) {
        if (op == dlg_op_state) {
            BLSE_DialogState st = {};
            st.struct_size = sizeof(st);
            st.active = r.u8() ? 1 : 0;
            st.serial = r.u32();
            copy_cstr(r.str(), st.npc_text, sizeof(st.npc_text));
            const std::uint8_t rc = r.u8();
            if (rc > 4) return;
            st.reply_count = rc;
            for (std::uint8_t i = 0; i < rc && r.ok(); ++i) {
                copy_cstr(r.str(), st.replies[i], sizeof(st.replies[i]));
                st.reply_kind[i] = r.i32();
                st.reply_level[i] = r.i32();
            }
            const std::uint8_t flags = r.u8();
            st.replies_shown = (flags & 1u) ? 1 : 0;
            st.picked_shown = (flags & 2u) ? 1 : 0;
            st.history_shown = (flags & 4u) ? 1 : 0;
            st.malkavian = (flags & 8u) ? 1 : 0;
            st.picked = r.i32();
            copy_cstr(r.str(), st.picked_text, sizeof(st.picked_text));
            st.picked_kind = r.i32();
            st.picked_level = r.i32();
            if (!r.at_end()) return;
            mirrored_dialog = st;
            has_mirrored_dialog = true;
        }
    }
}

void on_dialog_link_up() {
    if (split_role() == split_screen) {
        last_sent_dialog_valid = false;
    } else if (split_role() == split_world && world_dialog_watch_wanted) {
        LinkWriter w;
        w.u8(dlg_op_watch);
        world_dialog_watch_sent = split_bridge_send("dialog", w);
    }
}

void on_dialog_link_down() {
    if (split_role() == split_screen) {
        screen_dialog_watch = false;
        last_sent_dialog_valid = false;
    } else if (split_role() == split_world) {
        world_dialog_watch_sent = false;
        has_mirrored_dialog = false;
        std::memset(&mirrored_dialog, 0, sizeof(mirrored_dialog));
        mirrored_dialog.picked = -1;
    }
}
}

void init_dialog_hud(void (*log)(const char*)) {
    log_fn = log;
    init_dialog_hud_split();
}

void init_dialog_hud_split() {
    if (dialog_split_wired) return;
    dialog_split_wired = true;
    split_bridge_on("dialog", on_dialog_link_msg);
    split_bridge_on_link(on_dialog_link_up, on_dialog_link_down);
}

void dialog_hud_level_shutdown() {
    last_sent_dialog_valid = false;
    if (split_role() == split_world) {
        has_mirrored_dialog = false;
        std::memset(&mirrored_dialog, 0, sizeof(mirrored_dialog));
        mirrored_dialog.picked = -1;
    }
}

void dialog_hud_engine_restart() {
    client = nullptr;
    client_end = 0;
    looked = false;
    instance_global = nullptr;
    paint = nullptr;
    pick = nullptr;
    layout_checked = layout_ok = false;
    hooked_in = nullptr;
    // screen_dialog_watch stays: the world process asks once per link, and the link outlives this restart.
    world_dialog_watch_wanted = false;
    world_dialog_watch_sent = false;
    last_sent_dialog_valid = false;
    has_mirrored_dialog = false;
    std::memset(&mirrored_dialog, 0, sizeof(mirrored_dialog));
    mirrored_dialog.picked = -1;
}

void dialog_hud_tick() {
    if (split_role() != split_screen || !screen_dialog_watch || !split_linked()) return;
    BLSE_DialogState st = {};
    st.struct_size = sizeof(st);
    if (!read_dialog_state(st)) return;
    if (last_sent_dialog_valid && st.active == last_sent_dialog_active && st.serial == last_sent_dialog_serial) return;
    send_dialog_state_to_world(st);
}

void set_dialog_box_hidden(bool hide) {
    if (hide == hide_box) {
        if (hide) install_paint_hook(); // client.dll may have loaded again
        return;
    }
    hide_box = hide;
    if (hide && !install_paint_hook()) hide_box = false;
    else logf(hide ? "dialogue box: the game's dialogue box is hidden (a HUD replacement draws its own)"
                   : "dialogue box: the game's dialogue box is shown again");
}

bool dialog_box_hidden() { return hide_box; }

bool read_dialog_state(BLSE_DialogState& out) {
    const uint32_t size = out.struct_size;
    std::memset(&out, 0, sizeof(out));
    out.struct_size = size;
    out.picked = -1;
    if (split_role() == split_world) {
        if (!split_linked() || !world_level_running()) return false;
        world_dialog_watch_wanted = true;
        if (!world_dialog_watch_sent) {
            LinkWriter w;
            w.u8(dlg_op_watch);
            if (split_bridge_send("dialog", w)) world_dialog_watch_sent = true;
        }
        if (!has_mirrored_dialog) return false;
        out = mirrored_dialog;
        out.struct_size = size;
        return true;
    }
    if (!level_running() || !find_client()) return false;
    unsigned char* self = instance();
    if (!self) return false;
    if (!read_state(self, out)) {
        std::memset(&out, 0, sizeof(out));
        out.struct_size = size;
        out.picked = -1;
        return false;
    }
    return true;
}

namespace {
bool send_dialog_pick(int index) {
    if (!split_linked()) return false;
    LinkWriter w;
    w.u8(dlg_op_pick);
    w.i32(index);
    return split_bridge_send("dialog", w);
}
}

// As the game decides it (CHudDialog::Pick 0x100549F0): it does not look at whether the replies are shown yet.
bool dialog_reply_exists(int index, bool picked_shown, int reply_count) {
    return index < 0 || picked_shown || index < reply_count;
}
bool dialog_history_scrolled(int back, int lines, int shown) { return back > 0 && lines > shown; }

bool pick_dialog_reply(int index) {
    if (index != -2 && (index < 0 || index > 3)) return false;
    if (split_role() == split_world) {
        if (!world_level_running() || !has_mirrored_dialog || !mirrored_dialog.active) return false;
        if (!dialog_reply_exists(index, mirrored_dialog.picked_shown != 0, mirrored_dialog.reply_count)) return false;
        return send_dialog_pick(index);
    }
    if (!level_running() || !find_client()) return false;
    unsigned char* self = instance();
    if (!self) return false;
    bool active = false;
    __try {
        active = self[off_active] != 0 &&
                 dialog_reply_exists(index, self[off_picked_shown] != 0, *reinterpret_cast<const int*>(self + off_reply_count));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return active && call_pick(self, index);
}
}
