#include "entity_events.h"
#include "blse_api.h"
#include "game_entities.h"
#include "game_events.h"
#include "inline_hook.h"
#include "module_check.h"
#include <cstring>
#include <string>
namespace blse {
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
// Profile vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd. Both start with
// push esi; mov esi,ecx; test esi,esi (followed by a short je, which stays in place).
constexpr std::size_t rva_post_constructor = 0x9e120; // thiscall (const char* classname), ret 4
constexpr std::size_t rva_update_on_remove = 0xa47d0; // thiscall (), ret
const unsigned char prologue[5] = {0x56, 0x8B, 0xF1, 0x85, 0xF6};

InlineHook construct_hook, remove_hook;
MessageBus* bus = nullptr;
DWORD main_thread = 0;
bool reported_failure = false;
void (*log_fn)(const char*) = nullptr;

constexpr int max_pending = 1024;
std::uint32_t pending[max_pending];
int pending_count = 0;
unsigned dropped = 0;

typedef void (__fastcall* ConstructFn)(void*, void*, const char*);
typedef void (__fastcall* RemoveFn)(void*, void*);

bool wanted(const char* topic) {
    return bus && GetCurrentThreadId() == main_thread && world_level_running() && bus->subscriber_count(topic);
}

// Payload: classname, targetname, handle (decimal; the same value in entity_spawned and
// entity_removed for one entity).
void publish(const char* topic, const void* entity, std::uint32_t handle, bool internals) {
    try {
        std::string p = entity_classname(entity);
        p.push_back('\0');
        p.append(entity_name(entity)).push_back('\0');
        p.append(std::to_string(handle));
        if (internals) {
            InternalsScope scope; // Python subscribers get this at the next safe point
            bus->publish(topic, p.data(), p.size());
        } else {
            bus->publish(topic, p.data(), p.size());
        }
    } catch (...) {
        if (!reported_failure && log_fn) log_fn("entity events: a subscriber threw a C++ exception (further reports suppressed)");
        reported_failure = true;
    }
}

void __fastcall hook_post_constructor(void* self, void* edx, const char* classname) {
    reinterpret_cast<ConstructFn>(construct_hook.original())(self, edx, classname);
    if (!wanted(BLSE_MSG_ENTITY_SPAWNED)) return;
    const std::uint32_t handle = entity_handle(self);
    if (handle == 0xFFFFFFFFu) return;
    if (pending_count < max_pending) pending[pending_count++] = handle;
    else ++dropped;
}

// An entity removed in the frame it was created in was never announced: it is reported neither
// spawned nor removed.
bool forget_pending(std::uint32_t handle) {
    for (int i = 0; i < pending_count; ++i) {
        if (pending[i] != handle) continue;
        pending[i] = pending[--pending_count];
        return true;
    }
    return false;
}

void __fastcall hook_update_on_remove(void* self, void* edx) {
    if (bus && GetCurrentThreadId() == main_thread && world_level_running()) {
        const std::uint32_t handle = entity_handle(self);
        if (!forget_pending(handle) && bus->subscriber_count(BLSE_MSG_ENTITY_REMOVED)) publish(BLSE_MSG_ENTITY_REMOVED, self, handle, true);
    }
    reinterpret_cast<RemoveFn>(remove_hook.original())(self, edx);
}
}

void flush_spawned_entities() {
    if (!bus || GetCurrentThreadId() != main_thread || (!pending_count && !dropped)) return;
    // Take the batch first: subscribers may create entities, which then wait for the next frame.
    std::uint32_t batch[max_pending];
    const int count = pending_count;
    std::memcpy(batch, pending, sizeof(std::uint32_t) * static_cast<std::size_t>(count));
    pending_count = 0;
    for (int i = 0; i < count; ++i) {
        const void* entity = entity_from_handle(batch[i]); // gone already (removed in the same frame): skipped
        if (entity && world_level_running()) publish(BLSE_MSG_ENTITY_SPAWNED, entity, batch[i], false);
    }
    if (dropped && log_fn) {
        char line[120];
        sprintf_s(line, "entity events: %u spawned entities not reported (more than %d in one frame)", dropped, max_pending);
        log_fn(line);
    }
    dropped = 0;
}

EntityEventsResult install_entity_events(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread,
                                         void (*log)(const char*)) {
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    auto* base = reinterpret_cast<unsigned char*>(vampire);
    if (!is_module_code(vampire, base + rva_post_constructor) || !is_module_code(vampire, base + rva_update_on_remove))
        return {false, "entity method address is not code"};
    HookResult r = construct_hook.install(base + rva_post_constructor, prologue, sizeof(prologue), reinterpret_cast<void*>(hook_post_constructor));
    if (r != HookResult::installed && r != HookResult::already_installed) return {false, describe(r)};
    r = remove_hook.install(base + rva_update_on_remove, prologue, sizeof(prologue), reinterpret_cast<void*>(hook_update_on_remove));
    if (r != HookResult::installed && r != HookResult::already_installed) {
        construct_hook.uninstall(); // all or nothing
        return {false, describe(r)};
    }
    bus = &message_bus;
    main_thread = thread;
    log_fn = log;
    pending_count = 0;
    return {true, "installed"};
}
}
