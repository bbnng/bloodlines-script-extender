// Front-end screens: see screen_backdrop.h.
#include "screen_backdrop.h"
#include "blse_api.h"
#include "draw_callbacks.h"
#include "game_events.h"
#include "hud_d3d9.h"
#include "hud_overlay.h"
#include "inline_hook.h"
#include "menus.h"
#include "patch_registry.h"
#include "python_module.h"
#include "split_bridge.h"
#include "split_link.h"
#include <windows.h>
#include <intrin.h>
#include <d3d9.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
namespace blse {

void backdrop_cover_uv(int iw, int ih, int sw, int sh, float& u0, float& v0, float& u1, float& v1) {
    u0 = v0 = 0.0f;
    u1 = v1 = 1.0f;
    if (iw <= 0 || ih <= 0 || sw <= 0 || sh <= 0) return;
    const float ia = static_cast<float>(iw) / static_cast<float>(ih);
    const float sa = static_cast<float>(sw) / static_cast<float>(sh);
    if (ia > sa) { // wider than the screen: crop the sides
        const float f = sa / ia;
        u0 = (1.0f - f) * 0.5f;
        u1 = u0 + f;
    } else if (ia < sa) { // taller: crop top and bottom
        const float f = ia / sa;
        v0 = (1.0f - f) * 0.5f;
        v1 = v0 + f;
    }
}

int backdrop_screen_index(const char* screen) {
    if (!screen) return -1;
    if (!std::strcmp(screen, "game_menu")) return 0;
    if (!std::strcmp(screen, "loading")) return 1;
    if (!std::strcmp(screen, "character")) return 2;           // 0.8: the character sheet (also creation)
    if (!std::strcmp(screen, "character_creation")) return 3;  // 0.8: the creation questionnaire
    return -1;
}

namespace {
void (*log_fn)(const char*) = nullptr;
void logf(const char* line) { if (log_fn) log_fn(line); }

struct Backdrop { Owner owner; int screen; std::string image; };
std::vector<Backdrop>& backdrops() { static std::vector<Backdrop> v; return v; }

constexpr int screen_count = 4;
const char* const screen_names[screen_count] = {"game_menu", "loading", "character", "character_creation"};
const char* const screen_classes[screen_count] = {"CVMainMenu", "CLoadingDiscPanel", "CharEditPanel", "VCharWizardUI"};
// The first bytes of each Paint (whole instructions, no relative addresses).
const unsigned char paint_menu_code[5] = {0x56, 0x8B, 0xF1, 0x8B, 0x06};                  // push esi; mov esi,ecx; mov eax,[esi]
const unsigned char paint_loading_code[7] = {0x83, 0xEC, 0x2C, 0x8D, 0x44, 0x24, 0x0C};    // sub esp,2Ch; lea eax,[esp+0Ch]
// CharEditPanel's panel part is its second base (offset 16); its Paint (0x10172B50: push esi; mov esi,ecx;
// mov eax,[esi]) only shows one of its two fog pictures (CFogBkgnd / CFogBkgnd2) each frame, by page.
// VCharWizardUI's (0x101ACF10: sub esp,24h; push esi; mov esi,ecx).
const unsigned char paint_sheet_code[5] = {0x56, 0x8B, 0xF1, 0x8B, 0x06};
const unsigned char paint_wizard_code[6] = {0x83, 0xEC, 0x24, 0x56, 0x8B, 0xF1};
const unsigned char* const paint_code[screen_count] = {paint_menu_code, paint_loading_code, paint_sheet_code, paint_wizard_code};
const std::size_t paint_size[screen_count] = {sizeof(paint_menu_code), sizeof(paint_loading_code), sizeof(paint_sheet_code),
                                              sizeof(paint_wizard_code)};
constexpr int slot_paint_bg = 97;
constexpr int slot_paint = 98;
constexpr std::size_t loading_alpha = 0x88;

typedef void(__fastcall* PaintFn)(void*, void*);
typedef bool(__fastcall* MenuIsVisibleFn)(void*, void*);
typedef void(__fastcall* LoadCmdFn)(void*, void*, const char*);
InlineHook hooks[screen_count];
HMODULE hooked_in[screen_count] = {};
bool reported[screen_count] = {};

// 0.8: transparent pause-menu backdrop hooks (client.dll)
InlineHook menu_visible_hook;
InlineHook menu_smoke_hook;
PaintFn orig_paint_bg = nullptr;
HMODULE transparent_hooked_in = nullptr;
void* render_view_ret_addr = nullptr;

// 0.8: transition deferral (CLoadGameDialog::OnCommand("Load") in GameUI.dll)
std::vector<Owner>& defer_owners() { static std::vector<Owner> v; return v; }
InlineHook load_cmd_hook;
HMODULE load_cmd_hooked_in = nullptr;
bool load_cmd_reported = false;
void* pending_load_dialog = nullptr;
ULONGLONG pending_load_since = 0;
bool committing_load = false;

const Backdrop* current(int screen) {
    const auto& v = backdrops();
    for (std::size_t i = v.size(); i-- > 0;) if (v[i].screen == screen) return &v[i];
    return nullptr;
}

bool is_transparent_game_menu() {
    const Backdrop* b = current(0);
    return b && b->image == "transparent" && level_running();
}

int read_alpha(const void* self) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(self) + loading_alpha); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 255; }
}

// Skips CVMainMenu's 2-second fade-out (127.5/s at +0x2D8/+0x2DC) when a mod owns game_menu,
// so Esc unpause, Continue, Reload, New Game, Main Menu, and Quit dispatch immediately.
void snap_menu_fade_out(void* self) {
    __try {
        auto* base = static_cast<unsigned char*>(self);
        float* alpha = reinterpret_cast<float*>(base + 0x2D8);
        const float target = *reinterpret_cast<const float*>(base + 0x2DC);
        float* btn_alpha = reinterpret_cast<float*>(base + 0x2E0);
        if (target <= 0.0f && *alpha > 0.0f) {
            *alpha = 0.0f;
            *btn_alpha = 0.0f;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void* swap_menu_image_ptr(void* self, void* replacement) {
    __try {
        auto** slot = reinterpret_cast<void**>(static_cast<unsigned char*>(self) + 0x300);
        void* prev = *slot;
        *slot = replacement;
        return prev;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool read_u32_safe(const void* p, std::uint32_t& out) {
    __try { std::memcpy(&out, p, 4); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

const void* read_ptr_safe(const void* p) {
    __try { return *static_cast<const void* const*>(p); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool is_str_at(const void* p, const char* expected) {
    if (!p || !expected) return false;
    __try {
        const std::size_t n = std::strlen(expected);
        return std::memcmp(p, expected, n + 1) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool load_dialog_has_selection(void* self) {
    __try {
        void* list = *reinterpret_cast<void**>(static_cast<unsigned char*>(self) + 0xE4);
        if (!list) return false;
        void* const* vt = *static_cast<void* const* const*>(list);
        typedef int(__fastcall* GetSelFn)(void*, void*, int);
        auto get_sel = reinterpret_cast<GetSelFn>(vt[0x214 / 4]);
        return get_sel(list, nullptr, 0) >= 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool __fastcall hook_menu_is_visible(void* self, void* edx) {
    if (is_transparent_game_menu() && render_view_ret_addr && _ReturnAddress() == render_view_ret_addr) {
        return false;
    }
    return reinterpret_cast<MenuIsVisibleFn>(menu_visible_hook.original())(self, edx);
}

void __fastcall hook_menu_paint_bg(void* self, void* edx) {
    if (is_transparent_game_menu()) return;
    if (orig_paint_bg) orig_paint_bg(self, edx);
}

void __fastcall hook_menu_smoke(void* self, void* edx) {
    if (is_transparent_game_menu()) return;
    reinterpret_cast<PaintFn>(menu_smoke_hook.original())(self, edx);
}

void __fastcall hook_load_dialog_command(void* self, void* edx, const char* command) {
    if (command && _stricmp(command, "Load") == 0 && !committing_load && transition_defer_active() &&
        on_menu_thread() && menu_bus() && menu_bus()->subscriber_count(BLSE_MSG_TRANSITION_REQUEST)) {
        if (load_dialog_has_selection(self)) {
            if (pending_load_dialog == self) return; // debounce while fade-in is playing
            pending_load_dialog = self;
            pending_load_since = GetTickCount64();
            try {
                const char payload[] = "load_game";
                menu_bus()->publish(BLSE_MSG_TRANSITION_REQUEST, payload, sizeof(payload) - 1);
                return;
            } catch (...) {
                pending_load_dialog = nullptr;
            }
        }
    }
    reinterpret_cast<LoadCmdFn>(load_cmd_hook.original())(self, edx, command);
}

bool commit_pending_load_dialog() {
    if (!pending_load_dialog || !load_cmd_hook.in_place()) {
        pending_load_dialog = nullptr;
        return false;
    }
    void* dlg = pending_load_dialog;
    pending_load_dialog = nullptr;
    if (open_screen_object("load_game") != dlg) return false;
    committing_load = true;
    try {
        reinterpret_cast<LoadCmdFn>(load_cmd_hook.original())(dlg, nullptr, "Load");
    } catch (...) {}
    committing_load = false;
    return true;
}

// Draws the screen's backdrop in place of its own painting. False: nothing drawn (the game paints).
bool draw_backdrop(int screen, void* self) {
    const Backdrop* b = current(screen);
    if (!b) return false;
    void* device = d3d9_device();
    if (!device) return false;
    int sw = 0, sh = 0;
    if (!hud_overlay().screen_size(sw, sh)) {
        D3DVIEWPORT9 vp = {};
        if (FAILED(static_cast<IDirect3DDevice9*>(device)->GetViewport(&vp))) return false;
        sw = static_cast<int>(vp.Width);
        sh = static_cast<int>(vp.Height);
    }
    int iw = 0, ih = 0;
    if (!hud_image_file_size(b->image.c_str(), iw, ih)) return false;
    int opacity = 255;
    if (screen == 1) {
        opacity = read_alpha(self);
        if (opacity < 0) opacity = 0;
        if (opacity > 255) opacity = 255;
    }
    HudD3D9Pass pass;
    if (!hud_d3d9_begin(device, sw, sh, pass)) return false;
    HudElement e;
    e.kind = HudKind::sprite;
    e.path = b->image;
    e.x = e.y = 0.0f;
    e.w = e.h = 1.0f;
    e.color = 0xFFFFFFFFu;
    backdrop_cover_uv(iw, ih, sw, sh, e.u0, e.v0, e.u1, e.v1);
    const bool ok = hud_d3d9_draw_element(pass, e, opacity);
    hud_d3d9_end(pass);
    return ok;
}

// The screen's own paint always runs first and is then covered. It is more than drawing: the game
// menu's runs a pressed button's action once its buttons have faded out (CVMainMenu paint calls the
// action with the pressed button's id at +0x2E8; skipped, New Game / Load / Quit ... never happen and
// the menu ignores every later press), and the loading screen's puts the tip's text into its TxtHelp
// child, which a mod reads with menu_panels.
template <int Screen>
void __fastcall hook_paint(void* self, void* edx) {
    // Once a modded loading screen enters its post-load fade-out, skip painting the fading
    // loading disc/picture so the mod's own reveal transition uncovers the live 3D world cleanly.
    if (Screen == 1 && current(1) && is_loading_fading()) return;
    if (Screen == 0 && current(0)) {
        snap_menu_fade_out(self);
        if (is_transparent_game_menu()) {
            void* saved_img = swap_menu_image_ptr(self, nullptr);
            reinterpret_cast<PaintFn>(hooks[0].original())(self, edx);
            swap_menu_image_ptr(self, saved_img);
            return;
        }
    }
    reinterpret_cast<PaintFn>(hooks[Screen].original())(self, edx);
    const Backdrop* b = current(Screen);
    if (!b || (Screen == 0 && b->image == "transparent")) return;
    try { draw_backdrop(Screen, self); } catch (...) {}
}
void* const detours[screen_count] = {reinterpret_cast<void*>(&hook_paint<0>), reinterpret_cast<void*>(&hook_paint<1>),
                                     reinterpret_cast<void*>(&hook_paint<2>), reinterpret_cast<void*>(&hook_paint<3>)};


bool in_module(HMODULE m, const void* p) {
    if (!m || !p) return false;
    __try {
        auto* base = reinterpret_cast<const unsigned char*>(m);
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const auto at = reinterpret_cast<std::uintptr_t>(p), lo = reinterpret_cast<std::uintptr_t>(base);
        return at >= lo && at < lo + nt->OptionalHeader.SizeOfImage;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* vtable_slot_of(const void* object, int slot) {
    __try { return (*static_cast<void* const* const*>(object))[slot]; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void** vtable_slot_addr(const void* object, int slot) {
    __try { return (*static_cast<void** const*>(object)) + slot; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool code_is(const void* code, const unsigned char* expected, std::size_t n) {
    __try { return std::memcmp(code, expected, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool swap_vtable_slot(void** slot, void* replacement, void** original, const char* label) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    *original = InterlockedExchangePointer(slot, replacement);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), old, &ignored);
    claim_internal_patch(slot, sizeof(void*), PatchKind::pointer, label, original);
    return true;
}

void install_transparent_hooks(HMODULE client, void* menu_object) {
    if (!client || !menu_object) return;
    if (transparent_hooked_in == client && menu_visible_hook.in_place() && menu_smoke_hook.in_place() &&
        vtable_slot_of(menu_object, slot_paint_bg) == reinterpret_cast<void*>(&hook_menu_paint_bg))
        return;
    auto* base = reinterpret_cast<unsigned char*>(client);

    // 1. CVMainMenuInterface::IsVisible (+0x655F0) and CViewRender::RenderView call site (+0x19DC2A)
    const unsigned char mov_ecx[2] = {0x8B, 0x0D};
    const unsigned char rv_tail[11] = {0x85, 0xC9, 0x74, 0x0D, 0x8B, 0x01, 0xFF, 0x50, 0x18, 0x84, 0xC0};
    const unsigned char vis_tail[7] = {0x85, 0xC9, 0x75, 0x03, 0x32, 0xC0, 0xC3};
    unsigned char* rv = base + 0x19DC2A;
    unsigned char* vis = base + 0x655F0;
    std::uint32_t rv_sym = 0, vis_sym = 0;
    const bool rv_ok = in_module(client, rv) && code_is(rv, mov_ecx, 2) &&
                       read_u32_safe(rv + 2, rv_sym) && rv_sym == reinterpret_cast<std::uintptr_t>(base + 0x288318) &&
                       code_is(rv + 6, rv_tail, sizeof(rv_tail));
    const bool vis_ok = in_module(client, vis) && code_is(vis, mov_ecx, 2) &&
                        read_u32_safe(vis + 2, vis_sym) && vis_sym == reinterpret_cast<std::uintptr_t>(base + 0x3EF0B4) &&
                        code_is(vis + 6, vis_tail, sizeof(vis_tail));
    if (rv_ok && vis_ok) {
        unsigned char expected6[6] = {0x8B, 0x0D, 0, 0, 0, 0};
        std::memcpy(expected6 + 2, &vis_sym, 4);
        const HookResult r = menu_visible_hook.install(vis, expected6, 6, reinterpret_cast<void*>(&hook_menu_is_visible),
                                                       internal_owner, "BLSE: transparent pause menu view");
        if (r == HookResult::installed || r == HookResult::already_installed) {
            render_view_ret_addr = base + 0x19DC39;
        }
    }

    // 2. CVMainMenu::PaintBackground (vtable slot 97, +0x65C40)
    void** bg_slot = vtable_slot_addr(menu_object, slot_paint_bg);
    void* bg_fn = vtable_slot_of(menu_object, slot_paint_bg);
    const unsigned char bg_code[15] = {0x56, 0x8B, 0xF1, 0xE8, 0x88, 0x6C, 0x14, 0x00, 0x8B, 0x10, 0x68, 0xFF, 0x00, 0x00, 0x00};
    if (bg_slot && bg_fn && bg_fn != reinterpret_cast<void*>(&hook_menu_paint_bg) &&
        in_module(client, bg_fn) && code_is(bg_fn, bg_code, sizeof(bg_code))) {
        void* old = nullptr;
        if (swap_vtable_slot(bg_slot, reinterpret_cast<void*>(&hook_menu_paint_bg), &old, "BLSE: transparent pause menu bg")) {
            orig_paint_bg = reinterpret_cast<PaintFn>(old);
        }
    }

    // 3. CVMainMenu 3D smoke scene (+0x66AF0)
    unsigned char* smoke = base + 0x66AF0;
    const unsigned char smoke_check[9] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 0x70};
    if (in_module(client, smoke) && code_is(smoke, smoke_check, sizeof(smoke_check))) {
        menu_smoke_hook.install(smoke, smoke_check, 6, reinterpret_cast<void*>(&hook_menu_smoke),
                                internal_owner, "BLSE: transparent pause menu scene");
    }

    if (menu_visible_hook.in_place() && menu_smoke_hook.in_place()) {
        transparent_hooked_in = client;
        logf("menu backdrop: transparent pause menu hooks active");
    }
}

void install_load_dialog_hook() {
    // Cached per engine start (screen_backdrop_engine_restart clears load_cmd_hooked_in).
    if (load_cmd_hooked_in) return;
    HMODULE gameui = GetModuleHandleW(L"GameUI.dll");
    if (!gameui) return;
    if (load_cmd_hook.original() && load_cmd_hook.in_place()) { load_cmd_hooked_in = gameui; return; }
    auto* fn = reinterpret_cast<unsigned char*>(gameui) + 0x13E20;
    const unsigned char head[16] = {0x81, 0xEC, 0x00, 0x01, 0x00, 0x00, 0x56, 0x57, 0x8B, 0xBC, 0x24, 0x0C, 0x01, 0x00, 0x00, 0x68};
    const unsigned char mid[3] = {0x57, 0x8B, 0xF1};
    const unsigned char tail[17] = {0x83, 0xC4, 0x08, 0x85, 0xC0, 0x0F, 0x85, 0xBB, 0x00, 0x00, 0x00, 0x8B, 0x8E, 0xE4, 0x00, 0x00, 0x00};
    if (!in_module(gameui, fn) || !code_is(fn, head, sizeof(head)) || !is_str_at(read_ptr_safe(fn + 0x10), "Load") ||
        !code_is(fn + 0x14, mid, sizeof(mid)) || !code_is(fn + 0x1C, tail, sizeof(tail))) {
        if (!load_cmd_reported) {
            load_cmd_reported = true;
            logf("transition defer: GameUI.dll CLoadGameDialog::OnCommand differs (Load Game transitions will not defer)");
        }
        return;
    }
    const HookResult r = load_cmd_hook.install(fn, head, 6, reinterpret_cast<void*>(&hook_load_dialog_command),
                                               internal_owner, "BLSE: load game transition defer");
    if (r == HookResult::installed || r == HookResult::already_installed) {
        load_cmd_hooked_in = gameui;
        logf("transition defer: GameUI.dll CLoadGameDialog::OnCommand hooked");
    }
}

void install(int screen) {
    // Fast path: once hooked in the current client.dll (cleared on screen_backdrop_engine_restart),
    // skip GetModuleHandleW and SEH checks on every painted frame.
    if (hooked_in[screen] && (screen != 0 || transparent_hooked_in == hooked_in[screen])) return;
    void* object = open_screen_object(screen_names[screen]);
    if (!object) return;
    HMODULE client = GetModuleHandleW(L"client.dll");
    if (!client) return;
    if (screen == 0 && rtti_class_name(object) == screen_classes[0]) {
        install_transparent_hooks(client, object);
    }
    if (hooks[screen].original() && hooked_in[screen] == client) return;
    if (hooks[screen].original() && hooks[screen].in_place()) { hooked_in[screen] = client; return; }
    if (rtti_class_name(object) != screen_classes[screen]) return;
    void* paint = vtable_slot_of(object, slot_paint);
    if (!in_module(client, paint) || !code_is(paint, paint_code[screen], paint_size[screen])) {
        if (!reported[screen]) {
            reported[screen] = true;
            char line[200];
            sprintf_s(line, "menu backdrop: %s's paint is not the analyzed one (another client.dll?): its backdrop is not shown", screen_names[screen]);
            logf(line);
        }
        return;
    }
    static const char* const owners[screen_count] = {"BLSE: game menu backdrop", "BLSE: loading screen backdrop", "BLSE: character sheet backdrop",
                                                     "BLSE: character creation backdrop"};
    const HookResult r = hooks[screen].install(paint, paint_code[screen], paint_size[screen], detours[screen], internal_owner, owners[screen]);
    if (r == HookResult::installed || r == HookResult::already_installed) {
        hooked_in[screen] = client;
        char line[160];
        sprintf_s(line, "menu backdrop: %s's picture can be replaced now", screen_names[screen]);
        logf(line);
    }
    else if (!reported[screen]) {
        reported[screen] = true;
        char line[200];
        sprintf_s(line, "menu backdrop: %s's paint could not be hooked (%s): its backdrop is not shown", screen_names[screen], describe(r));
        logf(line);
    }
}

typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
typedef int(__fastcall* ProgressFn)(void*, void*);
const unsigned char progress_code[1] = {0xA0};        // mov al,[loading] (its address follows)
const unsigned char progress_test[2] = {0x84, 0xC0};  // test al,al
void* progress_engine_client = nullptr;
HMODULE progress_engine_module = nullptr;
bool progress_checked = false;
bool backdrop_split_wired = false;
bool world_loading_watch_wanted = false;
bool world_loading_watch_sent = false;
bool screen_loading_watch = false;
int mirrored_loading_progress = -1;
int last_sent_loading_progress = -2;

enum : std::uint8_t {
    backdrop_op_set = 1,
    backdrop_op_clear = 2,
    backdrop_op_progress = 3,
    backdrop_op_progress_watch = 4,
};

void send_backdrop_set(int screen_index, const char* image) {
    if (split_role() != split_world || !split_linked() || screen_index < 0 || screen_index >= screen_count) return;
    LinkWriter w;
    w.u8(backdrop_op_set);
    w.str(screen_names[screen_index]);
    w.str(image ? image : "");
    split_bridge_send("backdrop", w);
}
}

void init_screen_backdrop(void (*log)(const char*)) {
    log_fn = log;
    init_screen_backdrop_split();
    pending_load_dialog = nullptr;
    pending_load_since = 0;
    committing_load = false;
    load_cmd_reported = false;
    for (bool& r : reported) r = false;
    progress_engine_client = nullptr;
    progress_engine_module = nullptr;
    progress_checked = false;
}

bool set_menu_backdrop(Owner owner, const char* screen, const char* image, std::string* why) {
    if (owner != python_owner &&
        split_refuse_window_feature("menu_backdrop", "this is the world process of the split; menus live in the game window's process")) {
        if (why) *why = "world process of the split";
        return false;
    }
    const int index = backdrop_screen_index(screen);
    if (index < 0) { if (why) *why = "unknown screen (game_menu, loading, character or character_creation)"; return false; }
    auto& v = backdrops();
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (v[i].owner == owner && v[i].screen == index) { v.erase(v.begin() + static_cast<std::ptrdiff_t>(i)); break; }
    }
    if (image && *image) {
        if (std::strlen(image) > 260) { if (why) *why = "image path too long"; return false; }
        v.push_back({owner, index, image});
        if (split_role() != split_world) {
            try { install(index); } catch (...) {}
        }
    }
    if (split_role() == split_world && owner == python_owner) send_backdrop_set(index, image);
    return true;
}

void menu_backdrop_remove_owner(Owner owner) {
    auto& v = backdrops();
    bool had = false;
    for (std::size_t i = v.size(); i-- > 0;)
        if (v[i].owner == owner) { v.erase(v.begin() + static_cast<std::ptrdiff_t>(i)); had = true; }
    if (had && split_role() == split_world && owner == python_owner && split_linked()) {
        LinkWriter w;
        w.u8(backdrop_op_clear);
        split_bridge_send("backdrop", w);
    }
}

void screen_backdrop_tick() {
    if (!on_menu_thread()) return;
    if (!backdrops().empty()) {
        for (int s = 0; s < screen_count; ++s) if (current(s)) install(s);
    }
    if (split_role() == split_screen && split_linked()) {
        const int p = loading_progress();
        if (p != last_sent_loading_progress) {
            LinkWriter w;
            w.u8(backdrop_op_progress);
            w.i32(p);
            if (split_bridge_send("backdrop", w)) last_sent_loading_progress = p;
        }
    }
    if (transition_defer_active()) install_load_dialog_hook();
    if (pending_load_dialog) {
        if (open_screen_object("load_game") != pending_load_dialog) {
            pending_load_dialog = nullptr;
        } else if (GetTickCount64() - pending_load_since >= 2500) {
            commit_pending_load_dialog();
        }
    }
}

void transition_defer_set(Owner owner, bool enabled) {
    auto& v = defer_owners();
    for (std::size_t i = v.size(); i-- > 0;) if (v[i] == owner) v.erase(v.begin() + static_cast<std::ptrdiff_t>(i));
    if (enabled) {
        v.push_back(owner);
        if (on_menu_thread()) { try { install_load_dialog_hook(); } catch (...) {} }
    } else if (v.empty()) {
        // If no plugin defers transitions anymore, release any pending transition immediately.
        transition_commit();
    }
}

void transition_defer_remove_owner(Owner owner) {
    transition_defer_set(owner, false);
}

bool transition_defer_active() {
    return !defer_owners().empty();
}

bool transition_commit() {
    const bool a = commit_pending_load_dialog();
    const bool b = commit_pending_change_level();
    return a || b;
}

namespace {
int world_loading_progress() {
    if (!split_linked()) return -1;
    world_loading_watch_wanted = true;
    if (!world_loading_watch_sent) {
        LinkWriter w;
        w.u8(backdrop_op_progress_watch);
        if (split_bridge_send("backdrop", w)) world_loading_watch_sent = true;
    }
    return mirrored_loading_progress;
}
}

int loading_progress() {
    if (split_role() == split_world) return world_loading_progress();
    // The game's flag is off while its loading screen fades out and also when nothing loads at all.
    if (is_loading_fading()) return screen_open([](const char* n) { return std::strcmp(n, "loading") == 0; }) ? -1 : 0;
    // Cached per engine start (screen_backdrop_engine_restart / init_screen_backdrop clear progress_checked).
    if (!progress_checked) {
        HMODULE engine = GetModuleHandleW(L"engine.dll");
        if (!engine) return -1;
        progress_engine_module = engine;
        progress_engine_client = nullptr;
        progress_checked = true;
        auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(engine, "CreateInterface"));
        void* ec = create ? create("VEngineClient006", nullptr) : nullptr;
        if (ec) {
            void* slot = nullptr;
            __try { slot = (*static_cast<void* const* const*>(ec))[59]; } __except (EXCEPTION_EXECUTE_HANDLER) { slot = nullptr; }
            // CEngineClient slot 59: `mov al,[loading]; test al,al; ...` (0x2001AA20)
            if (slot && in_module(engine, slot) && code_is(slot, progress_code, 1) &&
                code_is(static_cast<const unsigned char*>(slot) + 5, progress_test, 2)) progress_engine_client = ec;
            else logf("loading progress: the engine's progress function is not the analyzed one: loading_progress is unavailable");
        }
    }
    if (!progress_engine_client) return -1;
    int v = -1;
    __try {
        void* slot = (*static_cast<void* const* const*>(progress_engine_client))[59];
        v = reinterpret_cast<ProgressFn>(slot)(progress_engine_client, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) { v = -1; }
    if (v > 100) v = 100;
    return v;
}

namespace {
void send_backdrop_snapshot(bool clear_first) {
    if (split_role() != split_world || !split_linked()) return;
    if (clear_first) {
        LinkWriter wc;
        wc.u8(backdrop_op_clear);
        split_bridge_send("backdrop", wc);
    }
    for (const auto& b : backdrops()) {
        if (b.owner == python_owner) send_backdrop_set(b.screen, b.image.c_str());
    }
    if (world_loading_watch_wanted && !world_loading_watch_sent) {
        LinkWriter w;
        w.u8(backdrop_op_progress_watch);
        if (split_bridge_send("backdrop", w)) world_loading_watch_sent = true;
    }
}

void on_backdrop_msg(LinkReader& r) {
    const std::uint8_t op = r.u8();
    if (!r.ok()) return;
    if (split_role() == split_screen) {
        if (op == backdrop_op_set) {
            const std::string screen = r.str();
            const std::string image = r.str();
            if (!r.at_end()) return;
            set_menu_backdrop(remote_python_owner, screen.c_str(), image.empty() ? nullptr : image.c_str());
        } else if (op == backdrop_op_clear) {
            if (!r.at_end()) return;
            menu_backdrop_remove_owner(remote_python_owner);
        } else if (op == backdrop_op_progress_watch) {
            if (!r.at_end()) return;
            screen_loading_watch = true;
            last_sent_loading_progress = -2;
            const int p = loading_progress();
            LinkWriter w;
            w.u8(backdrop_op_progress);
            w.i32(p);
            if (split_bridge_send("backdrop", w)) last_sent_loading_progress = p;
        }
    } else if (split_role() == split_world) {
        if (op == backdrop_op_progress) {
            const int p = r.i32();
            if (!r.at_end()) return;
            mirrored_loading_progress = p;
        }
    }
}

void on_backdrop_link_up() {
    if (split_role() == split_world) {
        send_backdrop_snapshot(true);
    } else if (split_role() == split_screen) {
        last_sent_loading_progress = -2;
        const int p = loading_progress();
        LinkWriter w;
        w.u8(backdrop_op_progress);
        w.i32(p);
        if (split_bridge_send("backdrop", w)) last_sent_loading_progress = p;
    }
}

void on_backdrop_link_down() {
    if (split_role() == split_screen) {
        screen_loading_watch = false;
        last_sent_loading_progress = -2;
    } else if (split_role() == split_world) {
        world_loading_watch_sent = false;
        mirrored_loading_progress = -1;
    }
}

void on_backdrop_snapshot() { send_backdrop_snapshot(false); }

void on_backdrop_drop() {
    if (split_role() == split_screen) menu_backdrop_remove_owner(remote_python_owner);
}
}

void screen_backdrop_engine_restart() {
    for (HMODULE& h : hooked_in) h = nullptr;
    for (bool& r : reported) r = false;
    transparent_hooked_in = nullptr;
    load_cmd_hooked_in = nullptr;
    load_cmd_reported = false;
    pending_load_dialog = nullptr;
    pending_load_since = 0;
    committing_load = false;
    progress_engine_client = nullptr;
    progress_engine_module = nullptr;
    progress_checked = false;
    world_loading_watch_wanted = false;
    world_loading_watch_sent = false;
    screen_loading_watch = false;
    mirrored_loading_progress = -1;
    last_sent_loading_progress = -2;
}

void init_screen_backdrop_split() {
    if (backdrop_split_wired) return;
    backdrop_split_wired = true;
    split_bridge_on("backdrop", on_backdrop_msg);
    split_bridge_on_link(on_backdrop_link_up, on_backdrop_link_down);
    split_bridge_snapshot(on_backdrop_snapshot);
    split_bridge_on_drop(on_backdrop_drop);
}
}
