#include "module_check.h"
#include <cstddef>
namespace blse {
bool module_contains(HMODULE module, const void* p) {
    MEMORY_BASIC_INFORMATION mbi = {};
    return module && p && VirtualQuery(p, &mbi, sizeof(mbi)) && mbi.AllocationBase == module && mbi.State == MEM_COMMIT;
}

bool is_module_code(HMODULE module, const void* p) {
    if (!module_contains(module, p)) return false;
    auto base = reinterpret_cast<const unsigned char*>(module);
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    const auto rva = static_cast<std::size_t>(static_cast<const unsigned char*>(p) - base);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        const std::size_t size = section->Misc.VirtualSize ? section->Misc.VirtualSize : section->SizeOfRawData;
        if (rva >= section->VirtualAddress && rva < section->VirtualAddress + size)
            return (section->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
    }
    return false;
}

HMODULE module_of(const void* p) {
    HMODULE owner = nullptr;
    if (!p || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  static_cast<LPCWSTR>(p), &owner)) return nullptr;
    return owner;
}
}
