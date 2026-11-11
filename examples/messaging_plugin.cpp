// Example: subscribe to a topic and react to BLSE lifecycle messages.
#include "blse_api.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static BLSE_LogFn log_message = NULL;
static BLSE_PublishFn publish = NULL;
static void* context = NULL;

static void BLSE_CALL on_message(const char* topic, const void* payload, size_t size, void*) {
    char line[256];
    snprintf(line, sizeof(line), "example: got '%s' (%u bytes)", topic, (unsigned)size);
    log_message(line);
    if (!strcmp(topic, BLSE_MSG_POST_LOAD)) {
        // All plugins are loaded: safe to talk to other plugins and to Python subscribers.
        publish(context, "example.ready", "hello", 5);
    } else if (!strcmp(topic, BLSE_MSG_ENGINE_RESTART) && size == sizeof(uint32_t)) {
        uint32_t number; memcpy(&number, payload, sizeof(number));
        snprintf(line, sizeof(line), "example: engine restart #%u", number);
        log_message(line);
    }
}

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(host, publish)) return 0;
    log_message = host->log;
    publish = host->publish;
    context = host->context;
    return host->subscribe(context, BLSE_MSG_POST_LOAD, on_message, NULL) &&
           host->subscribe(context, BLSE_MSG_ENGINE_RESTART, on_message, NULL) &&
           host->subscribe(context, "example.ping", on_message, NULL);
}
