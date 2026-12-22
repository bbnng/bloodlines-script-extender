#include "draw_callbacks.h"
#include "log.h"
#include <windows.h>
#include <d3d9.h>
#include <algorithm>
#include <cstring>
#include <vector>
namespace blse {
namespace {
struct DrawEntry { Owner owner; int when; DrawCallback fn; void* user; bool dead; };
struct DeviceEntry { Owner owner; DeviceCallback fn; void* user; bool dead; };
std::vector<DrawEntry> draws;
std::vector<DeviceEntry> device_listeners;
int running = 0;          // callbacks being run (nested: a draw callback may cause a device event)
bool lost = false;        // between the material system's release and restore calls
std::uint32_t frames = 0; // painted frames with draw callbacks

void sweep() {
    if (running) return;
    draws.erase(std::remove_if(draws.begin(), draws.end(), [](const DrawEntry& e) { return e.dead; }), draws.end());
    device_listeners.erase(std::remove_if(device_listeners.begin(), device_listeners.end(), [](const DeviceEntry& e) { return e.dead; }),
                           device_listeners.end());
}

typedef void* (__cdecl* CreateInterfaceFn)(const char* name, int* code);
void* create_interface(HMODULE module, const char* name) {
    auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(module, "CreateInterface"));
    if (!create) return nullptr;
    __try { return create(name, nullptr); } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool bytes_at(const unsigned char* p, const unsigned char* expected, std::size_t n) {
    __try { return std::memcmp(p, expected, n) == 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool read_pointer(const void* at, void*& out) {
    __try { out = *static_cast<void* const volatile*>(at); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { out = nullptr; return false; }
}

// ---- shaderapidx9.dll (SHA-256 b939d046...; the same in the Unofficial Patch's backup copy)
// CShaderAPIDX8: the global object (rva 0x68848, the "ShaderApi027" interface), its vtable (rva
// 0x52ba8), slot 78 FlushBufferedPrimitives (rva 0x22320) and the device at +0x1C (CreateDevice's
// result is stored with `mov [esi+1Ch], eax` at rva 0x1726d).
constexpr std::uint32_t rva_shaderapi = 0x68848, rva_shaderapi_vtable = 0x52ba8, rva_flush = 0x22320, rva_device_store = 0x1726d;
constexpr int slot_flush = 78;
constexpr std::size_t device_offset = 0x1C;
const unsigned char flush_code[] = {0x53, 0x56, 0x8B, 0xF1, 0x8B, 0x9E, 0x30, 0x01, 0x00, 0x00, 0x57, 0x8B, 0xBE, 0x34, 0x01, 0x00};
const unsigned char device_store_code[] = {0x89, 0x46, 0x1C};
HMODULE shaderapi_checked = nullptr; // the module the checks ran for
void* shaderapi = nullptr;           // the object, if the checks passed
const char* shaderapi_reason = "";

void* shaderapi_object() {
    // Cached per engine start (draw_callbacks_engine_restart clears shaderapi_checked / shaderapi).
    if (shaderapi_checked) return shaderapi;
    HMODULE m = GetModuleHandleW(L"shaderapidx9.dll");
    if (!m) { shaderapi_reason = "shaderapidx9.dll is not loaded"; return nullptr; }
    shaderapi_checked = m;
    shaderapi = nullptr;
    auto* base = reinterpret_cast<unsigned char*>(m);
    void* object = create_interface(m, "ShaderApi027");
    void* vtable = nullptr;
    void* flush = nullptr;
    if (object != base + rva_shaderapi || !read_pointer(object, vtable) || vtable != base + rva_shaderapi_vtable ||
        !read_pointer(static_cast<void**>(vtable) + slot_flush, flush) || flush != base + rva_flush ||
        !bytes_at(base + rva_flush, flush_code, sizeof(flush_code)) || !bytes_at(base + rva_device_store, device_store_code, sizeof(device_store_code))) {
        shaderapi_reason = "shaderapidx9.dll is not the analyzed version";
        log::write("draw callbacks: shaderapidx9.dll is not the analyzed version; plugins get no Direct3D device");
        return nullptr;
    }
    shaderapi = object;
    shaderapi_reason = "";
    return shaderapi;
}

// The device pointer as the shader API holds it (null before it is created). It must
// look like a device: each of its 119 IDirect3DDevice9 methods points to executable memory, the IUnknown ones
// inside a loaded image (d3d9.dll, DXVK's d3d9.dll, an overlay's proxy). The vtable itself may be
// anywhere: Windows' own 32-bit d3d9.dll builds it in heap memory (checked on Windows 11, behavior
// flags 0x52; only DXVK keeps it in its image, so a MEM_IMAGE vtable check refused the normal renderer).
constexpr int device_methods = 119;
bool executable_at(const void* p, bool image) {
    MEMORY_BASIC_INFORMATION info = {};
    if (!p || !VirtualQuery(p, &info, sizeof(info)) || info.State != MEM_COMMIT) return false;
    if (image && info.Type != MEM_IMAGE) return false;
    const DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (info.Protect & exec) != 0 && !(info.Protect & PAGE_GUARD);
}
const char* device_reason = "the device is not created yet";
bool looks_like_device(void* device) {
    void* vtable = nullptr;
    if (!read_pointer(device, vtable) || !vtable) return false;
    for (int i = 0; i < device_methods; ++i) {
        void* method = nullptr;
        if (!read_pointer(static_cast<void**>(vtable) + i, method) || !executable_at(method, i < 3)) return false;
    }
    return true;
}
void* checked_device = nullptr;
void* refused_device = nullptr;
void* raw_device() {
    void* object = shaderapi_object();
    if (!object) return nullptr;
    void* device = nullptr;
    if (!read_pointer(static_cast<unsigned char*>(object) + device_offset, device) || !device) {
        device_reason = "the device is not created yet";
        return nullptr;
    }
    if (device == checked_device) return device;
    if (device == refused_device) return nullptr; // logged once; checked again when the pointer changes
    if (!looks_like_device(device)) {
        refused_device = device;
        device_reason = "the shader API's device pointer does not look like a Direct3D 9 device";
        log::writef("draw callbacks: %s (%p); plugins get no Direct3D device", device_reason, device);
        return nullptr;
    }
    checked_device = device;
    return device;
}

void (*internal_release_fn)() = nullptr;
void release_cached_state_blocks();

void flush_game_drawing_raw() {
    void* object = shaderapi;
    if (!object) return;
    __try {
        void** vtable = *static_cast<void***>(object);
        reinterpret_cast<void (__fastcall*)(void*, void*)>(vtable[slot_flush])(object, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// ---- MaterialSystem.dll (SHA-256 e7e694c7...): IMaterialSystem ("VMaterialSystem074", the object
// at rva 0x4f730, vtable rva 0x49708). Slots 118 AddReleaseFunc, 119 RemoveReleaseFunc, 120
// AddRestoreFunc, 121 RemoveRestoreFunc: `void (*)()` lists that ReleaseShaderObjects (rva 0x5420) and
// RestoreShaderObjects (rva 0x5500) call around every device Reset (shaderapidx9: CheckDeviceLost and
// the mode change paths). Slot 121 shrinks the list even when the function is missing: BLSE never
// removes its functions (they stay valid for the process lifetime).
constexpr std::uint32_t rva_material_system = 0x4f730, rva_material_vtable = 0x49708;
constexpr int slot_add_release = 118, slot_add_restore = 120;
constexpr std::uint32_t rva_add_release = 0x5180, rva_remove_release = 0x5260, rva_add_restore = 0x52d0, rva_remove_restore = 0x53b0;
const unsigned char add_release_code[] = {0x53, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0xD4, 0x00, 0x00, 0x00, 0x57, 0x8B};
const unsigned char remove_release_code[] = {0x56, 0x8B, 0xF1, 0x8B, 0x96, 0xDC, 0x00, 0x00, 0x00, 0x33, 0xC0, 0x85};
const unsigned char add_restore_code[] = {0x53, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0xE8, 0x00, 0x00, 0x00, 0x57, 0x8B};
const unsigned char remove_restore_code[] = {0x56, 0x8B, 0xF1, 0x8B, 0x96, 0xF0, 0x00, 0x00, 0x00, 0x33, 0xC0, 0x85};
HMODULE watched = nullptr;     // the MaterialSystem.dll our functions are registered with
HMODULE watch_failed = nullptr; // a MaterialSystem.dll the checks failed for (not retried)
const char* watch_reason = "the device is not watched yet";

void notify(int event) {
    void* device = raw_device();
    ++running;
    const std::size_t count = device_listeners.size(); // additions wait for the next event
    for (std::size_t i = 0; i < count; ++i) {
        const DeviceEntry e = device_listeners[i];
        if (e.dead) continue;
        try { e.fn(e.user, event, device); } catch (...) {}
    }
    --running;
    sweep();
}
void on_release() {
    if (lost) return;
    lost = true;
    log::write("draw callbacks: the Direct3D device is being reset (plugins release their resources)");
    release_cached_state_blocks();
    if (internal_release_fn) { try { internal_release_fn(); } catch (...) {} }
    notify(device_lost);
}
void on_restore() {
    if (!lost) return;
    lost = false;
    log::write("draw callbacks: the Direct3D device was reset");
    notify(device_reset);
}

typedef void (*ShaderObjectsFn)();
bool watch_device() {
    // Cached per engine start (draw_callbacks_engine_restart clears watched / watch_failed).
    if (watched) return true;
    HMODULE m = GetModuleHandleW(L"MaterialSystem.dll");
    if (!m) { watch_reason = "MaterialSystem.dll is not loaded"; return false; }
    if (m == watch_failed) return false;
    watched = nullptr;
    lost = false; // a material system loaded again starts with a working device
    auto* base = reinterpret_cast<unsigned char*>(m);
    void* object = create_interface(m, "VMaterialSystem074");
    void* vtable = nullptr;
    void* add_release = nullptr;
    void* add_restore = nullptr;
    void* remove_release = nullptr;
    void* remove_restore = nullptr;
    void** slots = nullptr;
    bool ok = object == base + rva_material_system && read_pointer(object, vtable) && vtable == base + rva_material_vtable;
    if (ok) {
        slots = static_cast<void**>(vtable);
        ok = read_pointer(slots + slot_add_release, add_release) && read_pointer(slots + slot_add_release + 1, remove_release) &&
             read_pointer(slots + slot_add_restore, add_restore) && read_pointer(slots + slot_add_restore + 1, remove_restore) &&
             add_release == base + rva_add_release && remove_release == base + rva_remove_release && add_restore == base + rva_add_restore &&
             remove_restore == base + rva_remove_restore && bytes_at(base + rva_add_release, add_release_code, sizeof(add_release_code)) &&
             bytes_at(base + rva_remove_release, remove_release_code, sizeof(remove_release_code)) &&
             bytes_at(base + rva_add_restore, add_restore_code, sizeof(add_restore_code)) &&
             bytes_at(base + rva_remove_restore, remove_restore_code, sizeof(remove_restore_code));
    }
    if (!ok) {
        watch_failed = m;
        watch_reason = "MaterialSystem.dll is not the analyzed version (device resets could not be passed on)";
        log::write("draw callbacks: MaterialSystem.dll is not the analyzed version; plugins get no Direct3D device (resets could not be passed on)");
        return false;
    }
    typedef void (__fastcall* AddFn)(void*, void*, ShaderObjectsFn);
    __try {
        reinterpret_cast<AddFn>(add_release)(object, nullptr, &on_release);
        reinterpret_cast<AddFn>(add_restore)(object, nullptr, &on_restore);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        watch_failed = m;
        watch_reason = "registering with the material system failed";
        return false;
    }
    watched = m;
    watch_reason = "";
    log::write("draw callbacks: watching the Direct3D device (the material system's release/restore functions)");
    return true;
}

// Persistent per-device state blocks reused via Capture()/Apply() to avoid allocating and freeing
// driver state blocks every frame. Released on device change, device loss, and engine restart.
IDirect3DStateBlock9* cached_hud_sb = nullptr;
IDirect3DDevice9* cached_hud_sb_dev = nullptr;
bool cached_hud_sb_in_use = false;
bool cached_hud_sb_failed = false;

IDirect3DStateBlock9* cached_all_sb = nullptr;
IDirect3DDevice9* cached_all_sb_dev = nullptr;
bool cached_all_sb_in_use = false;
bool cached_all_sb_failed = false;

void release_cached_hud_sb() {
    if (cached_hud_sb) {
        __try { cached_hud_sb->Release(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        cached_hud_sb = nullptr;
    }
    cached_hud_sb_dev = nullptr;
    cached_hud_sb_in_use = false;
    cached_hud_sb_failed = false;
}

void release_cached_all_sb() {
    if (cached_all_sb) {
        __try { cached_all_sb->Release(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        cached_all_sb = nullptr;
    }
    cached_all_sb_dev = nullptr;
    cached_all_sb_in_use = false;
    cached_all_sb_failed = false;
}

void release_cached_state_blocks() {
    release_cached_hud_sb();
    release_cached_all_sb();
}

// Records only the ~50 D3D9 pipeline states that hud_d3d9.cpp modifies (shaders, vertex decl/FVF,
// stream 0, stage 0 texture/samplers, stages 0-1 TSS, 22 render states, viewport, scissor rect)
// so Capture()/Apply() avoids snapshotting and restoring all ~500 states in D3DSBT_ALL.
IDirect3DStateBlock9* create_minimal_hud_sb(IDirect3DDevice9* d) {
    if (FAILED(d->BeginStateBlock())) return nullptr;
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_LIGHTING, FALSE);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    d->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    d->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
    d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_DEPTHBIAS, 0);
    d->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
    d->SetRenderState(D3DRS_WRAP0, 0);
    d->SetRenderState(D3DRS_ANTIALIASEDLINEENABLE, FALSE);
    d->SetTextureStageState(0, D3DTSS_RESULTARG, D3DTA_CURRENT);
    d->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    d->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    d->SetSamplerState(0, D3DSAMP_MIPMAPLODBIAS, 0);
    d->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    d->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    d->SetVertexDeclaration(nullptr);
    d->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    d->SetStreamSource(0, nullptr, 0, 0);
    d->SetTexture(0, nullptr);
    D3DVIEWPORT9 vp = {0, 0, 1, 1, 0.0f, 1.0f};
    d->SetViewport(&vp);
    RECT rc = {0, 0, 1, 1};
    d->SetScissorRect(&rc);
    IDirect3DStateBlock9* sb = nullptr;
    if (FAILED(d->EndStateBlock(&sb))) return nullptr;
    return sb;
}

// The vertex streams whose offset a reused state block would lose (see D3D9SavedState). Works on a
// pure device too: GetStreamSource is not among the methods it refuses.
struct StreamOffsets {
    IDirect3DVertexBuffer9* buffers[16];
    UINT offsets[16], strides[16];
};
void read_stream_offsets(IDirect3DDevice9* d, StreamOffsets& s, UINT count) {
    std::memset(&s, 0, sizeof(s));
    for (UINT i = 0; i < count; ++i) {
        IDirect3DVertexBuffer9* vb = nullptr;
        UINT offset = 0, stride = 0;
        if (FAILED(d->GetStreamSource(i, &vb, &offset, &stride))) break; // past the device's streams
        if (!vb) continue;
        s.buffers[i] = vb; // also with offset 0: the block may hold another one
        s.offsets[i] = offset;
        s.strides[i] = stride;
    }
}
void write_stream_offsets(IDirect3DDevice9* d, StreamOffsets& s) {
    for (UINT i = 0; i < 16; ++i) {
        if (!s.buffers[i]) continue;
        d->SetStreamSource(i, s.buffers[i], s.offsets[i], s.strides[i]);
        s.buffers[i]->Release();
        s.buffers[i] = nullptr;
    }
}
void stream_offsets_out(const StreamOffsets& s, D3D9SavedState& out) {
    for (int i = 0; i < 16; ++i) {
        out.streams[i] = s.buffers[i];
        out.stream_offsets[i] = s.offsets[i];
        out.stream_strides[i] = s.strides[i];
    }
}
void stream_offsets_in(const D3D9SavedState& in, StreamOffsets& s) {
    for (int i = 0; i < 16; ++i) {
        s.buffers[i] = static_cast<IDirect3DVertexBuffer9*>(in.streams[i]);
        s.offsets[i] = in.stream_offsets[i];
        s.strides[i] = in.stream_strides[i];
    }
}

// Saved device state around one callback.
struct Saved {
    IDirect3DStateBlock9* block;
    IDirect3DSurface9* targets[4];
    IDirect3DSurface9* depth;
    bool cached_block;
    StreamOffsets streams;
};
bool save_state(IDirect3DDevice9* d, Saved& s) {
    std::memset(&s, 0, sizeof(s));
    if (!cached_all_sb_in_use && !cached_all_sb_failed) {
        if (cached_all_sb && cached_all_sb_dev != d) release_cached_all_sb();
        if (!cached_all_sb) {
            __try {
                if (FAILED(d->CreateStateBlock(D3DSBT_ALL, &cached_all_sb))) cached_all_sb = nullptr;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                cached_all_sb = nullptr;
            }
            if (cached_all_sb) cached_all_sb_dev = d;
            else cached_all_sb_failed = true;
        }
        if (cached_all_sb) {
            HRESULT hr = E_FAIL;
            __try { hr = cached_all_sb->Capture(); } __except (EXCEPTION_EXECUTE_HANDLER) { hr = E_FAIL; }
            if (SUCCEEDED(hr)) {
                cached_all_sb_in_use = true;
                s.block = cached_all_sb;
                s.cached_block = true;
            } else {
                release_cached_all_sb();
                cached_all_sb_failed = true;
            }
        }
    }
    __try {
        if (!s.block && FAILED(d->CreateStateBlock(D3DSBT_ALL, &s.block))) s.block = nullptr;
        if (s.cached_block) read_stream_offsets(d, s.streams, 16);
        for (DWORD i = 0; i < 4; ++i)
            if (FAILED(d->GetRenderTarget(i, &s.targets[i]))) s.targets[i] = nullptr;
        if (FAILED(d->GetDepthStencilSurface(&s.depth))) s.depth = nullptr;
        return s.block && s.targets[0];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void restore_state(IDirect3DDevice9* d, Saved& s) {
    __try {
        if (s.targets[0]) {
            // Target 0 first: setting it resets the viewport, which the state block then puts back.
            d->SetRenderTarget(0, s.targets[0]);
            for (DWORD i = 1; i < 4; ++i) d->SetRenderTarget(i, s.targets[i]);
            d->SetDepthStencilSurface(s.depth);
        }
        if (s.block) s.block->Apply();
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try { write_stream_offsets(d, s.streams); } __except (EXCEPTION_EXECUTE_HANDLER) {} // also gives the buffers back
    __try {
        if (s.block) {
            if (s.cached_block) cached_all_sb_in_use = false;
            else s.block->Release();
        }
        for (auto* t : s.targets) if (t) t->Release();
        if (s.depth) s.depth->Release();
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// Logged once per device: how the game created it (a pure device keeps no state copy in the runtime:
// state blocks are then captured by the driver) and whether saving the state works.
void* described_device = nullptr;
bool save_failure_logged = false;
void describe_device(IDirect3DDevice9* d) {
    if (d == described_device) return;
    described_device = d;
    save_failure_logged = false;
    D3DDEVICE_CREATION_PARAMETERS p = {};
    HRESULT hr = E_FAIL;
    __try { hr = d->GetCreationParameters(&p); } __except (EXCEPTION_EXECUTE_HANDLER) { hr = E_FAIL; }
    if (FAILED(hr)) { log::writef("draw callbacks: Direct3D device %p (creation parameters unavailable, 0x%08lX)", static_cast<void*>(d), static_cast<unsigned long>(hr)); return; }
    log::writef("draw callbacks: Direct3D device %p, behavior flags 0x%lX%s", static_cast<void*>(d), static_cast<unsigned long>(p.BehaviorFlags),
                (p.BehaviorFlags & D3DCREATE_PUREDEVICE) ? " (a pure device)" : "");
}
void call_draw(const DrawEntry& e, const DrawFrame& frame) {
    try { e.fn(e.user, frame); } catch (...) {}
}
}

bool add_draw_callback(Owner owner, int when, DrawCallback fn, void* user) {
    if (!fn || (when != draw_before_overlay && when != draw_after_overlay)) return false;
    draws.push_back({owner, when, fn, user, false});
    watch_device();
    return true;
}
bool remove_draw_callback(Owner owner, int when, DrawCallback fn, void* user) {
    for (auto& e : draws)
        if (!e.dead && e.owner == owner && e.when == when && e.fn == fn && e.user == user) { e.dead = true; sweep(); return true; }
    return false;
}
bool add_device_callback(Owner owner, DeviceCallback fn, void* user) {
    if (!fn) return false;
    device_listeners.push_back({owner, fn, user, false});
    watch_device();
    return true;
}
bool remove_device_callback(Owner owner, DeviceCallback fn, void* user) {
    for (auto& e : device_listeners)
        if (!e.dead && e.owner == owner && e.fn == fn && e.user == user) { e.dead = true; sweep(); return true; }
    return false;
}
void draw_remove_owner(Owner owner) {
    for (auto& e : draws) if (e.owner == owner) e.dead = true;
    for (auto& e : device_listeners) if (e.owner == owner) e.dead = true;
    sweep();
}
std::size_t draw_callback_count() { return static_cast<std::size_t>(std::count_if(draws.begin(), draws.end(), [](const DrawEntry& e) { return !e.dead; })); }
std::size_t device_callback_count() {
    return static_cast<std::size_t>(std::count_if(device_listeners.begin(), device_listeners.end(), [](const DeviceEntry& e) { return !e.dead; }));
}
bool draw_callbacks_active() { return !draws.empty(); }
bool draw_callbacks_active_phase(int when) {
    for (const auto& e : draws) if (!e.dead && e.when == when) return true;
    return false;
}

void run_draw_callbacks(DrawFrame frame) {
    if (frame.when == draw_before_overlay) ++frames;
    bool any = false;
    for (const auto& e : draws) any = any || (!e.dead && e.when == frame.when);
    if (!any) return;
    frame.frame = frames;
    frame.device = d3d9_device();
    auto* device = static_cast<IDirect3DDevice9*>(frame.device);
    bool flushed = false;
    ++running;
    const std::size_t count = draws.size(); // additions wait for the next dispatch of this phase
    for (std::size_t i = 0; i < count; ++i) {
        const DrawEntry e = draws[i]; // a copy: a callback may add callbacks (the vector may move)
        if (e.dead || e.when != frame.when) continue;
        if (!device) { call_draw(e, frame); continue; }
        if (!flushed) { flush_game_drawing_raw(); describe_device(device); flushed = true; } // the game's pending quads first
        Saved saved;
        if (!save_state(device, saved)) {
            if (!save_failure_logged) {
                save_failure_logged = true;
                log::writef("draw callbacks: the device state could not be saved (state block %s, render target %s); plugins draw without "
                            "the device", saved.block ? "made" : "failed", saved.targets[0] ? "read" : "failed");
            }
            restore_state(device, saved); // releases what was taken
            DrawFrame without = frame;
            without.device = nullptr;
            call_draw(e, without);
            continue;
        }
        call_draw(e, frame);
        restore_state(device, saved);
    }
    --running;
    sweep();
}

void* d3d9_device() {
    if (!watch_device() || lost) return nullptr;
    return raw_device();
}
const char* d3d9_unavailable_reason() {
    if (!watch_device()) return watch_reason;
    if (lost) return "the device is lost (being reset)";
    if (!shaderapi_object()) return shaderapi_reason;
    return raw_device() ? "" : device_reason;
}
bool d3d9_device_lost() { return lost; }

void draw_callbacks_engine_restart() {
    release_cached_state_blocks();
    if (internal_release_fn) { try { internal_release_fn(); } catch (...) {} }
    watched = nullptr;
    watch_failed = nullptr;
    watch_reason = "the device is not watched yet";
    shaderapi_checked = nullptr;
    shaderapi = nullptr;
    checked_device = nullptr;
    refused_device = nullptr;
    lost = false;
    if (draw_callback_count() || device_callback_count()) watch_device();
}

void flush_game_drawing() { flush_game_drawing_raw(); }

bool d3d9_save_state(void* device, D3D9SavedState& out) {
    std::memset(&out, 0, sizeof(out));
    if (!device) return false;
    auto* d = static_cast<IDirect3DDevice9*>(device);
    Saved s;
    const bool ok = save_state(d, s);
    if (!ok) {
        restore_state(d, s);
        return false;
    }
    out.block = s.block;
    for (int i = 0; i < 4; ++i) out.targets[i] = s.targets[i];
    out.depth = s.depth;
    out.reused = s.cached_block;
    stream_offsets_out(s.streams, out);
    return true;
}

void d3d9_restore_state(void* device, D3D9SavedState& in) {
    if (!device) return;
    Saved s;
    s.cached_block = in.reused;
    s.block = static_cast<IDirect3DStateBlock9*>(in.block);
    stream_offsets_in(in, s.streams);
    for (int i = 0; i < 4; ++i) s.targets[i] = static_cast<IDirect3DSurface9*>(in.targets[i]);
    s.depth = static_cast<IDirect3DSurface9*>(in.depth);
    restore_state(static_cast<IDirect3DDevice9*>(device), s);
    std::memset(&in, 0, sizeof(in));
}

bool d3d9_save_hud_state(void* device, D3D9SavedState& out) {
    std::memset(&out, 0, sizeof(out));
    if (!device) return false;
    auto* d = static_cast<IDirect3DDevice9*>(device);
    if (!cached_hud_sb_in_use && !cached_hud_sb_failed) {
        if (cached_hud_sb && cached_hud_sb_dev != d) release_cached_hud_sb();
        if (!cached_hud_sb) {
            __try { cached_hud_sb = create_minimal_hud_sb(d); } __except (EXCEPTION_EXECUTE_HANDLER) { cached_hud_sb = nullptr; }
            if (cached_hud_sb) cached_hud_sb_dev = d;
            else cached_hud_sb_failed = true;
        }
        if (cached_hud_sb) {
            HRESULT hr = E_FAIL;
            __try { hr = cached_hud_sb->Capture(); } __except (EXCEPTION_EXECUTE_HANDLER) { hr = E_FAIL; }
            if (SUCCEEDED(hr)) {
                cached_hud_sb_in_use = true;
                out.block = cached_hud_sb;
                out.reused = true;
                StreamOffsets streams; // the HUD pass only uses stream 0
                __try { read_stream_offsets(d, streams, 1); } __except (EXCEPTION_EXECUTE_HANDLER) { std::memset(&streams, 0, sizeof(streams)); }
                stream_offsets_out(streams, out);
                return true;
            }
            release_cached_hud_sb();
            cached_hud_sb_failed = true;
        }
    }
    IDirect3DStateBlock9* block = nullptr;
    __try {
        if (FAILED(d->CreateStateBlock(D3DSBT_ALL, &block))) block = nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        block = nullptr;
    }
    out.block = block;
    return block != nullptr;
}

void d3d9_restore_hud_state(void* device, D3D9SavedState& in) {
    auto* block = static_cast<IDirect3DStateBlock9*>(in.block);
    if (block) {
        __try { block->Apply(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (in.reused) {
            StreamOffsets streams;
            stream_offsets_in(in, streams);
            __try { write_stream_offsets(static_cast<IDirect3DDevice9*>(device), streams); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            cached_hud_sb_in_use = false;
        } else {
            __try { block->Release(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }
    std::memset(&in, 0, sizeof(in));
}

void set_internal_device_release(void (*fn)()) { internal_release_fn = fn; }

bool device_plausible_for_tests(void* device) { return looks_like_device(device); }
void simulate_device_release_for_tests() { on_release(); }
void simulate_device_restore_for_tests() { on_restore(); }
}
