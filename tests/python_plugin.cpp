// Fixture: uses python_exec / python_eval (b0.5.2) at load. python_plugin_result() is 1 if every
// call behaved as expected with a working Python host, 2 if all failed cleanly without one.
#include "blse_api.h"
#include <cstring>

static int result = 0;

static bool with_python(const BLSE_HostAPI* h) {
    void* c = h->context;
    char buf[8] = "junk";
    size_t n = 99;
    if (h->python_exec(c, "fixture_value = hello") != 1) return false;      // fake Python: sets a str global
    if (!h->python_eval(c, "fixture_value", buf, sizeof(buf), &n) || n != 5 || std::strcmp(buf, "hello")) return false;
    if (!h->python_eval(c, "fixture_value", buf, 3, &n) || n != 5 || std::strcmp(buf, "he")) return false; // truncated, terminated
    if (!h->python_eval(c, "fixture_value", nullptr, 0, &n) || n != 5) return false;                       // length query
    if (h->python_exec(c, "raise") != 0 || h->python_eval(c, "raise", buf, sizeof(buf), &n) != 0 || n != 0 || buf[0]) return false;
    return h->python_exec(c, nullptr) == 0;
}

static bool without_python(const BLSE_HostAPI* h) {
    char buf[4] = "abc";
    size_t n = 99;
    return h->python_exec(h->context, "x = 1") == 0 && h->python_eval(h->context, "x", buf, sizeof(buf), &n) == 0 && n == 0 && !buf[0];
}

extern "C" BLSE_EXPORT int BLSE_CALL python_plugin_result() { return result; }

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(host, python_eval)) return 0;
    const bool python = host->python_exec(host->context, "fixture_probe = 1") == 1;
    result = python ? (with_python(host) ? 1 : 0) : (without_python(host) ? 2 : 0);
    return 1;
}
