// Fixture: exercises the 0.3 save-data host functions at load. save_plugin_result() reports
// 1 if every call behaved as with a working store, 2 if every call failed cleanly (no store),
// 0 otherwise.
#include "blse_api.h"
#include <cstring>

static int result = 0;

static bool with_store(const BLSE_HostAPI* h) {
    void* c = h->context;
    size_t n = 99;
    char buf[8] = {};
    if (!h->save_set(c, "fixture.a", "x\0y", 3)) return false;
    if (!h->save_get(c, "fixture.a", nullptr, 0, &n) || n != 3) return false;           // length query
    if (!h->save_get(c, "fixture.a", buf, 2, &n) || n != 3 || std::memcmp(buf, "x\0", 2) || buf[2]) return false; // truncated copy
    if (!h->save_get(c, "fixture.a", buf, sizeof(buf), nullptr) || std::memcmp(buf, "x\0y", 3)) return false;
    if (!h->save_set(c, "fixture.a", nullptr, 0)) return false;                          // remove
    if (h->save_get(c, "fixture.a", buf, sizeof(buf), &n) || n != 0) return false;
    if (h->save_set(c, "blse.reserved", "1", 1) || h->save_set(c, "fixture.b", nullptr, 5)) return false;
    return h->save_set(c, "fixture.kept", "1", 1) == 1;
}

static bool without_store(const BLSE_HostAPI* h) {
    size_t n = 99;
    return !h->save_set(h->context, "fixture.a", "x", 1) && !h->save_get(h->context, "fixture.a", nullptr, 0, &n) && n == 0;
}

extern "C" BLSE_EXPORT int BLSE_CALL save_plugin_result() { return result; }

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(host, save_get)) return 0;
    char probe = 0;
    size_t n = 0;
    // Decide which behavior is expected from whether a value can be stored at all.
    const bool store = host->save_set(host->context, "fixture.probe", &probe, 1) == 1;
    if (store) host->save_get(host->context, "fixture.probe", &probe, 1, &n);
    result = store ? (with_store(host) ? 1 : 0) : (without_store(host) ? 2 : 0);
    return 1;
}
