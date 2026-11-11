#include "entity_outputs.h"
#include "blse_api.h"
#include "inline_hook.h"
#include "module_check.h"
#include <cstring>
namespace blse {
namespace {
// Profile vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd (vampire.dll c546f4de...):
//   FireOutput at 0x100cd300: sub esp,1Ch / push ebx / push ebp / push esi; ends with ret 20h
//   GetDataDescMap: vtable slot 82 (checked for CBaseEntity, CBasePlayer, CAI_BaseNPC, CBaseDoor, ...)
//   m_iClassname at +0x11c, m_iName at +0x26c
const EntityLayout layouts[] = {
    {"vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd", 0xcd300, {0x83, 0xEC, 0x1C, 0x53, 0x55, 0x56}, 82, 0x11c, 0x26c},
};

// typedescription_t (0x2c bytes) and datamap_t as laid out in this engine version.
constexpr std::size_t desc_size = 0x2c, desc_offset = 0x08, desc_flags = 0x12, desc_external = 0x14;
constexpr unsigned short desc_flag_output = 0x10;
struct DataMap { const unsigned char* desc; int count; const char* class_name; const DataMap* base; };

struct Variant { unsigned char bytes[20]; }; // variant_t, passed by value
static_assert(sizeof(Variant) == 20, "variant_t is 20 bytes (FireOutput returns with ret 20h)");
typedef void (__fastcall* FireOutputFn)(void*, void*, Variant, void*, void*, float);

InlineHook hook; // one per process; re-installed after vampire.dll is reloaded
const EntityLayout* active = nullptr;
MessageBus* bus = nullptr;
DWORD main_thread = 0;
const void* code_begin = nullptr;
const void* code_end = nullptr;
bool reported_failure = false;
void (*log_fn)(const char*) = nullptr;

}

void read_entity_string(const void* entity, std::size_t offset, char (&out)[128]) {
    out[0] = 0;
    if (!entity) return;
    __try {
        const char* s = *reinterpret_cast<const char* const*>(static_cast<const unsigned char*>(entity) + offset);
        if (s) { std::size_t i = 0; for (; i < sizeof(out) - 1 && s[i]; ++i) out[i] = s[i]; out[i] = 0; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

namespace {
void __fastcall hook_fire_output(void* self, void* edx, Variant value, void* activator, void* caller, float delay) {
    const bool wanted = bus && active && GetCurrentThreadId() == main_thread && bus->subscriber_count(BLSE_MSG_ENTITY_OUTPUT);
    std::string payload;
    if (wanted) {
        // Read the entities before the game acts on the output.
        try {
            const char* name = find_output_name(caller, self, *active, code_begin, code_end);
            payload = output_payload(name ? name : "", caller, activator, *active);
        } catch (...) {}
    }
    reinterpret_cast<FireOutputFn>(hook.original())(self, edx, value, activator, caller, delay);
    if (payload.empty()) return;
    try {
        InternalsScope internals; // anything published from here reaches Python only at the next safe point
        bus->publish(BLSE_MSG_ENTITY_OUTPUT, payload.data(), payload.size());
    } catch (...) {
        if (!reported_failure && log_fn) log_fn("entity outputs: a subscriber threw a C++ exception (further reports suppressed)");
        reported_failure = true;
    }
}
}

const EntityLayout* entity_layout_for(const char* profile) {
    if (!profile) return nullptr;
    for (const auto& l : layouts) if (!std::strcmp(l.profile, profile)) return &l;
    return nullptr;
}

const char* find_output_name(const void* entity, const void* output, const EntityLayout& layout, const void* begin, const void* end) {
    if (!entity || !output || output < entity) return nullptr;
    const std::size_t field = static_cast<std::size_t>(static_cast<const unsigned char*>(output) - static_cast<const unsigned char*>(entity));
    __try {
        void* const* vtable = *static_cast<void* const* const*>(entity);
        void* fn = vtable[layout.datadesc_slot];
        if (fn < begin || fn >= end) return nullptr; // not a game method: never call it
        typedef const DataMap* (__fastcall* GetMapFn)(const void*, void*);
        const DataMap* map = reinterpret_cast<GetMapFn>(fn)(entity, nullptr);
        for (int depth = 0; map && depth < 32; ++depth, map = map->base) {
            for (int i = 0; i < map->count && i < 4096; ++i) {
                const unsigned char* d = map->desc + i * desc_size;
                const unsigned short flags = *reinterpret_cast<const unsigned short*>(d + desc_flags);
                if (!(flags & desc_flag_output)) continue;
                if (*reinterpret_cast<const int*>(d + desc_offset) != static_cast<int>(field)) continue;
                return *reinterpret_cast<const char* const*>(d + desc_external);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}

std::string output_payload(const char* output, const void* caller, const void* activator, const EntityLayout& layout) {
    char caller_class[128], caller_name[128], activator_class[128], activator_name[128];
    read_entity_string(caller, layout.classname_offset, caller_class);
    read_entity_string(caller, layout.name_offset, caller_name);
    read_entity_string(activator, layout.classname_offset, activator_class);
    read_entity_string(activator, layout.name_offset, activator_name);
    std::string p;
    p.append(output).push_back('\0');
    p.append(caller_class).push_back('\0');
    p.append(caller_name).push_back('\0');
    p.append(activator_class).push_back('\0');
    p.append(activator_name);
    return p;
}

EntityOutputsResult install_entity_outputs(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    const EntityLayout* layout = entity_layout_for(profile);
    if (!layout) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    auto* base = reinterpret_cast<unsigned char*>(vampire);
    void* target = base + layout->fire_output_rva;
    if (!is_module_code(vampire, target)) return {false, "FireOutput address is not code in vampire.dll"};
    // The .text range bounds which vtable entries may be called while resolving output names.
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* text = IMAGE_FIRST_SECTION(nt);
    // Detour first; only then let it publish.
    const HookResult r = hook.install(target, layout->prologue, sizeof(layout->prologue), reinterpret_cast<void*>(hook_fire_output));
    if (r != HookResult::installed && r != HookResult::already_installed) return {false, describe(r)};
    if (!hook.original()) return {false, "hook state lost"};
    code_begin = base + text->VirtualAddress;
    code_end = base + text->VirtualAddress + text->Misc.VirtualSize;
    bus = &message_bus;
    main_thread = thread;
    log_fn = log;
    active = layout;
    return {true, describe(r)};
}
}
