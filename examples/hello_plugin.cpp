// Minimal BLSE plugin: logs one line at load. Build as a 32-bit DLL and place it in
// Bin/loader/blse/mods/<your mod>/blse/plugins/.
#include "blse_api.h"

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    // Check only what this plugin uses, so it also loads on older and newer hosts.
    if (!host || host->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(host, log) || !host->log) return 0;
    host->log("Example plugin initialized");
    return 1;
}
