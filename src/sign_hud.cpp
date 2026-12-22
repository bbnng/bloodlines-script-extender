#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "sign_hud.h"
#include "dialog_hud.h"
#include "module_check.h"
#include "patch_registry.h"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
namespace blse {
namespace {

// Verified in client.dll:
//   CSignUI singleton at +0x3EEE40, open flag byte at +0x3EEE48, CSignUI::Paint at +0x60D70.
//   CSignUI layout: +0x28 paint_border, +0x29 paint_bg, +0x2A paint, +0x60 bg_image[256],
//   +0x178 alpha (float 0..255), +0x182 close_on_left_click, +0x190 text_blocks (count +0x19C),
//   +0x1A4 labels (count +0x1B0). TextBlock text at +0x128; Label text at +0xB8.
constexpr std::uint32_t rva_sign_global = 0x3EEE40;
constexpr std::uint32_t rva_sign_open   = 0x3EEE48;
constexpr std::uint32_t rva_sign_paint  = 0x60D70;
constexpr std::uint32_t rva_sign_close  = 0x613D0;
const unsigned char code_sign_paint[] = {
    0xA1, 0, 0, 0, 0, 0x81, 0xEC, 0x2C, 0x01, 0x00, 0x00, 0x85, 0xC0, 0x53, 0x56, 0x57
};
const unsigned char mask_sign_paint[] = {1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
const unsigned char code_sign_close[] = {
    0xA1, 0, 0, 0, 0, 0x85, 0xC0, 0x74, 0x6D, 0x8D, 0x88, 0x70, 0x01, 0x00, 0x00, 0x8B
};
const unsigned char mask_sign_close[] = {1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};

// CSignUI's vtable: Paint at slot 98, vgui Panel::PaintTraverse(repaint: one argument, ret 4) at slot 106 (it draws
// the panel's background, Paint, its text blocks and labels, and its border).
constexpr std::uint32_t rva_sign_vtable = 0x22AE9C;
constexpr std::uint32_t rva_paint_traverse = 0x1A9B80;
constexpr int slot_sign_paint = 98, slot_paint_traverse = 106;

constexpr std::size_t off_paint_border = 0x28;
constexpr std::size_t off_paint_bg     = 0x29;
constexpr std::size_t off_paint        = 0x2A;
constexpr std::size_t off_sign_bg_name = 0x60;
constexpr std::size_t off_sign_alpha   = 0x178;
constexpr std::size_t off_sign_lclick  = 0x182;
constexpr std::size_t off_sign_blocks  = 0x190;
constexpr std::size_t off_sign_bcount  = 0x19C;
constexpr std::size_t off_sign_labels  = 0x1A4;
constexpr std::size_t off_sign_lcount  = 0x1B0;
constexpr std::size_t off_block_text   = 0x128;
constexpr std::size_t off_label_text   = 0xB8;

// Verified in client.dll:
//   CHudInfoBar::Paint at +0x56910, InfoBarTypes table at +0x3EE160 (83 entries, stride 28,
//   +0x08 disabled byte). Indices 3 = Masquerade_Violation, 7 = Quest_Complete, 8 = Quest_Log_Updated,
//   12 = Humanity Lost, 29 = Item Gained:, 48 = Item Gained (UP).
constexpr std::uint32_t rva_infobar_paint  = 0x56910;
constexpr std::uint32_t rva_infobar_table  = 0x3EE160;
constexpr std::uint32_t rva_infobar_global = 0x3EEA74;
constexpr std::size_t infobar_stride = 28;
// All CHudInfoBar entries with HudMsg == 0 (top-center [icon] TEXT [icon] banners in infobartypes.txt).
// Disabling these hides the game's top-center banners, so a mod can show its own,
// while leaving HudMsg == 1 entries (Game Saved, Effect Gained, Obfuscate Timer, etc.) intact.
constexpr int infobar_banner_indices[] = {
    0,  // Frenzy
    1,  // Need_Blood
    2,  // Botch
    3,  // Masquerade_Violation
    4,  // Masquerade_Enforced (Masquerade Redemption)
    5,  // Criminal_Violation
    6,  // Inventory_Full
    7,  // Quest_Complete
    8,  // Quest_Log_Updated
    9,  // Experience_Rewarded
    10, // Money_Gained
    11, // Money_Lost
    12, // Humanity_Loss
    13, // Humanity_Gain
    14, // New_Discipline_Gained
    15, // Need_Lockpicks
    24, // Lockpicking_Skill_Too_Low
    25, // Skill_Increased
    29, // Item_Gained
    48, // Item_Gained (UP) / Physics_Hand_Standing_On_Object
    59, // Cop_Heightened_Alert_Start (Police Hunting)
    60, // Cop_Heightened_Alert_End (Police Giving Up)
    61, // Weapons_Not_Allowed
    62, // Disciplines_Not_Allowed
    75, // Lockpicking_Skill_Success
    82, // Inventory_Full_Dropped
};
constexpr std::size_t infobar_banner_count = sizeof(infobar_banner_indices) / sizeof(infobar_banner_indices[0]);
constexpr int infobar_trait_gained   = 27;
constexpr int infobar_trait_lost     = 28;
constexpr int infobar_disc_activated = 57;
constexpr int infobar_disc_deactivated = 58;
constexpr int infobar_obfuscate_paused = 63;
constexpr int infobar_obfuscate_running = 64;
const unsigned char code_infobar_paint[] = {
    0x83, 0xEC, 0x20, 0x55, 0x56, 0x8B, 0xF1, 0x8B, 0x06, 0xFF, 0x90, 0xAC, 0x01, 0x00, 0x00, 0x84
};

void (*log_fn)(const char*) = nullptr;
bool hide_popups = false;
bool hide_quest_notices = false;
bool hide_status_effects = false;
HMODULE verified_client = nullptr;
bool sign_code_ok = false;
bool sign_close_ok = false;
bool infobar_code_ok = false;
bool traverse_hooked = false; // a hidden popup is not drawn at all (hook_paint_traverse)

bool quest_disabled_applied = false;
unsigned char saved_disabled_banners[infobar_banner_count] = {};

bool status_disabled_applied = false;
unsigned char saved_disabled_trait_gained = 0;
unsigned char saved_disabled_trait_lost = 0;
unsigned char saved_disabled_disc_activated = 0;
unsigned char saved_disabled_disc_deactivated = 0;
unsigned char saved_disabled_obf_paused = 0;
unsigned char saved_disabled_obf_running = 0;

bool bytes_match(const unsigned char* at, const unsigned char* code, const unsigned char* mask, std::size_t n) {
    __try {
        for (std::size_t i = 0; i < n; ++i) {
            if ((!mask || mask[i]) && at[i] != code[i]) return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

HMODULE check_client() {
    // Cached per engine start (sign_hud_engine_restart forgets it) to avoid calling
    // GetModuleHandleW on every rendered frame via sign_is_open().
    if (verified_client) return verified_client;
    HMODULE m = GetModuleHandleW(L"client.dll");
    if (!m) {
        verified_client = nullptr;
        sign_code_ok = false;
        sign_close_ok = false;
        infobar_code_ok = false;
        quest_disabled_applied = false;
        status_disabled_applied = false;
        return nullptr;
    }
    if (m != verified_client) {
        verified_client = m;
        quest_disabled_applied = false;
        status_disabled_applied = false;
        auto* base = reinterpret_cast<const unsigned char*>(m);
        sign_code_ok = bytes_match(base + rva_sign_paint, code_sign_paint, mask_sign_paint, sizeof(code_sign_paint));
        sign_close_ok = bytes_match(base + rva_sign_close, code_sign_close, mask_sign_close, sizeof(code_sign_close));
        infobar_code_ok = bytes_match(base + rva_infobar_paint, code_infobar_paint, nullptr, sizeof(code_infobar_paint));
    }
    return m;
}

bool starts_with_icase(const char* s, const char* prefix) {
    if (!s || !prefix) return false;
    while (*prefix) {
        if (std::tolower(static_cast<unsigned char>(*s)) != std::tolower(static_cast<unsigned char>(*prefix)))
            return false;
        ++s;
        ++prefix;
    }
    return true;
}

bool is_empty_placeholder(const std::string& s) {
    std::string low;
    low.reserve(s.size());
    for (char c : s) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc == ' ' || uc == '\t' || uc == '\r' || uc == '\n' || uc == '"') continue;
        low.push_back(static_cast<char>(std::tolower(uc)));
    }
    return low.empty() || low == "empty";
}

bool is_click_prompt(const std::string& s) {
    std::string low;
    low.reserve(s.size());
    for (char c : s) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc == '\r' || uc == '\n') continue;
        low.push_back(static_cast<char>(std::tolower(uc)));
    }
    while (!low.empty() && (low.front() == ' ' || low.front() == '\t')) low.erase(low.begin());
    while (!low.empty() && (low.back() == ' ' || low.back() == '\t')) low.pop_back();
    return low.find("left-click to continue") != std::string::npos ||
           low.find("left click to continue") != std::string::npos ||
           low.find("click to continue") != std::string::npos;
}

void apply_quest_notice_hide(HMODULE m) {
    if (!m || !infobar_code_ok) return;
    __try {
        auto* base = reinterpret_cast<unsigned char*>(m);
        void* ib = *reinterpret_cast<void**>(base + rva_infobar_global);
        if (!ib) return;
        if (hide_quest_notices) {
            if (!quest_disabled_applied) {
                for (std::size_t i = 0; i < infobar_banner_count; ++i) {
                    saved_disabled_banners[i] = *(base + rva_infobar_table + infobar_banner_indices[i] * infobar_stride + 8);
                }
                quest_disabled_applied = true;
            }
            for (std::size_t i = 0; i < infobar_banner_count; ++i) {
                *(base + rva_infobar_table + infobar_banner_indices[i] * infobar_stride + 8) = 1;
            }
        } else if (quest_disabled_applied) {
            for (std::size_t i = 0; i < infobar_banner_count; ++i) {
                *(base + rva_infobar_table + infobar_banner_indices[i] * infobar_stride + 8) = saved_disabled_banners[i];
            }
            quest_disabled_applied = false;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void apply_status_effect_hide(HMODULE m) {
    if (!m || !infobar_code_ok) return;
    __try {
        auto* base = reinterpret_cast<unsigned char*>(m);
        void* ib = *reinterpret_cast<void**>(base + rva_infobar_global);
        if (!ib) return;
        unsigned char* d27 = base + rva_infobar_table + infobar_trait_gained * infobar_stride + 8;
        unsigned char* d28 = base + rva_infobar_table + infobar_trait_lost * infobar_stride + 8;
        unsigned char* d57 = base + rva_infobar_table + infobar_disc_activated * infobar_stride + 8;
        unsigned char* d58 = base + rva_infobar_table + infobar_disc_deactivated * infobar_stride + 8;
        unsigned char* d63 = base + rva_infobar_table + infobar_obfuscate_paused * infobar_stride + 8;
        unsigned char* d64 = base + rva_infobar_table + infobar_obfuscate_running * infobar_stride + 8;
        if (hide_status_effects) {
            if (!status_disabled_applied) {
                saved_disabled_trait_gained = *d27;
                saved_disabled_trait_lost = *d28;
                saved_disabled_disc_activated = *d57;
                saved_disabled_disc_deactivated = *d58;
                saved_disabled_obf_paused = *d63;
                saved_disabled_obf_running = *d64;
                status_disabled_applied = true;
            }
            *d27 = 1;
            *d28 = 1;
            *d57 = 1;
            *d58 = 1;
            *d63 = 1;
            *d64 = 1;
        } else if (status_disabled_applied) {
            *d27 = saved_disabled_trait_gained;
            *d28 = saved_disabled_trait_lost;
            *d57 = saved_disabled_disc_activated;
            *d58 = saved_disabled_disc_deactivated;
            *d63 = saved_disabled_obf_paused;
            *d64 = saved_disabled_obf_running;
            status_disabled_applied = false;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

struct RawSignData {
    bool open;
    bool is_popup;
    bool close_on_left_click;
    float alpha;
    char bg[128];
    char raw_blocks[16][1536];
    int raw_count;
};

void set_popup_paint_flags(void* sign, bool suppress) {
    if (!sign || (suppress && traverse_hooked)) return;
    __try {
        auto* p = static_cast<unsigned char*>(sign);
        const unsigned char v = suppress ? 0 : 1;
        // Keep +0x2A (CSignUI::Paint) enabled so fade/close timers continue running normally;
        // suppress only the background image (+0x29), border (+0x28), and child text panels.
        *(p + off_paint_border) = 0;
        *(p + off_paint_bg) = v;
        void** blocks = *reinterpret_cast<void***>(p + off_sign_blocks);
        const int bcount = *reinterpret_cast<const int*>(p + off_sign_bcount);
        if (blocks && bcount > 0 && bcount <= 64) {
            for (int i = 0; i < bcount; ++i) {
                auto* b = static_cast<unsigned char*>(blocks[i]);
                if (!b) continue;
                // CSignTextBlock::ApplySchemeSettings (client.dll 0x10060560) explicitly sets
                // SetPaintBorderEnabled(false); never turn child borders on when restoring notes/letters.
                *(b + off_paint_border) = 0;
                *(b + off_paint_bg) = v;
                *(b + off_paint) = v;
            }
        }
        void** labels = *reinterpret_cast<void***>(p + off_sign_labels);
        const int lcount = *reinterpret_cast<const int*>(p + off_sign_lcount);
        if (labels && lcount > 0 && lcount <= 64) {
            for (int i = 0; i < lcount; ++i) {
                auto* l = static_cast<unsigned char*>(labels[i]);
                if (!l) continue;
                *(l + off_paint_border) = 0;
                *(l + off_paint_bg) = v;
                *(l + off_paint) = v;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool read_raw_sign(HMODULE m, RawSignData& out) {
    std::memset(&out, 0, sizeof(out));
    if (!m || !sign_code_ok) return false;
    __try {
        const auto* base = reinterpret_cast<const unsigned char*>(m);
        void* sign = *reinterpret_cast<void* const*>(base + rva_sign_global);
        const unsigned char is_open = *(base + rva_sign_open);
        if (!sign) return false;
        const auto* p = static_cast<const unsigned char*>(sign);
        const float raw_alpha = *reinterpret_cast<const float*>(p + off_sign_alpha);
        if (!is_open && raw_alpha <= 1.0f) return true;

        const char* bg = reinterpret_cast<const char*>(p + off_sign_bg_name);
        std::size_t blen = 0;
        while (blen + 1 < sizeof(out.bg) && bg[blen]) {
            out.bg[blen] = (bg[blen] == '\\') ? '/' : bg[blen];
            ++blen;
        }
        out.bg[blen] = '\0';

        out.open = (is_open != 0) || (raw_alpha > 1.0f);
        out.is_popup = starts_with_icase(out.bg, "interface/pop_ups/");
        out.close_on_left_click = (*(p + off_sign_lclick) != 0);
        out.alpha = (std::max)(0.0f, (std::min)(1.0f, raw_alpha / 255.0f));
        if (is_open != 0 && out.alpha < 0.01f) out.alpha = 1.0f;

        auto append_raw = [&](const char* txt) {
            if (!txt || !*txt || out.raw_count >= 16) return;
            char* dst = out.raw_blocks[out.raw_count++];
            std::size_t n = 0;
            while (n + 1 < 1536 && txt[n]) { dst[n] = txt[n]; ++n; }
            dst[n] = '\0';
        };

        void** blocks = *reinterpret_cast<void***>(const_cast<unsigned char*>(p) + off_sign_blocks);
        const int bcount = *reinterpret_cast<const int*>(p + off_sign_bcount);
        if (blocks && bcount > 0 && bcount <= 64) {
            for (int i = 0; i < bcount; ++i) {
                const auto* b = static_cast<const unsigned char*>(blocks[i]);
                if (!b) continue;
                const char* txt = *reinterpret_cast<const char* const*>(b + off_block_text);
                append_raw(txt);
            }
        }
        void** labels = *reinterpret_cast<void***>(const_cast<unsigned char*>(p) + off_sign_labels);
        const int lcount = *reinterpret_cast<const int*>(p + off_sign_lcount);
        if (labels && lcount > 0 && lcount <= 64) {
            for (int i = 0; i < lcount; ++i) {
                const auto* l = static_cast<const unsigned char*>(labels[i]);
                if (!l) continue;
                const char* txt = *reinterpret_cast<const char* const*>(l + off_label_text);
                append_raw(txt);
            }
        }

        if (out.is_popup) {
            set_popup_paint_flags(sign, hide_popups);
        } else {
            // Ensure readable notes/letters always paint cleanly even if a tutorial popup was suppressed earlier.
            set_popup_paint_flags(sign, false);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Hiding a popup by its paint flags is a frame late: it can open after this frame's check, and its texts
// switch their painting on again when they are set up. So the panel's drawing itself is skipped, whatever
// the flags say. Paint still runs: it draws nothing, but it fades and closes the popup.
typedef void(__fastcall* PaintTraverseFn)(void*, void*, int);
typedef void(__fastcall* SignPaintFn)(void*, void*);
PaintTraverseFn original_paint_traverse = nullptr;
bool hidden_popup_open() {
    static RawSignData raw; // main thread only
    if (!hide_popups || !read_raw_sign(verified_client, raw) || !raw.open) return false;
    if (raw.is_popup) return true;
    for (int i = 0; i < raw.raw_count; ++i) // as read_sign_state: a sign that says "left-click to continue"
        if (is_click_prompt(raw.raw_blocks[i])) return true;
    return false;
}
void __fastcall hook_paint_traverse(void* self, void* edx, int repaint) {
    bool hidden = false;
    try { hidden = hidden_popup_open(); } catch (...) {}
    if (hidden) (*reinterpret_cast<SignPaintFn**>(self))[slot_sign_paint](self, edx);
    else original_paint_traverse(self, edx, repaint);
}
// Puts the hook into CSignUI's vtable once the sign exists; checked again each tick (client.dll may be new).
void ensure_traverse_hook(HMODULE m) {
    traverse_hooked = false;
    if (!m || !sign_code_ok) return;
    __try {
        auto* base = reinterpret_cast<unsigned char*>(m);
        void* sign = *reinterpret_cast<void**>(base + rva_sign_global);
        if (!sign) return;
        void** vtable = *reinterpret_cast<void***>(sign);
        if (vtable != reinterpret_cast<void**>(base + rva_sign_vtable) || vtable[slot_sign_paint] != base + rva_sign_paint) return;
        void** slot = &vtable[slot_paint_traverse];
        if (*slot != reinterpret_cast<void*>(&hook_paint_traverse)) {
            if (*slot != base + rva_paint_traverse) return; // another mod's: the paint flags have to do
            void* const before = *slot;
            DWORD old = 0, ignored = 0;
            if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return;
            original_paint_traverse = reinterpret_cast<PaintTraverseFn>(before);
            *slot = reinterpret_cast<void*>(&hook_paint_traverse);
            VirtualProtect(slot, sizeof(void*), old, &ignored);
            claim_internal_patch(slot, sizeof(void*), PatchKind::pointer, "hidden tutorial popups", &before);
            if (log_fn) log_fn("sign HUD: hidden tutorial popups are not drawn (CSignUI's paint hooked)");
        }
        traverse_hooked = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void suppress_sign_in_module(HMODULE m) {
    if (!m) return;
    __try {
        void* sign = *reinterpret_cast<void* const*>(reinterpret_cast<const unsigned char*>(m) + rva_sign_global);
        set_popup_paint_flags(sign, true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void restore_sign_in_module(HMODULE m) {
    __try {
        set_popup_paint_flags(*reinterpret_cast<void* const*>(reinterpret_cast<const unsigned char*>(m) + rva_sign_global), false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void sync_popup_paint_flags_fast(HMODULE m) {
    if (!m || !sign_code_ok) return;
    __try {
        const auto* base = reinterpret_cast<const unsigned char*>(m);
        void* sign = *reinterpret_cast<void* const*>(base + rva_sign_global);
        if (!sign) return;
        const auto* p = static_cast<const unsigned char*>(sign);
        const unsigned char is_open = *(base + rva_sign_open);
        const float raw_alpha = *reinterpret_cast<const float*>(p + off_sign_alpha);
        if (!is_open && raw_alpha <= 1.0f) return;
        const char* bg = reinterpret_cast<const char*>(p + off_sign_bg_name);
        char norm[128];
        std::size_t n = 0;
        while (n + 1 < sizeof(norm) && bg[n]) {
            norm[n] = (bg[n] == '\\') ? '/' : bg[n];
            ++n;
        }
        norm[n] = '\0';
        if (starts_with_icase(norm, "interface/pop_ups/")) {
            set_popup_paint_flags(sign, hide_popups);
        } else {
            set_popup_paint_flags(sign, false);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

} // namespace

void sign_hud_engine_restart() { verified_client = nullptr; traverse_hooked = false; } // client.dll is loaded again: check_client looks at the new one

void init_sign_hud(void (*log)(const char*)) {
    log_fn = log;
    hide_popups = false;
    hide_quest_notices = false;
    hide_status_effects = false;
    verified_client = nullptr;
    sign_code_ok = false;
    sign_close_ok = false;
    infobar_code_ok = false;
    quest_disabled_applied = false;
    status_disabled_applied = false;
}

void set_popups_hidden(bool hide) {
    const bool shown_again = hide_popups && !hide;
    hide_popups = hide;
    HMODULE m = check_client();
    if (!m) return;
    if (hide) ensure_traverse_hook(m);
    if (shown_again && sign_code_ok) restore_sign_in_module(m); // also with no popup open: the next one paints again
    sync_popup_paint_flags_fast(m);
}

void set_quest_notices_hidden(bool hide) {
    hide_quest_notices = hide;
    if (HMODULE m = check_client()) apply_quest_notice_hide(m);
}

void set_status_effects_hidden(bool hide) {
    hide_status_effects = hide;
    if (HMODULE m = check_client()) apply_status_effect_hide(m);
}

void sign_hud_tick() {
    HMODULE m = check_client();
    if (!m) return;
    if (hide_quest_notices || quest_disabled_applied) apply_quest_notice_hide(m);
    if (hide_status_effects || status_disabled_applied) apply_status_effect_hide(m);
    if (hide_popups) ensure_traverse_hook(m);
    if (hide_popups && sign_code_ok) sync_popup_paint_flags_fast(m);
}

bool read_sign_state(BLSE_SignState& out) {
    if (out.struct_size < sizeof(BLSE_SignState)) return false;
    const std::uint32_t sz = out.struct_size;
    std::memset(&out, 0, sizeof(out));
    out.struct_size = sz;

    HMODULE m = check_client();
    if (!m || !sign_code_ok) return false;
    RawSignData raw;
    if (!read_raw_sign(m, raw)) return false;
    if (!raw.open) return true;

    out.active = 1;
    out.is_popup = raw.is_popup ? 1 : 0;
    out.close_on_left_click = raw.close_on_left_click ? 1 : 0;
    out.alpha = raw.alpha;
    std::snprintf(out.background, sizeof(out.background), "%s", raw.bg);

    std::string body;
    std::string prompt;
    for (int i = 0; i < raw.raw_count; ++i) {
        char u8[1536] = {};
        dialog_text_utf8(raw.raw_blocks[i], u8, sizeof(u8));
        std::string s(u8);
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
        if (s.empty() || is_empty_placeholder(s)) continue;
        if (is_click_prompt(s)) {
            if (prompt.empty()) prompt = s;
        } else {
            if (!body.empty()) body += "\n\n";
            body += s;
        }
    }
    if (!out.is_popup && !prompt.empty()) {
        // Fallback: if a sign explicitly says "left-click to continue", treat it as a tutorial popup too.
        out.is_popup = 1;
        if (hide_popups) suppress_sign_in_module(m);
    }
    std::snprintf(out.text, sizeof(out.text), "%s", body.c_str());
    std::snprintf(out.prompt, sizeof(out.prompt), "%s", prompt.c_str());
    return true;
}

bool sign_is_open() {
    HMODULE m = check_client();
    if (!m || !sign_code_ok) return false;
    __try {
        const auto* base = reinterpret_cast<const unsigned char*>(m);
        if (*(base + rva_sign_open) != 0) return true;
        void* sign = *reinterpret_cast<void* const*>(base + rva_sign_global);
        if (!sign) return false;
        const float raw_alpha = *reinterpret_cast<const float*>(static_cast<const unsigned char*>(sign) + off_sign_alpha);
        return raw_alpha > 1.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool close_sign() {
    HMODULE m = check_client();
    if (!m || !sign_code_ok || !sign_close_ok) return false;
    __try {
        auto* base = reinterpret_cast<unsigned char*>(m);
        if (*(base + rva_sign_open) == 0) {
            void* sign = *reinterpret_cast<void* const*>(base + rva_sign_global);
            if (!sign) return false;
            const float raw_alpha = *reinterpret_cast<const float*>(static_cast<const unsigned char*>(sign) + off_sign_alpha);
            if (raw_alpha <= 1.0f) return false;
        }
        typedef int (__cdecl* CloseSignFn)();
        reinterpret_cast<CloseSignFn>(base + rva_sign_close)();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace blse
