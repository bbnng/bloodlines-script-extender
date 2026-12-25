// The game's ambient NPC subtitles (CHudChat / CHudChatLine): see subtitle_hud.h.
#include "subtitle_hud.h"
#include "dialog_hud.h"
#include "game_events.h"
#include "inline_hook.h"
#include "signature.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
namespace blse {
namespace {
void (*log_fn)(const char*) = nullptr;
void logf(const char* line) { if (log_fn) log_fn(line); }

// ClientModeShared::InitViewport / Init (0x100D3FA0): finds "CHudChat" and stores it in a global (0x104CEF90).
//   83 EC 0C B9 ?? ?? ?? ?? 68 <"CHudChat"> E8 ?? ?? ?? ?? 85 C0 A3 <global> 74
//   0  1  2  3  4  5  6  7  8  9..12        13 14..17      18 19 20 21..24   25
const char* const chat_init_pattern = "83 EC 0C B9 ?? ?? ?? ?? 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 A3 ?? ?? ?? ?? 74";
constexpr std::size_t chat_name_at = 9, chat_global_at = 21;

// CHudChatLine::Paint (vtable slot 98, 0x100F14D0): sub esp,14h; push esi; mov esi,ecx
const unsigned char paint_code[6] = {0x83, 0xEC, 0x14, 0x56, 0x8B, 0xF1};
constexpr int slot_paint = 98;

constexpr int kMaxLines = 6;
constexpr std::size_t off_chat_lines = 0x68;    // CHudChat::m_pChatLines[6]
constexpr std::size_t off_vpanel = 0x04;        // vgui2::Panel::_vpanel
constexpr std::size_t off_vp_visible = 0x42;    // VPanel visible byte
constexpr std::size_t off_label_image = 0x5C;   // vgui2::Label::_textImage
constexpr std::size_t off_image_text = 0x1C;    // vgui2::TextImage::_utext (wchar_t*)
constexpr std::size_t off_expire_time = 0xB8;   // CHudChatLine::m_flExpireTime (float)
constexpr std::size_t off_start_time = 0xBC;    // CHudChatLine::m_flStartTime (float)
constexpr std::size_t off_color_r = 0xCC;       // CHudChatLine color R/G/B (int)
constexpr std::size_t off_color_g = 0xD0;
constexpr std::size_t off_color_b = 0xD4;

typedef void(__fastcall* PaintFn)(void*, void*);

HMODULE client = nullptr;
std::uintptr_t client_end = 0;
bool looked = false;
void** chat_global = nullptr;
InlineHook paint_hook;
HMODULE hooked_in = nullptr;
bool hide_subtitles = false;
bool reported_missing = false;

struct TrackedLine {
    float start_time = -1.0f;
    std::string text;
    ULONGLONG seen_ms = 0;
};
TrackedLine tracked[kMaxLines];
std::uint32_t last_serial = 0;
std::string last_signature;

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
bool names_chat(const unsigned char* code) {
    if (!code) return false;
    __try {
        const char* text = nullptr;
        std::memcpy(&text, code + chat_name_at, 4);
        return in_client(text, 9) && std::memcmp(text, "CHudChat", 9) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool find_client() {
    // Cached per engine start (subtitle_hud_engine_restart clears client / looked).
    if (looked && client) return chat_global != nullptr;
    HMODULE m = GetModuleHandleW(L"client.dll");
    if (!m) return false;
    if (m != client || !looked) {
        client = m;
        client_end = image_end(m);
        looked = true;
        chat_global = nullptr;
        reported_missing = false;
        const unsigned char* fn = find_code(m, chat_init_pattern);
        if (fn && names_chat(fn)) {
            std::memcpy(&chat_global, fn + chat_global_at, 4);
            if (!in_client(chat_global, 4)) chat_global = nullptr;
        }
    }
    return chat_global != nullptr;
}

void* current_chat() {
    if (!find_client()) return nullptr;
    __try { return *chat_global; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

void* chat_line_at(void* chat, int index) {
    if (!chat || index < 0 || index >= kMaxLines) return nullptr;
    __try {
        return *reinterpret_cast<void* const*>(static_cast<const unsigned char*>(chat) + off_chat_lines + static_cast<std::size_t>(index) * sizeof(void*));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

void __fastcall hook_paint(void* self, void* edx) {
    if (hide_subtitles) return;
    reinterpret_cast<PaintFn>(paint_hook.original())(self, edx);
}

void ensure_paint_hook() {
    if (!find_client()) return;
    if (paint_hook.original() && hooked_in == client) return;
    if (paint_hook.original() && paint_hook.in_place()) { hooked_in = client; return; }
    void* chat = current_chat();
    void* line = chat_line_at(chat, 0);
    if (!line) return;
    void* paint = nullptr;
    bool ok = false;
    __try {
        void** vt = *static_cast<void***>(line);
        if (in_client(vt, (slot_paint + 1) * sizeof(void*))) {
            paint = vt[slot_paint];
            if (in_client(paint, sizeof(paint_code)) && std::memcmp(paint, paint_code, sizeof(paint_code)) == 0) ok = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    if (!ok) {
        if (!reported_missing) {
            reported_missing = true;
            logf("subtitles: CHudChatLine::Paint is not the analyzed one (another client.dll?): vanilla subtitles stay shown");
        }
        return;
    }
    const HookResult r = paint_hook.install(paint, paint_code, sizeof(paint_code), reinterpret_cast<void*>(&hook_paint),
                                            internal_owner, "BLSE: ambient subtitles");
    if (r == HookResult::installed || r == HookResult::already_installed) {
        if (hooked_in != client) logf("subtitles: hooked CHudChatLine::Paint (ambient NPC subtitles available)");
        hooked_in = client;
    } else if (!reported_missing) {
        reported_missing = true;
        char msg[160];
        sprintf_s(msg, "subtitles: CHudChatLine::Paint could not be hooked (%s)", describe(r));
        logf(msg);
    }
}

struct RawLine {
    bool visible;
    float start_time;
    float expire_time;
    int r, g, b;
    wchar_t wtext[512];
};

// Reads all 6 CHudChatLine slots in a single SEH block. Returns the number of visible non-empty lines.
int read_visible_lines_raw(void* chat, RawLine (&out)[kMaxLines], int (&slot_idx)[kMaxLines]) {
    int found = 0;
    __try {
        const auto* c = static_cast<const unsigned char*>(chat);
        void* const* lines = reinterpret_cast<void* const*>(c + off_chat_lines);
        for (int i = 0; i < kMaxLines; ++i) {
            const auto* p = static_cast<const unsigned char*>(lines[i]);
            if (!p) continue;
            const auto* vp = *reinterpret_cast<const unsigned char* const*>(p + off_vpanel);
            if (!vp || *(vp + off_vp_visible) == 0) continue;
            const auto* img = *reinterpret_cast<const unsigned char* const*>(p + off_label_image);
            if (!img) continue;
            const wchar_t* ws = *reinterpret_cast<const wchar_t* const*>(img + off_image_text);
            if (!ws || !ws[0]) continue;
            RawLine& dst = out[found];
            dst.visible = true;
            dst.expire_time = *reinterpret_cast<const float*>(p + off_expire_time);
            dst.start_time = *reinterpret_cast<const float*>(p + off_start_time);
            dst.r = *reinterpret_cast<const int*>(p + off_color_r);
            dst.g = *reinterpret_cast<const int*>(p + off_color_g);
            dst.b = *reinterpret_cast<const int*>(p + off_color_b);
            std::size_t k = 0;
            for (; k + 1 < 512 && ws[k]; ++k) dst.wtext[k] = ws[k];
            dst.wtext[k] = 0;
            slot_idx[found] = i;
            ++found;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return found;
    }
    return found;
}

std::string wide_to_utf8(const wchar_t* w) {
    if (!w || !*w) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

} // namespace

void subtitle_hud_engine_restart() {
    client = nullptr;
    client_end = 0;
    looked = false;
    chat_global = nullptr;
    hooked_in = nullptr;
    reported_missing = false;
}

void init_subtitle_hud(void (*log)(const char*)) {
    log_fn = log;
    hide_subtitles = false;
    subtitle_hud_engine_restart();
    last_serial = 0;
    last_signature.clear();
    for (auto& t : tracked) t = TrackedLine{};
}

void set_subtitles_hidden(bool hide) {
    hide_subtitles = hide;
    if (hide) ensure_paint_hook();
}

bool read_subtitle_state(BLSE_SubtitleState& out) {
    if (out.struct_size < sizeof(BLSE_SubtitleState)) return false;
    const std::uint32_t sz = out.struct_size;
    std::memset(&out, 0, sizeof(out));
    out.struct_size = sz;

    if (!level_running()) return true;
    void* chat = current_chat();
    if (!chat) return false;
    if (hide_subtitles) ensure_paint_hook();

    RawLine visible_lines[kMaxLines];
    int slot_idx[kMaxLines];
    const int vis_count = read_visible_lines_raw(chat, visible_lines, slot_idx);
    if (vis_count == 0) {
        if (!last_signature.empty()) {
            for (auto& t : tracked) t.text.clear();
            last_signature.clear();
            ++last_serial;
        }
        out.serial = last_serial;
        return true;
    }

    bool seen_slot[kMaxLines] = {};
    struct Item {
        float start_time;
        float alpha;
        int r, g, b;
        std::string text;
    };
    std::vector<Item> items;
    items.reserve(static_cast<std::size_t>(vis_count));
    const ULONGLONG now_ms = GetTickCount64();

    for (int v = 0; v < vis_count; ++v) {
        const int i = slot_idx[v];
        const RawLine& raw = visible_lines[v];
        std::string text = wide_to_utf8(raw.wtext);
        if (text.empty()) continue;
        seen_slot[i] = true;
        if (tracked[i].text != text || tracked[i].start_time != raw.start_time) {
            tracked[i].text = text;
            tracked[i].start_time = raw.start_time;
            tracked[i].seen_ms = now_ms;
        }
        float alpha = 1.0f;
        const float raw_duration = raw.expire_time - raw.start_time;
        // Let HUD replacements control final pacing (e.g. MCM duration slider); enforce only the
        // engine's own expire_time (or a 16s safety cap) here so shorter or longer scales work cleanly.
        float effective_duration = 12.0f;
        if (raw_duration > 0.25f && raw_duration < 60.0f) {
            effective_duration = (std::min)(raw_duration, 16.0f);
        }
        const float elapsed = static_cast<float>(now_ms - tracked[i].seen_ms) * 0.001f;
        const float remaining = effective_duration - elapsed;
        if (remaining <= 0.0f) continue;
        if (remaining < 0.6f) alpha = std::clamp(remaining / 0.6f, 0.0f, 1.0f);
        items.push_back({raw.start_time, alpha, std::clamp(raw.r, 0, 255), std::clamp(raw.g, 0, 255), std::clamp(raw.b, 0, 255),
                         std::move(text)});
    }
    for (int i = 0; i < kMaxLines; ++i) {
        if (!seen_slot[i]) tracked[i].text.clear();
    }

    // Oldest line first (top), newest last (bottom).
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.start_time < b.start_time; });

    std::string sig;
    const int count = static_cast<int>(std::min<std::size_t>(items.size(), BLSE_SUBTITLE_MAX_LINES));
    out.line_count = count;
    for (int i = 0; i < count; ++i) {
        const Item& it = items[static_cast<std::size_t>(i)];
        BLSE_SubtitleLine& dst = out.lines[i];
        copy_utf8(it.text, dst.text, sizeof(dst.text));
        dst.alpha = it.alpha;
        dst.r = it.r;
        dst.g = it.g;
        dst.b = it.b;
        sig += it.text;
        sig.push_back('\n');
    }
    if (sig != last_signature) {
        last_signature = std::move(sig);
        ++last_serial;
    }
    out.serial = last_serial;
    return true;
}

} // namespace blse
