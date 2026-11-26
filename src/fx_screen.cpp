// Screen overlays: the game side (fx_screen.h). client.dll and MaterialSystem.dll of the analyzed build;
// each function is checked by its bytes before the redirect is written or anything is called.
#include "fx_screen.h"
#include "game_events.h"
#include "game_files.h"
#include "log.h"
#include "module_check.h"
#include "patch_registry.h"
#include "split_bridge.h"
#include "split_link.h"
#include <windows.h>
#include <cmath>
#include <cstring>
namespace blse {
namespace {
// client.dll (rva): the view render's `call DrawRedVision` and what surrounds it.
constexpr std::uint32_t rva_call_site = 0x19E05D, rva_red_vision = 0x19F480, rva_feedback = 0x19E530, rva_feedback_ret = 0x19EE70,
                        rva_screen_delay = 0x198640, rva_full_frame = 0x198380;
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
bool acquire(ScreenOverlay& o) {
    o.handle = nullptr;
    void* m = find_material(o.material.c_str());
    if (!m || !material_ref(m, true)) return false;
    o.handle = m;
    o.handle_module = checked_materials;
    return true;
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
    if (overlays.size() && level_running() && checked_client == patched_client && material_system && draw_faults < 8) {
        // The game's binding (Auspex's DrawInsightModel draws after this point) is put back afterwards.
        void* game_copy = copy_texture();
        FrameState f = {false, nullptr};
        bool rebound = false;
        for (const ScreenOverlay* o : overlays.drawing_order()) {
            if (!o->handle || o->handle_module != checked_materials) continue;
            rebound = rebound || o->frame != frame_none;
            if ((!prepare_frame(*o, f) || !draw_one(self, view, *o)) && ++draw_faults == 8)
                log::write("fx: screen overlays stopped: drawing them faulted 8 times");
        }
        if (rebound) set_copy_texture(game_copy);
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
    patched_client = nullptr;
    draw_faults = 0;
    // the material system may have been shut down and loaded again at the same address,
    // which the module handle cannot tell: no material of before is touched again (not even
    // released; a material system that stayed only keeps one reference too many). Looked up anew by
    // screen_overlays_tick.
    checked_materials = nullptr;
    material_system = nullptr;
    for (auto& o : overlays.all()) { o.handle = nullptr; o.handle_module = nullptr; }
    overlays.remove_owner(python);
}

void screen_overlays_tick() {
    if (split_role() == split_world) return;
    if (!overlays.size()) return;
    if (patched_client != GetModuleHandleW(L"client.dll")) install();
    // Materials from a material system that was loaded again are looked up again.
    const HMODULE ms = GetModuleHandleW(L"MaterialSystem.dll");
    for (auto& o : overlays.all()) {
        if (o.handle && o.handle_module == ms && ms == checked_materials) continue;
        if (o.handle && o.handle_module != ms) { o.handle = nullptr; o.handle_module = nullptr; } // the old one is gone: nothing to release
        if (!o.handle && check_materials()) acquire(o);
    }
}
}
