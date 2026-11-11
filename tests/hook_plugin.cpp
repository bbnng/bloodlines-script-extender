// Test fixture for the plugin hook API (b0.5.28). At load it hooks the function the test exposes as
// `blse_test_hook_target` (int f(int)) so that f(x) returns f's result times 10, and loads only if
// `blse_test_hook_accept` is nonzero (a declined plugin's hooks must be undone). Other exports run
// single hook calls for the test.
#include "blse_api.h"
#include <windows.h>
static const BLSE_HostAPI* host = nullptr;
typedef int (__cdecl* IntFn)(int);
static IntFn original_f = nullptr, original_call = nullptr, original_pointer = nullptr, original_other = nullptr;
static int __cdecl times_ten(int x) { return original_f(x) * 10; }
static int __cdecl plus_hundred(int x) { return original_call(x) + 100; }
static int __cdecl minus_one(int x) { return original_pointer(x) - 1; }
static int __cdecl doubled(int x) { return original_other(x) * 2; }
static const unsigned char expected[6] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08}; // push ebp; mov ebp,esp; mov eax,[ebp+8]

template <typename T> static T from_exe(const char* name) {
    return reinterpret_cast<T>(GetProcAddress(GetModuleHandleW(nullptr), name));
}

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* h) {
    if (!h || !BLSE_HOST_HAS(h, find_pattern)) return 0;
    host = h;
    void** target = from_exe<void**>("blse_test_hook_target");
    int* accept = from_exe<int*>("blse_test_hook_accept");
    if (!target || !accept) return 0;
    if (h->hook_function(h->context, *target, expected, sizeof(expected), reinterpret_cast<void*>(&times_ten),
                         reinterpret_cast<void**>(&original_f)) != BLSE_HOOK_OK)
        return 0;
    return *accept;
}

extern "C" BLSE_EXPORT int hook_plugin_function(void* target) {
    return host->hook_function(host->context, target, expected, sizeof(expected), reinterpret_cast<void*>(&doubled),
                               reinterpret_cast<void**>(&original_other));
}
extern "C" BLSE_EXPORT int hook_plugin_wrong_bytes(void* target) {
    static const unsigned char wrong[6] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
    void* ignored = nullptr;
    return host->hook_function(host->context, target, wrong, sizeof(wrong), reinterpret_cast<void*>(&doubled), &ignored);
}
extern "C" BLSE_EXPORT int hook_plugin_call(void* site) {
    return host->hook_call(host->context, site, reinterpret_cast<void*>(&plus_hundred), reinterpret_cast<void**>(&original_call));
}
extern "C" BLSE_EXPORT int hook_plugin_pointer(void** slot) {
    return host->hook_pointer(host->context, slot, reinterpret_cast<void*>(&minus_one), reinterpret_cast<void**>(&original_pointer));
}
extern "C" BLSE_EXPORT int hook_plugin_unhook(void* target) { return host->unhook(host->context, target); }
extern "C" BLSE_EXPORT int hook_plugin_find(const char* module, const char* pattern, void** address) {
    return host->find_pattern(host->context, module, pattern, address);
}
// Distinctive bytes in this DLL's code for find_pattern (never executed).
extern "C" BLSE_EXPORT __declspec(naked) void hook_plugin_marker() {
    __asm {
        _emit 0x0F
        _emit 0x0B
        _emit 0x13
        _emit 0x37
        _emit 0xC0
        _emit 0xDE
        _emit 0x42
        _emit 0x99
        ret
    }
}
