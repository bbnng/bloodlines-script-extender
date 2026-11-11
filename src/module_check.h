#ifndef BLSE_MODULE_CHECK_H
#define BLSE_MODULE_CHECK_H
// Sanity checks for pointers obtained from game interfaces, before BLSE writes to or calls them.
#include <windows.h>
namespace blse {
// True if `p` is committed memory inside the image of `module`.
bool module_contains(HMODULE module, const void* p);
// True if `p` lies in an executable section of `module` according to its PE headers. Page
// protection is not used: the loader leaves patched code pages writable (the game runs without DEP).
bool is_module_code(HMODULE module, const void* p);
// The module containing `p`, or nullptr.
HMODULE module_of(const void* p);
// True if `p` is code in some loaded module.
inline bool is_code(const void* p) { HMODULE m = module_of(p); return m && is_module_code(m, p); }
}
#endif
