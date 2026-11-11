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
}

bool patch_module_unchanged(const Patch& p) {
    std::uintptr_t base = 0;
    std::uint32_t stamp = 0;
    return module_at(p.address, base, stamp) && base == p.module && stamp == p.module_stamp;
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
    patches_.erase(std::remove_if(patches_.begin(), patches_.end(), [](const Patch& p) { return !patch_module_unchanged(p); }),
                   patches_.end());
    return before - patches_.size();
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

void claim_internal_patch(const void* address, std::size_t size, PatchKind kind, const char* what) {
    try {
        Patch p;
        p.address = reinterpret_cast<std::uintptr_t>(address);
        p.size = size;
        p.owner = internal_owner;
        p.kind = kind;
        p.label = std::string("BLSE: ") + (what ? what : "patch");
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
                claim_internal_patch(&slots->u1.Function, sizeof(void*), PatchKind::pointer, what);
                return previous;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}
}
