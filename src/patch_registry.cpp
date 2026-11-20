#include "patch_registry.h"
#include <algorithm>
#include <windows.h>
#include <cstring>
namespace blse {
namespace {
bool overlap(std::uintptr_t a, std::size_t an, std::uintptr_t b, std::size_t bn) { return a < b + bn && b < a + an; }
// The loaded module containing `address`, with its header's time stamp and image size; false if none.
bool module_at(std::uintptr_t address, std::uintptr_t& base, std::uint32_t& stamp) {
    base = 0;
    stamp = 0;
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(address), &m) || !m) return false;
    base = reinterpret_cast<std::uintptr_t>(m);
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(m);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const unsigned char*>(m) + dos->e_lfanew);
        stamp = nt->FileHeader.TimeDateStamp ^ (nt->OptionalHeader.SizeOfImage * 0x9E3779B1u);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        stamp = 0;
    }
    return true;
}
bool read_memory(std::uintptr_t address, unsigned char* out, std::size_t size) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(address), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// True if the patch's bytes are no longer there: the memory holds the original bytes again, or no
// longer what the patch wrote. A DLL an engine restart unloaded and loaded again at the same address
// has the same base and header, so only its bytes tell that BLSE's patches went with the old copy.
bool patch_gone(const Patch& p) {
    unsigned char now[64];
    if (p.size > sizeof(now) || !read_memory(p.address, now, p.size)) return false;
    if (p.original.size() == p.size && std::memcmp(now, p.original.data(), p.size) == 0) return true;
    // a pointer (vtable or import slot) another mod replaced with its own, chaining
    // to the patch's, is still in use: only the original pointer back means the patch is gone.
    if (p.kind == PatchKind::pointer && p.original.size() == p.size) return false;
    return p.patched.size() == p.size && std::memcmp(now, p.patched.data(), p.size) != 0;
}
}

bool patch_module_unchanged(const Patch& p) {
    std::uintptr_t base = 0;
    std::uint32_t stamp = 0;
    return module_at(p.address, base, stamp) && base == p.module && stamp == p.module_stamp;
}

std::size_t PatchRegistry::restore_original(std::uintptr_t address, unsigned char* bytes, std::size_t size) const {
    std::size_t applied = 0;
    for (const auto& p : patches_) {
        if (!overlap(p.address, p.size, address, size) || p.original.size() != p.size) continue;
        // a record of a DLL that was unloaded (another DLL may be there now, until
        // forget_unloaded drops it) says nothing about the code at that address.
        if (!patch_module_unchanged(p)) continue;
        for (std::size_t i = 0; i < p.size; ++i) {
            const std::uintptr_t at = p.address + i;
            if (at >= address && at < address + size) bytes[at - address] = p.original[i];
        }
        ++applied;
    }
    return applied;
}

bool code_or_recorded_hook(const void* code, const unsigned char* expected, const unsigned char* mask, std::size_t size) {
    unsigned char now[256];
    if (!code || !expected || !size || size > sizeof(now) || !read_memory(reinterpret_cast<std::uintptr_t>(code), now, size)) return false;
    auto same = [&]() {
        for (std::size_t i = 0; i < size; ++i)
            if ((!mask || mask[i]) && now[i] != expected[i]) return false;
        return true;
    };
    if (same()) return true;
    return patch_registry().restore_original(reinterpret_cast<std::uintptr_t>(code), now, size) && same();
}

const Patch* PatchRegistry::overlapping(std::uintptr_t address, std::size_t size) const {
    for (const auto& p : patches_) if (overlap(p.address, p.size, address, size)) return &p;
    return nullptr;
}

bool PatchRegistry::claim(const Patch& patch, std::string* conflict) {
    if (!patch.address || !patch.size) return false;
    for (auto& p : patches_) {
        if (!overlap(p.address, p.size, patch.address, patch.size)) continue;
        if (p.owner == patch.owner && p.address == patch.address && p.size == patch.size) return true; // again
        if (conflict) *conflict = p.label;
        return false;
    }
    patches_.push_back(patch);
    module_at(patch.address, patches_.back().module, patches_.back().module_stamp);
    return true;
}

std::size_t PatchRegistry::forget_unloaded() {
    const std::size_t before = patches_.size();
    patches_.erase(std::remove_if(patches_.begin(), patches_.end(), [](const Patch& p) { return !patch_module_unchanged(p) || patch_gone(p); }),
                   patches_.end());
    return before - patches_.size();
}

std::size_t PatchRegistry::forget_moved() {
    const std::size_t before = patches_.size();
    patches_.erase(std::remove_if(patches_.begin(), patches_.end(), [](const Patch& p) { return !patch_module_unchanged(p); }), patches_.end());
    return before - patches_.size();
}

bool PatchRegistry::module_loaded_again(std::uintptr_t before, std::uintptr_t now) const {
    if (!before) return false;
    if (now != before) return true;
    for (const auto& p : patches_) {
        if (p.module != before || p.original.size() != p.size || !p.size) continue;
        unsigned char bytes[64];
        if (p.size <= sizeof(bytes) && read_memory(p.address, bytes, p.size) && std::memcmp(bytes, p.original.data(), p.size) == 0) return true;
    }
    return false;
}

bool PatchRegistry::release(std::uintptr_t address, Owner owner, Patch* out) {
    for (auto it = patches_.begin(); it != patches_.end(); ++it) {
        if (it->address != address || it->owner != owner) continue;
        if (out) *out = *it;
        patches_.erase(it);
        return true;
    }
    return false;
}

std::vector<Patch> PatchRegistry::owned_by(Owner owner) const {
    std::vector<Patch> out;
    for (const auto& p : patches_) if (p.owner == owner) out.push_back(p);
    return out;
}

PatchRegistry& patch_registry() {
    static PatchRegistry r;
    return r;
}

void claim_internal_patch(const void* address, std::size_t size, PatchKind kind, const char* what, const void* original) {
    try {
        Patch p;
        p.address = reinterpret_cast<std::uintptr_t>(address);
        p.size = size;
        p.owner = internal_owner;
        p.kind = kind;
        p.label = std::string("BLSE: ") + (what ? what : "patch");
        if (original) p.original.assign(static_cast<const unsigned char*>(original), static_cast<const unsigned char*>(original) + size);
        unsigned char now[64]; // written already: what is there now is the patch (forget_unloaded compares it)
        if (size <= sizeof(now) && read_memory(p.address, now, size)) p.patched.assign(now, now + size);
        patch_registry().claim(p);
    } catch (...) {}
}

bool write_protected(void* address, const void* bytes, std::size_t size) {
    DWORD old = 0;
    if (!VirtualProtect(address, size, PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(address, bytes, size);
    DWORD ignored = 0;
    VirtualProtect(address, size, old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), address, size);
    return true;
}

void* patch_import(HMODULE module, const char* dll, const char* function, void* replacement, const char* what) {
    if (!module) return nullptr;
    auto* base = reinterpret_cast<unsigned char*>(module);
    __try {
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress) return nullptr;
        for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
            if (_stricmp(reinterpret_cast<const char*>(base + d->Name), dll) != 0 || !d->OriginalFirstThunk) continue;
            auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->OriginalFirstThunk);
            auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->FirstThunk);
            for (; names->u1.AddressOfData; ++names, ++slots) {
                if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
                auto* by_name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
                if (std::strcmp(reinterpret_cast<const char*>(by_name->Name), function) != 0) continue;
                void* previous = reinterpret_cast<void*>(slots->u1.Function);
                if (previous == replacement) return nullptr;
                DWORD old = 0;
                if (!VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) return nullptr;
                slots->u1.Function = reinterpret_cast<ULONG_PTR>(replacement);
                DWORD ignored = 0;
                VirtualProtect(&slots->u1.Function, sizeof(void*), old, &ignored);
                claim_internal_patch(&slots->u1.Function, sizeof(void*), PatchKind::pointer, what, &previous);
                return previous;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}
}
