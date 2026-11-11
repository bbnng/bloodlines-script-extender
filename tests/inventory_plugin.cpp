// Fixture: lists inventories through the host API (b0.5.12).
//   inventory_plugin_list(name) -> the NUL-separated list with NULs shown as '|', or "(failed)"
#include "blse_api.h"
#include <cstring>

static const BLSE_HostAPI* host = nullptr;
static char text[512];

extern "C" BLSE_EXPORT const char* inventory_plugin_list(const char* name) {
    char buffer[256];
    size_t size = 0;
    if (!BLSE_HOST_HAS(host, list_inventory) || !host->list_inventory(host->context, name, buffer, sizeof(buffer), &size)) return "(failed)";
    size_t n = size < sizeof(buffer) ? size : sizeof(buffer);
    for (size_t i = 0; i < n; ++i) text[i] = buffer[i] ? buffer[i] : '|';
    text[n] = 0;
    return text;
}

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* h) {
    if (!h || h->api_version != BLSE_API_VERSION) return 0;
    host = h;
    return 1;
}
