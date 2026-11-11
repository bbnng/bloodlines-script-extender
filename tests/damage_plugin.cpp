// Fixture: adds a damage filter (b0.5.3) that doubles damage the player takes from "npc_" attackers
// and logs which plugin BLSE attributes it to. Declines to load if filters are unavailable.
#include "blse_api.h"
#include <cstring>

static BLSE_LogFn log_line = nullptr;

static void BLSE_CALL filter(BLSE_Damage* d, void*) {
    if (d->struct_size < sizeof(BLSE_Damage)) return;
    if (!std::strcmp(d->victim_class, "player") && !std::strncmp(d->attacker_class, "npc_", 4)) d->damage *= 2.0f;
    log_line("filter ran");
}

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(host, add_damage_filter)) return 0;
    log_line = host->log;
    return host->add_damage_filter(host->context, filter, nullptr);
}
