// Fixture: adds Python functions (b0.5.7).
//   fixture_add(a, b) -> int        adds two ints
//   fixture_upper(s) -> str         upper-cases a str (result from a static buffer)
//   fixture_fail() -> raises        returns 0 with a message
//   fixture_crash() -> crashes      writes through a null pointer
//   fixture_bad() -> crashes        returns a STRING result with an invalid pointer
// Declines to load if Python functions are unavailable.
#include "blse_api.h"
#include <cstring>

static BLSE_LogFn log_line = nullptr;

static int BLSE_CALL add(const BLSE_Value* args, int argc, BLSE_Value* result, void*) {
    if (argc != 2 || args[0].type != BLSE_VALUE_INT || args[1].type != BLSE_VALUE_INT) {
        result->type = BLSE_VALUE_STRING;
        result->s = "expects two ints";
        result->size = std::strlen(result->s);
        return 0;
    }
    log_line("add called");
    result->type = BLSE_VALUE_INT;
    result->i = args[0].i + args[1].i;
    return 1;
}

static int BLSE_CALL upper(const BLSE_Value* args, int argc, BLSE_Value* result, void*) {
    static char buffer[256];
    if (argc != 1 || args[0].type != BLSE_VALUE_STRING || args[0].size >= sizeof(buffer)) return 0;
    for (size_t i = 0; i < args[0].size; ++i) {
        const char c = args[0].s[i];
        buffer[i] = (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c;
    }
    result->type = BLSE_VALUE_STRING;
    result->s = buffer;
    result->size = args[0].size;
    return 1;
}

static int BLSE_CALL fail(const BLSE_Value*, int, BLSE_Value* result, void*) {
    result->type = BLSE_VALUE_STRING;
    result->s = "deliberate failure";
    result->size = std::strlen(result->s);
    return 0;
}

static int BLSE_CALL crash(const BLSE_Value*, int, BLSE_Value*, void*) {
    *static_cast<volatile int*>(nullptr) = 1;
    return 1;
}

static int BLSE_CALL bad(const BLSE_Value*, int, BLSE_Value* result, void*) {
    result->type = BLSE_VALUE_STRING;
    result->s = reinterpret_cast<const char*>(0x10);
    result->size = 4;
    return 1;
}

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(host, add_python_function)) return 0;
    log_line = host->log;
    return host->add_python_function(host->context, "fixture_add", "fixture_add(a, b) -> int", add, nullptr) &&
           host->add_python_function(host->context, "fixture_upper", "fixture_upper(s) -> str", upper, nullptr) &&
           host->add_python_function(host->context, "fixture_fail", "", fail, nullptr) &&
           host->add_python_function(host->context, "fixture_crash", "", crash, nullptr) &&
           host->add_python_function(host->context, "fixture_bad", "", bad, nullptr);
}
