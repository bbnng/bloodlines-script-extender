// Fixture: a plugin with bugs. Its "test.crash" handler writes through a null pointer, its console
// command "fixture_crash" reads through one, and its damage filter divides by zero. Its
// "test.count" handler counts calls, to check that a disabled plugin is no longer called.
#include "blse_api.h"

static int count = 0;
static const BLSE_HostAPI* kept = nullptr; // kept after BLSE_PluginLoad (valid for the process lifetime)
extern "C" BLSE_EXPORT int crash_plugin_count() { return count; }

static void BLSE_CALL on_count(const char*, const void*, size_t, void*) {
    ++count;
    kept->log("count");
}
static void BLSE_CALL on_crash(const char*, const void*, size_t, void*) { *static_cast<volatile int*>(nullptr) = 1; }
// Publishes "test.inner": a crash in one of its subscribers unwinds through BLSE's own frames.
static void BLSE_CALL on_relay(const char*, const void*, size_t, void*) { kept->publish(kept->context, "test.inner", "", 0); }
static void BLSE_CALL command(int, const char* const*, const char*, void*) {
    volatile int* p = nullptr;
    count += *p;
}
static void BLSE_CALL filter(BLSE_Damage* d, void*) {
    volatile int zero = 0;
    d->damage = static_cast<float>(10 / zero);
}

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->api_version != BLSE_API_VERSION) return 0;
    kept = host;
    if (!host->subscribe(host->context, "test.count", on_count, nullptr)) return 0;
    if (!host->subscribe(host->context, "test.crash", on_crash, nullptr)) return 0;
    if (!host->subscribe(host->context, "test.relay", on_relay, nullptr)) return 0;
    if (BLSE_HOST_HAS(host, add_command)) host->add_command(host->context, "fixture_crash", "Crashes.", command, nullptr);
    if (BLSE_HOST_HAS(host, add_damage_filter)) host->add_damage_filter(host->context, filter, nullptr);
    return 1;
}
