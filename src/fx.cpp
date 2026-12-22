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
#include "inline_hook.h"
#include "log.h"
#include "models.h"
#include "module_check.h"
#include "patch_registry.h"
#include "python_module.h"
#include "split_bridge.h"
#include "split_link.h"
#include "world.h"
#include <windows.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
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
                        rva_pool_init = 0xB4560, rva_pool_term = 0xB4750, rva_pool_level_shutdown = 0xB4780,
                        rva_env_alloc = 0xA1EB0, rva_env_ctor = 0xAE970, rva_env_deleting_dtor = 0xAEAC0, rva_env_init = 0xAF000, rva_env_term = 0xAF040,
                        rva_on_data_changed = 0xAED50, rva_lookup_attachment = 0x94EC0, rva_vtable = 0x22ED24, rva_vtable_net = 0x22EC94,
                        rva_handle_getter = 0x9F060, rva_move = 0xAEC70, rva_list_pointer = 0x2B8E98, rva_list_pointer_alt = 0x2B8E9C,
                        rva_list = 0x4A6DA8, rva_engine_client = 0x4A57D4, rva_particle_manager = 0x4A581C, rva_sweep = 0xB45D0,
                        rva_pool_array = 0x4A1D10, rva_pool_end = 0x4A1F10, rva_pool_flag = 0x4A1D08;
constexpr std::size_t f_particle = 0x410, f_active = 0x418, f_attach_type = 0x420, f_rate = 0x428, f_red = 0x42C, f_mask = 0x438,
                      f_size = 0x43C, f_rate_target = 0x450, f_emitter = 0x46C, f_handle = 0xE4, c_env_particle_size = 0x4C0;
constexpr int slot_deleting_dtor = 8, slot_move = 122, slot_lookup_particle = 103, slot_destroy = 14, slot_data_changed = 7;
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

// Pool expansion verification patterns (client.dll VA base 0x10000000; every xref to 0x104A1D10):
// 0x100B3560 +0x29: push 4C0h; call 0x100A1EB0; add esp,4; test eax,eax; jz +9; mov ecx,eax; call 0x100AE970
const unsigned char code_pool_alloc_body[] = {0x68, 0xC0, 0x04, 0x00, 0x00, 0xE8, 0x1D, 0xE9, 0xFE, 0xFF, 0x83, 0xC4, 0x04,
                                              0x85, 0xC0, 0x74, 0x09, 0x8B, 0xC8, 0xE8, 0xCF, 0xB3, 0xFF, 0xFF};
// 0x100B3560 +0x47: mov [esi*4+pool],eax; call 0x100AF000; mov eax,[esi*4+pool]; pop esi; retn
const unsigned char code_pool_alloc_tail[] = {0x89, 0x04, 0xB5, 0, 0, 0, 0, 0xE8, 0x4D, 0xBA, 0xFF, 0xFF,
                                              0x8B, 0x04, 0xB5, 0, 0, 0, 0, 0x5E, 0xC3};
const unsigned char mask_pool_alloc_tail[] = {1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1};
// 0x100B4560 (24B): push edi; mov ecx,80h; xor eax,eax; mov edi,pool; rep stosd; mov byte [flag],1; pop edi; retn
const unsigned char code_pool_init[] = {0x57, 0xB9, 0x80, 0x00, 0x00, 0x00, 0x33, 0xC0, 0xBF, 0, 0, 0, 0,
                                        0xF3, 0xAB, 0xC6, 0x05, 0, 0, 0, 0, 0x01, 0x5F, 0xC3};
const unsigned char mask_pool_init[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1};
// 0x100B45D0 +0x13 (39B): test eax,eax; jnz +18h; call 0x100AF040; mov ecx,[esi]; test ecx,ecx; jz +7; mov eax,[ecx]; push 1; call [eax+20h]; mov [esi],0; add esi,4; cmp esi,pool_end; jl
const unsigned char code_sweep_tail[] = {0x85, 0xC0, 0x75, 0x18, 0xE8, 0x54, 0xAA, 0xFF, 0xFF, 0x8B, 0x0E, 0x85, 0xC9, 0x74, 0x07,
                                         0x8B, 0x01, 0x6A, 0x01, 0xFF, 0x50, 0x20, 0xC7, 0x06, 0x00, 0x00, 0x00, 0x00,
                                         0x83, 0xC6, 0x04, 0x81, 0xFE, 0, 0, 0, 0, 0x7C, 0xCD};
const unsigned char mask_sweep_tail[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                         1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                         1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1};
// 0x100B4750 (36B): clears pool[0..127], HUD target slot, and initialized flag
const unsigned char code_pool_term[] = {0xB8, 0, 0, 0, 0, 0x33, 0xC9, 0x39, 0x08, 0x74, 0x02, 0x89, 0x08,
                                        0x83, 0xC0, 0x04, 0x3D, 0, 0, 0, 0, 0x7C, 0xF0, 0x89, 0x0D, 0, 0, 0, 0,
                                        0x88, 0x0D, 0, 0, 0, 0, 0xC3};
const unsigned char mask_pool_term[] = {1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1,
                                        1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0,
                                        1, 1, 0, 0, 0, 0, 1};
// 0x100B4780 (37B): level shutdown clears pool[0..127] and HUD target slot
const unsigned char code_pool_level_shutdown[] = {0xB8, 0, 0, 0, 0, 0x83, 0x38, 0x00, 0x74, 0x06,
                                                  0xC7, 0x00, 0x00, 0x00, 0x00, 0x00, 0x83, 0xC0, 0x04,
                                                  0x3D, 0, 0, 0, 0, 0x7C, 0xEB, 0xC7, 0x05, 0, 0, 0, 0,
                                                  0x00, 0x00, 0x00, 0x00, 0xC3};
const unsigned char mask_pool_level_shutdown[] = {1, 0, 0, 0, 0, 1, 1, 1, 1, 1,
                                                  1, 1, 1, 1, 1, 1, 1, 1, 1,
                                                  1, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0,
                                                  1, 1, 1, 1, 1};
// Callees of 0x100B3560 and 0x100B45D0:
const unsigned char code_env_alloc[] = {0x8B, 0x44, 0x24, 0x04, 0x50, 0x6A, 0x01, 0xE8, 0, 0, 0, 0, 0x83, 0xC4, 0x08, 0xC3};
const unsigned char mask_env_alloc[] = {1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1};
const unsigned char code_env_ctor[] = {0x56, 0x57, 0x8B, 0xF1, 0xE8, 0, 0, 0, 0, 0x33, 0xFF,
                                       0x89, 0xBE, 0x70, 0x04, 0x00, 0x00, 0x89, 0xBE, 0x74, 0x04, 0x00, 0x00};
const unsigned char mask_env_ctor[] = {1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
const unsigned char code_env_init[] = {0x51, 0x56, 0x8B, 0xF1, 0x8B, 0x0D, 0, 0, 0, 0,
                                       0x8D, 0x44, 0x24, 0x04, 0x56, 0x50, 0xE8, 0, 0, 0, 0};
const unsigned char mask_env_init[] = {1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0};
const unsigned char code_env_term[] = {0x56, 0x8B, 0xF1, 0x8B, 0x8E, 0xE4, 0x00, 0x00, 0x00,
                                       0x83, 0xF9, 0xFF, 0x74, 0x28, 0x51, 0x8B, 0xC4, 0x89, 0x08};

struct Client {
    HMODULE module = nullptr;      // the client.dll checked
    bool ok = false;
    bool pool_expanded = false;
    const char* reason = "not checked yet";
    unsigned char* base = nullptr;
    void* create = nullptr;
    void* simulate = nullptr;
    void* lookup_attachment = nullptr;
    void* env_alloc = nullptr;
    void* env_ctor = nullptr;
    void* env_init = nullptr;
    void* env_term = nullptr;
    void** pool = nullptr;
    unsigned char* list = nullptr;
    void* const* engine_client = nullptr;   // where client.dll keeps its IVEngineClient*
    void* const* particle_manager = nullptr; // where client.dll keeps the TParticleManager004*
} client;

ClientParticlePool particle_pool;
InlineHook hook_pool_alloc_obj, hook_pool_init_obj, hook_pool_sweep_obj, hook_pool_term_obj, hook_pool_level_shutdown_obj;
bool pool_full_logged = false;
const char* pool_fallback_logged = nullptr;

void* read_pool_slot(void* const* p) { return read_ptr(p); }
bool write_pool_slot(void** p, void* v) { return write_u32(p, static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(v))); }

typedef void* (__cdecl* AllocFn)(std::size_t);
typedef void* (__fastcall* CtorFn)(void*, void*);
typedef void* (__cdecl* CreateFn)(const char*, const float*, const float*, void*, int, int, float, float, float);
typedef void (__fastcall* ThisFn)(void*, void*);
typedef void (__fastcall* ThisIntFn)(void*, void*, int);
typedef void (__fastcall* ThisPtrFn)(void*, void*, const void*);
typedef int (__fastcall* LookupFn)(void*, void*, const char*);
typedef const float* (__fastcall* VectorFn)(void*, void*);

void* call_env_alloc(std::size_t bytes) {
    __try { return reinterpret_cast<AllocFn>(client.env_alloc)(bytes); } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void* call_env_ctor(void* mem) {
    __try { return reinterpret_cast<CtorFn>(client.env_ctor)(mem, nullptr); } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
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

// Expanded pool detours (client.dll 0xB3560 / 0xB4560 / 0xB45D0 / 0xB4750 / 0xB4780; all 0-arg __cdecl).
void* __cdecl hook_pool_alloc() {
    if (!client.ok || !client.pool_expanded) return nullptr;
    const int slot = particle_pool.find_free_slot(read_pool_slot);
    if (slot < 0) {
        if (!pool_full_logged) {
            pool_full_logged = true;
            log::writef("fx: expanded client particle pool full (%d/%d slots used)", particle_pool.capacity(), particle_pool.capacity());
        }
        return nullptr;
    }
    void* mem = call_env_alloc(c_env_particle_size);
    if (!mem) return nullptr;
    void* obj = call_env_ctor(mem);
    if (!obj) return nullptr;
    if (!particle_pool.store_slot(slot, obj, write_pool_slot)) {
        call_virtual_int(obj, slot_deleting_dtor, 1);
        return nullptr;
    }
    call_this(client.env_init, obj);
    return particle_pool.at(slot, read_pool_slot);
}

int __cdecl hook_pool_init() {
    int result = 0;
    if (auto orig = reinterpret_cast<int(__cdecl*)()>(hook_pool_init_obj.original())) result = orig();
    particle_pool.reset_extra();
    pool_full_logged = false;
    return result;
}

int __cdecl hook_pool_sweep() {
    int result = 0;
    if (auto orig = reinterpret_cast<int(__cdecl*)()>(hook_pool_sweep_obj.original())) result = orig();
    if (client.ok && client.pool_expanded) {
        particle_pool.sweep_extra(
            [](void* obj) {
                std::uint32_t handle = 0;
                return read_u32(static_cast<const unsigned char*>(obj) + f_emitter, handle) && handle == 0;
            },
            [](void*& slot_ref) {
                void* obj = slot_ref;
                if (!obj) return;
                call_this(client.env_term, obj);
                // Re-read slot_ref as vanilla 0x100B45EC re-reads [esi] before calling the deleting destructor.
                if (void* cur = slot_ref) call_virtual_int(cur, slot_deleting_dtor, 1);
                slot_ref = nullptr;
            });
    }
    return result;
}

void* __cdecl hook_pool_term() {
    void* result = nullptr;
    if (auto orig = reinterpret_cast<void*(__cdecl*)()>(hook_pool_term_obj.original())) result = orig();
    particle_pool.reset_extra();
    pool_full_logged = false;
    return result;
}

void* __cdecl hook_pool_level_shutdown() {
    void* result = nullptr;
    if (auto orig = reinterpret_cast<void*(__cdecl*)()>(hook_pool_level_shutdown_obj.original())) result = orig();
    particle_pool.reset_extra();
    pool_full_logged = false;
    return result;
}

void uninstall_pool_expansion() {
    hook_pool_alloc_obj.uninstall();
    hook_pool_init_obj.uninstall();
    hook_pool_sweep_obj.uninstall();
    hook_pool_term_obj.uninstall();
    hook_pool_level_shutdown_obj.uninstall();
    particle_pool.detach();
    pool_full_logged = false;
}

bool install_pool_expansion(unsigned char* b) {
    const std::uintptr_t pool_va = reinterpret_cast<std::uintptr_t>(b + rva_pool_array);
    const std::uintptr_t pool_end_va = reinterpret_cast<std::uintptr_t>(b + rva_pool_end);
    const std::uintptr_t flag_va = reinterpret_cast<std::uintptr_t>(b + rva_pool_flag);
    const std::uintptr_t list_ptr_alt_va = reinterpret_cast<std::uintptr_t>(b + rva_list_pointer_alt);
    const char* why = nullptr;
    if (!code_is(b + rva_pool_alloc + 0x29, code_pool_alloc_body, nullptr, sizeof(code_pool_alloc_body)) ||
        !code_is(b + rva_pool_alloc + 0x47, code_pool_alloc_tail, mask_pool_alloc_tail, sizeof(code_pool_alloc_tail)) ||
        operand(b + rva_pool_alloc + 0x4A) != pool_va || operand(b + rva_pool_alloc + 0x56) != pool_va)
        why = "pool allocator body differs";
    else if (!code_is(b + rva_pool_init, code_pool_init, mask_pool_init, sizeof(code_pool_init)) ||
             operand(b + rva_pool_init + 9) != pool_va || operand(b + rva_pool_init + 17) != flag_va)
        why = "pool init differs";
    else if (!code_is(b + rva_sweep + 0x13, code_sweep_tail, mask_sweep_tail, sizeof(code_sweep_tail)) ||
             operand(b + rva_sweep + 0x34) != pool_end_va)
        why = "pool sweep tail differs";
    else if (!code_is(b + rva_pool_term, code_pool_term, mask_pool_term, sizeof(code_pool_term)) ||
             operand(b + rva_pool_term + 1) != pool_va || operand(b + rva_pool_term + 17) != pool_end_va ||
             operand(b + rva_pool_term + 25) != pool_end_va || operand(b + rva_pool_term + 31) != flag_va)
        why = "pool shutdown differs";
    else if (!code_is(b + rva_pool_level_shutdown, code_pool_level_shutdown, mask_pool_level_shutdown, sizeof(code_pool_level_shutdown)) ||
             operand(b + rva_pool_level_shutdown + 1) != pool_va || operand(b + rva_pool_level_shutdown + 20) != pool_end_va ||
             operand(b + rva_pool_level_shutdown + 28) != pool_end_va)
        why = "pool level shutdown differs";
    else if (!code_is(b + rva_env_alloc, code_env_alloc, mask_env_alloc, sizeof(code_env_alloc)) ||
             !code_is(b + rva_env_ctor, code_env_ctor, mask_env_ctor, sizeof(code_env_ctor)) ||
             !code_is(b + rva_env_init, code_env_init, mask_env_init, sizeof(code_env_init)) ||
             operand(b + rva_env_init + 6) != list_ptr_alt_va ||
             !code_is(b + rva_env_term, code_env_term, nullptr, sizeof(code_env_term)) ||
             original_ptr(reinterpret_cast<void* const*>(b + rva_vtable) + slot_deleting_dtor) != b + rva_env_deleting_dtor)
        why = "C_EnvParticle helpers differ";

    if (why) {
        log_once(pool_fallback_logged, why, "fx: particle pool expansion unavailable (%s); falling back to vanilla 128-slot pool (64 BLSE limit)");
        particle_pool.attach(client.pool, false);
        return false;
    }

    const std::uint32_t pool_u32 = static_cast<std::uint32_t>(pool_va);
    unsigned char exp_alloc[10] = {0x56, 0x33, 0xF6, 0x8B, 0x04, 0xB5, 0, 0, 0, 0};
    std::memcpy(exp_alloc + 6, &pool_u32, 4);
    const unsigned char exp_init[6] = {0x57, 0xB9, 0x80, 0x00, 0x00, 0x00};
    unsigned char exp_sweep[7] = {0x51, 0x56, 0xBE, 0, 0, 0, 0};
    std::memcpy(exp_sweep + 3, &pool_u32, 4);
    unsigned char exp_term[7] = {0xB8, 0, 0, 0, 0, 0x33, 0xC9};
    std::memcpy(exp_term + 1, &pool_u32, 4);
    unsigned char exp_lshut[5] = {0xB8, 0, 0, 0, 0};
    std::memcpy(exp_lshut + 1, &pool_u32, 4);

    auto ok_res = [](HookResult r) { return r == HookResult::installed || r == HookResult::already_installed; };
    const HookResult r_init = hook_pool_init_obj.install(b + rva_pool_init, exp_init, sizeof(exp_init), reinterpret_cast<void*>(hook_pool_init),
                                                         internal_owner, "BLSE: client particle pool init");
    const HookResult r_term = ok_res(r_init)
                                  ? hook_pool_term_obj.install(b + rva_pool_term, exp_term, sizeof(exp_term), reinterpret_cast<void*>(hook_pool_term),
                                                               internal_owner, "BLSE: client particle pool term")
                                  : r_init;
    const HookResult r_lshut = ok_res(r_term)
                                   ? hook_pool_level_shutdown_obj.install(b + rva_pool_level_shutdown, exp_lshut, sizeof(exp_lshut),
                                                                          reinterpret_cast<void*>(hook_pool_level_shutdown), internal_owner,
                                                                          "BLSE: client particle pool level shutdown")
                                   : r_term;
    const HookResult r_sweep = ok_res(r_lshut)
                                   ? hook_pool_sweep_obj.install(b + rva_sweep, exp_sweep, sizeof(exp_sweep), reinterpret_cast<void*>(hook_pool_sweep),
                                                                 internal_owner, "BLSE: client particle pool sweep")
                                   : r_lshut;
    const HookResult r_alloc = ok_res(r_sweep)
                                   ? hook_pool_alloc_obj.install(b + rva_pool_alloc, exp_alloc, sizeof(exp_alloc), reinterpret_cast<void*>(hook_pool_alloc),
                                                                 internal_owner, "BLSE: client particle pool alloc")
                                   : r_sweep;

    if (!ok_res(r_alloc)) {
        if (r_sweep == HookResult::installed) hook_pool_sweep_obj.uninstall();
        if (r_lshut == HookResult::installed) hook_pool_level_shutdown_obj.uninstall();
        if (r_term == HookResult::installed) hook_pool_term_obj.uninstall();
        if (r_init == HookResult::installed) hook_pool_init_obj.uninstall();
        const char* desc = describe(r_alloc);
        log_once(pool_fallback_logged, desc, "fx: particle pool expansion hook failed (%s); falling back to vanilla 128-slot pool (64 BLSE limit)");
        particle_pool.attach(client.pool, false);
        return false;
    }

    pool_fallback_logged = nullptr;
    pool_full_logged = false;
    particle_pool.attach(client.pool, true);
    if (r_alloc == HookResult::installed)
        log::writef("fx: client.dll particle pool expanded from %d to %d slots (%d BLSE limit)",
                    vanilla_fx_pool_size, expanded_fx_pool_size, max_fx_client);
    return true;
}

bool check_client() {
    HMODULE m = GetModuleHandleW(L"client.dll");
    if (!m) { uninstall_pool_expansion(); client = Client(); client.reason = "client.dll is not loaded"; return false; }
    if (m == client.module && client.ok && (!client.pool_expanded || hook_pool_alloc_obj.in_place())) return true;
    static const char* logged = nullptr;
    uninstall_pool_expansion();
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
                 operand(b + rva_pool_alloc + 6) != reinterpret_cast<std::uintptr_t>(b + rva_pool_array)))
        why = "the client particle pool differs";
    if (!why && (!code_is(b + rva_sweep, code_sweep, mask_sweep, sizeof(code_sweep)) || operand(b + rva_sweep + 3) != reinterpret_cast<std::uintptr_t>(b + rva_pool_array)))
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
        particle_pool.detach();
        log_once(logged, why, "fx: world and entity effects are unavailable: client.dll: %s (another build or mod)");
        return false;
    }
    if (logged) log::write("fx: world and entity effects are available again (client.dll checked)");
    logged = nullptr;
    client.create = b + rva_create;
    client.simulate = b + rva_simulate;
    client.lookup_attachment = b + rva_lookup_attachment;
    client.env_alloc = b + rva_env_alloc;
    client.env_ctor = b + rva_env_ctor;
    client.env_init = b + rva_env_init;
    client.env_term = b + rva_env_term;
    client.pool = reinterpret_cast<void**>(b + rva_pool_array);
    client.list = b + rva_list;
    client.engine_client = reinterpret_cast<void* const*>(b + rva_engine_client);
    client.particle_manager = reinterpret_cast<void* const*>(b + rva_particle_manager);
    client.ok = true;
    client.reason = "";
    client.pool_expanded = install_pool_expansion(b);
    return true;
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

// 0.7.2: client-side bone lookup for window-copy entity effects in split mode (same studiohdr_t
// layout as appearance.cpp read_skeleton: entity +0x6ac model ptr, hdr +0xf0 bone count, +0xf4 table,
// 0xa0 bytes per bone, +0 name offset).
constexpr std::size_t client_model_offset = 0x6AC, hdr_bone_count = 0xF0, hdr_bone_table = 0xF4, studio_bone_size = 0xA0;
constexpr int max_client_bones = 128;
int client_bone_index(void* ce, const char* name) {
    if (!ce || !name || !*name) return -1;
    __try {
        const auto* hdr = *reinterpret_cast<const unsigned char* const*>(static_cast<const unsigned char*>(ce) + client_model_offset);
        if (!hdr) return -1;
        const int count = *reinterpret_cast<const int*>(hdr + hdr_bone_count);
        const int table = *reinterpret_cast<const int*>(hdr + hdr_bone_table);
        if (count <= 0 || count > max_client_bones || table <= 0) return -1;
        for (int b = 0; b < count; ++b) {
            const unsigned char* bone = hdr + table + static_cast<std::size_t>(b) * studio_bone_size;
            const int name_off = *reinterpret_cast<const int*>(bone);
            if (name_off <= 0 || name_off > 0x100000) continue;
            const char* bname = reinterpret_cast<const char*>(bone + name_off);
            if (_stricmp(bname, name) == 0) return b;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return -1;
}

// True if `emitter` is still the emitter BLSE made (handle `handle`) and still in the pool (O(1) via pool_slot).
bool emitter_alive(void* emitter, std::uint32_t handle, int pool_slot) {
    if (!client.ok || !emitter || client.module != GetModuleHandleW(L"client.dll")) return false;
    const int index = static_cast<int>(handle & 0x1FFF);
    std::uint32_t serial = 0;
    if (read_ptr(client.list + 12 * index + 4) != emitter || !read_u32(client.list + 12 * index + 8, serial) || serial != (handle >> 13))
        return false;
    const bool in_pool = particle_pool.contains(emitter, pool_slot, read_pool_slot);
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

constexpr char topic_fx[] = "fx";
constexpr char topic_fx_screen[] = "fx_screen";
constexpr char topic_fx_pre[] = "fx_pre";
std::set<std::string> precache_asked; // window role 2: definitions requested via blse.link.fx_pre this level

void request_remote_precache(const char* definition) {
    if (!definition || !*definition) return;
    std::string key = definition;
    for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (precache_asked.count(key)) return;
    precache_asked.insert(key);
    LinkWriter w;
    w.str(definition);
    split_bridge_send(topic_fx_pre, w);
}

// ---------------------------------------------------------------- the backend
class GameBackend : public FxBackend {
public:
    const char* unavailable(FxPlaceKind kind) override {
        if (split_role() == split_world) {
            if (!check_engine()) return engine.reason;
            if (kind == FxPlaceKind::screen) return check_server() ? nullptr : server.reason;
            return nullptr;
        }
        if (split_role() == split_screen && split_linked()) {
            if (kind == FxPlaceKind::screen) return nullptr; // forwarded to world
            return check_client() ? nullptr : client.reason;
        }
        if (!check_engine()) return engine.reason;
        if (kind == FxPlaceKind::screen) return check_server() ? nullptr : server.reason;
        return check_client() ? nullptr : client.reason;
    }
    bool level_ready() override {
        if (split_role() == split_screen && split_linked())
            return split_client_level() && check_client() && client_entity_at(1) != nullptr;
        return world_level_running() && entity_by_index(1) != nullptr;
    }
    FxResult check_definition(const char* definition) override {
        if (split_role() == split_screen && split_linked()) {
            if (!valid_fx_definition(definition)) return FxResult::invalid;
            if (!definition_exists(definition)) return FxResult::no_definition;
            if (check_client() && client_particle_index(definition) <= 0) request_remote_precache(definition);
            return FxResult::ok;
        }
        return fx_precache(definition);
    }

    FxMake make(FxRecord& r) override {
        if (r.place.kind == FxPlaceKind::screen) return make_screen(r);
        return make_client(r);
    }
    // Dead as BLSE's kill check sees it (damage.h): health 0 or less, or the life state not alive.
    bool entity_dead(const FxRecord& r) override {
        if (split_role() == split_screen && split_linked()) return false; // world process checks entity_dead
        // The entity it was made on (its handle): once that is gone, an index would find another one.
        const void* e = r.server_handle ? entity_from_handle(r.server_handle) : entity_from_ref(r.place.entity);
        std::uint32_t health = 0, life = 0;
        if (!e || !read_u32(static_cast<const unsigned char*>(e) + entity_health, health) ||
            !read_u32(static_cast<const unsigned char*>(e) + entity_life_state, life))
            return false;
        return static_cast<std::int32_t>(health) <= 0 || life != 0;
    }
    int max_client_effects() const override {
        if (split_role() == split_world) return max_fx_client;
        return check_client() ? particle_pool.max_blse_effects() : max_fx_client;
    }
    bool alive(const FxRecord& r) override {
        if (r.place.kind == FxPlaceKind::screen) {
            const void* e = entity_from_handle(r.server_handle);
            return e && entity_named_ours(e, r.serial);
        }
        if (!emitter_alive(r.emitter, r.client_handle, r.pool_slot)) return false;
        if (r.place.kind == FxPlaceKind::entity && r.place.attach == FxAttach::origin) {
            const bool split_client = r.resolved || (split_role() == split_screen && split_linked());
            const bool entity_ok = split_client ? (client_entity_at(r.client_index) != nullptr) : (entity_from_handle(r.server_handle) != nullptr);
            if (!entity_ok) {
                // Not parented in the game (BLSE moves it): stopped here when its entity is gone.
                FxRecord copy = r;
                stop(copy, false);
                return false;
            }
        }
        return true;
    }
    void stop(FxRecord& r, bool now) override {
        if (r.place.kind == FxPlaceKind::screen) {
            if (!entity_named_ours(entity_from_handle(r.server_handle), r.serial)) return;
            fire_input(r.server_handle, now ? "Kill" : "TurnOff", nullptr, 0xFFFFFFFFu);
            return;
        }
        if (!emitter_alive(r.emitter, r.client_handle, r.pool_slot)) return;
        auto* e = static_cast<unsigned char*>(r.emitter);
        if (now) {
            std::uint32_t handle = 0;
            void* manager = read_ptr(client.particle_manager);
            void* const* vt = manager ? static_cast<void* const*>(read_ptr(manager)) : nullptr;
            void* destroy = vt ? original_ptr(vt + slot_destroy) : nullptr;
            HMODULE eng = engine.module ? engine.module : GetModuleHandleW(L"engine.dll");
            if (read_u32(e + f_emitter, handle) && handle && destroy && eng && module_contains(eng, destroy) &&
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
        if (!emitter_alive(r.emitter, r.client_handle, r.pool_slot)) return false;
        return call_virtual_ptr(r.emitter, slot_move, r.place.position) && call_virtual_ptr(r.emitter, slot_move + 1, r.place.angles);
    }
    void follow(FxRecord& r) override {
        const bool split_client = r.resolved || (split_role() == split_screen && split_linked());
        void* parent = split_client ? client_entity_at(r.client_index) : client_entity_for(r.server_handle);
        float at[3];
        if (!parent || !render_origin(parent, at)) return;
        if (emitter_alive(r.emitter, r.client_handle, r.pool_slot)) call_virtual_ptr(r.emitter, slot_move, at);
    }
    bool apply_options(FxRecord& r) override {
        if (r.place.kind == FxPlaceKind::screen) {
            if (!entity_named_ours(entity_from_handle(r.server_handle), r.serial)) return false;
            server_options(r.server_handle, r.options);
            return true;
        }
        if (!emitter_alive(r.emitter, r.client_handle, r.pool_slot)) return false;
        client_options(r.emitter, r.options);
        return true;
    }
    void remove_entity(std::uint32_t handle) override {
        const void* e = entity_from_handle(handle);
        if (e && entity_name(e).compare(0, 8, "blse_fx_") == 0) fire_input(handle, "Kill", nullptr, 0xFFFFFFFFu);
    }
    int clear_leftovers() override {
        if (split_role() == split_screen && split_linked()) return 0; // screen entities live in the world process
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
        const bool split_client = split_role() == split_screen && split_linked();
        if (!check_client() || (!split_client && !check_engine()))
            return fail(r, FxResult::unavailable, client.ok ? engine.reason : client.reason);
        if (!level_ready()) return FxMake::retry;
        if (client_particle_index(r.definition.c_str()) <= 0) {
            if (split_client) {
                request_remote_precache(r.definition.c_str());
                r.last_error = "waiting for the precached definition to reach the client";
                return FxMake::retry;
            }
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
            void* ce = nullptr;
            if (r.resolved) {
                ce = client_entity_at(r.client_index);
                if (!ce) { r.last_error = "the entity has no client-side copy yet"; return FxMake::retry; }
            } else if (split_client) {
                r.client_index = static_cast<int>(r.place.entity & 0x1FFFu);
                ce = client_entity_at(r.client_index);
                if (!ce) { r.last_error = "the entity has no client-side copy yet"; return FxMake::retry; }
            } else {
                const void* server_entity = entity_from_ref(r.place.entity);
                if (!server_entity) return fail(r, FxResult::no_entity);
                r.server_handle = entity_handle(server_entity); // for entity places: the entity's handle
                ce = client_entity_for(r.place.entity);
                if (!ce) { r.last_error = "the entity has no client-side copy yet"; return FxMake::retry; } // spawned this frame
            }
            if (r.place.attach == FxAttach::origin) {
                if (!render_origin(ce, origin)) return fail(r, FxResult::no_entity);
            } else {
                parent = ce;
                type = fx_game_attach_type(r.place.attach);
                switch (r.place.attach) {
                case FxAttach::bone:
                    point = r.resolved ? r.point : (split_client ? client_bone_index(ce, r.place.name.c_str()) : bone_index(r.place.entity, r.place.name.c_str()));
                    if (point < 0) return fail(r, FxResult::no_bone);
                    break;
                case FxAttach::hitbox:
                    point = r.resolved ? r.point : (r.place.name.empty() ? 0 : (split_client ? client_bone_index(ce, r.place.name.c_str()) : bone_index(r.place.entity, r.place.name.c_str())));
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
        const int used = particle_pool.used_count(read_pool_slot);
        if (used >= particle_pool.capacity() - particle_pool.headroom())
            return fail(r, FxResult::full, "client.dll's particle pool is (almost) full");
        void* e = call_create(r.definition.c_str(), origin, angles, parent, type, point);
        if (!e) return fail(r, FxResult::failed);
        std::uint32_t handle = 0;
        if (read_ptr(e) != client.base + rva_vtable || !read_u32(static_cast<unsigned char*>(e) + f_handle, handle))
            return fail(r, FxResult::failed, "the game made something else");
        client_options(e, r.options);
        call_this(client.simulate, e); // as the game does right after creating: makes the engine emitter
        r.emitter = e;
        r.client_handle = handle;
        r.pool_slot = particle_pool.slot_of(e, read_pool_slot);
        if (!emitter_alive(e, handle, r.pool_slot)) return fail(r, FxResult::failed, "the game did not start the emitter");
        return FxMake::made;
    }

    FxMake make_screen(FxRecord& r) {
        if (!check_server() || !check_engine()) return fail(r, FxResult::unavailable, server.ok ? engine.reason : server.reason);
        if (!world_level_running() || !entity_by_index(1)) return FxMake::retry;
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
RemoteFxTable remote_fx;
RemoteFxTable window_screen_fx; // role 2: screen effects forwarded to world
bool fx_split_wired = false;

void write_fx_link(LinkWriter& w, const FxLinkMessage& m) {
    w.u8(m.op);
    w.str(m.owner);
    w.str(m.id);
    auto write_place = [&]() {
        w.u8(static_cast<std::uint8_t>(m.place.kind));
        w.vec3(m.place.position);
        w.vec3(m.place.angles);
        w.u16(m.entity_index);
        w.u8(static_cast<std::uint8_t>(m.place.attach));
        w.i16(m.point);
        w.str(m.place.name);
        w.u8(static_cast<std::uint8_t>(m.place.screen));
    };
    auto write_options = [&]() {
        w.f32(m.options.rate);
        w.f32(m.options.size);
        w.f32(m.options.alpha);
        w.u32(m.options.rgb);
        std::uint8_t flags = 0;
        if (m.options.rate_set) flags |= 1u << 0;
        if (m.options.size_set) flags |= 1u << 1;
        if (m.options.alpha_set) flags |= 1u << 2;
        if (m.options.color_set) flags |= 1u << 3;
        if (m.options.third_person) flags |= 1u << 4;
        if (m.options.until_death) flags |= 1u << 5;
        w.u8(flags);
        w.f32(m.options.life);
    };
    if (m.op == fx_op_start) {
        w.str(m.definition);
        write_place();
        write_options();
    } else if (m.op == fx_op_move) {
        write_place();
    } else if (m.op == fx_op_options) {
        write_options();
    } else if (m.op == fx_op_stop) {
        w.u8(m.now ? 1u : 0u);
    }
}

bool read_fx_link(LinkReader& r, FxLinkMessage& out) {
    out = FxLinkMessage();
    out.op = r.u8();
    out.owner = r.str();
    out.id = r.str();
    auto read_place = [&]() -> bool {
        const std::uint8_t kind = r.u8();
        r.vec3(out.place.position);
        r.vec3(out.place.angles);
        out.entity_index = r.u16();
        const std::uint8_t attach = r.u8();
        out.point = r.i16();
        out.place.name = r.str();
        const std::uint8_t screen = r.u8();
        if (!r.ok() || kind > 2 || attach > 5 || screen > 3) return false;
        out.place.kind = static_cast<FxPlaceKind>(kind);
        out.place.entity = out.entity_index;
        out.place.attach = static_cast<FxAttach>(attach);
        out.place.screen = static_cast<FxScreen>(screen);
        return true;
    };
    auto read_options = [&]() -> bool {
        out.options.rate = r.f32();
        out.options.size = r.f32();
        out.options.alpha = r.f32();
        out.options.rgb = r.u32();
        const std::uint8_t flags = r.u8();
        out.options.life = r.f32();
        if (!r.ok()) return false;
        out.options.rate_set = (flags & (1u << 0)) != 0;
        out.options.size_set = (flags & (1u << 1)) != 0;
        out.options.alpha_set = (flags & (1u << 2)) != 0;
        out.options.color_set = (flags & (1u << 3)) != 0;
        out.options.third_person = (flags & (1u << 4)) != 0;
        out.options.until_death = (flags & (1u << 5)) != 0;
        return true;
    };
    if (out.op == fx_op_start) {
        out.definition = r.str();
        if (!read_place() || !read_options()) return false;
    } else if (out.op == fx_op_move) {
        if (!read_place()) return false;
    } else if (out.op == fx_op_options) {
        if (!read_options()) return false;
    } else if (out.op == fx_op_stop) {
        out.now = r.u8() != 0;
    } else if (out.op != fx_op_owner_gone) {
        return false;
    }
    return r.at_end();
}

void send_fx_msg(const char* topic, const FxLinkMessage& m) {
    LinkWriter w;
    write_fx_link(w, m);
    split_bridge_send(topic, w);
}

void send_fx_start(const char* topic, const std::string& owner_name, const char* id, const char* definition, const FxPlace& place,
                   std::uint16_t entity_index, std::int16_t point, const FxOptions& options) {
    FxLinkMessage m;
    m.op = fx_op_start;
    m.owner = owner_name;
    m.id = id ? id : "";
    m.definition = definition ? definition : "";
    m.place = place;
    m.entity_index = entity_index;
    m.point = point;
    m.options = options;
    send_fx_msg(topic, m);
}

void send_fx_move(const char* topic, const std::string& owner_name, const char* id, const FxPlace& place,
                  std::uint16_t entity_index, std::int16_t point) {
    FxLinkMessage m;
    m.op = fx_op_move;
    m.owner = owner_name;
    m.id = id ? id : "";
    m.place = place;
    m.entity_index = entity_index;
    m.point = point;
    send_fx_msg(topic, m);
}

void send_fx_options(const char* topic, const std::string& owner_name, const char* id, const FxOptions& options) {
    FxLinkMessage m;
    m.op = fx_op_options;
    m.owner = owner_name;
    m.id = id ? id : "";
    m.options = options;
    send_fx_msg(topic, m);
}

void send_fx_stop(const char* topic, const std::string& owner_name, const char* id, bool now) {
    FxLinkMessage m;
    m.op = fx_op_stop;
    m.owner = owner_name;
    m.id = id ? id : "";
    m.now = now;
    send_fx_msg(topic, m);
}

void send_fx_owner_gone(const char* topic, const std::string& owner_name) {
    FxLinkMessage m;
    m.op = fx_op_owner_gone;
    m.owner = owner_name;
    send_fx_msg(topic, m);
}

FxResult resolve_server_place(const FxPlace& place, std::uint16_t& entity_index, std::int16_t& point, std::uint32_t& server_handle) {
    entity_index = 0;
    point = -1;
    server_handle = 0;
    if (place.kind != FxPlaceKind::entity) return FxResult::ok;
    const void* e = entity_from_ref(place.entity);
    if (!e) return FxResult::no_entity;
    server_handle = entity_handle(e);
    if (server_handle == 0xFFFFFFFFu) return FxResult::no_entity;
    entity_index = static_cast<std::uint16_t>(server_handle & 0x1FFFu);
    if (place.attach == FxAttach::bone) {
        const int b = bone_index(place.entity, place.name.c_str());
        if (b < 0) return FxResult::no_bone;
        point = static_cast<std::int16_t>(b);
    } else if (place.attach == FxAttach::hitbox) {
        const int b = place.name.empty() ? 0 : bone_index(place.entity, place.name.c_str());
        if (b < 0) return FxResult::no_bone;
        point = static_cast<std::int16_t>(b);
    }
    return FxResult::ok;
}

bool server_entity_dead(std::uint32_t handle) {
    const void* e = entity_from_handle(handle);
    std::uint32_t health = 0, life = 0;
    if (!e || !read_u32(static_cast<const unsigned char*>(e) + entity_health, health) ||
        !read_u32(static_cast<const unsigned char*>(e) + entity_life_state, life))
        return false;
    return static_cast<std::int32_t>(health) <= 0 || life != 0;
}

void tick_remote_fx(float dt) {
    if (!(dt >= 0) || dt > 1.0f) dt = 0;
    auto& list = remote_fx.entries();
    for (std::size_t i = 0; i < list.size();) {
        RemoteFxEntry& e = list[i];
        e.age += dt;
        if (e.options.life > 0 && e.age >= e.options.life) {
            send_fx_stop(topic_fx, e.owner_name, e.id.c_str(), false);
            list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (e.place.kind == FxPlaceKind::entity && e.server_handle) {
            if (!entity_from_handle(e.server_handle)) {
                send_fx_stop(topic_fx, e.owner_name, e.id.c_str(), false);
                list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            if (e.options.until_death) {
                if (!server_entity_dead(e.server_handle)) {
                    e.seen_alive = true;
                } else if (e.seen_alive) {
                    send_fx_stop(topic_fx, e.owner_name, e.id.c_str(), false);
                    list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;
                }
            }
        }
        ++i;
    }
}

void on_fx_link_message(LinkReader& r) {
    if (split_role() != split_screen) return;
    FxLinkMessage m;
    if (!read_fx_link(r, m)) return;
    const Owner owner = split_resolve_owner(m.owner);
    switch (m.op) {
    case fx_op_start:
        fx_manager().start_from_link(owner, m.id.c_str(), m.definition.c_str(), m.place, m.options,
                                     m.place.kind == FxPlaceKind::entity, m.entity_index, m.point);
        break;
    case fx_op_move:
        fx_manager().move_from_link(owner, m.id.c_str(), m.place,
                                    m.place.kind == FxPlaceKind::entity, m.entity_index, m.point);
        break;
    case fx_op_options:
        fx_manager().set_options(owner, m.id.c_str(), m.options);
        break;
    case fx_op_stop:
        fx_manager().stop(owner, m.id.c_str(), m.now);
        break;
    case fx_op_owner_gone:
        fx_manager().remove_owner(owner);
        break;
    default: break;
    }
}

void on_fx_screen_message(LinkReader& r) {
    if (split_role() != split_world) return;
    FxLinkMessage m;
    if (!read_fx_link(r, m)) return;
    const Owner owner = split_resolve_owner(m.owner);
    switch (m.op) {
    case fx_op_start:
        fx_manager().start(owner, m.id.c_str(), m.definition.c_str(), m.place, m.options);
        break;
    case fx_op_move:
        fx_manager().move(owner, m.id.c_str(), m.place);
        break;
    case fx_op_options:
        fx_manager().set_options(owner, m.id.c_str(), m.options);
        break;
    case fx_op_stop:
        fx_manager().stop(owner, m.id.c_str(), m.now);
        break;
    case fx_op_owner_gone:
        fx_manager().remove_owner(owner);
        break;
    default: break;
    }
}

void on_fx_pre_message(LinkReader& r) {
    if (split_role() != split_world) return;
    const std::string def = r.str();
    if (!r.at_end()) return;
    fx_precache(def.c_str());
}

void on_fx_snapshot() {
    if (split_role() != split_world) return;
    for (auto& e : remote_fx.entries()) {
        send_fx_start(topic_fx, e.owner_name, e.id.c_str(), e.definition.c_str(), e.place, e.entity_index, e.point, e.options);
        e.sent = true;
    }
}

void on_fx_drop() {
    if (split_role() != split_screen) return;
    fx_manager().remove_from_link();
    precache_asked.clear();
}

void on_fx_link_down() {
    if (split_role() != split_screen) return;
    window_screen_fx.clear();
}

void on_level_ended(const char*, const void*, std::size_t, void*) {
    fx_manager().level_ended();
    precache_asked.clear();
    if (split_role() == split_world) {
        for (const auto& e : remote_fx.clear()) send_fx_stop(topic_fx, e.owner_name, e.id.c_str(), true);
    }
}
void on_before_save(const char*, const void*, std::size_t, void*) { fx_manager().before_save(); }
void on_saved(const char*, const void*, std::size_t, void*) { fx_manager().after_save(); }
}

std::string encode_fx_link(const FxLinkMessage& m) {
    LinkWriter w;
    write_fx_link(w, m);
    return w.data();
}

bool decode_fx_link(const void* data, std::size_t size, FxLinkMessage& out) {
    LinkReader r(data, size);
    return read_fx_link(r, out);
}

RemoteFxEntry* RemoteFxTable::find(Owner owner, const char* id) {
    if (!id) return nullptr;
    for (auto& e : entries_)
        if (e.owner == owner && e.id == id) return &e;
    return nullptr;
}
const RemoteFxEntry* RemoteFxTable::find(Owner owner, const char* id) const { return const_cast<RemoteFxTable*>(this)->find(owner, id); }

FxResult RemoteFxTable::start(Owner owner, const std::string& owner_name, const char* id, const char* definition, const FxPlace& place,
                              std::uint16_t entity_index, std::int16_t point, std::uint32_t server_handle, const FxOptions& options, bool sent) {
    if (!valid_fx_id(id) || !valid_fx_definition(definition) || !valid_fx_place(place) || !valid_fx_options(options))
        return FxResult::invalid;
    RemoteFxEntry* existing = find(owner, id);
    if (!existing && entries_.size() >= static_cast<std::size_t>(max_fx_client)) return FxResult::full;
    RemoteFxEntry entry;
    entry.owner = owner;
    entry.owner_name = owner_name;
    entry.id = id;
    entry.definition = definition;
    entry.place = place;
    entry.entity_index = entity_index;
    entry.point = point;
    entry.server_handle = server_handle;
    entry.options = options;
    entry.sent = sent;
    if (existing) *existing = entry;
    else entries_.push_back(entry);
    return FxResult::ok;
}

FxResult RemoteFxTable::move(Owner owner, const char* id, const FxPlace& place, std::uint16_t entity_index, std::int16_t point,
                             std::uint32_t server_handle) {
    RemoteFxEntry* e = find(owner, id);
    if (!e) return FxResult::no_effect;
    if (!valid_fx_place(place)) return FxResult::invalid;
    e->place = place;
    e->entity_index = entity_index;
    e->point = point;
    e->server_handle = server_handle;
    e->seen_alive = false;
    return FxResult::ok;
}

FxResult RemoteFxTable::set_options(Owner owner, const char* id, const FxOptions& options) {
    RemoteFxEntry* e = find(owner, id);
    if (!e) return FxResult::no_effect;
    if (!valid_fx_options(options)) return FxResult::invalid;
    e->options = options;
    return FxResult::ok;
}

bool RemoteFxTable::stop(Owner owner, const char* id, RemoteFxEntry* removed) {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].owner != owner || !id || entries_[i].id != id) continue;
        if (removed) *removed = entries_[i];
        entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
        return true;
    }
    return false;
}

std::vector<RemoteFxEntry> RemoteFxTable::remove_owner(Owner owner) {
    std::vector<RemoteFxEntry> gone;
    for (std::size_t i = entries_.size(); i-- > 0;) {
        if (entries_[i].owner != owner) continue;
        gone.push_back(entries_[i]);
        entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    return gone;
}

std::vector<RemoteFxEntry> RemoteFxTable::clear() {
    std::vector<RemoteFxEntry> gone = std::move(entries_);
    entries_.clear();
    return gone;
}

std::vector<std::string> RemoteFxTable::list(Owner owner) const {
    std::vector<std::string> out;
    for (const auto& e : entries_)
        if (e.owner == owner) out.push_back(e.id);
    return out;
}

bool RemoteFxTable::state(Owner owner, const char* id, FxStateInfo& out) const {
    const RemoteFxEntry* e = find(owner, id);
    if (!e) return false;
    out.definition = e->definition;
    out.place = e->place;
    out.options = e->options;
    out.made = e->sent;
    out.pending = !e->sent;
    out.age = e->age;
    out.last_error.clear();
    return true;
}

FxManager& fx_manager() {
    if (!manager) {
        manager = new FxManager(backend); // never freed: lives for the process
        manager->set_log([](const char* line) { log::write(line); });
    }
    return *manager;
}

FxResult fx_start(Owner owner, const char* id, const char* definition, const FxPlace& place, const FxOptions& options) {
    if (split_role() == split_none) return fx_manager().start(owner, id, definition, place, options);
    if (split_role() == split_world) {
        if (place.kind == FxPlaceKind::screen) {
            RemoteFxEntry old;
            const FxResult r = fx_manager().start(owner, id, definition, place, options);
            if (r == FxResult::ok && remote_fx.stop(owner, id, &old)) send_fx_stop(topic_fx, old.owner_name, id, true);
            return r;
        }
        if (!valid_fx_id(id) || !valid_fx_definition(definition) || !valid_fx_place(place) || !valid_fx_options(options))
            return FxResult::invalid;
        if (const char* why = backend.unavailable(place.kind)) { (void)why; return FxResult::unavailable; }
        if (!backend.level_ready()) return FxResult::no_level;
        const FxResult pre = fx_precache(definition);
        if (pre != FxResult::ok) return pre;
        std::uint16_t entity_index = 0;
        std::int16_t point = -1;
        std::uint32_t server_handle = 0;
        const FxResult res = resolve_server_place(place, entity_index, point, server_handle);
        if (res != FxResult::ok) return res;
        const std::string oname = split_owner_name(owner);
        const bool linked = split_linked();
        const FxResult stored = remote_fx.start(owner, oname, id, definition, place, entity_index, point, server_handle, options, linked);
        if (stored != FxResult::ok) return stored;
        fx_manager().stop(owner, id, true); // if an old screen effect shared the id
        send_fx_start(topic_fx, oname, id, definition, place, entity_index, point, options);
        return FxResult::ok;
    }
    // Window (role 2): screen places go to world when local, no-op when mirrored.
    if (split_role() == split_screen && split_linked()) {
        if (place.kind == FxPlaceKind::screen) {
            if (!valid_fx_id(id) || !valid_fx_definition(definition) || !valid_fx_place(place) || !valid_fx_options(options))
                return FxResult::invalid;
            if (split_mirrored()) return FxResult::ok;
            if (!window_screen_fx.find(owner, id) && window_screen_fx.size() >= static_cast<std::size_t>(max_fx_screen))
                return FxResult::full;
            const std::string oname = split_owner_name(owner);
            const FxResult stored = window_screen_fx.start(owner, oname, id, definition, place, 0, -1, 0, options, true);
            if (stored != FxResult::ok) return stored;
            fx_manager().stop(owner, id, true);
            send_fx_start(topic_fx_screen, oname, id, definition, place, 0, -1, options);
            return FxResult::ok;
        }
        const FxResult r = fx_manager().start(owner, id, definition, place, options);
        if (r == FxResult::ok) {
            RemoteFxEntry old;
            if (window_screen_fx.stop(owner, id, &old) && !split_mirrored())
                send_fx_stop(topic_fx_screen, old.owner_name, id, true);
        }
        return r;
    }
    return fx_manager().start(owner, id, definition, place, options);
}

FxResult fx_move(Owner owner, const char* id, const FxPlace& place) {
    if (split_role() == split_none) return fx_manager().move(owner, id, place);
    if (split_role() == split_world) {
        if (RemoteFxEntry* e = remote_fx.find(owner, id)) {
            if (!valid_fx_place(place)) return FxResult::invalid;
            if (place.kind == FxPlaceKind::screen) {
                const std::string def = e->definition;
                const FxOptions opts = e->options;
                return fx_start(owner, id, def.c_str(), place, opts);
            }
            std::uint16_t entity_index = 0;
            std::int16_t point = -1;
            std::uint32_t server_handle = 0;
            const FxResult res = resolve_server_place(place, entity_index, point, server_handle);
            if (res != FxResult::ok) return res;
            const FxResult r = remote_fx.move(owner, id, place, entity_index, point, server_handle);
            if (r == FxResult::ok) send_fx_move(topic_fx, e->owner_name, id, place, entity_index, point);
            return r;
        }
        FxStateInfo info;
        if (fx_manager().state(owner, id, info) && place.kind != FxPlaceKind::screen) {
            if (!valid_fx_place(place)) return FxResult::invalid;
            return fx_start(owner, id, info.definition.c_str(), place, info.options);
        }
        return fx_manager().move(owner, id, place);
    }
    if (split_role() == split_screen && split_linked()) {
        if (RemoteFxEntry* e = window_screen_fx.find(owner, id)) {
            if (!valid_fx_place(place)) return FxResult::invalid;
            if (place.kind == FxPlaceKind::screen) {
                const FxResult r = window_screen_fx.move(owner, id, place, 0, -1, 0);
                if (r == FxResult::ok && !split_mirrored()) send_fx_move(topic_fx_screen, e->owner_name, id, place, 0, -1);
                return r;
            }
            const std::string def = e->definition;
            const FxOptions opts = e->options;
            return fx_start(owner, id, def.c_str(), place, opts);
        }
        FxStateInfo info;
        if (fx_manager().state(owner, id, info) && place.kind == FxPlaceKind::screen) {
            if (!valid_fx_place(place)) return FxResult::invalid;
            return fx_start(owner, id, info.definition.c_str(), place, info.options);
        }
    }
    return fx_manager().move(owner, id, place);
}

FxResult fx_set_options(Owner owner, const char* id, const FxOptions& options) {
    if (split_role() == split_none) return fx_manager().set_options(owner, id, options);
    if (split_role() == split_world) {
        if (RemoteFxEntry* e = remote_fx.find(owner, id)) {
            const FxResult r = remote_fx.set_options(owner, id, options);
            if (r == FxResult::ok) send_fx_options(topic_fx, e->owner_name, id, options);
            return r;
        }
        return fx_manager().set_options(owner, id, options);
    }
    if (split_role() == split_screen && split_linked()) {
        if (RemoteFxEntry* e = window_screen_fx.find(owner, id)) {
            const FxResult r = window_screen_fx.set_options(owner, id, options);
            if (r == FxResult::ok && !split_mirrored()) send_fx_options(topic_fx_screen, e->owner_name, id, options);
            return r;
        }
    }
    return fx_manager().set_options(owner, id, options);
}

bool fx_stop(Owner owner, const char* id, bool now) {
    if (split_role() == split_none) return fx_manager().stop(owner, id, now);
    if (split_role() == split_world) {
        RemoteFxEntry gone;
        if (remote_fx.stop(owner, id, &gone)) {
            send_fx_stop(topic_fx, gone.owner_name, id, now);
            return true;
        }
        return fx_manager().stop(owner, id, now);
    }
    if (split_role() == split_screen) {
        RemoteFxEntry gone;
        if (window_screen_fx.stop(owner, id, &gone)) {
            if (split_linked() && !split_mirrored()) send_fx_stop(topic_fx_screen, gone.owner_name, id, now);
            return true;
        }
    }
    return fx_manager().stop(owner, id, now);
}

std::vector<std::string> fx_list(Owner owner) {
    std::vector<std::string> out = fx_manager().list(owner);
    if (split_role() == split_world) {
        for (const auto& id : remote_fx.list(owner)) out.push_back(id);
    } else if (split_role() == split_screen) {
        for (const auto& id : window_screen_fx.list(owner)) out.push_back(id);
    }
    return out;
}

bool fx_state(Owner owner, const char* id, FxStateInfo& out) {
    if (split_role() == split_world && remote_fx.state(owner, id, out)) return true;
    if (split_role() == split_screen && window_screen_fx.state(owner, id, out)) return true;
    return fx_manager().state(owner, id, out);
}

bool fx_available(FxPlaceKind kind, const char** reason) {
    const char* why = backend.unavailable(kind);
    if (reason) *reason = why ? why : "";
    return why == nullptr;
}

FxResult fx_precache(const char* definition) {
    if (!valid_fx_definition(definition)) return FxResult::invalid;
    if (split_role() == split_screen && split_linked()) {
        if (!definition_exists(definition)) return FxResult::no_definition;
        if (!split_client_level()) return FxResult::no_level;
        if (check_client() && client_particle_index(definition) > 0) return FxResult::ok;
        request_remote_precache(definition);
        return FxResult::ok;
    }
    if (!check_engine()) return FxResult::unavailable;
    if (!world_level_running()) return FxResult::no_level;
    if (!definition_exists(definition)) return FxResult::no_definition;
    if (split_role() != split_world && check_client() && client_particle_index(definition) > 0) return FxResult::ok; // already there
    int count = 0, size = 0;
    if (!table_room(count, size)) return FxResult::unavailable;
    if (count >= size - precache_headroom) {
        log::writef("fx: '%s' not precached: the particle table has %d of %d entries", definition, count, size);
        return FxResult::table_full;
    }
    return call_precache(definition) > 0 ? FxResult::ok : FxResult::failed;
}

std::uint32_t fx_view_model(int index) {
    if (index < 0 || index > 1 || !world_level_running()) return 0;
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
    if (!fx_split_wired) {
        fx_split_wired = true;
        split_bridge_on(topic_fx, on_fx_link_message);
        split_bridge_on(topic_fx_screen, on_fx_screen_message);
        split_bridge_on(topic_fx_pre, on_fx_pre_message);
        split_bridge_snapshot(on_fx_snapshot);
        split_bridge_on_drop(on_fx_drop);
        split_bridge_on_link(nullptr, on_fx_link_down);
    }
    init_screen_overlays_split();
}

void fx_tick() {
    if (GetCurrentThreadId() != main_thread) return;
    const bool need_manager = manager && (manager->size() + manager->dying() || manager->level_start_pending());
    const bool need_remote = split_role() == split_world && remote_fx.size();
    static bool was_idle = true;
    if (need_manager || need_remote) {
        static const LARGE_INTEGER frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const float dt = (!was_idle && frequency.QuadPart)
            ? static_cast<float>(static_cast<double>(now.QuadPart - last_tick.QuadPart) / static_cast<double>(frequency.QuadPart))
            : 0.0f;
        last_tick = now;
        was_idle = false;
        // Also with no effects: the first frame of a level removes BLSE entities a save brought back.
        if (need_manager) manager->tick(dt);
        if (need_remote) tick_remote_fx(dt);
    } else {
        was_idle = true;
    }
    screen_overlays_tick();
}

void fx_engine_restart() {
    // client.dll is loaded again at every engine restart (engine.dll and vampire.dll may be): checked
    // again at the next use. Emitters, entity numbers and Python's effects end.
    uninstall_pool_expansion();
    client = Client();
    engine = Engine();
    server = Server();
    pool_fallback_logged = nullptr;
    definition_files.clear();
    precache_asked.clear();
    if (split_role() == split_world) {
        if (!remote_fx.remove_owner(python_owner).empty()) send_fx_owner_gone(topic_fx, split_owner_name(python_owner));
    }
    if (split_role() == split_screen) {
        if (!window_screen_fx.remove_owner(python_owner).empty() && split_linked())
            send_fx_owner_gone(topic_fx_screen, split_owner_name(python_owner));
    }
    if (manager) manager->engine_restart(python_owner);
    screen_overlays_engine_restart(python_owner);
}

void fx_remove_owner(Owner owner) {
    if (split_role() == split_world) {
        if (!remote_fx.remove_owner(owner).empty()) send_fx_owner_gone(topic_fx, split_owner_name(owner));
    }
    if (split_role() == split_screen) {
        if (!window_screen_fx.remove_owner(owner).empty() && split_linked())
            send_fx_owner_gone(topic_fx_screen, split_owner_name(owner));
    }
    if (manager) manager->remove_owner(owner);
    screen_overlays_remove_owner(owner);
}
}
