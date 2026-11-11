// Test fixtures for plugin information and dependencies (b0.5.26), built into build\meta\:
//   META_MODE 1 -> meta_base.dll      "metabase" 1.2.0
//   META_MODE 2 -> aaa_dependent.dll  needs metabase>=1.0 (sorts first by file name; must load after it)
//   META_MODE 3 -> meta_newer.dll     needs BLSE b99.0
//   META_MODE 4 -> meta_missing.dll   needs "nothere"
//   META_MODE 5 -> meta_tooold.dll    needs metabase>=2.0
//   META_MODE 6 -> meta_chain.dll     needs meta_missing (refused, so this one is too)
//   META_MODE 7 -> meta_bad.dll       an invalid name
// Each loaded plugin publishes "meta.loaded" with its name; the dependent also publishes
// "meta.sees" with the version plugin_version reports for metabase.
#include "blse_api.h"
#include <cstring>
#ifndef META_MODE
#define META_MODE 1
#endif
#if META_MODE == 1
#define META_NAME "metabase"
BLSE_PLUGIN_INFO("metabase", "1.2.0", "BLSE tests", "Base plugin", "b0.5.0", nullptr);
#elif META_MODE == 2
#define META_NAME "dependent"
BLSE_PLUGIN_INFO("dependent", "0.1", "BLSE tests", "Needs metabase", nullptr, "metabase>=1.0");
#elif META_MODE == 3
#define META_NAME "newer"
BLSE_PLUGIN_INFO("newer", "1.0", nullptr, nullptr, "b99.0", nullptr);
#elif META_MODE == 4
#define META_NAME "missing"
BLSE_PLUGIN_INFO("meta_missing", "1.0", nullptr, nullptr, nullptr, "nothere");
#elif META_MODE == 5
#define META_NAME "tooold"
BLSE_PLUGIN_INFO("tooold", "1.0", nullptr, nullptr, nullptr, "metabase >= 2.0");
#elif META_MODE == 6
#define META_NAME "chain"
BLSE_PLUGIN_INFO("chain", "1.0", nullptr, nullptr, nullptr, "meta_missing");
#else
#define META_NAME "bad"
BLSE_PLUGIN_INFO("bad name!", "1.0", nullptr, nullptr, nullptr, nullptr);
#endif

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || !BLSE_HOST_HAS(host, list_plugins)) return 0;
    host->publish(host->context, "meta.loaded", META_NAME, std::strlen(META_NAME));
#if META_MODE == 2
    char version[32] = "";
    size_t size = 0;
    if (host->plugin_version(host->context, "METABASE", version, sizeof(version), &size)) host->publish(host->context, "meta.sees", version, size);
#endif
    return 1;
}
