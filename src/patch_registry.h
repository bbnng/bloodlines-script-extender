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
    // unloaded; another DLL may now be loaded over the old addresses), and patches whose bytes are
    // gone (the original bytes are back, or what the patch wrote is not there: the same DLL loaded
    // again at the same address). How many were dropped.
    std::size_t forget_unloaded();
    // Only the first half of forget_unloaded: patches whose module is gone or changed (used
    // by the mod folders before they hook a reloaded filesystem_stdio.dll, while records of a DLL loaded
    // again at the same address must stay until the engine restart has looked at them).
    std::size_t forget_moved();
    // true if the DLL that was at `before` at the last engine start was loaded again: it
    // is now at another address (`now`, null if not loaded), or a patch made in it has its original
    // bytes back (a reload at the same address restores the DLL's own code). False when `before` is
    // null. Call before forget_unloaded, which drops those records.
    bool module_loaded_again(std::uintptr_t before, std::uintptr_t now) const;
    // Writes the recorded original bytes of every patch overlapping [address, address + size) over
    // `bytes` (what is there now): the code as it was before BLSE or a plugin hooked it. Patches
    // without their original bytes are skipped. How many patches were applied.
    std::size_t restore_original(std::uintptr_t address, unsigned char* bytes, std::size_t size) const;
    std::size_t size() const { return patches_.size(); }
    void clear() { patches_.clear(); } // tests
private:
    std::vector<Patch> patches_;
};
PatchRegistry& patch_registry();

// Records one of BLSE's own patches (label "BLSE: <what>"), after it was written. `original`: the
// `size` bytes that were there before (optional; pointer patches pass the old pointer, so a record
// is kept while another mod chained its own pointer over BLSE's).
void claim_internal_patch(const void* address, std::size_t size, PatchKind kind, const char* what, const void* original = nullptr);
// True if the `size` bytes at `code` are `expected` (mask: bytes whose mask is 0 are not compared;
// null compares all), either as they are, or as they were before patches recorded in the registry
// (a plugin's hook_function on the function start, another BLSE hook) replaced some of them: the
// recorded original bytes stand in for the patched ones and every other byte is compared as it is
// now. Calling the function's start then goes through the other mod's hook, as the game's own calls
// do. Faults read as a mismatch. At most 256 bytes. Main thread.
bool code_or_recorded_hook(const void* code, const unsigned char* expected, const unsigned char* mask, std::size_t size);
// Writes `size` bytes at `address` (code or read-only data), restoring the protection; false if
// the memory cannot be made writable.
bool write_protected(void* address, const void* bytes, std::size_t size);
// Replaces `function` imported from `dll` in `module`'s import table (recorded as "BLSE: <what>");
// returns the previous pointer, or null if not imported, already replaced, or not writable.
void* patch_import(HMODULE module, const char* dll, const char* function, void* replacement, const char* what);
}
#endif
