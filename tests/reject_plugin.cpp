#include "blse_api.h"
static void BLSE_CALL bad_callback(const char*, const void*, size_t, void*) {}
static void BLSE_CALL clan_filter(BLSE_ChargenClan*, void*) {}
extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (host && host->struct_size >= sizeof(BLSE_HostAPI) && host->subscribe)
        host->subscribe(host->context, "test.message", bad_callback, nullptr);
    // clan rules and filters of a plugin that declines must go too (the filter's record is freed).
    if (host && host->struct_size >= sizeof(BLSE_HostAPI) && host->add_chargen_clan_filter && host->set_chargen_clan_rule) {
        host->add_chargen_clan_filter(host->context, clan_filter, nullptr);
        host->set_chargen_clan_rule(host->context, "Brujah", "Gangrel");
    }
    return 0;
}
