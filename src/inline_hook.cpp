#include "inline_hook.h"
#include "patch_registry.h"
#include <windows.h>
#include <cstdint>
#include <cstring>
namespace blse {
namespace {
constexpr std::size_t jmp_size = 5;
constexpr std::size_t max_stolen = 16;

// Encodes "jmp to" as it must appear at address `where` into `out` (which may be a staging buffer).
void encode_jmp(unsigned char* out, const unsigned char* where, const void* to) {
    out[0] = 0xE9;
    const std::int32_t rel = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(to) - reinterpret_cast<std::intptr_t>(where + jmp_size));
    std::memcpy(out + 1, &rel, sizeof(rel));
}

bool points_to(const unsigned char* at, const void* to) {
    if (at[0] != 0xE9) return false;
    std::int32_t rel = 0;
    std::memcpy(&rel, at + 1, sizeof(rel));
    return at + jmp_size + rel == to;
}
bool patch_intact(const void* target, const void* detour, std::size_t size) {
    __try {
        const auto* code = static_cast<const unsigned char*>(target);
        if (!points_to(code, detour)) return false;
        for (std::size_t i = jmp_size; i < size; ++i) if (code[i] != 0x90) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}

namespace {
// installed = the expected bytes are there (copied to `saved`); already_installed = it already
// jumps to `detour`; bytes_differ; bad_arguments if unreadable. No C++ objects here (SEH).
HookResult check_code(const unsigned char* code, const unsigned char* expected, std::size_t size, const void* detour, unsigned char* saved) {
    __try {
        if (points_to(code, detour)) return HookResult::already_installed;
        std::memcpy(saved, code, size);
        if (std::memcmp(code, expected, size) != 0) return HookResult::bytes_differ;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return HookResult::bad_arguments;
    }
    return HookResult::installed;
}
// Records the hook in the patch registry; false (with the other patch's label) if it overlaps one.
bool claim_patch(void* target, std::size_t size, Owner owner, const char* label, const unsigned char* original, std::string& conflict) {
    try {
        Patch p;
        p.address = reinterpret_cast<std::uintptr_t>(target);
        p.size = size;
        p.owner = owner;
        p.kind = PatchKind::inline_hook;
        p.label = label ? label : "BLSE";
        p.original.assign(original, original + size);
        return patch_registry().claim(p, &conflict);
    } catch (...) {
        return false;
    }
}
}

bool jumps_to(const void* target, const void* detour) {
    if (!target) return false;
    __try {
        return points_to(static_cast<const unsigned char*>(target), detour);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const char* describe(HookResult r) {
    switch (r) {
    case HookResult::installed: return "installed";
    case HookResult::already_installed: return "already installed";
    case HookResult::bytes_differ: return "function bytes differ from the analyzed build (another mod may have patched it)";
    case HookResult::bad_arguments: return "invalid hook arguments";
    case HookResult::no_memory: return "could not allocate the trampoline";
    case HookResult::protect_failed: return "could not make the code writable";
    case HookResult::conflict: return "the code is already patched by another hook (BLSE or a plugin)";
    }
    return "unknown result";
}

HookResult InlineHook::install(void* target, const unsigned char* expected, std::size_t size, void* detour, Owner owner, const char* label) {
    if (!target || !expected || !detour || size < jmp_size || size > max_stolen) return HookResult::bad_arguments;
    auto* code = static_cast<unsigned char*>(target);
    conflict_.clear();
    if (const Patch* other = patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(target), size)) {
        if (other->owner != owner || other->address != reinterpret_cast<std::uintptr_t>(target)) {
            conflict_ = other->label;
            return HookResult::conflict;
        }
    }
    const HookResult checked = check_code(code, expected, size, detour, saved_);
    if (checked == HookResult::already_installed) { target_ = target; detour_ = detour; }
    if (checked != HookResult::installed) return checked;
    if (!claim_patch(target, size, owner, label, saved_, conflict_)) return HookResult::conflict;
    const auto unclaim = [&] { patch_registry().release(reinterpret_cast<std::uintptr_t>(target), owner); };
    auto* tramp = static_cast<unsigned char*>(VirtualAlloc(nullptr, size + jmp_size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) { unclaim(); return HookResult::no_memory; }
    std::memcpy(tramp, code, size);
    encode_jmp(tramp + size, tramp + size, code + size);
    FlushInstructionCache(GetCurrentProcess(), tramp, size + jmp_size);

    DWORD old = 0;
    if (!VirtualProtect(code, size, PAGE_EXECUTE_READWRITE, &old)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        unclaim();
        return HookResult::protect_failed;
    }
    // Publish the trampoline before the jump exists, so the detour can always call it.
    trampoline_ = tramp;
    target_ = target;
    detour_ = detour;
    unsigned char patch[max_stolen];
    encode_jmp(patch, code, detour); // relative to where it will live, not to the staging buffer
    for (std::size_t i = jmp_size; i < size; ++i) patch[i] = 0x90; // the rest is never executed
    // The tail first, then the 5-byte jump; installed from the game's main thread at load time.
    std::memcpy(code + jmp_size, patch + jmp_size, size - jmp_size);
    std::memcpy(code, patch, jmp_size);
    DWORD ignored = 0;
    VirtualProtect(code, size, old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), code, size);
    size_ = size;
    owner_ = owner;
    return HookResult::installed;
}

bool InlineHook::uninstall() {
    if (!target_ || !size_) return false;
    if (!patch_intact(target_, detour_, size_)) { // not ours to undo any more: writing could damage other code
        patch_registry().release(reinterpret_cast<std::uintptr_t>(target_), owner_);
        size_ = 0;
        return false;
    }
    if (!write_protected(target_, saved_, size_)) return false;
    patch_registry().release(reinterpret_cast<std::uintptr_t>(target_), owner_);
    size_ = 0;
    return true;
}
}
