#include "blse_api.h"
#include <cstring>
static BLSE_LogFn logger = nullptr;
static void BLSE_CALL receive(const char* topic, const void* data, size_t size, void*) {
    if (logger && !strcmp(topic, "test.message") && data && size == 3 && !memcmp(data, "abc", 3)) logger("message received");
}
extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->struct_size < sizeof(BLSE_HostAPI) || !host->subscribe || !host->log) return 0;
    logger = host->log;
    return host->subscribe(host->context, "test.message", receive, nullptr) != 0;
}
