// Screen overlays: the game side (fx_screen.h). client.dll and MaterialSystem.dll of the analyzed build;
// each function is checked by its bytes before the redirect is written or anything is called.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "fx_screen.h"
#include "barter_hud.h"
#include "blse_api.h"
#include "draw_callbacks.h"
#include "game_events.h"
#include "game_files.h"
#include "hud_d3d9.h"
#include "input.h"
#include "console_ui.h"
#include "menus.h"
#include "time_scale.h"
#include "log.h"
#include "module_check.h"
#include "patch_registry.h"
#include "sign_hud.h"
#include "split_bridge.h"
#include "split_link.h"
#include <windows.h>
#include <d3d9.h>
#include <algorithm>
#include <cmath>
#include <cstring>
namespace blse {
namespace {
// client.dll (rva): the view render's `call DrawRedVision` and what surrounds it.
constexpr std::uint32_t rva_call_site = 0x19E05D, rva_red_vision = 0x19F480, rva_feedback = 0x19E530, rva_feedback_ret = 0x19EE70,
                        rva_screen_delay = 0x198640, rva_full_frame = 0x198380;
// client.dll (rva) for the prop highlight glow:
constexpr std::uint32_t rva_local_player    = 0x4A0D50;
constexpr std::uint32_t rva_g_input_ptr     = 0x27BA58;
constexpr std::uint32_t rva_ent_list_iface  = 0x2B8E9C;
constexpr std::uint32_t rva_get_client_ent  = 0x0D0CF0;
constexpr std::uint32_t rva_draw_insight    = 0x19FB50;
constexpr std::uint32_t rva_model_render    = 0x4A57D8;
constexpr std::uint32_t rva_render_view     = 0x4A57E4;
constexpr std::uint32_t rva_mat_sys_client  = 0x4A57EC;
constexpr std::uint32_t rva_client_leaf_sys = 0x2B9060;
constexpr std::size_t off_input_thirdperson = 0x00F0;
constexpr std::size_t off_player_use_target = 0x16AC;
constexpr std::size_t off_player_hl_type    = 0x16BC;
constexpr std::size_t off_ent_render_handle = 0x00E8;
constexpr std::size_t off_ent_model_inst    = 0x0164;
constexpr std::size_t off_ent_skin          = 0x055C;
constexpr std::size_t off_ent_body          = 0x0560;
constexpr std::size_t off_view_frustum      = 0x022C;
const unsigned char code_get_client_ent[] = {
    0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x7C, 0x13, 0x8D, 0x04, 0x40, 0x8B, 0x4C, 0x81, 0x04, 0x85
};
const unsigned char code_draw_insight[] = {
    0x83, 0xEC, 0x08, 0xA1, 0, 0, 0, 0, 0x8B, 0x15, 0, 0, 0, 0, 0x53, 0x56
};
const unsigned char mask_draw_insight[] = {1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1};
// call UpdateScreenDelayTexture; push esi; mov ecx,ebp; call DrawRedVision; test bl,bl
const unsigned char code_site[] = {0xE8, 0xC6, 0xA6, 0xFF, 0xFF, 0x56, 0x8B, 0xCD, 0xE8, 0x1E, 0x14, 0x00, 0x00, 0x84, 0xDB};
const unsigned char code_red_vision[] = {0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00, 0xA1};
// sub esp,168h; mov eax,[g_ScopeTraceStackDepth]; mov edx,[g_ScopeTraceStack]; mov [esp+10h],ecx
const unsigned char code_feedback[] = {0x81, 0xEC, 0x68, 0x01, 0x00, 0x00, 0xA1, 0, 0, 0, 0, 0x8B, 0x15, 0, 0, 0, 0, 0x89, 0x4C, 0x24, 0x10};
const unsigned char mask_feedback[] = {1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1};
const unsigned char code_feedback_ret[] = {0xC2, 0x20, 0x00};
// push ecx; mov eax,[g_ScopeTraceStackDepth]; mov edx,[g_ScopeTraceStack]; push esi
const unsigned char code_screen_delay[] = {0x51, 0xA1, 0, 0, 0, 0, 0x8B, 0x15, 0, 0, 0, 0, 0x56};
const unsigned char mask_screen_delay[] = {1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1};
// GetFullFrameFrameBufferTexture: mov eax,[depth]; mov edx,[stack]; sub esp,8; mov eax,[eax]; lea ecx,[eax+eax*2];
// mov [edx+ecx*4], offset "::GetFullFrameFrameBufferTexture"
const unsigned char code_full_frame[] = {0xA1, 0, 0, 0, 0, 0x8B, 0x15, 0, 0, 0, 0, 0x83, 0xEC, 0x08, 0x8B, 0x00, 0x8D, 0x0C, 0x40, 0xC7, 0x04, 0x8A};
const unsigned char mask_full_frame[] = {1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
// The scope names the two functions record (operands of their first scope store), checked as text.
constexpr std::size_t full_frame_name_at = 22, screen_delay_name_at = 0x15;
const char full_frame_name[] = "::GetFullFrameFrameBufferTexture";
const char screen_delay_name[] = "::SetScreenDelayTexture";
// IMaterialSystem slots (MaterialSystem.dll): 61 CopyRenderTargetToTexture(ITexture*) (rva 0xDC60; the
// game's frame copy), 62 SetFrameBufferCopyTexture(ITexture*, index) (rva 0x6940), 63
// GetFrameBufferCopyTexture(index) (rva 0x6980), 65 Flush(bool) (rva 0xDDB0). DrawRedVision calls 65(0),
// 61(full frame texture), 62(it, 0) before its overlay.
constexpr int slot_copy_to_texture = 61, slot_set_copy_texture = 62, slot_get_copy_texture = 63, slot_flush = 65;
const unsigned char code_copy_to_texture[] = {0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x85, 0xFF, 0x8B, 0xF1, 0x74, 0x3A};
const unsigned char code_set_copy_texture[] = {0x56, 0x8B, 0x74, 0x24, 0x0C, 0x85, 0xF6, 0x57, 0x8B, 0xF9, 0x7C, 0x2B};
const unsigned char code_get_copy_texture[] = {0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x7C, 0x0F, 0x83, 0xF8, 0x04, 0x7F, 0x0A};
const unsigned char code_flush[] = {0x83, 0xEC, 0x08, 0x55, 0x8B, 0x2D, 0, 0, 0, 0, 0x56, 0x57};
const unsigned char mask_flush[] = {1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1};
// IMaterial slot 11 FindVar(name, bool* found, bool complain) (rva 0x3920): whether a material has $blur.
constexpr int slot_find_var = 11;
const unsigned char code_find_var[] = {0x53, 0x55, 0x56, 0x8B, 0xF1, 0x8B, 0x06, 0x57, 0xFF, 0x90, 0xD0, 0x00, 0x00, 0x00};
// MaterialSystem.dll: IMaterialSystem ("VMaterialSystem074") slot 25 FindMaterial(name, bool* found,
// bool complain) (rva 0x47F0); IMaterial slots 12/13 add and drop a reference (inc/dec word [ecx+1Ch]).
constexpr int slot_find_material = 25, slot_add_ref = 12, slot_release = 13;
const unsigned char code_find[] = {0x8B, 0x54, 0x24, 0x0C, 0x8B, 0x01, 0x56, 0x57, 0x6A, 0x00, 0x52};
const unsigned char code_add_ref[] = {0x66, 0xFF, 0x41, 0x1C, 0xC2, 0x04, 0x00};
const unsigned char code_release[] = {0x66, 0xFF, 0x49, 0x1C, 0xC2, 0x04, 0x00};

// As they are now (BLSE's own redirect, the game's call).
bool live_code_is(const unsigned char* at, const unsigned char* bytes, const unsigned char* mask, std::size_t n) {
    __try {
        for (std::size_t i = 0; i < n; ++i)
            if ((!mask || mask[i]) && at[i] != bytes[i]) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// As they were before hooks recorded in the patch registry (another plugin hooking a function start).
bool code_is(const unsigned char* at, const unsigned char* bytes, const unsigned char* mask, std::size_t n) {
    return code_or_recorded_hook(at, bytes, mask, n);
}
void* read_ptr(const void* p) {
    __try { return *static_cast<void* const volatile*>(p); } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// The 4-byte operand at `at` points to the text `name` (a scope name the function records).
bool names_text(const unsigned char* at, const char* name) {
    __try {
        const char* text = *reinterpret_cast<const char* const*>(at);
        return text && std::strcmp(text, name) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

ScreenOverlayList overlays;
const char* reason = "not checked yet";
HMODULE checked_client = nullptr;
bool client_ok = false;
unsigned char* client_base = nullptr;
void* red_vision = nullptr;
void* feedback = nullptr;
void* screen_delay = nullptr;
void* full_frame = nullptr;
HMODULE patched_client = nullptr; // the client.dll the redirect is in
bool patch_failed = false;
int draw_faults = 0;
bool prop_glow_code_ok = false;
PropHighlightStack prop_highlights;
std::string prop_glow_mat_name;
bool prop_glow_vmt_checked = false;
bool prop_glow_vmt_exists = false;
void* prop_glow_mat = nullptr;
HMODULE prop_glow_mat_module = nullptr;
int prop_glow_faults = 0;
int prop_glow_last_ent = 0;
int prop_glow_last_hl = 0;
float prop_glow_alpha = 0.0f;
DWORD prop_glow_last_ms = 0;
int prop_glow_logged_state = 0; // 0=none, 1=ok, <0=bail step

bool check_client() {
    HMODULE m = GetModuleHandleW(L"client.dll");
    if (!m) { reason = "client.dll is not loaded"; checked_client = nullptr; client_ok = false; return false; }
    if (m == checked_client && client_ok) return true;
    static const char* logged = nullptr; // a failed check runs again at the next use, logged once
    checked_client = m;
    client_ok = false;
    patch_failed = false;
    auto* b = reinterpret_cast<unsigned char*>(m);
    const char* why = nullptr;
    // The site: either the game's call, or BLSE's own redirect made earlier in this same client.dll.
    if (!code_is(b + rva_call_site - 8, code_site, nullptr, 8) || !code_is(b + rva_call_site + 5, code_site + 13, nullptr, 2))
        why = "the view render's overlay calls differ";
    else if (!code_is(b + rva_red_vision, code_red_vision, nullptr, sizeof(code_red_vision)))
        why = "DrawRedVision differs";
    else if (!code_is(b + rva_feedback, code_feedback, mask_feedback, sizeof(code_feedback)) ||
             !code_is(b + rva_feedback_ret, code_feedback_ret, nullptr, sizeof(code_feedback_ret)))
        why = "ScreenFeedbackOverlay differs";
    else if (!code_is(b + rva_screen_delay, code_screen_delay, mask_screen_delay, sizeof(code_screen_delay)) ||
             !names_text(b + rva_screen_delay + screen_delay_name_at, screen_delay_name))
        why = "SetScreenDelayTexture differs";
    else if (!code_is(b + rva_full_frame, code_full_frame, mask_full_frame, sizeof(code_full_frame)) ||
             !names_text(b + rva_full_frame + full_frame_name_at, full_frame_name))
        why = "GetFullFrameFrameBufferTexture differs";
    if (why) {
        reason = why;
        if (logged != why) log::writef("fx: screen overlays are unavailable: client.dll: %s (another build or mod)", why);
        logged = why;
        return false;
    }
    logged = nullptr;
    client_base = b;
    red_vision = b + rva_red_vision;
    feedback = b + rva_feedback;
    screen_delay = b + rva_screen_delay;
    full_frame = b + rva_full_frame;
    client_ok = true;
    prop_glow_code_ok = code_is(b + rva_get_client_ent, code_get_client_ent, nullptr, sizeof(code_get_client_ent)) &&
                        code_is(b + rva_draw_insight, code_draw_insight, mask_draw_insight, sizeof(code_draw_insight));
    reason = "";
    return true;
}

// ---- materials
HMODULE checked_materials = nullptr;
void* material_system = nullptr;
typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
bool check_materials() {
    HMODULE m = GetModuleHandleW(L"MaterialSystem.dll");
    if (!m) { material_system = nullptr; checked_materials = nullptr; return false; }
    if (m == checked_materials && material_system) return true;
    checked_materials = m;
    material_system = nullptr;
    auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(m, "CreateInterface"));
    void* ms = nullptr;
    if (create) { __try { ms = create("VMaterialSystem074", nullptr); } __except (EXCEPTION_EXECUTE_HANDLER) { ms = nullptr; } }
    void* const* vt = ms ? static_cast<void* const*>(read_ptr(ms)) : nullptr;
    auto* find = vt ? static_cast<unsigned char*>(read_ptr(vt + slot_find_material)) : nullptr;
    auto slot_code = [&](int slot) { return vt ? static_cast<unsigned char*>(read_ptr(vt + slot)) : nullptr; };
    if (!ms || !module_contains(m, vt) || !find || !module_contains(m, find) || !code_is(find, code_find, nullptr, sizeof(code_find)) ||
        !code_is(slot_code(slot_copy_to_texture), code_copy_to_texture, nullptr, sizeof(code_copy_to_texture)) ||
        !code_is(slot_code(slot_set_copy_texture), code_set_copy_texture, nullptr, sizeof(code_set_copy_texture)) ||
        !code_is(slot_code(slot_get_copy_texture), code_get_copy_texture, nullptr, sizeof(code_get_copy_texture)) ||
        !code_is(slot_code(slot_flush), code_flush, mask_flush, sizeof(code_flush))) {
        static HMODULE told = nullptr;
        if (told != m) log::write("fx: screen overlays are unavailable: MaterialSystem.dll's FindMaterial or frame copy functions differ");
        told = m;
        checked_materials = nullptr; // checked again at the next use
        return false;
    }
    material_system = ms;
    return true;
}
typedef void* (__fastcall* FindFn)(void*, void*, const char*, bool*, bool);
typedef void (__fastcall* RefFn)(void*, void*, int);
void* find_material(const char* name) {
    if (!check_materials()) return nullptr;
    bool found = false;
    void* m = nullptr;
    __try {
        void** vt = *static_cast<void***>(material_system);
        m = reinterpret_cast<FindFn>(vt[slot_find_material])(material_system, nullptr, name, &found, true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    return m && found ? m : nullptr;
}
bool material_ref(void* material, bool add) {
    __try {
        void** vt = *static_cast<void***>(material);
        void* fn = vt[add ? slot_add_ref : slot_release];
        if (!code_is(static_cast<unsigned char*>(fn), add ? code_add_ref : code_release, nullptr, 7)) return false;
        reinterpret_cast<RefFn>(fn)(material, nullptr, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void release(ScreenOverlay& o) {
    // Only into the material system it came from (an engine restart may have loaded another one).
    if (o.handle && o.handle_module == GetModuleHandleW(L"MaterialSystem.dll") && o.handle_module == checked_materials) material_ref(o.handle, false);
    o.handle = nullptr;
    o.handle_module = nullptr;
}
std::string vmt_text_of(const std::string& material) {
    std::string data;
    if (!read_game_file(("materials/" + material + ".vmt").c_str(), data, 8192)) data.clear();
    return data;
}
bool acquire(ScreenOverlay& o) {
    o.handle = nullptr;
    o.pure_blur = o.no_alpha = false;
    void* m = find_material(o.material.c_str());
    if (!m || !material_ref(m, true)) return false;
    o.handle = m;
    o.handle_module = checked_materials;
    const std::string vmt = vmt_text_of(o.material);
    o.pure_blur = is_pure_blur_vmt_text(vmt);
    o.no_alpha = ignores_alpha_vmt_text(vmt);
    return true;
}

// ---- deterministic D3D9 bilinear/Kawase pyramid blur (replaces VTMB's random-angle 4-tap ScreenFeedback jitter)
struct BlurQuadVertex {
    float x, y, z, rhw;
    D3DCOLOR color;
    float u, v;
};
constexpr DWORD kBlurFvf = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;

void safe_release(IUnknown* p) {
    if (!p) return;
    __try { p->Release(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

struct D3D9BlurCache {
    IDirect3DDevice9* device = nullptr;
    UINT w = 0, h = 0;
    D3DFORMAT fmt = D3DFMT_UNKNOWN;
    bool has_msaa = false;
    IDirect3DTexture9* lv[5] = {};
    UINT lw[5] = {}, lh[5] = {};
    // Frozen half-res source & blurred output while a menu blur overlay stays open:
    // prevents live dynamic lightstyles / neon / bloom under time_scale=0.001 from flickering through blur.
    IDirect3DTexture9* frozen_src = nullptr;
    IDirect3DTexture9* frozen_out = nullptr;
    bool frozen_valid = false;
    float frozen_blur = -1.0f;

    void invalidate_frozen() {
        frozen_valid = false;
        frozen_blur = -1.0f;
    }

    void release() {
        for (int i = 0; i < 5; ++i) {
            safe_release(lv[i]);
            lv[i] = nullptr;
            lw[i] = lh[i] = 0;
        }
        safe_release(frozen_src); frozen_src = nullptr;
        safe_release(frozen_out); frozen_out = nullptr;
        invalidate_frozen();
        device = nullptr;
        w = h = 0;
        fmt = D3DFMT_UNKNOWN;
        has_msaa = false;
    }
};
D3D9BlurCache g_blur;

bool ensure_blur_targets(IDirect3DDevice9* dev, UINT w, UINT h, D3DFORMAT fmt, bool msaa) {
    if (g_blur.device == dev && g_blur.w == w && g_blur.h == h && g_blur.fmt == fmt && g_blur.has_msaa == msaa &&
        g_blur.lv[1] && g_blur.lv[2] && g_blur.lv[3] && g_blur.lv[4] &&
        g_blur.frozen_src && g_blur.frozen_out && (!msaa || g_blur.lv[0])) {
        return true;
    }
    g_blur.release();
    set_internal_device_release(hud_d3d9_release_resources);
    const int start_i = msaa ? 0 : 1;
    for (int i = start_i; i < 5; ++i) {
        const UINT tw = std::max<UINT>(1u, w >> i);
        const UINT th = std::max<UINT>(1u, h >> i);
        IDirect3DTexture9* tex = nullptr;
        if (FAILED(dev->CreateTexture(tw, th, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &tex, nullptr)) || !tex) {
            g_blur.release();
            return false;
        }
        g_blur.lv[i] = tex;
        g_blur.lw[i] = tw;
        g_blur.lh[i] = th;
    }
    const UINT hw = std::max<UINT>(1u, w >> 1);
    const UINT hh = std::max<UINT>(1u, h >> 1);
    // Keep frozen_src at full backbuffer resolution so we can seal rt0 100% opaque underneath
    // alpha-blended frozen_out (live world lights do not flicker through behind a menu).
    if (FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &g_blur.frozen_src, nullptr)) || !g_blur.frozen_src ||
        FAILED(dev->CreateTexture(hw, hh, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &g_blur.frozen_out, nullptr)) || !g_blur.frozen_out) {
        g_blur.release();
        return false;
    }
    g_blur.device = dev;
    g_blur.w = w;
    g_blur.h = h;
    g_blur.fmt = fmt;
    g_blur.has_msaa = msaa;
    return true;
}

void setup_blur_quad_state(IDirect3DDevice9* dev, UINT w, UINT h) {
    D3DVIEWPORT9 vp = {0, 0, w, h, 0.0f, 1.0f};
    dev->SetViewport(&vp);
    dev->SetVertexShader(nullptr);
    dev->SetPixelShader(nullptr);
    dev->SetVertexDeclaration(nullptr);
    dev->SetFVF(kBlurFvf);
    dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_COLORVERTEX, TRUE);
    dev->SetRenderState(D3DRS_DIFFUSEMATERIALSOURCE, D3DMCS_COLOR1);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0x0Fu);
    dev->SetRenderState(D3DRS_CLIPPING, FALSE);
    dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRS_SPECULARENABLE, FALSE);
    dev->SetRenderState(D3DRS_DITHERENABLE, FALSE);
    dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_TFACTOR);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
    dev->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
}

void draw_blur_quad(IDirect3DDevice9* dev, float w, float h, float du, float dv, D3DCOLOR col) {
    dev->SetRenderState(D3DRS_TEXTUREFACTOR, col);
    const BlurQuadVertex verts[4] = {
        {-0.5f,     -0.5f,     0.0f, 1.0f, col, 0.0f + du, 0.0f + dv},
        {w - 0.5f,  -0.5f,     0.0f, 1.0f, col, 1.0f + du, 0.0f + dv},
        {-0.5f,     h - 0.5f,  0.0f, 1.0f, col, 0.0f + du, 1.0f + dv},
        {w - 0.5f,  h - 0.5f,  0.0f, 1.0f, col, 1.0f + du, 1.0f + dv},
    };
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(BlurQuadVertex));
}

void draw_blur_tent(IDirect3DDevice9* dev, IDirect3DTexture9* src, UINT sw, UINT sh,
                    IDirect3DSurface9* dst, UINT dw, UINT dh, float radius_texels) {
    dev->SetRenderTarget(0, dst);
    dev->SetDepthStencilSurface(nullptr);
    setup_blur_quad_state(dev, dw, dh);
    dev->SetTexture(0, src);
    const float ox = radius_texels / static_cast<float>(sw);
    const float oy = radius_texels / static_cast<float>(sh);
    const float fw = static_cast<float>(dw), fh = static_cast<float>(dh);
    // 4-tap deterministic diagonal Kawase/tent average (64+64+64+63 = 255 exact weight).
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    draw_blur_quad(dev, fw, fh, -ox, -oy, D3DCOLOR_ARGB(255, 64, 64, 64));
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
    draw_blur_quad(dev, fw, fh, +ox, -oy, D3DCOLOR_ARGB(255, 64, 64, 64));
    draw_blur_quad(dev, fw, fh, -ox, +oy, D3DCOLOR_ARGB(255, 64, 64, 64));
    draw_blur_quad(dev, fw, fh, +ox, +oy, D3DCOLOR_ARGB(255, 63, 63, 63));
}

bool draw_d3d9_blur_raw(IDirect3DDevice9* dev, float alpha, float blur, std::uint32_t rgb) {
    IDirect3DSurface9* rt0 = nullptr;
    IDirect3DSurface9* s[5] = {};
    IDirect3DSurface9* fsrc = nullptr;
    IDirect3DSurface9* fout = nullptr;
    D3D9SavedState saved = {};
    bool state_saved = false;
    bool ok = false;
    __try {
        void** vt = *static_cast<void***>(material_system);
        reinterpret_cast<void (__fastcall*)(void*, void*, int)>(vt[slot_flush])(material_system, nullptr, 0);
        flush_game_drawing();
        if (FAILED(dev->GetRenderTarget(0, &rt0)) || !rt0) __leave;
        D3DSURFACE_DESC desc = {};
        if (FAILED(rt0->GetDesc(&desc)) || desc.Width < 16 || desc.Height < 16) __leave;
        const bool msaa = desc.MultiSampleType != D3DMULTISAMPLE_NONE;
        if (!ensure_blur_targets(dev, desc.Width, desc.Height, desc.Format, msaa)) __leave;
        if (FAILED(g_blur.frozen_src->GetSurfaceLevel(0, &fsrc)) || !fsrc) __leave;
        if (FAILED(g_blur.frozen_out->GetSurfaceLevel(0, &fout)) || !fout) __leave;

        const bool need_capture = !g_blur.frozen_valid;
        const bool need_reblur  = need_capture || std::fabs(blur - g_blur.frozen_blur) > 0.0001f;

        if (need_capture) {
            IDirect3DSurface9* src = rt0;
            if (msaa) {
                if (FAILED(g_blur.lv[0]->GetSurfaceLevel(0, &s[0])) || !s[0]) __leave;
                if (FAILED(dev->StretchRect(rt0, nullptr, s[0], nullptr, D3DTEXF_NONE))) __leave;
                src = s[0];
            }
            if (FAILED(dev->StretchRect(src, nullptr, fsrc, nullptr, D3DTEXF_NONE))) __leave;
            g_blur.frozen_valid = true;
            g_blur.frozen_blur = -1.0f;
        }

        if (!d3d9_save_state(dev, saved)) __leave;
        state_saved = true;

        if (need_reblur) {
            for (int i = 1; i < 5; ++i) {
                if (FAILED(g_blur.lv[i]->GetSurfaceLevel(0, &s[i])) || !s[i]) __leave;
            }
            // Downsample full-res frozen_src -> 1/2 (s[1]) then 4-tap tent -> 1/4 (s[2]) so bright lights never shimmer.
            if (FAILED(dev->StretchRect(fsrc, nullptr, s[1], nullptr, D3DTEXF_LINEAR))) __leave;
            draw_blur_tent(dev, g_blur.lv[1], g_blur.lw[1], g_blur.lh[1], s[2], g_blur.lw[2], g_blur.lh[2], 1.0f);

            if (blur < 0.0022f) {
                const float tap_r = std::max(0.45f, std::min(1.35f, blur * 520.0f));
                draw_blur_tent(dev, g_blur.lv[2], g_blur.lw[2], g_blur.lh[2], fout, g_blur.lw[1], g_blur.lh[1], tap_r);
            } else {
                draw_blur_tent(dev, g_blur.lv[2], g_blur.lw[2], g_blur.lh[2], s[3], g_blur.lw[3], g_blur.lh[3], 1.0f);
                if (blur >= 0.0052f) {
                    draw_blur_tent(dev, g_blur.lv[3], g_blur.lw[3], g_blur.lh[3], s[4], g_blur.lw[4], g_blur.lh[4], 1.0f);
                    draw_blur_tent(dev, g_blur.lv[4], g_blur.lw[4], g_blur.lh[4], s[3], g_blur.lw[3], g_blur.lh[3], 0.90f);
                }
                const float tap_r = (blur >= 0.0052f)
                    ? std::max(1.00f, std::min(1.85f, blur * 220.0f))
                    : std::max(0.55f, std::min(1.45f, (blur - 0.0012f) * 280.0f));
                draw_blur_tent(dev, g_blur.lv[3], g_blur.lw[3], g_blur.lh[3], s[2], g_blur.lw[2], g_blur.lh[2], tap_r);
                draw_blur_tent(dev, g_blur.lv[2], g_blur.lw[2], g_blur.lh[2], fout, g_blur.lw[1], g_blur.lh[1], 0.65f);
            }
            g_blur.frozen_blur = blur;
        }

        // Composite stable frozen blurred texture onto backbuffer with overlay's (alpha, r, g, b).
        // First seal rt0 100% opaque with frozen_src when alpha < 1 so unpaused world lights never bleed through.
        dev->SetRenderTarget(0, rt0);
        dev->SetDepthStencilSurface(nullptr);
        setup_blur_quad_state(dev, desc.Width, desc.Height);
        const int a = std::max(0, std::min(255, static_cast<int>(alpha * 255.0f + 0.5f)));
        const int r = static_cast<int>((rgb >> 16) & 0xFFu);
        const int g = static_cast<int>((rgb >> 8) & 0xFFu);
        const int b = static_cast<int>(rgb & 0xFFu);
        if (a < 255) {
            dev->SetTexture(0, g_blur.frozen_src);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            draw_blur_quad(dev, static_cast<float>(desc.Width), static_cast<float>(desc.Height),
                           0.0f, 0.0f, D3DCOLOR_ARGB(255, 255, 255, 255));
            dev->SetTexture(0, g_blur.frozen_out);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            draw_blur_quad(dev, static_cast<float>(desc.Width), static_cast<float>(desc.Height),
                           0.0f, 0.0f, D3DCOLOR_ARGB(a, r, g, b));
        } else {
            dev->SetTexture(0, g_blur.frozen_out);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            draw_blur_quad(dev, static_cast<float>(desc.Width), static_cast<float>(desc.Height),
                           0.0f, 0.0f, D3DCOLOR_ARGB(255, r, g, b));
        }
        dev->SetTexture(0, nullptr);
        ok = true;
    } __finally {
        safe_release(fout);
        safe_release(fsrc);
        for (int i = 0; i < 5; ++i) safe_release(s[i]);
        safe_release(rt0);
        if (state_saved) d3d9_restore_state(dev, saved);
    }
    return ok;
}

bool try_draw_d3d9_blur(const ScreenOverlay& o) {
    if (!o.pure_blur || o.frame != frame_full || !(o.blur > 0.0f) || o.expand > 0.0f || !(o.alpha > 0.0f)) return false;
    if (d3d9_device_lost()) return false;
    auto* dev = static_cast<IDirect3DDevice9*>(d3d9_device());
    if (!dev) return false;
    // During play the picture moves: blur each frame anew.
    if (!blur_holds_still(screen_open() || console_ui_is_open(), cursor_mode(), time_scale_current())) g_blur.invalidate_frozen();
    __try {
        return draw_d3d9_blur_raw(dev, o.alpha, o.blur, o.rgb);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_blur.release();
        return false;
    }
}

// ---- opacity for overlays whose shader has none: the picture from before the overlay is laid over it again
struct FadeCopy {
    IDirect3DDevice9* device = nullptr;
    IDirect3DTexture9* texture = nullptr;
    UINT w = 0, h = 0;
    D3DFORMAT fmt = D3DFMT_UNKNOWN;
    void release() {
        safe_release(texture);
        texture = nullptr;
        device = nullptr;
        w = h = 0;
    }
};
FadeCopy g_fade;
void flush_all_drawing() {
    void** vt = *static_cast<void***>(material_system);
    reinterpret_cast<void (__fastcall*)(void*, void*, int)>(vt[slot_flush])(material_system, nullptr, 0);
    flush_game_drawing();
}
// keep: copies the frame as it is now. Else draws that copy over the frame with `strength`.
bool fade_step(IDirect3DDevice9* dev, bool keep, float strength) {
    IDirect3DSurface9* rt0 = nullptr;
    IDirect3DSurface9* copy = nullptr;
    D3D9SavedState saved = {};
    bool state_saved = false, ok = false;
    __try {
        flush_all_drawing();
        D3DSURFACE_DESC desc = {};
        if (FAILED(dev->GetRenderTarget(0, &rt0)) || !rt0 || FAILED(rt0->GetDesc(&desc))) __leave;
        if (keep) {
            if (!g_fade.texture || g_fade.device != dev || g_fade.w != desc.Width || g_fade.h != desc.Height || g_fade.fmt != desc.Format) {
                g_fade.release();
                set_internal_device_release(hud_d3d9_release_resources);
                if (FAILED(dev->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT, &g_fade.texture, nullptr)) ||
                    !g_fade.texture) { g_fade.texture = nullptr; __leave; }
                g_fade.device = dev;
                g_fade.w = desc.Width;
                g_fade.h = desc.Height;
                g_fade.fmt = desc.Format;
            }
            if (FAILED(g_fade.texture->GetSurfaceLevel(0, &copy)) || !copy) __leave;
            ok = SUCCEEDED(dev->StretchRect(rt0, nullptr, copy, nullptr, D3DTEXF_NONE));
            __leave;
        }
        if (!g_fade.texture || g_fade.device != dev || g_fade.w != desc.Width || g_fade.h != desc.Height) __leave;
        if (!d3d9_save_state(dev, saved)) __leave;
        state_saved = true;
        setup_blur_quad_state(dev, desc.Width, desc.Height);
        dev->SetTexture(0, g_fade.texture);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        const int a = std::max(0, std::min(255, static_cast<int>(strength * 255.0f + 0.5f)));
        draw_blur_quad(dev, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0.0f, 0.0f, D3DCOLOR_ARGB(a, 255, 255, 255));
        dev->SetTexture(0, nullptr);
        ok = true;
    } __finally {
        safe_release(copy);
        safe_release(rt0);
        if (state_saved) d3d9_restore_state(dev, saved);
    }
    return ok;
}
bool fade_frame(const ScreenOverlay& o, bool keep) {
    if (!o.no_alpha || !(o.alpha > 0.0f) || o.alpha >= 1.0f || d3d9_device_lost()) return false;
    auto* dev = static_cast<IDirect3DDevice9*>(d3d9_device());
    if (!dev) return false;
    __try {
        return fade_step(dev, keep, 1.0f - o.alpha);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_fade.release();
        return false;
    }
}

// ---- Real-time D3D9 Gaussian outer-aura + soft inner-rim glow for targeted interactable props
struct D3D9PropGlowCache {
    IDirect3DDevice9* device = nullptr;
    UINT w = 0, h = 0;
    D3DFORMAT fmt = D3DFMT_UNKNOWN;
    D3DMULTISAMPLE_TYPE ms_type = D3DMULTISAMPLE_NONE;
    DWORD ms_qual = 0;
    IDirect3DTexture9* mask_tex = nullptr;
    IDirect3DSurface9* mask_msaa = nullptr;
    IDirect3DTexture9* blur_tmp = nullptr;

    void release() {
        safe_release(mask_tex);  mask_tex = nullptr;
        safe_release(mask_msaa); mask_msaa = nullptr;
        safe_release(blur_tmp);  blur_tmp = nullptr;
        device = nullptr;
        w = h = 0;
        fmt = D3DFMT_UNKNOWN;
        ms_type = D3DMULTISAMPLE_NONE;
        ms_qual = 0;
    }
};
D3D9PropGlowCache g_glow;

bool ensure_prop_glow_targets(IDirect3DDevice9* dev, UINT w, UINT h, D3DFORMAT fmt,
                              D3DMULTISAMPLE_TYPE ms_type, DWORD ms_qual) {
    const bool msaa = ms_type != D3DMULTISAMPLE_NONE;
    if (g_glow.device == dev && g_glow.w == w && g_glow.h == h && g_glow.fmt == fmt &&
        g_glow.ms_type == ms_type && g_glow.ms_qual == ms_qual &&
        g_glow.mask_tex && g_glow.blur_tmp && (!msaa || g_glow.mask_msaa)) {
        return true;
    }
    g_glow.release();
    set_internal_device_release(hud_d3d9_release_resources);
    if (FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &g_glow.mask_tex, nullptr)) || !g_glow.mask_tex) {
        g_glow.release();
        return false;
    }
    const UINT hw = std::max<UINT>(1u, w >> 1);
    const UINT hh = std::max<UINT>(1u, h >> 1);
    if (FAILED(dev->CreateTexture(hw, hh, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &g_glow.blur_tmp, nullptr)) || !g_glow.blur_tmp) {
        g_glow.release();
        return false;
    }
    if (msaa) {
        if (FAILED(dev->CreateRenderTarget(w, h, fmt, ms_type, ms_qual, FALSE, &g_glow.mask_msaa, nullptr)) || !g_glow.mask_msaa) {
            g_glow.release();
            return false;
        }
    }
    g_glow.device = dev;
    g_glow.w = w;
    g_glow.h = h;
    g_glow.fmt = fmt;
    g_glow.ms_type = ms_type;
    g_glow.ms_qual = ms_qual;
    return true;
}

void safe_clear_override(void* model_render) {
    if (!model_render) return;
    __try {
        void** mrvt = *static_cast<void***>(model_render);
        reinterpret_cast<void (__fastcall*)(void*, void*, void*)>(mrvt[3])(model_render, nullptr, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void safe_set_blend(void* render_view, float blend) {
    if (!render_view) return;
    __try {
        void** rvvt = *static_cast<void***>(render_view);
        reinterpret_cast<void (__fastcall*)(void*, void*, float)>(rvvt[6])(render_view, nullptr, blend);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void safe_pop_proj(void* mat_sys) {
    if (!mat_sys) return;
    __try {
        void** cmvt = *static_cast<void***>(mat_sys);
        reinterpret_cast<void (__fastcall*)(void*, void*, int)>(cmvt[70])(mat_sys, nullptr, 1);
        reinterpret_cast<void (__fastcall*)(void*, void*)>(cmvt[72])(mat_sys, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void safe_pop_view(void* mat_sys) {
    if (!mat_sys) return;
    __try {
        void** cmvt = *static_cast<void***>(mat_sys);
        reinterpret_cast<void (__fastcall*)(void*, void*, int)>(cmvt[70])(mat_sys, nullptr, 0);
        reinterpret_cast<void (__fastcall*)(void*, void*)>(cmvt[72])(mat_sys, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool is_third_person_raw() {
    __try {
        void* inp = *reinterpret_cast<void**>(client_base + rva_g_input_ptr);
        return inp && *(static_cast<const unsigned char*>(inp) + off_input_thirdperson) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void draw_third_person_player_mask(IDirect3DDevice9* dev, IDirect3DSurface9* rt0, IDirect3DSurface9* ds,
                                   IDirect3DSurface9* mask_draw, IDirect3DSurface9* mask_surf,
                                   bool msaa, const D3DVIEWPORT9& vp_full,
                                   void* model_render, void* ent) {
    __try {
        void* player = *reinterpret_cast<void**>(client_base + rva_local_player);
        if (!player || player == ent) return;
        auto* pb = static_cast<unsigned char*>(player);
        void** pvt = *static_cast<void***>(player);
        void* prend = pb + 4;
        void** prvt = *static_cast<void***>(prend);
        if (!pvt || !prvt) return;

        typedef const void* (__fastcall* RenderablePtrFn)(void*, void*);
        typedef void (__fastcall* FlushMatFn)(void*, void*, int);
        typedef int (__fastcall* DrawModelFn)(void*, void*, int, void*, std::uint32_t, const void*, const void*, const void*, int, int, int);

        const void* pmodel = *reinterpret_cast<const void* const*>(pb + 0x40);
        if (!pmodel && prvt[8]) pmodel = reinterpret_cast<RenderablePtrFn>(prvt[8])(prend, nullptr);
        if (!pmodel) return;
        const void* porig = reinterpret_cast<RenderablePtrFn>(pvt[9])(player, nullptr);
        const void* pang  = reinterpret_cast<RenderablePtrFn>(pvt[10])(player, nullptr);
        if (!porig || !pang) return;

        int lighting = 0;
        const std::uint16_t rhandle = *reinterpret_cast<const std::uint16_t*>(pb + off_ent_render_handle);
        if (rhandle != 0xFFFFu) {
            void* leaf_sys = *reinterpret_cast<void**>(client_base + rva_client_leaf_sys);
            if (leaf_sys) {
                void** lvt = *static_cast<void***>(leaf_sys);
                typedef int (__fastcall* LeafSlot21Fn)(void*, void*, std::uint32_t);
                if (lvt && lvt[21]) lighting = reinterpret_cast<LeafSlot21Fn>(lvt[21])(leaf_sys, nullptr, static_cast<std::uint32_t>(rhandle));
            }
        }
        const int pskin = *reinterpret_cast<const int*>(pb + off_ent_skin);
        const int pbody = *reinterpret_cast<const int*>(pb + off_ent_body);
        const std::uint16_t pinst = *reinterpret_cast<const std::uint16_t*>(pb + off_ent_model_inst);

        if (FAILED(dev->SetRenderTarget(0, mask_draw))) return;
        dev->SetDepthStencilSurface(ds);
        dev->SetViewport(&vp_full);

        void** mrvt = *static_cast<void***>(model_render);
        void** msvt = *static_cast<void***>(material_system);
        reinterpret_cast<DrawModelFn>(mrvt[2])(model_render, nullptr, 9, prend, static_cast<std::uint32_t>(pinst),
                                               pmodel, porig, pang, pskin, pbody, lighting);
        reinterpret_cast<FlushMatFn>(msvt[slot_flush])(material_system, nullptr, 0);

        dev->SetRenderTarget(0, rt0);
        dev->SetDepthStencilSurface(nullptr);
        if (msaa) dev->StretchRect(g_glow.mask_msaa, nullptr, mask_surf, nullptr, D3DTEXF_NONE);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        dev->SetRenderTarget(0, rt0);
        dev->SetDepthStencilSurface(nullptr);
    }
}

bool draw_prop_glow_raw(IDirect3DDevice9* dev, void* view_render, void* view, int ent_idx, int hl_type, float alpha) {
    if (!dev || !view_render || !view || ent_idx <= 0 || alpha <= 0.005f || !prop_glow_mat) return false;
    IDirect3DSurface9* rt0 = nullptr;
    IDirect3DSurface9* ds = nullptr;
    IDirect3DSurface9* mask_surf = nullptr;
    IDirect3DSurface9* blur_tmp_surf = nullptr;
    IDirect3DSurface9* s[4] = {};
    D3D9SavedState saved = {};
    D3DVIEWPORT9 orig_vp = {};
    bool have_orig_vp = false;
    bool rt_changed = false;
    bool state_saved = false;
    bool proj_pushed = false;
    bool view_pushed = false;
    bool override_set = false;
    bool blend_changed = false;
    float old_blend = 1.0f;
    void* mat_sys = nullptr;
    void* model_render = nullptr;
    void* render_view = nullptr;
    bool ok = false;

    __try {
        void* ent_list = *reinterpret_cast<void**>(client_base + rva_ent_list_iface);
        if (!ent_list) __leave;
        typedef void* (__fastcall* GetClientEntFn)(void*, void*, int);
        void* ent = reinterpret_cast<GetClientEntFn>(client_base + rva_get_client_ent)(ent_list, nullptr, ent_idx);
        if (!ent) __leave;

        auto* eb = static_cast<unsigned char*>(ent);
        void** evt = *static_cast<void***>(ent);
        void* renderable = eb + 4;
        void** rvt = *static_cast<void***>(renderable);
        if (!evt || !rvt) {
            if (prop_glow_logged_state != -2) { prop_glow_logged_state = -2; log::write("fx: prop glow bail: null entity vtable"); }
            __leave;
        }
        typedef const void* (__fastcall* RenderablePtrFn)(void*, void*);
        // As the game's own highlight pass (0x10093237..0x10093258): model at +0x40 (fallback rvt[8]), origin evt[9], angles evt[10].
        // m_ModelInstance (+0x164) is 0xFFFF (MODEL_INSTANCE_INVALID) on props without decals: a valid value here.
        const void* model = *reinterpret_cast<const void* const*>(eb + 0x40);
        if (!model) model = reinterpret_cast<RenderablePtrFn>(rvt[8])(renderable, nullptr);
        if (!model) {
            if (prop_glow_logged_state != -3) { prop_glow_logged_state = -3; log::writef("fx: prop glow bail: null model on ent %d", ent_idx); }
            __leave;
        }
        const std::uint16_t instance = *reinterpret_cast<const std::uint16_t*>(eb + off_ent_model_inst);
        const void* origin = reinterpret_cast<RenderablePtrFn>(evt[9])(ent, nullptr);  // +0x24 GetAbsOrigin()
        const void* angles = reinterpret_cast<RenderablePtrFn>(evt[10])(ent, nullptr); // +0x28 GetAbsAngles()
        if (!origin || !angles) {
            if (prop_glow_logged_state != -4) { prop_glow_logged_state = -4; log::write("fx: prop glow bail: null origin/angles"); }
            __leave;
        }

        int lighting = 0;
        const std::uint16_t rhandle = *reinterpret_cast<const std::uint16_t*>(eb + off_ent_render_handle);
        if (rhandle != 0xFFFFu) {
            void* leaf_sys = *reinterpret_cast<void**>(client_base + rva_client_leaf_sys);
            if (leaf_sys) {
                void** lvt = *static_cast<void***>(leaf_sys);
                typedef int (__fastcall* LeafSlot21Fn)(void*, void*, std::uint32_t);
                if (lvt && lvt[21]) lighting = reinterpret_cast<LeafSlot21Fn>(lvt[21])(leaf_sys, nullptr, static_cast<std::uint32_t>(rhandle));
            }
        }
        const int skin = *reinterpret_cast<const int*>(eb + off_ent_skin);
        const int body = *reinterpret_cast<const int*>(eb + off_ent_body);

        mat_sys = *reinterpret_cast<void**>(client_base + rva_mat_sys_client);
        model_render = *reinterpret_cast<void**>(client_base + rva_model_render);
        render_view = *reinterpret_cast<void**>(client_base + rva_render_view);
        if (!mat_sys || !model_render || !render_view) __leave;

        void** msvt = *static_cast<void***>(material_system);
        typedef void (__fastcall* FlushMatFn)(void*, void*, int);
        reinterpret_cast<FlushMatFn>(msvt[slot_flush])(material_system, nullptr, 0);
        flush_game_drawing();

        if (FAILED(dev->GetRenderTarget(0, &rt0)) || !rt0) __leave;
        dev->GetDepthStencilSurface(&ds);
        D3DSURFACE_DESC desc = {};
        if (FAILED(rt0->GetDesc(&desc)) || desc.Width < 16 || desc.Height < 16) __leave;
        const bool msaa = desc.MultiSampleType != D3DMULTISAMPLE_NONE;
        bool ds_ok = false;
        if (ds) {
            D3DSURFACE_DESC ds_desc = {};
            if (SUCCEEDED(ds->GetDesc(&ds_desc)) && ds_desc.Width == desc.Width && ds_desc.Height == desc.Height &&
                ds_desc.MultiSampleType == desc.MultiSampleType && ds_desc.MultiSampleQuality == desc.MultiSampleQuality) {
                ds_ok = true;
            }
        }
        if (!ensure_blur_targets(dev, desc.Width, desc.Height, desc.Format, msaa)) __leave;
        if (!ensure_prop_glow_targets(dev, desc.Width, desc.Height, desc.Format, desc.MultiSampleType, desc.MultiSampleQuality)) __leave;
        if (FAILED(g_glow.mask_tex->GetSurfaceLevel(0, &mask_surf)) || !mask_surf) __leave;
        if (FAILED(g_glow.blur_tmp->GetSurfaceLevel(0, &blur_tmp_surf)) || !blur_tmp_surf) __leave;
        for (int i = 1; i <= 3; ++i) {
            if (FAILED(g_blur.lv[i]->GetSurfaceLevel(0, &s[i])) || !s[i]) __leave;
        }
        have_orig_vp = SUCCEEDED(dev->GetViewport(&orig_vp));

        // 1. Push 3D camera view (identical to CViewRender::DrawInsightModel @ client.dll+0x19FC08).
        // MaterialSystem/DrawModel calls are not wrapped inside d3d9_save_state/d3d9_restore_state —
        // doing so restores hardware D3D9 states (e.g. D3DTOP_MODULATE2X) while CShaderAPIDX8's software
        // shadow cache stays updated from DrawModel, desyncing subsequent VGUI panels (e.g. CSignUI notes).
        void** cmvt = *static_cast<void***>(mat_sys);
        void** rvvt = *static_cast<void***>(render_view);
        void** mrvt = *static_cast<void***>(model_render);
        typedef void (__fastcall* MatModeFn)(void*, void*, int);
        typedef void (__fastcall* VoidCallFn)(void*, void*);
        typedef void (__fastcall* RvSlot33Fn)(void*, void*, std::uint32_t, std::uint32_t, std::uint32_t);
        typedef void (__fastcall* Push3DFn)(void*, void*, void*, void*);
        typedef float (__fastcall* GetBlendFn)(void*, void*);
        typedef void (__fastcall* SetBlendFn)(void*, void*, float);
        typedef void (__fastcall* ForceMatFn)(void*, void*, void*);
        typedef int (__fastcall* DrawModelFn)(void*, void*, int, void*, std::uint32_t, const void*, const void*, const void*, int, int, int);

        reinterpret_cast<MatModeFn>(cmvt[70])(mat_sys, nullptr, 1);  // MatrixMode(MATERIAL_PROJECTION)
        reinterpret_cast<VoidCallFn>(cmvt[71])(mat_sys, nullptr);    // PushMatrix()
        proj_pushed = true;
        reinterpret_cast<MatModeFn>(cmvt[70])(mat_sys, nullptr, 0);  // MatrixMode(MATERIAL_VIEW)
        reinterpret_cast<VoidCallFn>(cmvt[71])(mat_sys, nullptr);    // PushMatrix()
        view_pushed = true;

        // Copy CViewSetup (37 dwords = 148 bytes, verified in client.dll 0x1019DBD0 & engine.dll 0x20078EA0)
        // and zero clearColor (+20) / clearDepth (+21). DrawRedVision receives the original CViewSetup
        // whose clearDepth flag is still 1; passing it unmodified makes CRender::ViewSetup3D call
        // IMaterialSystem::ClearBuffers and wipe the live scene depth buffer (causing wall-embedded
        // containers like mailboxes to render right through walls).
        std::uint32_t view_copy[37];
        std::memcpy(view_copy, view, sizeof(view_copy));
        view_copy[5] &= ~0xFFFFu;
        reinterpret_cast<RvSlot33Fn>(rvvt[33])(render_view, nullptr, view_copy[10], view_copy[23], view_copy[24]);
        reinterpret_cast<Push3DFn>(rvvt[29])(render_view, nullptr, view_copy, static_cast<unsigned char*>(view_render) + off_view_frustum);
        reinterpret_cast<FlushMatFn>(msvt[slot_flush])(material_system, nullptr, 0);

        // 2. Render pure white depth-tested silhouette into offscreen mask surface (preserving live scene Z).
        IDirect3DSurface9* mask_draw = msaa ? g_glow.mask_msaa : mask_surf;
        if (FAILED(dev->SetRenderTarget(0, mask_draw))) __leave;
        rt_changed = true;
        dev->SetDepthStencilSurface(ds_ok ? ds : nullptr);
        D3DVIEWPORT9 vp_full = {0, 0, desc.Width, desc.Height, 0.0f, 1.0f};
        dev->SetViewport(&vp_full);
        dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0x00000000u, 1.0f, 0);

        old_blend = reinterpret_cast<GetBlendFn>(rvvt[7])(render_view, nullptr);
        reinterpret_cast<SetBlendFn>(rvvt[6])(render_view, nullptr, 1.0f);
        blend_changed = true;
        reinterpret_cast<ForceMatFn>(mrvt[3])(model_render, nullptr, prop_glow_mat);
        override_set = true;

        // flags = 9 (STUDIO_RENDER | STUDIO_NOSHADOWS), as the game's own highlight pass (client.dll 0x10092970)
        reinterpret_cast<DrawModelFn>(mrvt[2])(model_render, nullptr, 9, renderable, static_cast<std::uint32_t>(instance),
                                               model, origin, angles, skin, body, lighting);
        reinterpret_cast<FlushMatFn>(msvt[slot_flush])(material_system, nullptr, 0);

        // Unbind mask_draw before StretchRect so D3D9 never reads from an active render target.
        dev->SetRenderTarget(0, rt0);
        dev->SetDepthStencilSurface(ds);
        if (have_orig_vp) dev->SetViewport(&orig_vp);
        rt_changed = false;

        // Copy prop-only mask into s[1] BEFORE occluding with the 3rd-person player so the blur halo
        // comes strictly from the prop, while Pass A's mask subtraction cuts out the player's body too.
        if (msaa) {
            if (FAILED(dev->StretchRect(g_glow.mask_msaa, nullptr, mask_surf, nullptr, D3DTEXF_NONE))) __leave;
        }
        if (FAILED(dev->StretchRect(mask_surf, nullptr, s[1], nullptr, D3DTEXF_LINEAR))) __leave;

        // Third-person occlusion: draw the local player into mask_draw (depth-tested against live scene Z)
        // only in third-person mode, isolated in its own SEH block so it can never fault prop glow.
        if (ds_ok && is_third_person_raw()) {
            draw_third_person_player_mask(dev, rt0, ds, mask_draw, mask_surf, msaa, vp_full, model_render, ent);
            dev->SetRenderTarget(0, rt0);
            dev->SetDepthStencilSurface(ds);
            if (have_orig_vp) dev->SetViewport(&orig_vp);
        }

        reinterpret_cast<ForceMatFn>(mrvt[3])(model_render, nullptr, nullptr);
        override_set = false;
        reinterpret_cast<SetBlendFn>(rvvt[6])(render_view, nullptr, old_blend);
        blend_changed = false;
        reinterpret_cast<MatModeFn>(cmvt[70])(mat_sys, nullptr, 0);
        reinterpret_cast<VoidCallFn>(cmvt[72])(mat_sys, nullptr);
        view_pushed = false;
        reinterpret_cast<MatModeFn>(cmvt[70])(mat_sys, nullptr, 1);
        reinterpret_cast<VoidCallFn>(cmvt[72])(mat_sys, nullptr);
        proj_pushed = false;
        reinterpret_cast<FlushMatFn>(msvt[slot_flush])(material_system, nullptr, 0);
        flush_game_drawing();

        // Device state is saved around the direct Direct3D 9 passes only, so CShaderAPIDX8 stays in sync.
        if (!d3d9_save_state(dev, saved)) __leave;
        state_saved = true;

        // 3. Run smooth 3-level Gaussian pyramid blur on the prop-only s[1] mask (1/2 -> 1/4 -> 1/8 -> upsample).
        if (FAILED(dev->StretchRect(s[1], nullptr, s[2], nullptr, D3DTEXF_LINEAR))) __leave;
        if (FAILED(dev->StretchRect(s[2], nullptr, s[3], nullptr, D3DTEXF_LINEAR))) __leave;

        draw_blur_tent(dev, g_blur.lv[3], g_blur.lw[3], g_blur.lh[3], s[2], g_blur.lw[2], g_blur.lh[2], 1.35f);
        draw_blur_tent(dev, g_blur.lv[2], g_blur.lw[2], g_blur.lh[2], s[1], g_blur.lw[1], g_blur.lh[1], 1.15f);
        draw_blur_tent(dev, g_blur.lv[1], g_blur.lw[1], g_blur.lh[1], blur_tmp_surf, g_blur.lw[1], g_blur.lh[1], 0.90f);

        // 4. Composite onto scene backbuffer:
        //    Pass A (outer glow): max(0, 2 * blur * aura_col - mask) added onto scene.
        //      Max channel <= 122 guarantees 2 * 1.0 * (122/255) - 1.0 < 0 -> 0 inside the prop.
        //    Pass B (inner rim): 2 * max(0, mask - blur) * rim_col added onto scene.
        //      Highlights only the outermost silhouette contour; the inside of the prop stays as it is.
        dev->SetRenderTarget(0, rt0);
        dev->SetDepthStencilSurface(nullptr);
        setup_blur_quad_state(dev, desc.Width, desc.Height);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
        dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);

        dev->SetSamplerState(1, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(1, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(1, D3DSAMP_SRGBTEXTURE, FALSE);
        dev->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 0);
        dev->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);

        const PropHighlightConfig* cfg = prop_highlights.active();
        if (!cfg) { ok = true; __leave; }
        const float eff_int = (hl_type == 7 && cfg->pickup_intensity >= 0.0f) ? cfg->pickup_intensity : cfg->intensity;
        const float a = std::max(0.0f, std::min(1.0f, alpha)) * std::max(0.0f, std::min(1.0f, eff_int));
        if (a <= 0.002f) { ok = true; __leave; }
        const std::uint32_t rgb = (hl_type == 5) ? cfg->grab_rgb
                                : (hl_type == 2 || hl_type == 4) ? cfg->lock_rgb
                                : cfg->loot_rgb;
        const float cr = static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f;
        const float cg = static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f;
        const float cb = static_cast<float>(rgb & 0xFFu) / 255.0f;
        // Max channel <= 124 guarantees 2 * 1.0 * (124/255) - 1.0 < 0 -> exact 0 inside prop silhouette.
        const int ar = std::min(124, static_cast<int>(cr * 124.0f * a + 0.5f));
        const int ag = std::min(124, static_cast<int>(cg * 124.0f * a + 0.5f));
        const int ab = std::min(124, static_cast<int>(cb * 124.0f * a + 0.5f));
        const D3DCOLOR aura_col = D3DCOLOR_ARGB(255, ar, ag, ab);

        // Pass A: Outer Gaussian halo (strictly 0 inside prop and 3rd-person player silhouette)
        dev->SetTexture(0, g_glow.blur_tmp);
        dev->SetTexture(1, g_glow.mask_tex);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE2X);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_TFACTOR);
        dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_SUBTRACT);
        dev->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
        dev->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TEXTURE);
        dev->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE);
        dev->SetTextureStageState(2, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
        draw_blur_quad(dev, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0.0f, 0.0f, aura_col);

        // Pass B: Crisp silhouette rim edge for containers/props only (skipped for thin pickups hl==7
        // and doorknobs/locks hl==2,3,4 so weapons, lockpicks, and doorknobs never turn flat solid colour —
        // only their outer outline glows).
        if (hl_type != 7 && hl_type != 2 && hl_type != 3 && hl_type != 4) {
            const int rr = std::min(255, static_cast<int>(cr * 44.0f * a + 0.5f));
            const int rg = std::min(255, static_cast<int>(cg * 44.0f * a + 0.5f));
            const int rb = std::min(255, static_cast<int>(cb * 44.0f * a + 0.5f));
            const D3DCOLOR rim_col = D3DCOLOR_ARGB(255, rr, rg, rb);
            dev->SetTexture(0, g_glow.mask_tex);
            dev->SetTexture(1, g_glow.blur_tmp);
            dev->SetTexture(2, g_glow.mask_tex); // keep stage 2 bound for strict DX9 fixed-function drivers
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_SUBTRACT);
            dev->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
            dev->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TEXTURE);
            dev->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_MODULATE2X);
            dev->SetTextureStageState(2, D3DTSS_COLORARG1, D3DTA_CURRENT);
            dev->SetTextureStageState(2, D3DTSS_COLORARG2, D3DTA_TFACTOR);
            dev->SetTextureStageState(2, D3DTSS_TEXCOORDINDEX, 0);
            dev->SetTextureStageState(2, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
            dev->SetTextureStageState(3, D3DTSS_COLOROP, D3DTOP_DISABLE);
            dev->SetTextureStageState(3, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
            draw_blur_quad(dev, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0.0f, 0.0f, rim_col);
        }

        dev->SetTexture(0, nullptr);
        dev->SetTexture(1, nullptr);
        dev->SetTexture(2, nullptr);
        dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        dev->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE);
        if (prop_glow_logged_state != 1) {
            prop_glow_logged_state = 1;
            log::writef("fx: prop glow active (ent=%d hl=%d %ux%u msaa=%d ds=%d)", ent_idx, hl_type, desc.Width, desc.Height, msaa ? 1 : 0, ds_ok ? 1 : 0);
        }
        ok = true;
    } __finally {
        if (override_set) safe_clear_override(model_render);
        if (blend_changed) safe_set_blend(render_view, old_blend);
        if (view_pushed) safe_pop_view(mat_sys);
        if (proj_pushed) safe_pop_proj(mat_sys);
        if (state_saved) {
            d3d9_restore_state(dev, saved);
        } else if (rt_changed && rt0) {
            dev->SetRenderTarget(0, rt0);
            dev->SetDepthStencilSurface(ds);
            if (have_orig_vp) dev->SetViewport(&orig_vp);
        }
        for (int i = 1; i <= 3; ++i) safe_release(s[i]);
        safe_release(blur_tmp_surf);
        safe_release(mask_surf);
        safe_release(ds);
        safe_release(rt0);
    }
    return ok;
}

void maybe_draw_prop_glow(void* view_render, void* view) {
    const PropHighlightConfig* cfg = prop_highlights.active();
    const float cont_int = cfg ? cfg->intensity : 0.0f;
    const float pick_int = cfg ? (cfg->pickup_intensity >= 0.0f ? cfg->pickup_intensity : cfg->intensity) : 0.0f;
    if (!cfg || (cont_int <= 0.005f && pick_int <= 0.005f) || !prop_glow_code_ok || !prop_glow_mat ||
        prop_glow_mat_module != checked_materials || prop_glow_mat_name != cfg->material) {
        prop_glow_alpha = 0.0f;
        prop_glow_last_ent = 0;
        return;
    }
    if (prop_glow_faults >= 4 || !level_running() || d3d9_device_lost()) {
        prop_glow_alpha = 0.0f;
        prop_glow_last_ent = 0;
        return;
    }

    int cur_ent = 0;
    int cur_hl = 0;
    __try {
        void* player = *reinterpret_cast<void**>(client_base + rva_local_player);
        if (player) {
            const auto* pb = static_cast<const unsigned char*>(player);
            const int target = *reinterpret_cast<const int*>(pb + off_player_use_target);
            if (target > 0) {
                const int hl = *reinterpret_cast<const int*>(pb + off_player_hl_type);
                const bool allow_containers = ((cfg->flags == 0u) || ((cfg->flags & BLSE_PROP_GLOW_CONTAINERS) != 0u)) && cont_int > 0.005f;
                const bool allow_pickups = ((cfg->flags == 0u) || ((cfg->flags & BLSE_PROP_GLOW_PICKUPS) != 0u)) && pick_int > 0.005f;
                const bool allow_doors = ((cfg->flags == 0u) || ((cfg->flags & BLSE_PROP_GLOW_DOORS) != 0u)) && cont_int > 0.005f;
                const bool hl_ok = ((hl == 1 || hl == 5) && allow_containers) ||
                                   (hl == 7 && allow_pickups) ||
                                   ((hl == 2 || hl == 3 || hl == 4) && allow_doors);
                if (hl_ok) {
                    cur_ent = target;
                    cur_hl = hl;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        cur_ent = 0;
    }

    // Fast path when no highlightable prop is targeted and none is fading out:
    // skip sign_is_open(), d3d9_device(), barter_overlay_active(), and std::exp().
    if (cur_ent == 0 && prop_glow_last_ent == 0) {
        prop_glow_alpha = 0.0f;
        return;
    }
    if (sign_is_open()) {
        prop_glow_alpha = 0.0f;
        prop_glow_last_ent = 0;
        return;
    }
    auto* dev = static_cast<IDirect3DDevice9*>(d3d9_device());
    if (!dev) return;

    const DWORD now = GetTickCount();
    static DWORD prop_glow_barter_grace_ms = 0;
    const bool barter_open = barter_overlay_active();
    if (barter_open) prop_glow_barter_grace_ms = now;

    float dt = (prop_glow_last_ms != 0) ? static_cast<float>(now - prop_glow_last_ms) * 0.001f : 0.016f;
    prop_glow_last_ms = now;
    if (dt < 0.0f || dt > 0.1f) dt = 0.016f;

    const bool hold_container_glow = (cur_ent == 0 && prop_glow_last_ent > 0 &&
                                      (prop_glow_last_hl == 1 || prop_glow_last_hl == 5) &&
                                      (barter_open || (prop_glow_barter_grace_ms != 0 && (now - prop_glow_barter_grace_ms) < 220u)));

    if (cur_ent > 0) {
        if (cur_ent != prop_glow_last_ent) {
            prop_glow_last_ent = cur_ent;
            prop_glow_last_hl = cur_hl;
            prop_glow_alpha = std::min(prop_glow_alpha, 0.25f);
        } else {
            prop_glow_last_hl = cur_hl;
        }
        const float k = 1.0f - std::exp(-16.0f * dt);
        prop_glow_alpha += (1.0f - prop_glow_alpha) * k;
    } else if (!hold_container_glow) {
        const float k = 1.0f - std::exp(-12.0f * dt);
        prop_glow_alpha *= (1.0f - k);
        if (prop_glow_alpha < 0.01f) {
            prop_glow_alpha = 0.0f;
            prop_glow_last_ent = 0;
        }
    }

    if (prop_glow_last_ent <= 0 || prop_glow_alpha <= 0.01f) return;

    __try {
        if (!draw_prop_glow_raw(dev, view_render, view, prop_glow_last_ent, prop_glow_last_hl, prop_glow_alpha)) {
            if (cur_ent == 0) {
                prop_glow_alpha = 0.0f;
                prop_glow_last_ent = 0;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (cur_ent == 0) {
            // Entity disappeared while fading out (e.g., item picked up) — just drop the fade without faulting.
            prop_glow_alpha = 0.0f;
            prop_glow_last_ent = 0;
        } else {
            g_glow.release();
            if (++prop_glow_faults == 4) {
                log::write("fx: prop glow stopped after 4 faults");
            }
        }
    }
}

// ---- drawing
typedef void (__fastcall* RedVisionFn)(void*, void*, void*);
typedef void (__fastcall* FeedbackFn)(void*, void*, void* view, void* material, float alpha, float blur, float expand, int r, int g, int b);
typedef void* (__fastcall* GetCopyFn)(void*, void*, int);
typedef void (__fastcall* SetCopyFn)(void*, void*, void*, int);
typedef void (__fastcall* OneArgFn)(void*, void*, void*);
typedef void (__fastcall* FlushFn)(void*, void*, int);
// The frame copy one overlay asks for. full: this frame at the back buffer's size, copied once per frame
// (as DrawRedVision does); delay: the game's 512x512 screen-delay texture (as Obfuscate does).
struct FrameState { bool full_copied; void* full_texture; };
bool prepare_frame(const ScreenOverlay& o, FrameState& f) {
    __try {
        void** vt = *static_cast<void***>(material_system);
        if (o.frame == frame_full) {
            if (!f.full_copied) {
                reinterpret_cast<FlushFn>(vt[slot_flush])(material_system, nullptr, 0);
                f.full_texture = reinterpret_cast<void* (__cdecl*)()>(full_frame)();
                if (f.full_texture) reinterpret_cast<OneArgFn>(vt[slot_copy_to_texture])(material_system, nullptr, f.full_texture);
                f.full_copied = true;
            }
            if (f.full_texture) reinterpret_cast<SetCopyFn>(vt[slot_set_copy_texture])(material_system, nullptr, f.full_texture, 0);
        } else if (o.frame == frame_delay) {
            reinterpret_cast<void (__cdecl*)()>(screen_delay)(); // SetScreenDelayTexture: binds it (and refreshes it at its own rate)
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool draw_one(void* self, void* view, const ScreenOverlay& o) {
    __try {
        reinterpret_cast<FeedbackFn>(feedback)(self, nullptr, view, o.handle, o.alpha, o.blur, o.expand, static_cast<int>((o.rgb >> 16) & 0xFF),
                                              static_cast<int>((o.rgb >> 8) & 0xFF), static_cast<int>(o.rgb & 0xFF));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void* copy_texture() {
    __try {
        void** vt = *static_cast<void***>(material_system);
        return reinterpret_cast<GetCopyFn>(vt[slot_get_copy_texture])(material_system, nullptr, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
void set_copy_texture(void* texture) {
    __try {
        void** vt = *static_cast<void***>(material_system);
        reinterpret_cast<SetCopyFn>(vt[slot_set_copy_texture])(material_system, nullptr, texture, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void __fastcall hook_red_vision(void* self, void* edx, void* view) {
    if (level_running() && checked_client == patched_client && material_system) {
        maybe_draw_prop_glow(self, view);
    }
    bool drew_pure_blur = false;
    if (overlays.size() && level_running() && checked_client == patched_client && material_system && draw_faults < 8) {
        // The game's binding (Auspex's DrawInsightModel draws after this point) is put back afterwards.
        void* game_copy = copy_texture();
        FrameState f = {false, nullptr};
        bool rebound = false;
        for (const ScreenOverlay* o : overlays.drawing_order()) {
            if (!o->handle || o->handle_module != checked_materials) continue;
            if (try_draw_d3d9_blur(*o)) {
                drew_pure_blur = true;
                continue;
            }
            rebound = rebound || o->frame != frame_none;
            const bool fades = fade_frame(*o, true);
            if ((!prepare_frame(*o, f) || !draw_one(self, view, *o)) && ++draw_faults == 8)
                log::write("fx: screen overlays stopped: drawing them faulted 8 times");
            if (fades) fade_frame(*o, false);
        }
        if (rebound) set_copy_texture(game_copy);
    }
    if (!drew_pure_blur) {
        g_blur.invalidate_frozen();
    }
    reinterpret_cast<RedVisionFn>(red_vision)(self, edx, view);
}

// Whether a material has $blur (the only materials ScreenFeedbackOverlay blurs).
bool has_blur(void* material) {
    bool found = false;
    __try {
        void** vt = *static_cast<void***>(material);
        if (!code_is(static_cast<unsigned char*>(vt[slot_find_var]), code_find_var, nullptr, sizeof(code_find_var))) return true; // unknown: no warning
        void* var = reinterpret_cast<void* (__fastcall*)(void*, void*, const char*, bool*, bool)>(vt[slot_find_var])(material, nullptr, "$blur", &found, false);
        return var && found;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

// Writes the redirect (once per client.dll).
bool install() {
    if (!check_client()) return false;
    if (patched_client == checked_client) return true;
    if (patch_failed) return false;
    unsigned char* site = client_base + rva_call_site;
    unsigned char call[5] = {0xE8};
    const std::int32_t rel = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(&hook_red_vision) - reinterpret_cast<std::intptr_t>(site + 5));
    std::memcpy(call + 1, &rel, 4);
    if (live_code_is(site, call, nullptr, sizeof(call))) { patched_client = checked_client; return true; } // still BLSE's from before
    // The game's call must still be there (not another mod's redirect).
    if (!live_code_is(site, code_site + 8, nullptr, 5)) {
        patch_failed = true;
        reason = "another mod changed the call to DrawRedVision";
        log::writef("fx: screen overlays are unavailable: %s", reason);
        return false;
    }
    Patch p;
    p.address = reinterpret_cast<std::uintptr_t>(site);
    p.size = 5;
    p.owner = internal_owner;
    p.kind = PatchKind::call;
    p.label = "BLSE: screen overlays";
    std::string conflict;
    if (const Patch* other = patch_registry().overlapping(p.address, p.size)) {
        if (other->owner != internal_owner) {
            patch_failed = true;
            reason = "another plugin patched the call to DrawRedVision";
            log::writef("fx: screen overlays are unavailable: %s (%s)", reason, other->label.c_str());
            return false;
        }
    }
    if (!write_protected(site, call, sizeof(call))) {
        patch_failed = true;
        reason = "the client's code could not be changed";
        return false;
    }
    claim_internal_patch(site, sizeof(call), PatchKind::call, "screen overlays", code_site + 8);
    patched_client = checked_client;
    log::write("fx: screen overlays installed (client.dll's call to DrawRedVision)");
    return true;
}

bool file_exists(const std::string& material) {
    unsigned char head[4];
    unsigned total = 0;
    return read_game_file_start(("materials/" + material + ".vmt").c_str(), head, sizeof(head), total) >= 0;
}

constexpr char topic_overlay[] = "overlay";
bool split_overlay_wired = false;

void write_overlay_link(LinkWriter& w, const OverlayLinkMessage& m) {
    w.u8(m.op);
    w.str(m.owner);
    w.str(m.id);
    if (m.op == overlay_op_set) {
        w.str(m.material);
        w.f32(m.alpha);
        w.f32(m.blur);
        w.f32(m.expand);
        w.u32(m.rgb);
        w.u8(static_cast<std::uint8_t>(m.frame));
        w.u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(m.order)));
        w.u8(m.visible ? 1u : 0u);
    } else if (m.op == overlay_op_alpha) {
        w.f32(m.alpha);
    }
}

bool read_overlay_link(LinkReader& r, OverlayLinkMessage& out) {
    out = OverlayLinkMessage();
    out.op = r.u8();
    out.owner = r.str();
    out.id = r.str();
    if (out.op == overlay_op_set) {
        out.material = r.str();
        out.alpha = r.f32();
        out.blur = r.f32();
        out.expand = r.f32();
        out.rgb = r.u32();
        out.frame = r.u8();
        out.order = static_cast<int>(static_cast<std::int8_t>(r.u8()));
        out.visible = r.u8() != 0;
    } else if (out.op == overlay_op_alpha) {
        out.alpha = r.f32();
    } else if (out.op != overlay_op_remove && out.op != overlay_op_owner_gone) {
        return false;
    }
    return r.at_end();
}

void send_overlay_msg(const OverlayLinkMessage& m) {
    LinkWriter w;
    write_overlay_link(w, m);
    split_bridge_send(topic_overlay, w);
}

void send_overlay_set(const ScreenOverlay& o) {
    OverlayLinkMessage m;
    m.op = overlay_op_set;
    m.owner = split_owner_name(o.owner);
    m.id = o.id;
    m.material = o.material;
    m.alpha = o.alpha;
    m.blur = o.blur;
    m.expand = o.expand;
    m.rgb = o.rgb;
    m.frame = o.frame;
    m.order = o.order;
    m.visible = o.visible;
    send_overlay_msg(m);
}

void send_overlay_snapshot() {
    if (split_role() != split_world) return;
    for (const auto& o : overlays.all()) send_overlay_set(o);
}

OverlayResult set_local_overlay(Owner owner, const char* id, const char* material, float alpha, float blur, float expand, std::uint32_t rgb,
                                int frame, int order, bool from_link, bool visible = true) {
    if (!material || !*material) return screen_overlay_remove(owner, id) ? OverlayResult::ok : OverlayResult::no_overlay;
    ScreenOverlay o;
    o.owner = owner;
    o.id = id ? id : "";
    o.material = material;
    for (char& c : o.material) if (c == '\\') c = '/';
    o.alpha = alpha;
    o.blur = blur;
    o.expand = expand;
    o.rgb = rgb;
    o.frame = frame;
    o.order = order;
    o.visible = visible;
    o.from_link = from_link;
    {
        ScreenOverlayList probe;
        if (probe.set(o) == OverlayResult::invalid) return OverlayResult::invalid;
    }
    if (!check_client() || !install()) return OverlayResult::unavailable;
    const ScreenOverlay* existing = overlays.find(owner, o.id.c_str());
    const bool same_material = existing && _stricmp(existing->material.c_str(), o.material.c_str()) == 0 && existing->handle;
    if (!same_material) {
        if (!file_exists(o.material)) return OverlayResult::no_material;
        if (!acquire(o)) return OverlayResult::no_material;
    }
    bool changed = false;
    ScreenOverlay previous;
    const bool had = existing != nullptr;
    if (had) previous = *existing;
    const OverlayResult r = overlays.set(o, &changed);
    if (r != OverlayResult::ok) {
        if (!same_material) release(o);
        return r;
    }
    if (had && changed) release(previous);
    if (!changed && !same_material && had) release(o);
    const ScreenOverlay* now = overlays.find(owner, o.id.c_str());
    if (now && now->blur > 0 && now->handle && (changed || !had || previous.blur <= 0) && !has_blur(now->handle))
        log::writef("fx: screen_effect('%s'): %s has no $blur, so 'blur' does nothing", o.id.c_str(), o.material.c_str());
    return OverlayResult::ok;
}

void on_overlay_message(LinkReader& r) {
    if (split_role() != split_screen) return;
    OverlayLinkMessage m;
    if (!read_overlay_link(r, m)) return;
    const Owner owner = split_resolve_owner(m.owner);
    switch (m.op) {
    case overlay_op_set:
        set_local_overlay(owner, m.id.c_str(), m.material.c_str(), m.alpha, m.blur, m.expand, m.rgb, m.frame, m.order, true, m.visible);
        break;
    case overlay_op_alpha:
        screen_overlay_alpha(owner, m.id.c_str(), m.alpha);
        break;
    case overlay_op_remove:
        screen_overlay_remove(owner, m.id.c_str());
        break;
    case overlay_op_owner_gone:
        screen_overlays_remove_owner(owner);
        break;
    default: break;
    }
}

void on_overlay_drop() {
    if (split_role() != split_screen) return;
    for (auto& gone : overlays.remove_from_link()) release(gone);
}

void on_overlay_link_up() {
    if (split_role() == split_world) send_overlay_snapshot();
}
}

std::string encode_overlay_link(const OverlayLinkMessage& m) {
    LinkWriter w;
    write_overlay_link(w, m);
    return w.data();
}

bool decode_overlay_link(const void* data, std::size_t size, OverlayLinkMessage& out) {
    LinkReader r(data, size);
    return read_overlay_link(r, out);
}

void init_screen_overlays_split() {
    if (split_overlay_wired) return;
    split_overlay_wired = true;
    split_bridge_on(topic_overlay, on_overlay_message);
    split_bridge_snapshot(send_overlay_snapshot);
    split_bridge_on_link(on_overlay_link_up, nullptr);
    split_bridge_on_drop(on_overlay_drop);
}

OverlayResult screen_overlay_set(Owner owner, const char* id, const char* material, float alpha, float blur, float expand, std::uint32_t rgb,
                                 int frame, int order) {
    if (split_role() == split_world) {
        if (!material || !*material) return screen_overlay_remove(owner, id) ? OverlayResult::ok : OverlayResult::no_overlay;
        ScreenOverlay o;
        o.owner = owner;
        o.id = id ? id : "";
        o.material = material;
        for (char& c : o.material) if (c == '\\') c = '/';
        o.alpha = alpha;
        o.blur = blur;
        o.expand = expand;
        o.rgb = rgb;
        o.frame = frame;
        o.order = order;
        {
            ScreenOverlayList probe;
            if (probe.set(o) == OverlayResult::invalid) return OverlayResult::invalid;
        }
        if (!game_files_available()) return OverlayResult::unavailable;
        const ScreenOverlay* existing = overlays.find(owner, o.id.c_str());
        const bool same_material = existing && _stricmp(existing->material.c_str(), o.material.c_str()) == 0;
        if (!same_material && !file_exists(o.material)) return OverlayResult::no_material;
        const OverlayResult r = overlays.set(o);
        if (r != OverlayResult::ok) return r;
        if (const ScreenOverlay* stored = overlays.find(owner, o.id.c_str())) send_overlay_set(*stored);
        return OverlayResult::ok;
    }
    return set_local_overlay(owner, id, material, alpha, blur, expand, rgb, frame, order, false);
}

bool screen_overlay_remove(Owner owner, const char* id) {
    ScreenOverlay gone;
    if (!overlays.remove(owner, id, &gone)) return false;
    if (split_role() == split_world) {
        OverlayLinkMessage m;
        m.op = overlay_op_remove;
        m.owner = split_owner_name(owner);
        m.id = id ? id : "";
        send_overlay_msg(m);
        return true;
    }
    release(gone);
    return true;
}

bool screen_overlay_alpha(Owner owner, const char* id, float alpha) {
    ScreenOverlay* o = overlays.find(owner, id);
    if (!o || !std::isfinite(alpha) || alpha < 0 || alpha > 1) return false;
    o->alpha = alpha;
    if (split_role() == split_world) {
        OverlayLinkMessage m;
        m.op = overlay_op_alpha;
        m.owner = split_owner_name(owner);
        m.id = id ? id : "";
        m.alpha = alpha;
        send_overlay_msg(m);
    }
    return true;
}

std::vector<std::string> screen_overlay_ids(Owner owner) { return overlays.ids(owner); }
const ScreenOverlay* screen_overlay(Owner owner, const char* id) { return overlays.find(owner, id); }

void screen_overlays_remove_owner(Owner owner) {
    fx_prop_highlight_remove_owner(owner);
    auto gone = overlays.remove_owner(owner);
    if (split_role() == split_world) {
        if (!gone.empty()) {
            OverlayLinkMessage m;
            m.op = overlay_op_owner_gone;
            m.owner = split_owner_name(owner);
            send_overlay_msg(m);
        }
        return;
    }
    for (auto& o : gone) release(o);
}

bool screen_overlays_available(const char** why) {
    if (split_role() == split_world) {
        const bool ok = game_files_available();
        if (why) *why = ok ? "" : "game files are unavailable";
        return ok;
    }
    const bool ok = check_client() && check_materials();
    if (why) *why = ok ? "" : (client_ok ? "MaterialSystem.dll's FindMaterial differs" : reason);
    return ok;
}

void screen_overlays_engine_restart(Owner python) {
    if (split_role() == split_world) {
        screen_overlays_remove_owner(python);
        return;
    }
    // A new client.dll has no redirect; the material system may be new too (its materials are then
    // looked up again at the next tick).
    checked_client = nullptr;
    client_ok = false;
    prop_glow_code_ok = false;
    patched_client = nullptr;
    draw_faults = 0;
    prop_glow_faults = 0;
    prop_glow_last_ent = 0;
    prop_glow_alpha = 0.0f;
    prop_glow_logged_state = 0;
    // audit6 #2: the material system may have been shut down and loaded again at the same address,
    // which the module handle cannot tell: no material of before is touched again (not even
    // released; a material system that stayed only keeps one reference too many). Looked up anew by
    // screen_overlays_tick.
    checked_materials = nullptr;
    material_system = nullptr;
    prop_glow_mat = nullptr;
    prop_glow_mat_module = nullptr;
    prop_glow_mat_name.clear();
    prop_glow_vmt_checked = false;
    prop_glow_vmt_exists = false;
    g_blur.release();
    g_glow.release();
    for (auto& o : overlays.all()) { o.handle = nullptr; o.handle_module = nullptr; o.pure_blur = false; }
    overlays.remove_owner(python);
}

bool blur_holds_still(bool screen_open, bool cursor_mode, float speed) { return screen_open || cursor_mode || speed < 0.05f; }

bool ignores_alpha_vmt_text(const std::string& vmt_text) {
    // The shader is the file's first word (after comments): "RedVision" or RedVision_dx8 and the like.
    std::size_t i = 0;
    for (;;) {
        while (i < vmt_text.size() && (static_cast<unsigned char>(vmt_text[i]) <= ' ' || vmt_text[i] == '"')) ++i;
        if (vmt_text.compare(i, 2, "//") != 0) break;
        while (i < vmt_text.size() && vmt_text[i] != '\n') ++i;
    }
    return _strnicmp(vmt_text.c_str() + (i < vmt_text.size() ? i : vmt_text.size()), "redvision", 9) == 0;
}

bool is_pure_blur_vmt_text(const std::string& vmt_text) {
    std::string data = vmt_text;
    for (char& c : data) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (data.find("screenfeedback") == std::string::npos) return false;
    if (data.find("$blur") == std::string::npos || data.find("_rt_fullframefb") == std::string::npos) return false;
    static const char* const kNonPureKeys[] = {
        "$normalmap", "$dudvmap", "$refract", "$additive", "$detail", "$envmap", "$texture2", "$color"
    };
    for (const char* key : kNonPureKeys) {
        if (data.find(key) != std::string::npos) return false;
    }
    return true;
}

bool PropHighlightStack::set(Owner owner, float intensity, std::uint32_t loot_rgb, std::uint32_t grab_rgb,
                             const char* material, std::uint32_t flags, float pickup_intensity, std::uint32_t lock_rgb) {
    if (!std::isfinite(intensity) || !std::isfinite(pickup_intensity)) return false;
    const float eff_pick = (pickup_intensity >= 0.0f) ? pickup_intensity : intensity;
    if (intensity <= 0.0f && eff_pick <= 0.0f) {
        clear(owner);
        return true;
    }
    if (!material || !*material) return false;
    std::string norm = material;
    for (char& c : norm) if (c == '\\') c = '/';
    if (!valid_overlay_material(norm.c_str())) return false;
    const float clamped = std::max(0.0f, std::min(1.0f, intensity));
    const float clamped_pick = (pickup_intensity >= 0.0f) ? std::max(0.0f, std::min(1.0f, pickup_intensity)) : -1.0f;
    const std::uint32_t eff_lock = (lock_rgb != 0u) ? (lock_rgb & 0xFFFFFFu) : 0xE0303Cu;
    for (auto it = list_.begin(); it != list_.end(); ++it) {
        if (it->owner == owner) {
            list_.erase(it);
            break;
        }
    }
    list_.push_back({owner, clamped, loot_rgb & 0xFFFFFFu, grab_rgb & 0xFFFFFFu, std::move(norm), flags, clamped_pick, eff_lock});
    return true;
}

void PropHighlightStack::clear(Owner owner) {
    for (auto it = list_.begin(); it != list_.end(); ++it) {
        if (it->owner == owner) {
            list_.erase(it);
            return;
        }
    }
}

void fx_screen_d3d9_release() {
    g_blur.release();
    g_fade.release();
    g_glow.release();
}

bool fx_prop_highlight_set(Owner owner, float intensity, std::uint32_t loot_rgb, std::uint32_t grab_rgb,
                           const char* material, std::uint32_t flags, float pickup_intensity, std::uint32_t lock_rgb) {
    if (split_role() == split_world) return false;
    if (!prop_highlights.set(owner, intensity, loot_rgb, grab_rgb, material, flags, pickup_intensity, lock_rgb)) return false;
    if (prop_highlights.empty()) {
        prop_glow_alpha = 0.0f;
        prop_glow_last_ent = 0;
    }
    return true;
}

void fx_prop_highlight_remove_owner(Owner owner) {
    prop_highlights.clear(owner);
    if (prop_highlights.empty()) {
        prop_glow_alpha = 0.0f;
        prop_glow_last_ent = 0;
    }
}

void screen_overlays_tick() {
    if (split_role() == split_world) return;
    const PropHighlightConfig* cfg = prop_highlights.active();
    if (!overlays.size() && !cfg) return;
    // Cached per engine start (screen_overlays_engine_restart clears patched_client,
    // checked_materials, prop_glow_mat, and overlay handles) so steady-state frames avoid
    // calling GetModuleHandleW for client.dll and MaterialSystem.dll.
    if (!patched_client) install();
    bool need_mat_check = false;
    if (cfg) {
        if (!prop_glow_mat || prop_glow_mat_name != cfg->material || prop_glow_mat_module != checked_materials)
            need_mat_check = true;
    }
    if (!need_mat_check) {
        for (const auto& o : overlays.all()) {
            if (!o.handle || o.handle_module != checked_materials) { need_mat_check = true; break; }
        }
    }
    if (!need_mat_check) return;
    // Materials from a material system that was loaded again are looked up again.
    const HMODULE ms = GetModuleHandleW(L"MaterialSystem.dll");
    if (cfg) {
        if (prop_glow_mat && (prop_glow_mat_module != ms || prop_glow_mat_name != cfg->material)) {
            if (prop_glow_mat_module == ms && prop_glow_mat_module == checked_materials) material_ref(prop_glow_mat, false);
            prop_glow_mat = nullptr;
            prop_glow_mat_module = nullptr;
            prop_glow_mat_name.clear();
            prop_glow_vmt_checked = false;
        }
        if (!prop_glow_mat && check_materials()) {
            if (!prop_glow_vmt_checked || prop_glow_mat_name != cfg->material) {
                prop_glow_vmt_checked = true;
                prop_glow_mat_name = cfg->material;
                prop_glow_vmt_exists = file_exists(cfg->material);
            }
            if (prop_glow_vmt_exists) {
                void* m = find_material(cfg->material.c_str());
                if (m && material_ref(m, true)) {
                    prop_glow_mat = m;
                    prop_glow_mat_module = checked_materials;
                }
            }
        }
    }
    for (auto& o : overlays.all()) {
        if (o.handle && o.handle_module == ms && ms == checked_materials) continue;
        if (o.handle && o.handle_module != ms) { o.handle = nullptr; o.handle_module = nullptr; } // the old one is gone: nothing to release
        if (!o.handle && check_materials()) acquire(o);
    }
}
}
