#ifndef BLSE_PATCH_REGISTRY_H
#define BLSE_PATCH_REGISTRY_H
// Every byte range of game code or data that BLSE or a plugin patched (b0.5.28): inline hooks,
// rewritten calls, vtable and import slots. A new patch that overlaps one of another owner is
// refused, so two mods never write over each other's hooks. Main thread only.
#include "message_bus.h"
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
enum class PatchKind { inline_hook, call, pointer };
struct Patch {
    std::uintptr_t address = 0;
    std::size_t size = 0;
    Owner owner = 0;
    PatchKind kind = PatchKind::inline_hook;
    std::string label;                  // "BLSE: HUD overlay", or the plugin's name
    std::vector<unsigned char> original; // the bytes before the patch (to undo it)
    std::vector<unsigned char> patched;  // what the patch wrote (plugins' calls and pointers): undone only while still there
    // Set by claim: the module the address was in, and its header's time stamp and image size.
    std::uintptr_t module = 0;
    std::uint32_t module_stamp = 0;
};
// True if `patch.address` is still in the module it was claimed in (same base, time stamp and size).
// An engine restart can put another game DLL where an unloaded one was.
bool patch_module_unchanged(const Patch& patch);

class PatchRegistry {
public:
    // The patch overlapping [address, address + size), or null.
    const Patch* overlapping(std::uintptr_t address, std::size_t size) const;
    // Records a patch; false if it overlaps a patch of another owner (`conflict` then names it).
    // The same owner patching the same range again is accepted (re-installation).
    bool claim(const Patch& patch, std::string* conflict = nullptr);
    // Forgets the patch at exactly `address` owned by `owner`; true with its record in `out`.
    bool release(std::uintptr_t address, Owner owner, Patch* out = nullptr);
    std::vector<Patch> owned_by(Owner owner) const;
    // Forgets patches whose address is no longer in the module it was made in (DLLs an engine restart
    // unloaded; another DLL may now be loaded over the old addresses). How many were dropped.
    std::size_t forget_unloaded();
    std::size_t size() const { return patches_.size(); }
    void clear() { patches_.clear(); } // tests
private:
    std::vector<Patch> patches_;
};
PatchRegistry& patch_registry();

// Records one of BLSE's own patches (label "BLSE: <what>"), after it was written.
void claim_internal_patch(const void* address, std::size_t size, PatchKind kind, const char* what);
// Writes `size` bytes at `address` (code or read-only data), restoring the protection; false if
// the memory cannot be made writable.
bool write_protected(void* address, const void* bytes, std::size_t size);
// Replaces `function` imported from `dll` in `module`'s import table (recorded as "BLSE: <what>");
// returns the previous pointer, or null if not imported, already replaced, or not writable.
void* patch_import(HMODULE module, const char* dll, const char* function, void* replacement, const char* what);
}
#endif
