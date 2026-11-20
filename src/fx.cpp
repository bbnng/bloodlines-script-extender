// Particle effects: the game backend and wiring (fx.h). Addresses are the analyzed build's (client.dll
// e88beae0..., vampire.dll c546f4de..., engine.dll 9d00b2c1...; Steam and GOG, Unofficial Patch 12);
// every function and field is checked by its bytes before use (absolute operands masked, so a
// relocated DLL passes), and a failed check turns that part off with one log line.
#include "fx.h"
#include "fx_screen.h"
#include "damage.h"
#include "game_entities.h"
#include "game_events.h"
#include "game_files.h"
#include "gameplay_events.h"
#include "log.h"
#include "models.h"
#include "module_check.h"
#include "patch_registry.h"
#include "python_module.h"
#include "world.h"
#include <windows.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
namespace blse {
namespace {
unsigned long main_thread = 0;
void (*log_fn)(const char*) = nullptr;

// ---------------------------------------------------------------- guarded memory and calls
bool read_u32(const void* p, std::uint32_t& out) {
    __try { out = *static_cast<const volatile std::uint32_t*>(p); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_u32(void* p, std::uint32_t v) {
    __try { *static_cast<volatile std::uint32_t*>(p) = v; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_float(void* p, float v) {
    __try { *static_cast<volatile float*>(p) = v; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* read_ptr(const void* p) {
    std::uint32_t v = 0;
    return read_u32(p, v) ? reinterpret_cast<void*>(static_cast<std::uintptr_t>(v)) : nullptr;
}
// Compares code with a pattern; mask 0 bytes are skipped (absolute addresses, relative calls). Code a
// plugin or BLSE hooked through BLSE (Engine Fixes hooks the particle simulate function at the first
// level load) is compared as it was before the hook: the registry's original bytes stand in for the
// patched ones, the rest must still match. BLSE then calls the function's start, through the hook,
// as the game does.
bool code_is(const unsigned char* at, const unsigned char* bytes, const unsigned char* mask, std::size_t n) {
    return code_or_recorded_hook(at, bytes, mask, n);
}
// The 4 bytes at `at` as they were before any recorded patch (an absolute operand in an instruction,
// or a vtable slot another mod replaced through BLSE).
std::uintptr_t operand(const void* at) {
    unsigned char b[4];
    std::uint32_t v = 0;
    if (!read_u32(at, v)) return 0;
    std::memcpy(b, &v, 4);
    patch_registry().restore_original(reinterpret_cast<std::uintptr_t>(at), b, 4);
    std::memcpy(&v, b, 4);
    return v;
}
void* original_ptr(const void* slot) { return reinterpret_cast<void*>(operand(slot)); }
// A failed check is made again at the next use (another mod's hook may appear later, at the first
// level load); its reason is logged once.
void log_once(const char*& last, const char* why, const char* format) {
    if (why == last) return;
    last = why;
    log::writef(format, why);
}
unsigned char* unchecked = nullptr;

// ---------------------------------------------------------------- client.dll
// Client-side emitters (C_EnvParticle, 0x4C0 bytes, client-only entities from a pool of 128):
//   0x100B47B0 create attached, by name (cdecl: name, const Vector* origin, const QAngle* angles,
//              C_BaseEntity* parent, int attach_type, int attach_point, float, float, float): looks
//              the definition up in the precache table (IVEngineClient slot 103, its global at
//              0x104A57D4), takes a pool slot (0x100B3560, array 0x104A1D10), sets the particle
//              index (+0x410), origin (slot 122), angles (slot 123), with a parent: attach type
//              (+0x420), attach point (+0x424), the parent's handle (+0x188), move type 11; then
//              OnDataChanged(0) (networkable +8 slot 7, 0x100AED50): turns on and asks for a client
//              think every frame (or registers with a view model). Callers: the flamethrower muzzle.
//   0x100AF150 simulate (thiscall): makes the engine emitter (+0x46C) on the first call; the game
//              calls it right after creating (the frame sweep 0x100B45D0 frees pool entries whose
//              +0x46C is 0) and from the client think. With move type 11 and the parent gone it
//              turns itself off.
//   Stop (the flamethrower's way): active +0x418 = 0, OnDataChanged(1): the engine emitter stops
//   emitting (TParticleManager004 slot 16); simulate frees it when its particles are gone.
//   Remove at once: TParticleManager004 slot 14 Destroy(+0x46C) (the manager's pointer: client global
//   0x104A581C), +0x46C = 0; the sweep frees the entity.
//   Scales: +0x428 current rate, +0x42C/0x430/0x434 red/green/blue, +0x438 mask, +0x43C size, +0x450
//   rate target (DT_EnvParticle's receive table, 0x100AE6D0).
//   The handle (+0xE4, primary slot 1) and the client entity list (0x104A6DA8: 12-byte entries,
//   +4 the entity, +8 the serial) tell whether an emitter BLSE made is still the same object: the
//   game frees finished emitters itself, and the pool may hand the memory to a new one.
//   0x10094EC0 C_BaseAnimating::LookupAttachment(name) (thiscall): the attachment index + 1, 0 none.
constexpr std::uint32_t rva_create = 0xB47B0, rva_create_body = 0xB4820, rva_simulate = 0xAF150, rva_pool_alloc = 0xB3560,
                        rva_on_data_changed = 0xAED50, rva_lookup_attachment = 0x94EC0, rva_vtable = 0x22ED24, rva_vtable_net = 0x22EC94,
                        rva_handle_getter = 0x9F060, rva_move = 0xAEC70, rva_list_pointer = 0x2B8E98, rva_list = 0x4A6DA8,
                        rva_engine_client = 0x4A57D4, rva_particle_manager = 0x4A581C, rva_sweep = 0xB45D0;
constexpr std::size_t f_particle = 0x410, f_active = 0x418, f_attach_type = 0x420, f_rate = 0x428, f_red = 0x42C, f_mask = 0x438,
                      f_size = 0x43C, f_rate_target = 0x450, f_emitter = 0x46C, f_handle = 0xE4;
constexpr int pool_size = 128, slot_move = 122, slot_lookup_particle = 103, slot_destroy = 14, slot_data_changed = 7;
// mov ecx,[engine client]; push esi; mov esi,[esp+8]; mov eax,[ecx]; push esi; call [eax+19Ch]; test eax,eax; jg
const unsigned char code_create[] = {0x8B, 0x0D, 0, 0, 0, 0, 0x56, 0x8B, 0x74, 0x24, 0x08, 0x8B, 0x01, 0x56, 0xFF, 0x90, 0x9C, 0x01, 0x00, 0x00, 0x85, 0xC0, 0x7F, 0x2C};
const unsigned char mask_create[] = {1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
// the by-index body: the stores it makes (index, attach type, attach point) and the origin/angles slots
const unsigned char code_body[] = {0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x85, 0xFF, 0x7F, 0x13};
struct Store { std::uint32_t rva; unsigned char bytes[6]; };
const Store body_stores[] = {{0xB4854, {0x89, 0xBE, 0x10, 0x04, 0x00, 0x00}}, {0xB485A, {0xFF, 0x90, 0xEC, 0x01, 0x00, 0x00}},
                             {0xB4869, {0xFF, 0x92, 0xE8, 0x01, 0x00, 0x00}}, {0xB487F, {0x89, 0x8E, 0x20, 0x04, 0x00, 0x00}},
                             {0xB4888, {0x89, 0x96, 0x24, 0x04, 0x00, 0x00}}};
const unsigned char code_simulate[] = {0x83, 0xEC, 0x44, 0x53, 0x56, 0x8B, 0xF1, 0x57, 0xC6, 0x44, 0x24, 0x0F, 0x00, 0x8B, 0x46, 0x0C, 0x8D, 0x7E, 0x0C, 0x8B, 0xCF, 0xFF, 0x50, 0x20};
// push esi; xor esi,esi; mov eax,[esi*4+pool]; test eax,eax; jz; inc esi; cmp esi,80h
const unsigned char code_pool[] = {0x56, 0x33, 0xF6, 0x8B, 0x04, 0xB5, 0, 0, 0, 0, 0x85, 0xC0, 0x74, 0x1B, 0x46, 0x81, 0xFE, 0x80, 0x00, 0x00, 0x00};
const unsigned char mask_pool[] = {1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
// the sweep tests +0x46C
const unsigned char code_sweep[] = {0x51, 0x56, 0xBE, 0, 0, 0, 0, 0x8B, 0x0E, 0x85, 0xC9, 0x74, 0x22, 0x8B, 0x81, 0x6C, 0x04, 0x00, 0x00};
const unsigned char mask_sweep[] = {1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
const unsigned char code_changed[] = {0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x8B, 0xF1, 0x57, 0xE8};
const unsigned char code_attachment[] = {0x8B, 0x44, 0x24, 0x04, 0x8B, 0x89, 0xAC, 0x06, 0x00, 0x00, 0x50, 0x51, 0xE8, 0, 0, 0, 0, 0x83, 0xC4, 0x08, 0x40, 0xC2, 0x04, 0x00};
const unsigned char mask_attachment[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1};
const unsigned char code_handle_getter[] = {0x8D, 0x81, 0xE4, 0x00, 0x00, 0x00, 0xC3};
// mov eax,[esp+4]; mov edx,[eax]; mov [ecx+2B4h],edx
const unsigned char code_move[] = {0x8B, 0x44, 0x24, 0x04, 0x8B, 0x10, 0x89, 0x91, 0xB4, 0x02, 0x00, 0x00};
// engine.dll TParticleManager004 slot 14 Destroy(handle): mov eax,[esp+4]; sub esp,0A0h; test eax,eax
const unsigned char code_destroy[] = {0x8B, 0x44, 0x24, 0x04, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00, 0x85, 0xC0, 0x74};

struct Client {
    HMODULE module = nullptr;      // the client.dll checked
    bool ok = false;
    const char* reason = "not checked yet";
    unsigned char* base = nullptr;
    void* create = nullptr;
    void* simulate = nullptr;
    void* lookup_attachment = nullptr;
    void** pool = nullptr;
    unsigned char* list = nullptr;
    void* const* engine_client = nullptr;   // where client.dll keeps its IVEngineClient*
    void* const* particle_manager = nullptr; // where client.dll keeps the TParticleManager004*
} client;

bool check_client() {
    HMODULE m = GetModuleHandleW(L"client.dll");
    if (!m) { client = Client(); client.reason = "client.dll is not loaded"; return false; }
    if (m == client.module && client.ok) return true;
    static const char* logged = nullptr;
    client = Client();
    client.module = m;
    auto* b = reinterpret_cast<unsigned char*>(m);
    client.base = b;
    const char* why = nullptr;
    if (!code_is(b + rva_create, code_create, mask_create, sizeof(code_create)) || operand(b + rva_create + 2) != reinterpret_cast<std::uintptr_t>(b + rva_engine_client))
        why = "the particle creator differs";
    else if (!code_is(b + rva_create_body, code_body, nullptr, sizeof(code_body)))
        why = "the particle creator's body differs";
    for (const Store& s : body_stores)
        if (!why && !code_is(b + s.rva, s.bytes, nullptr, sizeof(s.bytes))) why = "the particle creator's fields differ";
    if (!why && !code_is(b + rva_simulate, code_simulate, nullptr, sizeof(code_simulate))) why = "the particle simulate function differs";
    if (!why && (!code_is(b + rva_pool_alloc, code_pool, mask_pool, sizeof(code_pool)) ||
                 operand(b + rva_pool_alloc + 6) != reinterpret_cast<std::uintptr_t>(b + 0x4A1D10)))
        why = "the client particle pool differs";
    if (!why && (!code_is(b + rva_sweep, code_sweep, mask_sweep, sizeof(code_sweep)) || operand(b + rva_sweep + 3) != reinterpret_cast<std::uintptr_t>(b + 0x4A1D10)))
        why = "the client particle sweep differs";
    if (!why && !code_is(b + rva_on_data_changed, code_changed, nullptr, sizeof(code_changed))) why = "the particle's OnDataChanged differs";
    if (!why && !code_is(b + rva_lookup_attachment, code_attachment, mask_attachment, sizeof(code_attachment))) why = "LookupAttachment differs";
    if (!why && !code_is(b + rva_handle_getter, code_handle_getter, nullptr, sizeof(code_handle_getter))) why = "the entity handle getter differs";
    if (!why && !code_is(b + rva_move, code_move, nullptr, sizeof(code_move))) why = "the particle's origin setter differs";
    if (!why) {
        // The vtables: primary slots 1 (handle) and 122 (origin), networkable slot 7 (OnDataChanged).
        void* const* vt = reinterpret_cast<void* const*>(b + rva_vtable);
        void* const* net = reinterpret_cast<void* const*>(b + rva_vtable_net);
        if (original_ptr(vt + 1) != b + rva_handle_getter || original_ptr(vt + slot_move) != b + rva_move ||
            original_ptr(net + slot_data_changed) != b + rva_on_data_changed)
            why = "C_EnvParticle's tables differ";
    }
    if (!why && original_ptr(b + rva_list_pointer) != b + rva_list) why = "the client entity list differs";
    if (why) {
        client.reason = why;
        log_once(logged, why, "fx: world and entity effects are unavailable: client.dll: %s (another build or mod)");
        return false;
    }
    if (logged) log::write("fx: world and entity effects are available again (client.dll checked)");
    logged = nullptr;
    client.create = b + rva_create;
    client.simulate = b + rva_simulate;
    client.lookup_attachment = b + rva_lookup_attachment;
    client.pool = reinterpret_cast<void**>(b + 0x4A1D10);
    client.list = b + rva_list;
    client.engine_client = reinterpret_cast<void* const*>(b + rva_engine_client);
    client.particle_manager = reinterpret_cast<void* const*>(b + rva_particle_manager);
    client.ok = true;
    client.reason = "";
    return true;
}

typedef void* (__cdecl* CreateFn)(const char*, const float*, const float*, void*, int, int, float, float, float);
typedef void (__fastcall* ThisFn)(void*, void*);
typedef void (__fastcall* ThisIntFn)(void*, void*, int);
typedef void (__fastcall* ThisPtrFn)(void*, void*, const void*);
typedef int (__fastcall* LookupFn)(void*, void*, const char*);
typedef const float* (__fastcall* VectorFn)(void*, void*);

void* call_create(const char* name, const float* origin, const float* angles, void* parent, int type, int point) {
    __try { return reinterpret_cast<CreateFn>(client.create)(name, origin, angles, parent, type, point, 1.0f, 1.0f, 1.0f); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool call_this(void* fn, void* self) {
    __try { reinterpret_cast<ThisFn>(fn)(self, nullptr); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_virtual_int(void* self, int slot, int value) {
    __try {
        void** vt = *static_cast<void***>(self);
        reinterpret_cast<ThisIntFn>(vt[slot])(self, nullptr, value);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_virtual_ptr(void* self, int slot, const void* value) {
    __try {
        void** vt = *static_cast<void***>(self);
        reinterpret_cast<ThisPtrFn>(vt[slot])(self, nullptr, value);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
int call_virtual_lookup(void* self, int slot, const char* name) {
    __try {
        void** vt = *static_cast<void***>(self);
        return reinterpret_cast<LookupFn>(vt[slot])(self, nullptr, name);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
int call_lookup_attachment(void* entity, const char* name) {
    __try { return reinterpret_cast<LookupFn>(client.lookup_attachment)(entity, nullptr, name); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool render_origin(void* entity, float (&out)[3]) {
    __try {
        void* renderable = static_cast<unsigned char*>(entity) + 4;
        void** vt = *static_cast<void***>(renderable);
        const float* o = reinterpret_cast<VectorFn>(vt[1])(renderable, nullptr);
        if (!o) return false;
        for (int i = 0; i < 3; ++i) out[i] = o[i];
        return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The definition's index in the client's precache table (0 or less: not there yet).
int client_particle_index(const char* name) {
    void* engine_client = read_ptr(client.engine_client);
    if (!engine_client || !is_code(read_ptr(read_ptr(engine_client)))) return -1;
    return call_virtual_lookup(engine_client, slot_lookup_particle, name);
}

void* client_entity_at(int index) {
    if (index <= 0 || index >= max_entities) return nullptr;
    return read_ptr(client.list + 12 * index + 4);
}

// True if `emitter` is still the emitter BLSE made (handle `handle`) and still in the pool.
bool emitter_alive(void* emitter, std::uint32_t handle) {
    if (!client.ok || !emitter || client.module != GetModuleHandleW(L"client.dll")) return false;
    const int index = static_cast<int>(handle & 0x1FFF);
    std::uint32_t serial = 0;
    if (read_ptr(client.list + 12 * index + 4) != emitter || !read_u32(client.list + 12 * index + 8, serial) || serial != (handle >> 13))
        return false;
    bool in_pool = false;
    for (int i = 0; i < pool_size && !in_pool; ++i) in_pool = read_ptr(client.pool + i) == emitter;
    std::uint32_t engine_emitter = 0;
    return in_pool && read_u32(static_cast<unsigned char*>(emitter) + f_emitter, engine_emitter) && engine_emitter != 0;
}

void client_options(void* emitter, const FxOptions& o) {
    auto* e = static_cast<unsigned char*>(emitter);
    if (o.rate_set) { write_float(e + f_rate_target, o.rate); write_float(e + f_rate, o.rate); }
    if (o.color_set) {
        write_float(e + f_red, static_cast<float>((o.rgb >> 16) & 0xFF) / 255.0f);
        write_float(e + f_red + 4, static_cast<float>((o.rgb >> 8) & 0xFF) / 255.0f);
        write_float(e + f_red + 8, static_cast<float>(o.rgb & 0xFF) / 255.0f);
    }
    if (o.alpha_set) write_float(e + f_mask, o.alpha);
    if (o.size_set) write_float(e + f_size, o.size);
}

// ---------------------------------------------------------------- engine.dll: precache
// IVEngineServer ("VEngineServer014") slot 17 PrecacheParticle(name, preload) (0x20108930): a name
// starting with a byte <= ' ' and a full table both end the game (Host_Error). The table
// ("particleprecache", 256 entries, made at every map's server start) is the server string table
// container's (0x201A8238 -> CNetworkStringTableContainerServer) table id at 0x212FF588, both read
// from the instructions of 0x200F8290 (PrecacheParticle's worker); container slot 1 is its string
// count (table +0x28), slot 2 its size (table +0xC).
constexpr std::uint32_t rva_precache = 0x108930, rva_precache_worker = 0xF8290;
constexpr int slot_precache = 17, slot_strings = 1, slot_max_strings = 2;
const unsigned char code_precache[] = {0x56, 0x8B, 0x74, 0x24, 0x08, 0x80, 0x3E, 0x20, 0x7F, 0x0E, 0x56, 0x68, 0, 0, 0, 0, 0xE8};
const unsigned char mask_precache[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1};
const unsigned char code_worker[] = {0x8A, 0x44, 0x24, 0x08, 0x83, 0xEC, 0x08, 0x84, 0xC0, 0x53, 0x56, 0x57, 0xBB, 0x01, 0x00, 0x00, 0x00, 0x74, 0x05,
                                     0xBB, 0x09, 0x00, 0x00, 0x00, 0x8B, 0x7C, 0x24, 0x18, 0x8B, 0x0D, 0, 0, 0, 0, 0x8D, 0x54, 0x24, 0x0C, 0x52, 0x8B, 0x15};
const unsigned char mask_worker[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1};
// container slots 1 and 2: mov eax,[esp+4]; test eax,eax; jl; cmp eax,[ecx+14h]; jge; mov ecx,[ecx+8]; mov ecx,[ecx+eax*4]; test ecx,ecx; jnz
const unsigned char code_container_slot[] = {0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x7C, 0x0F, 0x3B, 0x41, 0x14, 0x7D, 0x0A, 0x8B, 0x49, 0x08, 0x8B, 0x0C, 0x81, 0x85, 0xC9, 0x75, 0x05};
struct Engine {
    HMODULE module = nullptr;
    bool ok = false;
    const char* reason = "not checked yet";
    void* server = nullptr;      // IVEngineServer
    void* precache = nullptr;
    void* const* container = nullptr; // where engine.dll keeps the container pointer
    const int* table_id = nullptr;
} engine;

typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
bool check_engine() {
    HMODULE m = GetModuleHandleW(L"engine.dll");
    if (!m) { engine = Engine(); engine.reason = "engine.dll is not loaded"; return false; }
    if (m == engine.module && engine.ok) return true;
    static const char* logged = nullptr;
    engine = Engine();
    engine.module = m;
    auto* b = reinterpret_cast<unsigned char*>(m);
    const char* why = nullptr;
    auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(m, "CreateInterface"));
    void* server = nullptr;
    if (create) { __try { server = create("VEngineServer014", nullptr); } __except (EXCEPTION_EXECUTE_HANDLER) { server = nullptr; } }
    if (!server || !module_contains(m, server)) why = "VEngineServer014 is missing";
    else if (original_ptr(static_cast<void* const*>(read_ptr(server)) + slot_precache) != b + rva_precache ||
             !code_is(b + rva_precache, code_precache, mask_precache, sizeof(code_precache)))
        why = "PrecacheParticle differs";
    else if (!code_is(b + rva_precache_worker, code_worker, mask_worker, sizeof(code_worker)))
        why = "PrecacheParticle's worker differs";
    std::uintptr_t container_at = 0, table_at = 0;
    if (!why) {
        container_at = operand(b + rva_precache_worker + 30);
        table_at = operand(b + rva_precache_worker + 41);
        void* container = read_ptr(reinterpret_cast<void*>(container_at));
        void* const* vt = container ? static_cast<void* const*>(read_ptr(container)) : nullptr;
        if (!module_contains(m, reinterpret_cast<void*>(container_at)) || !module_contains(m, reinterpret_cast<void*>(table_at)) || !vt ||
            !module_contains(m, vt) || !code_is(static_cast<unsigned char*>(original_ptr(vt + slot_strings)), code_container_slot, nullptr, sizeof(code_container_slot)) ||
            !code_is(static_cast<unsigned char*>(original_ptr(vt + slot_max_strings)), code_container_slot, nullptr, sizeof(code_container_slot)))
            why = "the precache string table differs";
    }
    if (why) {
        engine.reason = why;
        log_once(logged, why, "fx: effects are unavailable: engine.dll: %s (another build or mod)");
        return false;
    }
    logged = nullptr;
    engine.server = server;
    engine.precache = b + rva_precache;
    engine.container = reinterpret_cast<void* const*>(container_at);
    engine.table_id = reinterpret_cast<const int*>(table_at);
    engine.ok = true;
    engine.reason = "";
    return true;
}

typedef int (__fastcall* PrecacheFn)(void*, void*, const char*, int);
typedef int (__fastcall* ContainerFn)(void*, void*, int);
bool table_room(int& count, int& size) {
    count = size = -1;
    void* container = read_ptr(engine.container);
    std::uint32_t id = 0;
    if (!container || !read_u32(engine.table_id, id)) return false;
    __try {
        void** vt = *static_cast<void***>(container);
        count = reinterpret_cast<ContainerFn>(vt[slot_strings])(container, nullptr, static_cast<int>(id));
        size = reinterpret_cast<ContainerFn>(vt[slot_max_strings])(container, nullptr, static_cast<int>(id));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return size > 0 && count >= 0 && count <= size;
}
int call_precache(const char* name) {
    __try { return reinterpret_cast<PrecacheFn>(engine.precache)(engine.server, nullptr, name, 1); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

constexpr int precache_headroom = 16; // entries left for the game's own late precaches
std::map<std::string, bool> definition_files; // lower-case name -> particles/<name>.txt exists

bool definition_exists(const std::string& name) {
    std::string key = name;
    for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto it = definition_files.find(key);
    if (it != definition_files.end()) return it->second;
    unsigned char head[4];
    unsigned total = 0;
    const bool found = read_game_file_start(("particles/" + name + ".txt").c_str(), head, sizeof(head), total) >= 0;
    if (definition_files.size() < 4096) definition_files[key] = found;
    return found;
}

// ---------------------------------------------------------------- vampire.dll (server)
// CBasePlayer::InputPlayHUDParticle (0x1015F150): CreateEnvParticle(name) (an env_particle, precached
// and spawned), its handle kept at player+0x1E3C (stores at 0x1015F234 and 0x1015F23C), then
// AttachToEntity(view model, 14 ScreenCenter, "") (slot 243): one effect at a time, first person only.
// BLSE puts the player's previous handle back after each call, so the game's own Play/StopHUDParticle
// keep working and BLSE's effects are its own. The env_particle's networked fields (DT_EnvParticle,
// 0x100FA840, pushes checked): red/green/blue/mask/size scales +0x464..+0x474, rate target +0x48C,
// the third-person flag +0x4A0.
constexpr std::uint32_t rva_hud_store1 = 0x15F234, rva_hud_store2 = 0x15F23C;
constexpr std::size_t player_hud_particle = 0x1E3C, player_view_models = 0x2308, s_red = 0x464, s_mask = 0x470, s_size = 0x474;
struct Push { std::uint32_t rva; std::uint32_t value; };
const Push send_pushes[] = {{0xFA9AD, 0x464}, {0xFA9D3, 0x468}, {0xFA9FC, 0x46C}, {0xFAA22, 0x470}, {0xFAA4B, 0x474}, {0xFA935, 0x48C}, {0xFAB07, 0x4A0}};
const unsigned char code_hud_store1[] = {0x89, 0x86, 0x3C, 0x1E, 0x00, 0x00};
const unsigned char code_hud_store2[] = {0x89, 0xBE, 0x3C, 0x1E, 0x00, 0x00};
struct Server {
    HMODULE module = nullptr;
    bool ok = false;
    const char* reason = "not checked yet";
} server;

bool check_server() {
    HMODULE m = GetModuleHandleW(L"vampire.dll");
    if (!m) { server = Server(); server.reason = "vampire.dll is not loaded"; return false; }
    if (m == server.module && server.ok) return true;
    static const char* logged = nullptr;
    server = Server();
    server.module = m;
    auto* b = reinterpret_cast<unsigned char*>(m);
    const char* why = nullptr;
    if (!code_is(b + rva_hud_store1, code_hud_store1, nullptr, sizeof(code_hud_store1)) ||
        !code_is(b + rva_hud_store2, code_hud_store2, nullptr, sizeof(code_hud_store2)))
        why = "PlayHUDParticle differs";
    for (const Push& p : send_pushes) {
        unsigned char bytes[5] = {0x68, static_cast<unsigned char>(p.value), static_cast<unsigned char>(p.value >> 8), 0, 0};
        if (!why && !code_is(b + p.rva, bytes, nullptr, sizeof(bytes))) why = "env_particle's networked fields differ";
    }
    if (why) {
        server.reason = why;
        log_once(logged, why, "fx: screen effects are unavailable: vampire.dll: %s (another build or mod)");
        return false;
    }
    logged = nullptr;
    server.ok = true;
    server.reason = "";
    return true;
}

bool entity_named_ours(const void* e, std::uint32_t serial) {
    if (!e) return false;
    char want[32];
    std::snprintf(want, sizeof(want), "blse_fx_%u", serial);
    return entity_name(e) == want;
}

std::string format_float(float v) {
    char t[32];
    std::snprintf(t, sizeof(t), "%.2f", v); // rounded: fire_input keeps every distinct value text
    return t;
}

void server_options(std::uint32_t handle, const FxOptions& o) {
    void* e = const_cast<void*>(entity_from_handle(handle));
    if (!e) return;
    auto* p = static_cast<unsigned char*>(e);
    if (o.rate_set) fire_input(handle, "SetRateScale", format_float(o.rate).c_str(), 0xFFFFFFFFu);
    if (o.color_set) {
        write_float(p + s_red, static_cast<float>((o.rgb >> 16) & 0xFF) / 255.0f);
        write_float(p + s_red + 4, static_cast<float>((o.rgb >> 8) & 0xFF) / 255.0f);
        write_float(p + s_red + 8, static_cast<float>(o.rgb & 0xFF) / 255.0f);
    }
    if (o.alpha_set) write_float(p + s_mask, o.alpha);
    if (o.size_set) write_float(p + s_size, o.size);
}

// ---------------------------------------------------------------- the backend
class GameBackend : public FxBackend {
public:
    const char* unavailable(FxPlaceKind kind) override {
        if (!check_engine()) return engine.reason;
        if (kind == FxPlaceKind::screen) return check_server() ? nullptr : server.reason;
        return check_client() ? nullptr : client.reason;
    }
    bool level_ready() override { return level_running() && entity_by_index(1) != nullptr; }
    FxResult check_definition(const char* definition) override { return fx_precache(definition); }

    FxMake make(FxRecord& r) override {
        if (r.place.kind == FxPlaceKind::screen) return make_screen(r);
        return make_client(r);
    }
    // Dead as BLSE's kill check sees it (damage.h): health 0 or less, or the life state not alive.
    bool entity_dead(const FxRecord& r) override {
        // The entity it was made on (its handle): once that is gone, an index would find another one.
        const void* e = r.server_handle ? entity_from_handle(r.server_handle) : entity_from_ref(r.place.entity);
        std::uint32_t health = 0, life = 0;
        if (!e || !read_u32(static_cast<const unsigned char*>(e) + entity_health, health) ||
            !read_u32(static_cast<const unsigned char*>(e) + entity_life_state, life))
            return false;
        return static_cast<std::int32_t>(health) <= 0 || life != 0;
    }
    bool alive(const FxRecord& r) override {
        if (r.place.kind == FxPlaceKind::screen) {
            const void* e = entity_from_handle(r.server_handle);
            return e && entity_named_ours(e, r.serial);
        }
        if (!emitter_alive(r.emitter, r.client_handle)) return false;
        if (r.place.kind == FxPlaceKind::entity && r.place.attach == FxAttach::origin && !entity_from_handle(r.server_handle)) {
            // Not parented in the game (BLSE moves it): stopped here when its entity is gone.
            FxRecord copy = r;
            stop(copy, false);
            return false;
        }
        return true;
    }
    void stop(FxRecord& r, bool now) override {
        if (r.place.kind == FxPlaceKind::screen) {
            if (!entity_named_ours(entity_from_handle(r.server_handle), r.serial)) return;
            fire_input(r.server_handle, now ? "Kill" : "TurnOff", nullptr, 0xFFFFFFFFu);
            return;
        }
        if (!emitter_alive(r.emitter, r.client_handle)) return;
        auto* e = static_cast<unsigned char*>(r.emitter);
        if (now) {
            std::uint32_t handle = 0;
            void* manager = read_ptr(client.particle_manager);
            void* const* vt = manager ? static_cast<void* const*>(read_ptr(manager)) : nullptr;
            void* destroy = vt ? original_ptr(vt + slot_destroy) : nullptr;
            if (read_u32(e + f_emitter, handle) && handle && destroy && module_contains(engine.module, destroy) &&
                code_is(static_cast<unsigned char*>(destroy), code_destroy, nullptr, sizeof(code_destroy)) &&
                call_virtual_int(manager, slot_destroy, static_cast<int>(handle))) {
                write_u32(e + f_emitter, 0); // the frame sweep frees the entity
                return;
            }
        }
        write_u32(e + f_active, 0); // the flamethrower's stop: no new particles, the old ones fade
        call_virtual_int(e + 8, slot_data_changed, 1);
    }
    bool move(FxRecord& r) override {
        if (!emitter_alive(r.emitter, r.client_handle)) return false;
        return call_virtual_ptr(r.emitter, slot_move, r.place.position) && call_virtual_ptr(r.emitter, slot_move + 1, r.place.angles);
    }
    void follow(FxRecord& r) override {
        void* parent = client_entity_for(r.server_handle); // the entity it was made on (a handle: not another one at that index)
        float at[3];
        if (!parent || !render_origin(parent, at)) return;
        if (emitter_alive(r.emitter, r.client_handle)) call_virtual_ptr(r.emitter, slot_move, at);
    }
    bool apply_options(FxRecord& r) override {
        if (r.place.kind == FxPlaceKind::screen) {
            if (!entity_named_ours(entity_from_handle(r.server_handle), r.serial)) return false;
            server_options(r.server_handle, r.options);
            return true;
        }
        if (!emitter_alive(r.emitter, r.client_handle)) return false;
        client_options(r.emitter, r.options);
        return true;
    }
    void remove_entity(std::uint32_t handle) override {
        const void* e = entity_from_handle(handle);
        if (e && entity_name(e).compare(0, 8, "blse_fx_") == 0) fire_input(handle, "Kill", nullptr, 0xFFFFFFFFu);
    }
    int clear_leftovers() override {
        int n = 0;
        for (int i = 2; i < max_entities; ++i) {
            const void* e = entity_by_index(i);
            if (!e || entity_name(e).compare(0, 8, "blse_fx_") != 0) continue;
            const std::uint32_t h = entity_handle(e);
            if (h != 0xFFFFFFFFu && fire_input(h, "Kill", nullptr, 0xFFFFFFFFu)) ++n;
        }
        return n;
    }
    void switch_screen(FxRecord& r, bool on) override {
        if (entity_named_ours(entity_from_handle(r.server_handle), r.serial))
            fire_input(r.server_handle, on ? "TurnOn" : "TurnOff", nullptr, 0xFFFFFFFFu);
    }

private:
    static void* client_entity_for(std::uint32_t ref) {
        const void* e = entity_from_ref(ref);
        if (!e) return nullptr;
        const std::uint32_t h = entity_handle(e);
        return h == 0xFFFFFFFFu ? nullptr : client_entity_at(static_cast<int>(h & 0x1FFF));
    }

    FxMake fail(FxRecord& r, FxResult why, const char* text = nullptr) {
        r.error = why;
        r.last_error = text ? text : describe(why);
        return FxMake::failed;
    }

    FxMake make_client(FxRecord& r) {
        if (!check_client() || !check_engine()) return fail(r, FxResult::unavailable, client.ok ? engine.reason : client.reason);
        if (!level_ready()) return FxMake::retry;
        if (client_particle_index(r.definition.c_str()) <= 0) {
            // Not in the client's copy of the table yet: precached now (once), there next frame.
            const FxResult p = fx_precache(r.definition.c_str());
            if (p != FxResult::ok) return fail(r, p);
            r.last_error = "waiting for the precached definition to reach the client";
            return FxMake::retry;
        }
        void* parent = nullptr;
        int type = 0, point = 0;
        float origin[3] = {r.place.position[0], r.place.position[1], r.place.position[2]};
        const float* angles = r.place.angles;
        const float zero[3] = {0, 0, 0};
        if (r.place.kind == FxPlaceKind::entity) {
            angles = zero;
            const void* server_entity = entity_from_ref(r.place.entity);
            if (!server_entity) return fail(r, FxResult::no_entity);
            r.server_handle = entity_handle(server_entity); // for entity places: the entity's handle
            void* ce = client_entity_for(r.place.entity);
            if (!ce) { r.last_error = "the entity has no client-side copy yet"; return FxMake::retry; } // spawned this frame
            if (r.place.attach == FxAttach::origin) {
                if (!render_origin(ce, origin)) return fail(r, FxResult::no_entity);
            } else {
                parent = ce;
                type = fx_game_attach_type(r.place.attach);
                switch (r.place.attach) {
                case FxAttach::bone:
                    point = bone_index(r.place.entity, r.place.name.c_str());
                    if (point < 0) return fail(r, FxResult::no_bone);
                    break;
                case FxAttach::hitbox:
                    point = r.place.name.empty() ? 0 : bone_index(r.place.entity, r.place.name.c_str());
                    if (point < 0) return fail(r, FxResult::no_bone);
                    break;
                case FxAttach::attachment:
                    point = call_lookup_attachment(ce, r.place.name.c_str());
                    if (point <= 0) return fail(r, FxResult::no_bone);
                    break;
                default: // tree, tree_colors: the whole skeleton
                    point = -1;
                    break;
                }
                if (!render_origin(ce, origin)) return fail(r, FxResult::no_entity);
            }
        }
        // BLSE's share of the game's pool (the game's own client effects keep the rest).
        int used = 0;
        for (int i = 0; i < pool_size; ++i) used += read_ptr(client.pool + i) ? 1 : 0;
        if (used >= pool_size - 8) return fail(r, FxResult::full, "client.dll's particle pool is (almost) full");
        void* e = call_create(r.definition.c_str(), origin, angles, parent, type, point);
        if (!e) return fail(r, FxResult::failed);
        std::uint32_t handle = 0;
        if (read_ptr(e) != client.base + rva_vtable || !read_u32(static_cast<unsigned char*>(e) + f_handle, handle))
            return fail(r, FxResult::failed, "the game made something else");
        client_options(e, r.options);
        call_this(client.simulate, e); // as the game does right after creating: makes the engine emitter
        r.emitter = e;
        r.client_handle = handle;
        if (!emitter_alive(e, handle)) return fail(r, FxResult::failed, "the game did not start the emitter");
        return FxMake::made;
    }

    FxMake make_screen(FxRecord& r) {
        if (!check_server() || !check_engine()) return fail(r, FxResult::unavailable, server.ok ? engine.reason : server.reason);
        if (!level_ready()) return FxMake::retry;
        const FxResult p = fx_precache(r.definition.c_str()); // PlayHUDParticle would precache without checking the table
        if (p != FxResult::ok) return fail(r, p);
        auto* player = static_cast<unsigned char*>(const_cast<void*>(entity_by_index(1)));
        std::uint32_t before = 0, made = 0;
        if (!player || !read_u32(player + player_hud_particle, before)) return fail(r, FxResult::no_level);
        const bool sent = fire_input(1, "PlayHUDParticle", r.definition.c_str(), 0xFFFFFFFFu);
        read_u32(player + player_hud_particle, made);
        write_u32(player + player_hud_particle, before); // the player's own slot stays the game's
        if (!sent || made == before || !entity_from_handle(made)) return fail(r, FxResult::failed, "PlayHUDParticle made no particle");
        char name[32];
        std::snprintf(name, sizeof(name), "blse_fx_%u", r.serial);
        set_keyvalue(made, "targetname", name);
        if (r.place.screen != FxScreen::center) {
            char type[8];
            std::snprintf(type, sizeof(type), "%d", fx_game_screen_type(r.place.screen));
            fire_input(made, "SetAttachType", type, 0xFFFFFFFFu); // attaches to the view model again with this type
        }
        if (r.options.third_person) set_keyvalue(made, "hud_draw_third", "1");
        server_options(made, r.options);
        r.server_handle = made;
        return FxMake::made;
    }
};

GameBackend backend;
FxManager* manager = nullptr;
LARGE_INTEGER last_tick = {};

void on_level_ended(const char*, const void*, std::size_t, void*) { fx_manager().level_ended(); }
void on_before_save(const char*, const void*, std::size_t, void*) { fx_manager().before_save(); }
void on_saved(const char*, const void*, std::size_t, void*) { fx_manager().after_save(); }
}

FxManager& fx_manager() {
    if (!manager) {
        manager = new FxManager(backend); // never freed: lives for the process
        manager->set_log([](const char* line) { log::write(line); });
    }
    return *manager;
}

bool fx_available(FxPlaceKind kind, const char** reason) {
    const char* why = backend.unavailable(kind);
    if (reason) *reason = why ? why : "";
    return why == nullptr;
}

FxResult fx_precache(const char* definition) {
    if (!valid_fx_definition(definition)) return FxResult::invalid;
    if (!check_engine()) return FxResult::unavailable;
    if (!level_running()) return FxResult::no_level;
    if (!definition_exists(definition)) return FxResult::no_definition;
    if (check_client() && client_particle_index(definition) > 0) return FxResult::ok; // already there
    int count = 0, size = 0;
    if (!table_room(count, size)) return FxResult::unavailable;
    if (count >= size - precache_headroom) {
        log::writef("fx: '%s' not precached: the particle table has %d of %d entries", definition, count, size);
        return FxResult::table_full;
    }
    return call_precache(definition) > 0 ? FxResult::ok : FxResult::failed;
}

std::uint32_t fx_view_model(int index) {
    if (index < 0 || index > 1 || !level_running()) return 0;
    const auto* player = static_cast<const unsigned char*>(entity_by_index(1));
    std::uint32_t h = 0;
    if (!player || !read_u32(player + player_view_models + 4 * index, h)) return 0;
    const void* e = entity_from_handle(h);
    if (!e) return 0;
    const std::string cls = entity_classname(e);
    return cls.find("viewmodel") != std::string::npos ? h : 0;
}

void init_fx(MessageBus& bus, unsigned long thread, void (*log)(const char*)) {
    main_thread = thread;
    log_fn = log;
    bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, on_level_ended, nullptr);
    bus.subscribe(internal_owner, BLSE_MSG_BEFORE_LOAD, on_level_ended, nullptr);
    bus.subscribe(internal_owner, BLSE_MSG_BEFORE_SAVE, on_before_save, nullptr);
    bus.subscribe(internal_owner, BLSE_MSG_GAME_SAVED, on_saved, nullptr);
    QueryPerformanceCounter(&last_tick);
    fx_manager(); // made now, so the first frame of every level looks for BLSE entities a save brought back
}

void fx_tick() {
    if (GetCurrentThreadId() != main_thread) return;
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    const float dt = frequency.QuadPart ? static_cast<float>(static_cast<double>(now.QuadPart - last_tick.QuadPart) / static_cast<double>(frequency.QuadPart)) : 0.0f;
    last_tick = now;
    // Also with no effects: the first frame of a level removes BLSE entities a save brought back.
    if (manager && (manager->size() + manager->dying() || manager->level_start_pending())) manager->tick(dt);
    screen_overlays_tick();
}

void fx_engine_restart() {
    // client.dll is loaded again at every engine restart (engine.dll and vampire.dll may be): checked
    // again at the next use. Emitters, entity numbers and Python's effects end.
    client = Client();
    engine = Engine();
    server = Server();
    definition_files.clear();
    if (manager) manager->engine_restart(python_owner);
    screen_overlays_engine_restart(python_owner);
}

void fx_remove_owner(Owner owner) {
    if (manager) manager->remove_owner(owner);
    screen_overlays_remove_owner(owner);
}
}
