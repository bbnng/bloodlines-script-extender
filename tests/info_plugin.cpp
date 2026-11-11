// Fixture: uses the 0.2 runtime-information fields.
#include "blse_api.h"
#include <cstdio>
extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(host, build_profile) || !host->runtime_version) return 0;
    char line[160];
    std::snprintf(line, sizeof(line), "info plugin: runtime %s, profile %s", host->runtime_version,
                  host->build_profile ? host->build_profile : "unknown");
    host->log(line);
    return 1;
}
