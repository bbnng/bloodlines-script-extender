// Fixture: adds console command "fixture_echo" (0.4 host API). Its handler records the last
// call; command_plugin_last() returns "argc|argv[0]|argv[1]|args".
#include "blse_api.h"
#include <cstdio>

static char last[256] = "";
static BLSE_ConsolePrintFn print = nullptr;
static void* context = nullptr;

static void BLSE_CALL echo(int argc, const char* const* argv, const char* args, void* user) {
    std::snprintf(last, sizeof(last), "%d|%s|%s|%s|%s", argc, argv[0], argc > 1 ? argv[1] : "", args,
                  static_cast<const char*>(user));
    print(context, "fixture_echo ran\n");
}

extern "C" BLSE_EXPORT const char* BLSE_CALL command_plugin_last() { return last; }

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(host, console_print)) return 0;
    print = host->console_print;
    context = host->context;
    static char user[] = "user";
    // Invalid and reserved names are refused; the real one is accepted.
    if (host->add_command(context, "bad name", "", echo, user) || host->add_command(context, "blse_x", "", echo, user)) return 0;
    return host->add_command(context, "fixture_echo", "Fixture command.", echo, user);
}
