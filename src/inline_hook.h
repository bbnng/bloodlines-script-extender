#ifndef BLSE_INLINE_HOOK_H
#define BLSE_INLINE_HOOK_H
// Minimal x86 function-entry detour for build-specific hooks.
//
// The caller supplies the exact bytes expected at the target (taken from the analyzed binary).
// They must be whole instructions without relative branches or calls, at least 5 bytes long, so
// they can be relocated verbatim into the trampoline. If the bytes differ (another build, or
// another mod already patched the function), nothing is changed. Every hook is recorded in the
// patch registry (b0.5.28): a hook overlapping another owner's patch is refused.
#include "message_bus.h"
#include <cstddef>
#include <string>
namespace blse {
enum class HookResult { installed, already_installed, bytes_differ, bad_arguments, no_memory, protect_failed, conflict };
const char* describe(HookResult result);
// True if the code at `target` is a jump to `detour` (the hook is in place). A DLL an engine restart
// loaded again, even at the same address, has its original bytes back. Unreadable memory: false.
bool jumps_to(const void* target, const void* detour);

class InlineHook {
public:
    // Patches `target` to jump to `detour`. `original()` then calls the unmodified function.
    // `owner` and `label` identify the hook in the patch registry (BLSE's own by default).
    HookResult install(void* target, const unsigned char* expected, std::size_t size, void* detour,
                       Owner owner = internal_owner, const char* label = nullptr);
    // Puts the original bytes back (the trampoline stays valid). False if it was not installed. If the
    // target no longer jumps to the detour (its DLL was loaded again by an engine restart, or another
    // hook was put over this one), nothing is written: only the patch record is dropped.
    bool uninstall();
    // True while the target jumps to this hook's detour.
    bool in_place() const { return target_ && size_ && jumps_to(target_, detour_); }
    void* original() const { return trampoline_; }
    void* target() const { return target_; }
    // Who holds the conflicting patch after HookResult::conflict.
    const std::string& conflict() const { return conflict_; }
private:
    void* target_ = nullptr;
    void* trampoline_ = nullptr; // never freed: a thread may still be inside it
    void* detour_ = nullptr;
    std::size_t size_ = 0;
    Owner owner_ = 0;
    unsigned char saved_[16] = {};
    std::string conflict_;
};
}
#endif