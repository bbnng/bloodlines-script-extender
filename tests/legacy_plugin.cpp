#include <stdint.h>
#include <windows.h>
struct OldAPI { uint32_t struct_size; uint32_t api_version; void (__cdecl *log)(const char*); };
extern "C" __declspec(dllexport) int __cdecl BLSE_PluginLoad(const OldAPI* host) {
    if (!host || host->struct_size < sizeof(OldAPI) || host->api_version != 1 || !host->log) return 0;
    host->log("legacy plugin initialized"); return 1;
}
