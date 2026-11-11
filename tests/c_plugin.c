#include "blse_api.h"
#include <stddef.h>
BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->struct_size < offsetof(BLSE_HostAPI, log) + sizeof(host->log) ||
        host->api_version != BLSE_API_VERSION || !host->log) return 0;
    host->log("C plugin initialized"); return 1;
}
