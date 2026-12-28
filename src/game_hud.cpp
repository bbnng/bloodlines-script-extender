// Hiding the game's own HUD, shared by mods: see game_hud.h.
#include "game_hud.h"
#include "blse_api.h"
#include "cvars.h"
#include "game_events.h"
#include "inline_hook.h"
#include "patch_registry.h"
#include "python_module.h"
#include "signature.h"
#include "split_bridge.h"
#include "split_link.h"
#include "weapon_select.h"
#include "dialog_hud.h"
#include "subtitle_hud.h"
#include "sign_hud.h"
#include "camera_sound.h"
#include "barter_hud.h"
#include "screen_backdrop.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
namespace blse {

bool HudHides::set_request(Owner owner, int request) {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].owner != owner) continue;
        if (entries_[i].request == request) return false;
        if (request) entries_[i].request = request;
        else entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
        return true;
    }
    if (!request) return false;
    entries_.push_back({owner, request});
    return true;
}
bool HudHides::of(Owner owner) const {
    for (const Entry& e : entries_)
        if (e.owner == owner) return true;
    return false;
}
bool HudHides::full() const {
    for (const Entry& e : entries_)
        if (e.request == hud_request_full) return true;
    return false;
}
int HudHides::parts() const {
    int mask = 0;
    for (const Entry& e : entries_) mask |= e.request == hud_request_full ? hud_parts_full : (e.request & hud_parts_known);
    return mask;
}

int hidehud_while_hidden(int saved) { return (saved < 0 ? 0 : saved) | 4; }
bool game_hud_effective_hidden(const HudHides& hides, bool remote_hidden) { return hides.active() || remote_hidden; }
int game_hud_parts_request(long long parts) { return parts <= 0 ? 0 : static_cast<int>(parts & hud_parts_known); }
bool game_hud_progress_can_restore(unsigned flags) {
    constexpr unsigned active_bit = 0x01u;
    constexpr unsigned text_states = 0x04u | 0x20u | 0x80u; // lockpick, explosive, zombie
    return (flags & active_bit) != 0 && (flags & text_states) != 0;
}

namespace {
HudHides requests;
bool remote_hidden = false; // 0.7.2: window process's view of whether the world hides the HUD
bool remote_full = false;   // 0.8: the world's requests include the full hide
int remote_parts = 0;       // 0.8: the parts the world's requests switch off
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
bool subscribed = false;

void logf(const std::string& line) { if (log_fn) log_fn(line.c_str()); }

// ---- client.dll's HUD manager
// CHudManager keeps its parts in a list at +0x170 ({part, next} nodes). Each part (IManagedHudElement):
// slot 4 its flag, slot 5 enable(bool), slot 6 enabled. The barter screen hides and shows them through the
// manager (slots 113 / 114 with a flag mask), after a getter returning the manager's global:
//   call getter; mov edx,[eax]; push 0xA06D; mov ecx,eax; call [edx+0x1C8]; call getter; mov edx,[eax];
//   push 0x10; mov ecx,eax; call [edx+0x1C4]
// The getter is `mov eax,[global]; ret`. A part's vgui panel is the part - 0x170 (the interface's own
// slot 2 converts so); its slots 21 / 22 are SetVisible(bool) / IsVisible, the same functions as in the
// manager's own vtable (checked: a part without them is only switched off, which fades over 2 s).
const char* const manager_pattern =
    "E8 ?? ?? ?? ?? 8B 10 68 6D A0 00 00 8B C8 FF 92 C8 01 00 00 E8 ?? ?? ?? ?? 8B 10 6A 10 8B C8 FF 92 C4 01 00 00";
constexpr std::size_t list_offset = 0x170, part_panel = 0x170;
constexpr int slot_set_visible = 21, slot_is_visible = 22;
constexpr int max_remembered = 64;
typedef int(__fastcall* PartFlagsFn)(void*, void*);
typedef void(__fastcall* PartEnableFn)(void*, void*, int);
typedef char(__fastcall* PartEnabledFn)(void*, void*);
typedef void(__fastcall* PanelSetVisibleFn)(void*, void*, int);
typedef char(__fastcall* PanelVisibleFn)(void*, void*);

HMODULE hud_module = nullptr;      // the client.dll the manager was looked for in
std::uintptr_t hud_module_end = 0; // cached PE image end of hud_module (avoids per-frame PE header parse)
void** manager_global = nullptr;
bool manager_failed = false;       // a fault while walking the list (until client.dll changes)
void* parts_off[max_remembered];   // the parts BLSE switched off
int parts_off_count = 0;
void* panels_hidden[max_remembered];
int panels_hidden_count = 0;

// Cached CHudManager part panel pointers keyed by (manager instance, part_flag), cleared on
// level shutdown, engine restart, or whenever *manager_global changes.
constexpr int part_panel_cache_cap = 8;
struct CachedPartPanel {
    int flag;
    void* panel;
};
void* cached_panel_manager = nullptr;
CachedPartPanel part_panel_cache[part_panel_cache_cap] = {};
int part_panel_cache_count = 0;

void clear_part_panel_cache() {
    cached_panel_manager = nullptr;
    part_panel_cache_count = 0;
}

// cl_drawhud / hidehud before the first request
struct SavedCvar { const char* name; std::string saved; bool changed; };
SavedCvar saved_cvars[] = {{"cl_drawhud", {}, false}, {"hidehud", {}, false}};
bool applied = false;             // BLSE has the HUD hidden now (full or parts)
bool cvars_applied = false;       // cl_drawhud / hidehud are BLSE's values now (the full hide)
int applied_parts = 0;            // the part mask BLSE keeps switched off

std::uintptr_t image_end(HMODULE m) {
    __try {
        auto* base = reinterpret_cast<const unsigned char*>(m);
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        return reinterpret_cast<std::uintptr_t>(base) + nt->OptionalHeader.SizeOfImage;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool in_range(std::uintptr_t lo, std::uintptr_t hi, const void* p, std::size_t n) {
    const auto at = reinterpret_cast<std::uintptr_t>(p);
    return lo != 0 && hi > lo && at >= lo && at < hi && n <= hi - at;
}
bool in_module_of(HMODULE m, const void* p, std::size_t n) {
    if (!m) return false;
    const auto lo = reinterpret_cast<std::uintptr_t>(m);
    const auto hi = (m == hud_module && hud_module_end) ? hud_module_end : image_end(m);
    return in_range(lo, hi, p, n);
}
bool in_module(const void* p, std::size_t n) {
    return in_range(reinterpret_cast<std::uintptr_t>(hud_module), hud_module_end, p, n);
}
int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
bool parse(const char* text,std::vector<std::uint8_t>& bytes, std::vector<std::uint8_t>& mask) {
    for (const char* p = text; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (p[0] == '?' && p[1] == '?') { bytes.push_back(0); mask.push_back(0); p += 2; continue; }
        int hi = hex_digit(p[0]), lo = hi < 0 ? -1 : hex_digit(p[1]);
        if (hi < 0 || lo < 0) return false;
        bytes.push_back(static_cast<std::uint8_t>(hi * 16 + lo));
        mask.push_back(0xFF);
        p += 2;
    }
    return !bytes.empty();
}
const unsigned char* scan_sections(HMODULE m, const std::uint8_t* bytes, const std::uint8_t* mask, std::size_t n) {
    const unsigned char* found = nullptr;
    __try {
        auto* base = reinterpret_cast<const unsigned char*>(m);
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
const unsigned char* find_code(HMODULE m, const char* pattern) {
    std::vector<std::uint8_t> bytes, mask;
    if (!parse(pattern, bytes, mask)) return nullptr;
    return scan_sections(m, bytes.data(), mask.data(), bytes.size());
}

// Third-person 3D targeting reticle (HUD_targeting_emitter) and legacy 2D CHudSprite::DrawCrosshair.
// Neither is managed by CHudManager, so hiding BLSE_HUD_PART_TARGET (0x8000) alone leaves the
// third-person circular crosshair visible on screen. Hook both when BLSE_HUD_PART_TARGET is hidden:
//   - client.dll 0x100FF2CC: test al,al; jz +10h; lea edx,[esp+38h]; push 0; push edx; mov ecx,esi;
//     call DrawThirdPersonTarget (0x100FCCA0); jmp +5; call DestroyThirdPersonTarget (0x100B4A60)
//   - client.dll 0x100F2BD6: test al,al; jz +0Bh; mov ecx,[off_102BC800]; mov edx,[ecx]; call [edx+4Ch]
//     (CHudSprite::DrawCrosshair, vtable slot 19, starts with sub esp,48h; push esi; mov esi,ecx)
const char* const tp_target_pattern =
    "84 C0 74 10 8D 54 24 38 6A 00 52 8B CE E8 ?? ?? ?? ?? EB 05 E8 ?? ?? ?? ??";
constexpr std::size_t tp_draw_call_at = 13, tp_destroy_call_at = 20;
const char* const sprite_crosshair_pattern =
    "84 C0 74 0B 8B 0D ?? ?? ?? ?? 8B 11 FF 52 4C";
constexpr std::size_t sprite_global_at = 6;
constexpr int slot_sprite_crosshair = 19;
const unsigned char sprite_crosshair_code[6] = {0x83, 0xEC, 0x48, 0x56, 0x8B, 0xF1};

typedef int(__fastcall* TpTargetDrawFn)(void*, void*, void*, int);
typedef int(__cdecl* TpTargetDestroyFn)();
typedef int(__fastcall* SpriteCrosshairFn)(void*, void*);

HMODULE crosshair_module = nullptr;
unsigned char* tp_hook_site = nullptr;
TpTargetDrawFn orig_tp_target_draw = nullptr;
TpTargetDestroyFn tp_target_destroy = nullptr;
InlineHook sprite_crosshair_hook;
bool hide_crosshair_now = false;
// client.dll's code is searched once per engine start, not again at every frame when it differs.
bool tp_target_missing = false, sprite_crosshair_missing = false;
void** sprite_crosshair_global = nullptr;
float tp_target_pos[3] = {0.0f, 0.0f, 0.0f};
DWORD tp_target_seen_at = 0;
bool tp_target_active = false;

int __fastcall hook_tp_target_draw(void* self, void* edx, void* pos, int flags) {
    if (pos) {
        __try {
            const auto* p = static_cast<const float*>(pos);
            if (std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2])) {
                tp_target_pos[0] = p[0];
                tp_target_pos[1] = p[1];
                tp_target_pos[2] = p[2];
                tp_target_seen_at = GetTickCount();
                tp_target_active = true;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (hide_crosshair_now) {
        if (tp_target_destroy) return tp_target_destroy();
        return 0;
    }
    return orig_tp_target_draw(self, edx, pos, flags);
}

bool tp_hook_in_place(const unsigned char* site) {
    if (!site) return false;
    __try {
        if (site[0] != 0xE8) return false;
        std::int32_t rel = 0;
        std::memcpy(&rel, site + 1, 4);
        return site + 5 + rel == reinterpret_cast<const unsigned char*>(&hook_tp_target_draw);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int __fastcall hook_sprite_crosshair(void* self, void* edx) {
    if (hide_crosshair_now) return 0;
    return reinterpret_cast<SpriteCrosshairFn>(sprite_crosshair_hook.original())(self, edx);
}

void* read_sprite_crosshair_fn(HMODULE client, void** sprite_global) {
    __try {
        void* sprite_obj = *sprite_global;
        void** vtable = sprite_obj ? *static_cast<void***>(sprite_obj) : nullptr;
        return (vtable && in_module_of(client, vtable, (slot_sprite_crosshair + 1) * sizeof(void*)))
                   ? vtable[slot_sprite_crosshair]
                   : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void ensure_crosshair_hooks(HMODULE client) {
    if (!client) return;
    if (client != crosshair_module) {
        crosshair_module = client;
        tp_hook_site = nullptr;
        orig_tp_target_draw = nullptr;
        tp_target_destroy = nullptr;
        sprite_crosshair_hook.uninstall();
        tp_target_missing = sprite_crosshair_missing = false;
        sprite_crosshair_global = nullptr;
    }
    if (!tp_target_missing && !tp_hook_in_place(tp_hook_site)) {
        tp_target_missing = true; // until it is hooked below
        tp_hook_site = nullptr;
        orig_tp_target_draw = nullptr;
        tp_target_destroy = nullptr;
        if (const unsigned char* hit = find_code(client, tp_target_pattern)) {
            auto* draw_site = const_cast<unsigned char*>(hit + tp_draw_call_at);
            const unsigned char* destroy_site = hit + tp_destroy_call_at;
            std::int32_t draw_rel = 0, destroy_rel = 0;
            std::memcpy(&draw_rel, draw_site + 1, 4);
            std::memcpy(&destroy_rel, destroy_site + 1, 4);
            const unsigned char* draw_fn = draw_site + 5 + draw_rel;
            const unsigned char* destroy_fn = destroy_site + 5 + destroy_rel;
            if (in_module_of(client, draw_fn, 8) && in_module_of(client, destroy_fn, 8)) {
                unsigned char orig_bytes[5] = {};
                std::memcpy(orig_bytes, draw_site, 5);
                orig_tp_target_draw = reinterpret_cast<TpTargetDrawFn>(const_cast<unsigned char*>(draw_fn));
                tp_target_destroy = reinterpret_cast<TpTargetDestroyFn>(const_cast<unsigned char*>(destroy_fn));
                DWORD old = 0;
                if (VirtualProtect(draw_site, 5, PAGE_EXECUTE_READWRITE, &old)) {
                    const std::int32_t to_hook = static_cast<std::int32_t>(
                        reinterpret_cast<std::intptr_t>(&hook_tp_target_draw) - reinterpret_cast<std::intptr_t>(draw_site + 5));
                    std::memcpy(draw_site + 1, &to_hook, 4);
                    DWORD ignored = 0;
                    VirtualProtect(draw_site, 5, old, &ignored);
                    FlushInstructionCache(GetCurrentProcess(), draw_site, 5);
                    claim_internal_patch(draw_site, 5, PatchKind::call, "third-person crosshair hide", orig_bytes);
                    tp_hook_site = draw_site;
                    tp_target_missing = false;
                    logf("game HUD: hooked third-person targeting crosshair");
                }
            }
        }
    }
    if (!sprite_crosshair_missing && !sprite_crosshair_hook.in_place()) {
        if (!sprite_crosshair_global) {
            const unsigned char* hit = find_code(client, sprite_crosshair_pattern);
            if (hit) std::memcpy(&sprite_crosshair_global, hit + sprite_global_at, 4);
            if (!hit || !in_module_of(client, sprite_crosshair_global, 4)) {
                sprite_crosshair_global = nullptr;
                sprite_crosshair_missing = true;
                return;
            }
        }
        // The sprite object is made later than the first request: tried again until it is there.
        void* fn = read_sprite_crosshair_fn(client, sprite_crosshair_global);
        if (fn && in_module_of(client, fn, sizeof(sprite_crosshair_code))) {
            const HookResult r = sprite_crosshair_hook.install(
                fn, sprite_crosshair_code, sizeof(sprite_crosshair_code),
                reinterpret_cast<void*>(&hook_sprite_crosshair), internal_owner, "CHudSprite::DrawCrosshair");
            if (r == HookResult::installed || r == HookResult::already_installed) logf("game HUD: hooked CHudSprite::DrawCrosshair");
            else sprite_crosshair_missing = true;
        }
    }
}

// 0.8: detect when the game itself suppresses the HUD (cutscenes, scripted cameras, HIDEHUD_ALL,
// cinematic letterbox bars, v_hidevgui). Found by pattern (client.dll 0x10063C80 and 0x10163BF0).
const char* const hud_cutscene_pattern =
    "56 57 8B F9 8B 0D ?? ?? ?? ?? 85 C9 74 0E E8 ?? ?? ?? ?? 85 C0 74 05 5F 32 C0 5E C3";
constexpr std::size_t local_player_global_at = 6;
constexpr std::size_t offset_player_hidehud = 0x168C;
constexpr std::size_t offset_player_camera_override = 0x16E0;

const char* const cinematic_bars_pattern =
    "8B 0D ?? ?? ?? ?? 8B 01 FF 50 04 84 C0 75 2E 8B 0D ?? ?? ?? ?? 8B 41 2C 85 C0 74 21 8B 0D ?? ?? ?? ?? 8B 11 FF 92 D0 00 00 00";
constexpr std::size_t client_mode_global_at = 30;
constexpr int slot_cinematic_bars_height = 52; // +0xD0

HMODULE suppress_module = nullptr;
std::uintptr_t suppress_module_end = 0;
void** local_player_global = nullptr;
void** client_mode_global = nullptr;

void ensure_suppress_globals(HMODULE client) {
    if (!client || client == suppress_module) return;
    suppress_module = client;
    suppress_module_end = image_end(client);
    local_player_global = nullptr;
    client_mode_global = nullptr;
    if (const unsigned char* hit = find_code(client, hud_cutscene_pattern)) {
        void** lp = nullptr;
        std::memcpy(&lp, hit + local_player_global_at, 4);
        if (in_range(reinterpret_cast<std::uintptr_t>(client), suppress_module_end, lp, 4)) local_player_global = lp;
    }
    if (const unsigned char* hit = find_code(client, cinematic_bars_pattern)) {
        void** cm = nullptr;
        std::memcpy(&cm, hit + client_mode_global_at, 4);
        if (in_range(reinterpret_cast<std::uintptr_t>(client), suppress_module_end, cm, 4)) client_mode_global = cm;
    }
}

int probe_hud_suppressed_raw(HMODULE client, std::uintptr_t client_end) {
    int mask = 0;
    const auto lo = reinterpret_cast<std::uintptr_t>(client);
    __try {
        if (local_player_global) {
            auto* player = static_cast<const unsigned char*>(*local_player_global);
            if (player) {
                const int cam_ovr = *reinterpret_cast<const int*>(player + offset_player_camera_override);
                if (cam_ovr != 0) mask |= 1;
                const int hidehud = *reinterpret_cast<const int*>(player + offset_player_hidehud);
                if ((hidehud & 4) != 0) mask |= 2;
            }
        }
        if (client_mode_global) {
            void* cm = *client_mode_global;
            if (cm) {
                void** vt = *static_cast<void***>(cm);
                if (vt && in_range(lo, client_end, vt, (slot_cinematic_bars_height + 1) * sizeof(void*)) &&
                    in_range(lo, client_end, vt[slot_cinematic_bars_height], 1)) {
                    typedef float(__fastcall* GetBarsFn)(void*, void*);
                    const float bars = reinterpret_cast<GetBarsFn>(vt[slot_cinematic_bars_height])(cm, nullptr);
                    if (bars > 0.001f) mask |= 4;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return mask;
    }
    return mask;
}

bool crosshair_ready = false;
void prepare_crosshair_hooks() {
    if (crosshair_ready) return;
    HMODULE client = crosshair_module ? crosshair_module : GetModuleHandleW(L"client.dll");
    if (!client) return;
    ensure_crosshair_hooks(client);
    // in_place, not original(): that stays set when the hook is taken off for a new client.dll
    crosshair_ready = (tp_hook_site != nullptr || tp_target_missing) &&
                      (sprite_crosshair_hook.in_place() || sprite_crosshair_missing);
}

void set_crosshair_hidden(bool hidden) {
    hide_crosshair_now = hidden;
    if (hidden) prepare_crosshair_hooks();
}

// Selective suppression of bottom-center CHudUseIcon context icons (client.dll+0x05E8F0):
//   sub esp, 2Ch; push ebx; push esi; mov esi, ecx  (83 EC 2C 53 56 8B F1)
// Suppresses only Lootable (6) and/or Talk_Female / Talk_Male (14, 15) while keeping all other
// context icons (doors, lockpicks, computers, phones, switches, blood/feed, etc.) intact.
constexpr std::uint32_t rva_use_icon_paint = 0x05E8F0;
const unsigned char use_icon_paint_code[7] = {0x83, 0xEC, 0x2C, 0x53, 0x56, 0x8B, 0xF1};
constexpr std::size_t offset_player_use_target = 0x16AC; // 5804
constexpr std::size_t offset_player_use_icon   = 0x16C0; // 5824
constexpr std::size_t offset_use_icon_alpha    = 0x1A4;  // 420 (float fade alpha)
constexpr std::size_t offset_use_icon_last_id  = 0x1C0;  // 448 (int last loaded icon id)
constexpr int use_icon_id_lootable             = 6;
constexpr int use_icon_id_physics_hand         = 9;
constexpr int use_icon_id_talk_female          = 14;
constexpr int use_icon_id_talk_male            = 15;

typedef int(__fastcall* UseIconPaintFn)(void*, void*);

HMODULE use_icon_module = nullptr;
InlineHook use_icon_paint_hook;
int hide_use_icon_mask = 0;

bool use_icon_id_suppressed(int icon_id, int mask) {
    if ((mask & hud_part_use_loot) && icon_id == use_icon_id_lootable) return true;
    if ((mask & hud_part_use_grab) && icon_id == use_icon_id_physics_hand) return true;
    if ((mask & hud_part_use_talk) && (icon_id == use_icon_id_talk_female || icon_id == use_icon_id_talk_male)) return true;
    return false;
}

int __fastcall hook_use_icon_paint(void* self, void* edx) {
    const int mask = hide_use_icon_mask;
    if (mask != 0 && local_player_global) {
        bool suppress = false;
        __try {
            auto* player = static_cast<const unsigned char*>(*local_player_global);
            if (player) {
                const int use_tgt = *reinterpret_cast<const int*>(player + offset_player_use_target);
                const int use_icon = *reinterpret_cast<const int*>(player + offset_player_use_icon);
                if (use_tgt > 0) {
                    suppress = use_icon_id_suppressed(use_icon, mask);
                } else if (self) {
                    const int last_icon = *reinterpret_cast<const int*>(
                        static_cast<const unsigned char*>(self) + offset_use_icon_last_id);
                    suppress = use_icon_id_suppressed(last_icon, mask);
                }
                if (suppress && self) {
                    *reinterpret_cast<float*>(static_cast<unsigned char*>(self) + offset_use_icon_alpha) = 0.0f;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            suppress = false;
        }
        if (suppress) return 0;
    }
    return reinterpret_cast<UseIconPaintFn>(use_icon_paint_hook.original())(self, edx);
}

void ensure_use_icon_hook(HMODULE client) {
    if (!client) return;
    ensure_suppress_globals(client);
    if (client != use_icon_module) {
        use_icon_module = client;
        use_icon_paint_hook.uninstall();
    }
    if (!use_icon_paint_hook.in_place()) {
        auto* fn = reinterpret_cast<unsigned char*>(client) + rva_use_icon_paint;
        if (in_module_of(client, fn, sizeof(use_icon_paint_code))) {
            const HookResult r = use_icon_paint_hook.install(
                fn, use_icon_paint_code, sizeof(use_icon_paint_code),
                reinterpret_cast<void*>(&hook_use_icon_paint), internal_owner, "CHudUseIcon::Paint");
            if (r == HookResult::installed || r == HookResult::already_installed) {
                logf("game HUD: hooked CHudUseIcon::Paint for selective context icon hiding");
            }
        }
    }
}

bool use_icon_ready = false;
void set_use_icon_filter(int parts) {
    hide_use_icon_mask = parts & (hud_part_use_loot | hud_part_use_talk | hud_part_use_grab);
    if (hide_use_icon_mask != 0 && !use_icon_ready) {
        HMODULE client = use_icon_module ? use_icon_module : GetModuleHandleW(L"client.dll");
        if (client) {
            ensure_use_icon_hook(client);
            use_icon_ready = use_icon_paint_hook.in_place();
        }
    }
}

bool find_manager() {
    // Cached per engine start (game_hud_engine_restart clears hud_module).
    if (hud_module) return manager_global != nullptr && !manager_failed;
    HMODULE client = GetModuleHandleW(L"client.dll");
    if (!client) return false;
    hud_module = client; // a new client.dll (engine restart): what was remembered is gone
    hud_module_end = image_end(client);
    manager_global = nullptr;
    manager_failed = false;
    parts_off_count = panels_hidden_count = 0;
    clear_part_panel_cache();
    const unsigned char* call = find_code(client, manager_pattern);
    const unsigned char* getter = nullptr;
    if (call) {
        std::int32_t rel = 0;
        std::memcpy(&rel, call + 1, 4);
        getter = call + 5 + rel;
    }
    if (!call || !in_module(getter, 6) || getter[0] != 0xA1 || getter[5] != 0xC3) {
        logf("game HUD: client.dll's HUD manager was not found: its parts stay shown (the subtitles still hide)");
        return false;
    }
    void** global = nullptr;
    std::memcpy(&global, getter + 1, 4);
    if (!in_module(global, 4)) { logf("game HUD: the HUD manager's global is outside client.dll: its parts stay shown"); return false; }
    manager_global = global;
    return true;
}
bool part_ok(void* part) {
    if (!part) return false;
    void** vtable = *static_cast<void***>(part);
    return in_module(vtable, 7 * sizeof(void*)) && in_module(vtable[4], 1) && in_module(vtable[5], 1) && in_module(vtable[6], 1);
}
bool remembered(void* const* list, int count, void* p) {
    for (int i = 0; i < count; ++i)
        if (list[i] == p) return true;
    return false;
}
void** panel_of(void* part, void** manager_vtable) {
    void** panel = reinterpret_cast<void**>(static_cast<unsigned char*>(part) - part_panel);
    void** vtable = static_cast<void**>(panel[0]);
    if (!in_module(vtable, (slot_is_visible + 1) * sizeof(void*))) return nullptr;
    if (vtable[slot_set_visible] != manager_vtable[slot_set_visible] || vtable[slot_is_visible] != manager_vtable[slot_is_visible]) return nullptr;
    return panel;
}
// hide: switch off the shown parts in the mask (remembering them); else switch on the remembered ones
// still in the list.
void walk(bool hide, int hide_mask) {
    __try {
        auto* manager = static_cast<unsigned char*>(*manager_global);
        if (!manager) return; // no manager yet
        void** manager_vtable = *reinterpret_cast<void***>(manager);
        if (!in_module(manager_vtable, (slot_is_visible + 1) * sizeof(void*))) return;
        void** node = *reinterpret_cast<void***>(manager + list_offset);
        for (int guard = 0; node && guard < 128; ++guard, node = static_cast<void**>(node[1])) {
            void* part = node[0];
            if (!part_ok(part)) continue;
            void** vtable = *static_cast<void***>(part);
            void** panel = panel_of(part, manager_vtable);
            void** panel_vtable = panel ? static_cast<void**>(panel[0]) : nullptr;
            if (hide) {
                if (!(reinterpret_cast<PartFlagsFn>(vtable[4])(part, nullptr) & hide_mask)) continue;
                if (reinterpret_cast<PartEnabledFn>(vtable[6])(part, nullptr)) {
                    reinterpret_cast<PartEnableFn>(vtable[5])(part, nullptr, 0);
                    if (!remembered(parts_off, parts_off_count, part) && parts_off_count < max_remembered) parts_off[parts_off_count++] = part;
                }
                if (panel && reinterpret_cast<PanelVisibleFn>(panel_vtable[slot_is_visible])(panel, nullptr)) { // no fade-out
                    reinterpret_cast<PanelSetVisibleFn>(panel_vtable[slot_set_visible])(panel, nullptr, 0);
                    if (!remembered(panels_hidden, panels_hidden_count, panel) && panels_hidden_count < max_remembered) panels_hidden[panels_hidden_count++] = panel;
                }
            } else {
                const bool is_progress = (reinterpret_cast<PartFlagsFn>(vtable[4])(part, nullptr) & BLSE_HUD_PART_PROGRESS) != 0;
                bool allow_restore = true;
                if (is_progress) {
                    auto* pb = reinterpret_cast<unsigned char*>(panel);
                    allow_restore = pb != nullptr && game_hud_progress_can_restore(pb[0x1B4]);
                    if (!allow_restore && pb) {
                        // The game ended CProgBar while BLSE had it hidden: do not re-enable or unhide it,
                        // or CProgBar::Paint runs with an uninitialized stack label buffer and can hang on level change.
                        pb[0x17C] = 0;
                        pb[0x17D] = 0;
                        pb[0x17E] = 0;
                        float zero = 0.0f;
                        std::memcpy(pb + 0x178, &zero, sizeof(zero));
                    }
                }
                if (allow_restore) {
                    if (panel && remembered(panels_hidden, panels_hidden_count, panel)) reinterpret_cast<PanelSetVisibleFn>(panel_vtable[slot_set_visible])(panel, nullptr, 1);
                    if (remembered(parts_off, parts_off_count, part)) reinterpret_cast<PartEnableFn>(vtable[5])(part, nullptr, 1);
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        manager_failed = true;
    }
}
void hide_parts(int mask) {
    mask &= ~(hud_part_dialog | hud_part_weapon_list | hud_part_subtitles | hud_part_popup | hud_part_quest_notice |
              hud_part_barter | hud_part_use_loot | hud_part_use_talk | hud_part_use_grab |
              hud_part_status_effects); // paint/hooked parts, not CHudManager parts
    if (mask && find_manager()) {
        walk(true, mask);
        if (manager_failed) logf("game HUD: a fault while hiding the HUD's parts: they are left as they are until client.dll loads again");
    }
}
void show_parts() {
    if (find_manager()) walk(false, 0);
    parts_off_count = panels_hidden_count = 0;
}

// 0.8: {u8 hidden, u8 full, u32 parts}; a window that only reads the first byte still sees "hidden".
void send_hud_hide() {
    if (split_role() != split_world) return;
    LinkWriter w;
    w.u8(requests.active() ? 1u : 0u);
    w.u8(requests.full() ? 1u : 0u);
    w.u32(static_cast<std::uint32_t>(requests.parts()));
    split_bridge_send("hudhide", w);
}

void apply() {
    if (split_role() == split_world) return; // role 1 has no client HUD; state is bridged via blse.link.hudhide
    const bool remote = split_role() == split_screen && remote_hidden;
    const bool want = game_hud_effective_hidden(requests, remote);
    const bool want_full = want && (requests.full() || (remote && remote_full));
    const int want_parts = want ? (requests.parts() | (remote ? remote_parts : 0)) : 0;
    if (want_full && !cvars_applied) {
        cvars_applied = true;
        for (SavedCvar& c : saved_cvars) {
            CvarInfo info;
            c.changed = false;
            if (!cvar_get(c.name, info)) continue;
            c.saved = info.value;
            char value[16];
            if (!std::strcmp(c.name, "hidehud")) sprintf_s(value, "%d", hidehud_while_hidden(static_cast<int>(info.number)));
            else sprintf_s(value, "0");
            c.changed = cvar_set(c.name, value);
        }
    } else if (!want_full && cvars_applied) {
        cvars_applied = false;
        for (SavedCvar& c : saved_cvars)
            if (c.changed) { cvar_set(c.name, c.saved.c_str()); c.changed = false; }
    }
    set_weapon_list_hidden(!want_full && (want_parts & hud_part_weapon_list) != 0); // 0.8 (the full hide covers it)
    set_dialog_box_hidden((want_parts & hud_part_dialog) != 0); // 0.8: its paint, not the part (dialog_hud.h)
    set_subtitles_hidden((want_parts & hud_part_subtitles) != 0); // 0.8: CHudChatLine::Paint skipped (subtitle_hud.h)
    set_popups_hidden((want_parts & hud_part_popup) != 0); // 0.8: CSignUI tutorial popup graphics hidden (sign_hud.h)
    set_quest_notices_hidden((want_parts & hud_part_quest_notice) != 0); // 0.8: CHudInfoBar Quest_Complete/Quest_Log_Updated
    set_status_effects_hidden((want_parts & hud_part_status_effects) != 0); // 0.8: CHudInfoBar Trait_Effect/Discipline notices
    set_barter_hidden((want_parts & hud_part_barter) != 0); // 0.8: Shop/Barter VBarterUI+VItemInfoUI hidden (barter_hud.h)
    set_use_icon_filter(want_parts); // 0.8: selective CHudUseIcon hiding (Lootable / Talk / Grab)
    set_crosshair_hidden((want_parts & BLSE_HUD_PART_TARGET) != 0); // 0.8: third-person HUD_targeting_emitter & sprite crosshair
    if (want_parts != applied_parts) {
        // A smaller mask: show what BLSE hid, then hide the new mask's parts again (no flicker: same frame).
        if (applied_parts & ~want_parts) show_parts();
        applied_parts = want_parts;
        hide_parts(want_parts);
    }
    static bool logged_full = false;
    static int logged_parts = 0;
    if (want && (!applied || want_full != logged_full || want_parts != logged_parts)) {
        applied = true;
        logged_full = want_full;
        logged_parts = want_parts;
        char line[200];
        if (want_full)
            sprintf_s(line, "game HUD: hidden (everything; %d part(s) switched off%s)", parts_off_count,
                      manager_global && !manager_failed ? "" : "; the HUD manager is not available");
        else
            sprintf_s(line, "game HUD: parts 0x%X hidden (%d part(s) switched off; inventory, menus and hands unaffected%s)", want_parts,
                      parts_off_count, manager_global && !manager_failed ? "" : "; the HUD manager is not available");
        logf(line);
    } else if (!want && applied) {
        applied = false;
        show_parts();
        logf("game HUD: shown again");
    }
}

void on_hud_hide_msg(LinkReader& r) {
    if (split_role() != split_screen) return;
    const bool h = r.u8() != 0;
    bool full = h;
    int parts = h ? hud_parts_full : 0;
    if (!r.at_end()) {
        full = h && r.u8() != 0;
        parts = h ? static_cast<int>(r.u32()) & hud_parts_known : 0;
    }
    if (!r.at_end()) return;
    remote_hidden = h;
    remote_full = full;
    remote_parts = parts;
    try { apply(); } catch (...) {}
}

void on_hud_hide_snapshot() {
    if (split_role() == split_world && requests.active()) send_hud_hide();
}

void on_hud_hide_drop() {
    if (split_role() != split_screen) return;
    if (remote_hidden) {
        remote_hidden = remote_full = false;
        remote_parts = 0;
        try { apply(); } catch (...) {}
    }
}

void on_level_end(const char*, const void*, std::size_t, void*) {
    clear_part_panel_cache();
    tp_target_active = false;
    tp_target_seen_at = 0;
    if (!requests.active() && !applied && !remote_hidden) return;
    const bool was = requests.active();
    requests.clear();
    if (split_role() == split_world) {
        if (was) send_hud_hide();
        return;
    }
    if (split_role() == split_screen) { remote_hidden = remote_full = false; remote_parts = 0; }
    try { apply(); } catch (...) {}
}
}

void game_hud_engine_restart() {
    hud_module = nullptr;
    hud_module_end = 0;
    manager_global = nullptr;
    manager_failed = false;
    parts_off_count = panels_hidden_count = 0;
    clear_part_panel_cache();
    suppress_module = nullptr;
    suppress_module_end = 0;
    local_player_global = nullptr;
    client_mode_global = nullptr;
    crosshair_module = nullptr;
    tp_hook_site = nullptr;
    orig_tp_target_draw = nullptr;
    tp_target_destroy = nullptr;
    tp_target_missing = sprite_crosshair_missing = false;
    sprite_crosshair_global = nullptr;
    tp_target_active = false;
    tp_target_seen_at = 0;
    crosshair_ready = false;
    use_icon_module = nullptr;
    use_icon_ready = false;
}

void init_game_hud(MessageBus& bus, DWORD thread, void (*log)(const char*)) {
    main_thread = thread;
    log_fn = log;
    requests.clear();
    remote_hidden = remote_full = false;
    remote_parts = 0;
    game_hud_engine_restart(); // client.dll may be another copy now
    if (applied || applied_parts || cvars_applied) {
        try { apply(); } catch (...) {}
    }
    if (!subscribed) {
        subscribed = true;
        bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, on_level_end, nullptr);
        split_bridge_on("hudhide", on_hud_hide_msg);
        split_bridge_snapshot(on_hud_hide_snapshot);
        split_bridge_on_drop(on_hud_hide_drop);
    }
}

bool set_game_hud_hidden(Owner owner, bool hide, std::string* why) {
    return set_game_hud_request(owner, hide ? hud_request_full : 0, why);
}

bool set_game_hud_request(Owner owner, int request, std::string* why) {
    if (GetCurrentThreadId() != main_thread) { if (why) *why = "not on the main thread"; return false; }
    if (request && !level_running()) { if (why) *why = "no level is running"; return false; }
    if (request != hud_request_full && request < 0) { if (why) *why = "invalid HUD part mask"; return false; }
    const bool changed = requests.set_request(owner, request);
    if (split_role() == split_world) {
        if (changed) send_hud_hide();
        return true;
    }
    apply();
    return true;
}

bool game_hud_hidden() { return game_hud_effective_hidden(requests, split_role() == split_screen && remote_hidden); }
bool game_hud_hidden_by(Owner owner) { return requests.of(owner); }

int game_hud_suppressed() {
    if (split_role() == split_world) return 0;
    int mask = 0;
    HMODULE client = suppress_module;
    if (!client) {
        client = GetModuleHandleW(L"client.dll");
        if (client) ensure_suppress_globals(client);
    }
    if (client) mask |= probe_hud_suppressed_raw(client, suppress_module_end);
    float hidevgui = 0.0f;
    if (cvar_get_float("v_hidevgui", hidevgui) && hidevgui != 0.0f) mask |= 8;
    return mask;
}

void* game_hud_find_part_panel(int part_flag) {
    if (split_role() == split_world || part_flag == 0) return nullptr;
    if (!find_manager() || !manager_global) return nullptr;
    __try {
        auto* manager = static_cast<unsigned char*>(*manager_global);
        if (!manager) return nullptr;
        if (manager == cached_panel_manager) {
            for (int i = 0; i < part_panel_cache_count; ++i) {
                if (part_panel_cache[i].flag == part_flag) return part_panel_cache[i].panel;
            }
        } else {
            cached_panel_manager = manager;
            part_panel_cache_count = 0;
        }
        void** node = *reinterpret_cast<void***>(manager + list_offset);
        for (int n = 0; node && n < 128; ++n) {
            void* part = node[0];
            node = static_cast<void**>(node[1]);
            if (!part_ok(part)) continue;
            void** vtable = *static_cast<void***>(part);
            const int flag = reinterpret_cast<PartFlagsFn>(vtable[4])(part, nullptr);
            if (flag == part_flag) {
                void* panel = static_cast<unsigned char*>(part) - part_panel;
                if (part_panel_cache_count < part_panel_cache_cap) {
                    part_panel_cache[part_panel_cache_count++] = {part_flag, panel};
                }
                return panel;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    return nullptr;
}

bool game_hud_tp_target(float out_pos[3]) {
    prepare_crosshair_hooks(); // the place is seen as the game draws its mark, also when nobody hides that
    if (!tp_target_active || !out_pos) return false;
    if (static_cast<DWORD>(GetTickCount() - tp_target_seen_at) > 100u) {
        tp_target_active = false;
        return false;
    }
    out_pos[0] = tp_target_pos[0];
    out_pos[1] = tp_target_pos[1];
    out_pos[2] = tp_target_pos[2];
    return true;
}

void game_hud_tick() {
    if (split_role() == split_world) return;
    if (!applied || GetCurrentThreadId() != main_thread || !level_running()) return;
    if (manager_global && !manager_failed) hide_parts(applied_parts); // some parts switch themselves on (the use icon, the stealth meter)
    if (applied_parts & hud_part_weapon_list) set_weapon_list_hidden(!cvars_applied); // hooked again after an engine restart
    if (applied_parts & hud_part_dialog) set_dialog_box_hidden(true);
    if (applied_parts & hud_part_subtitles) set_subtitles_hidden(true);
    if (applied_parts & BLSE_HUD_PART_TARGET) set_crosshair_hidden(true);
    if (applied_parts & (hud_part_use_loot | hud_part_use_talk | hud_part_use_grab)) set_use_icon_filter(applied_parts);
    sign_hud_tick();
    barter_hud_tick();
}

void game_hud_remove_owner(Owner owner) {
    discipline_list_remove_owner(owner);
    if (!requests.of(owner)) return;
    requests.remove_owner(owner);
    if (GetCurrentThreadId() == main_thread) {
        if (split_role() == split_world) {
            send_hud_hide();
            return;
        }
        try { apply(); } catch (...) {}
    }
}

// --- Python ---
namespace {
const py::Api* api = nullptr;

py::Object* m_hide_game_hud(py::Object*, py::Object* args) {
    py::Object* arg = nullptr;
    py::Object* parts = nullptr;
    if (!api->ArgParseTuple(args, "|OO:hide_game_hud", &arg, &parts)) return nullptr;
    if (!arg || arg == api->None) return api->IntFromLong(game_hud_hidden() ? 1 : 0);
    if (arg->type != api->IntType || (parts && parts != api->None && parts->type != api->IntType)) {
        api->ErrSetString(*api->ExcTypeError, "hide_game_hud(on[, parts]): 1 hides the game's HUD (with parts: only those HUD parts), 0 lets go");
        return nullptr;
    }
    int request = 0;
    if (api->IntAsLong(arg) != 0) {
        request = hud_request_full;
        if (parts && parts != api->None) {
            request = game_hud_parts_request(api->IntAsLong(parts));
            if (!request) { api->ErrSetString(*api->ExcValueError, "hide_game_hud(1, parts): parts names no known HUD part (see BLSE_HUD_PART_* in the docs)"); return nullptr; }
        }
    }
    std::string why;
    bool ok = false;
    try { ok = set_game_hud_request(python_owner, request, &why); } catch (...) {}
    if (!ok) logf("game HUD: hide_game_hud refused: " + why);
    return api->IntFromLong(ok ? 1 : 0);
}

py::Object* none() { py::incref(api->None); return api->None; }
void set_item(py::Object* d, const char* key, py::Object* v) {
    if (v) { api->DictSetItemString(d, key, v); py::decref(v); }
}

// 0.8: blse.weapon_selection() -> dict or None (weapon_select.cpp)
py::Object* m_weapon_selection(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":weapon_selection")) return nullptr;
    BLSE_WeaponSelection ws = {};
    ws.struct_size = sizeof(ws);
    bool ok = false;
    try { ok = GetCurrentThreadId() == main_thread && read_weapon_selection(ws); } catch (...) {}
    if (!ok) return none();
    py::Object* d = api->DictNew();
    py::Object* items = api->ListNew(0);
    if (!d || !items) { py::decref(d); py::decref(items); return none(); }
    for (int i = 0; i < ws.item_count; ++i) {
        py::Object* name = api->StringFromString(ws.items[i]);
        if (name) { api->ListAppend(items, name); py::decref(name); }
    }
    set_item(d, "open", api->IntFromLong(ws.open));
    set_item(d, "category", api->IntFromLong(ws.category));
    set_item(d, "index", api->IntFromLong(ws.index));
    set_item(d, "highlighted", api->IntFromLong(ws.highlighted));
    set_item(d, "items", items);
    set_item(d, "active", api->StringFromString(ws.active));
    set_item(d, "clip", api->IntFromLong(ws.clip));
    set_item(d, "clip_size", api->IntFromLong(ws.clip_size));
    set_item(d, "reserve", api->IntFromLong(ws.reserve));
    return d;
}

// 0.8: blse.selected_discipline() -> (name, level) or None
py::Object* m_selected_discipline(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":selected_discipline")) return nullptr;
    char name[64] = {};
    int level = 0;
    bool ok = false;
    try { ok = GetCurrentThreadId() == main_thread && read_selected_discipline(name, sizeof(name), level); } catch (...) {}
    if (!ok) return none();
    return api->BuildValue("(si)", name, level);
}

// 0.8.6+: blse.discipline_list() -> dict or None
py::Object* m_discipline_list(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":discipline_list")) return nullptr;
    BLSE_DisciplineList dl = {};
    dl.struct_size = sizeof(dl);
    bool ok = false;
    try { ok = GetCurrentThreadId() == main_thread && read_discipline_list(dl); } catch (...) {}
    if (!ok) return none();
    py::Object* d = api->DictNew();
    py::Object* entries = api->ListNew(0);
    if (!d || !entries) { py::decref(d); py::decref(entries); return none(); }
    for (int i = 0; i < dl.count; ++i) {
        const auto& e = dl.entries[i];
        py::Object* row = api->BuildValue("(siiii)", e.name, e.level, e.usable, e.selected, e.stat_id);
        if (row) { api->ListAppend(entries, row); py::decref(row); }
    }
    set_item(d, "open", api->IntFromLong(dl.open));
    set_item(d, "highlighted", api->IntFromLong(dl.highlighted));
    set_item(d, "entries", entries);
    return d;
}

// 0.8.6+: blse.hide_discipline_list([on]) -> 1 or 0
py::Object* m_hide_discipline_list(py::Object*, py::Object* args) {
    py::Object* arg = nullptr;
    if (!api->ArgParseTuple(args, "|O:hide_discipline_list", &arg)) return nullptr;
    if (!arg || arg == api->None) return api->IntFromLong(discipline_list_hidden() ? 1 : 0);
    if (arg->type != api->IntType) {
        api->ErrSetString(*api->ExcTypeError, "hide_discipline_list([on]): 1 hides the game's Available Disciplines list, 0 lets go");
        return nullptr;
    }
    bool ok = false;
    try { ok = GetCurrentThreadId() == main_thread && set_discipline_list_hidden(python_owner, api->IntAsLong(arg) != 0); } catch (...) {}
    return api->IntFromLong(ok ? 1 : 0);
}

// 0.8.6+: blse.camera_turn(delta_yaw, delta_pitch) -> 1 or 0
py::Object* m_camera_turn(py::Object*, py::Object* args) {
    double yaw = 0.0, pitch = 0.0;
    if (!api->ArgParseTuple(args, "dd:camera_turn", &yaw, &pitch)) return nullptr;
    bool ok = false;
    try { ok = GetCurrentThreadId() == main_thread && camera_turn(static_cast<float>(yaw), static_cast<float>(pitch)); } catch (...) {}
    return api->IntFromLong(ok ? 1 : 0);
}

// 0.8: blse.dialog_state() -> dict or None, blse.dialog_pick(index) -> 1 or 0 (dialog_hud.cpp)
py::Object* m_dialog_state(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":dialog_state")) return nullptr;
    auto ds = std::make_unique<BLSE_DialogState>();
    std::memset(ds.get(), 0, sizeof(BLSE_DialogState));
    ds->struct_size = sizeof(BLSE_DialogState);
    bool ok = false;
    try { ok = GetCurrentThreadId() == main_thread && read_dialog_state(*ds); } catch (...) {}
    if (!ok) return none();
    py::Object* d = api->DictNew();
    py::Object* replies = api->ListNew(0);
    if (!d || !replies) { py::decref(d); py::decref(replies); return none(); }
    for (int i = 0; i < ds->reply_count; ++i) {
        py::Object* r = api->BuildValue("(sii)", ds->replies[i], ds->reply_kind[i], ds->reply_level[i]);
        if (r) { api->ListAppend(replies, r); py::decref(r); }
    }
    set_item(d, "active", api->IntFromLong(ds->active));
    set_item(d, "npc_text", api->StringFromString(ds->npc_text));
    set_item(d, "replies", replies);
    set_item(d, "replies_shown", api->IntFromLong(ds->replies_shown));
    set_item(d, "picked_shown", api->IntFromLong(ds->picked_shown));
    set_item(d, "picked", api->IntFromLong(ds->picked));
    set_item(d, "picked_text", api->StringFromString(ds->picked_text));
    set_item(d, "picked_kind", api->IntFromLong(ds->picked_kind));
    set_item(d, "picked_level", api->IntFromLong(ds->picked_level));
    set_item(d, "history_shown", api->IntFromLong(ds->history_shown));
    set_item(d, "malkavian", api->IntFromLong(ds->malkavian));
    set_item(d, "serial", api->IntFromLong(static_cast<long>(ds->serial & 0x7FFFFFFF)));
    return d;
}

py::Object* m_dialog_pick(py::Object*, py::Object* args) {
    int index = -1;
    if (!api->ArgParseTuple(args, "i:dialog_pick", &index)) return nullptr;
    bool ok = false;
    try { ok = GetCurrentThreadId() == main_thread && pick_dialog_reply(index); } catch (...) {}
    return api->IntFromLong(ok ? 1 : 0);
}

// 0.8: blse.menu_backdrop(screen, image) -> 1 or 0, blse.loading_progress() -> int (screen_backdrop.cpp)
py::Object* m_menu_backdrop(py::Object*, py::Object* args) {
    const char* screen = nullptr;
    const char* image = nullptr;
    if (!api->ArgParseTuple(args, "sz:menu_backdrop", &screen, &image)) return nullptr;
    bool ok = false;
    std::string why;
    // Python runs on the main thread; scripts run before init_game_hud records it, which is when a
    // menu backdrop is usually set.
    try { ok = set_menu_backdrop(python_owner, screen, image, &why); } catch (...) {}
    if (!ok && !why.empty()) logf("menu_backdrop refused: " + why);
    return api->IntFromLong(ok ? 1 : 0);
}

py::Object* m_loading_progress(py::Object*, py::Object* args) {
    if (!api->ArgParseTuple(args, ":loading_progress")) return nullptr;
    int v = -1;
    try { v = loading_progress(); } catch (...) {}
    return api->IntFromLong(v);
}

py::MethodDef methods[] = {
    {"hide_game_hud", m_hide_game_hud, py::meth_varargs, "hide_game_hud([on[, parts]]) -> with on: 1 or 0. 1 hides the game's own HUD (health, blood, Disciplines, use icon, subtitles; not BLSE's overlay) until hide_game_hud(0) or the level ends; it comes back when no mod asks any more. With parts (a mask of HUD part flags): only those parts hide, and the inventory, menus, weapon selection and first-person hands keep working (for HUD replacements). Without: 1 if some mod has it hidden."},
    {"weapon_selection", m_weapon_selection, py::meth_varargs, "weapon_selection() -> dict or None. The game's weapon selection list: open (1 while it is up), category (0 Disciplines, 1 melee, 2 ranged, 3 thrown, 4 armor, 7 maintenance), index (the highlighted Discipline row), items (the classnames of the weapons the list shows, categories 1-6) highlighted (the row of items the game has highlighted, -1 none), and the weapon in hand: active (classname), clip, clip_size and reserve (-1 if it uses no ammunition). None without a level or when unavailable. Hide the game's list with hide_game_hud(1, 0x400000)."},
    {"selected_discipline", m_selected_discipline, py::meth_varargs, "selected_discipline() -> (name, level) or None. The Discipline the player has selected (stats.txt name in lower case, '' none) and the level chosen for it. None without a level or when unavailable."},
    {"discipline_list", m_discipline_list, py::meth_varargs, "discipline_list() -> dict or None. The game's Available Disciplines list (slot1 / category 0): open (1 while up), highlighted (row index, -1 none), entries (list of (name, level, usable, selected, stat_id)). None without a level or when unavailable."},
    {"hide_discipline_list", m_hide_discipline_list, py::meth_varargs, "hide_discipline_list([on]) -> 1 or 0. 1 hides the game's Available Disciplines list (slot1) while keeping selection working; 0 restores it. Without an argument: 1 if hidden."},
    {"camera_turn", m_camera_turn, py::meth_varargs, "camera_turn(delta_yaw, delta_pitch) -> 1 or 0. Turns the player's view angles by the given degrees (positive yaw turns left, positive pitch looks down; pitch clamped to [-89, 89])."},
    {"dialog_state", m_dialog_state, py::meth_varargs, "dialog_state() -> dict or None. The game's dialogue box: active (1 during a conversation), npc_text, replies (a list of (text, kind, level): kind 0 plain, 1 Persuasion, 2 Intimidation, 3 Seduction, 4 Dominate, 5 Dementation, 6 another skill check; level the skill level it needs, 0 none), replies_shown, picked_shown with picked, picked_text, picked_kind and picked_level (the reply the player picked, shown while the NPC answers), history_shown, malkavian, serial (changes when any of it does). None without a level or when unavailable. Hide the game's box with hide_game_hud(1, 0x100)."},
    {"dialog_pick", m_dialog_pick, py::meth_varargs, "dialog_pick(index) -> 1 or 0. Picks reply index (0-3) of the game's dialogue box, as keys 1-4 do (while the picked reply is shown: skips the NPC's line). 0 if no conversation runs or unavailable."},
    {"menu_backdrop", m_menu_backdrop, py::meth_varargs, "menu_backdrop(screen, image) -> 1 or 0. Shows an image file (as for hud_sprite, e.g. 'materials/mymod/menu.jpg') instead of the picture of screen 'game_menu' (the main menu and Esc menu: the game's 3D scene and title) or 'loading' (the loading screen's art, tip box and bar). The screen's buttons and the dialogs opened over it still show on top. None or '' removes it."},
    {"loading_progress", m_loading_progress, py::meth_varargs, "loading_progress() -> int. The engine's loading progress in percent (0 when nothing loads), -1 if unavailable."},
    {nullptr, nullptr, 0, nullptr},
};
}

void install_game_hud_python(const py::Api& a, void (*logf_)(const char*)) {
    api = &a;
    game_hud_remove_owner(python_owner); // the previous Python start's request
    menu_backdrop_remove_owner(python_owner);
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf_) logf_("game HUD: the blse module is missing; hide_game_hud is not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf_) logf_((std::string("game HUD: ") + m->name + " could not be added").c_str()); }
        py::decref(fn);
    }
}
}
