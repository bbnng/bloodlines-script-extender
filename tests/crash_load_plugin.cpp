// Fixture: subscribes to "test.count", then crashes in BLSE_PluginLoad by calling a null function
// pointer. BLSE must survive, report the crash and remove the subscription.
#include "blse_api.h"

static void BLSE_CALL on_count(const char*, const void*, size_t, void*) {}

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->api_version != BLSE_API_VERSION) return 0;
    host->subscribe(host->context, "test.count", on_count, nullptr);
    void (*volatile nothing)() = nullptr;
    nothing();
    return 1;
}
