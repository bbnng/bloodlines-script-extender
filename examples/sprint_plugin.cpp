// sprint: the Sprint example mod as a native BLSE plugin (the same as examples/mods/sprint/blse/scripts/sprint.py;
// install one of the two, not both: they use the same console commands and settings file).
//
// Build as a 32-bit DLL (build.cmd does) and copy it to <game>\Bin\loader\blse\mods\sprint\blse\plugins\sprint.dll
// (instead of the folder's blse\scripts\sprint.py: install one of the two).
// Settings: <game>\Bin\loader\blse\mods\sprint\sprint.ini (examples/mods/sprint/sprint.ini; made with the
// defaults if it is missing). After editing it, type "sprint reload" in the console.
//
// Hold the sprint key (Alt by default) while running forward: the player runs faster while stamina
// lasts; a small bar above the HUD shows the stamina while it is not full.
//
// Shows: plugin information (BLSE_PLUGIN_INFO), checking for the host functions it uses, settings
// files (ini_get / ini_set), game settings (cvar_get / cvar_set), key and control state, the
// per-frame event, HUD boxes, console commands, and putting the game's value back when the level ends.
#include "blse_api.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <windows.h>

BLSE_PLUGIN_INFO("sprint", "1.0.0", "BLSE examples", "Sprint while holding a key, with stamina", "b0.5.37", nullptr);

namespace {
const BLSE_HostAPI* host = nullptr;
const char* const mod = "sprint";
const char* const section = "Sprint";
const char* const speed_setting = "sv_runscale"; // the game's running speed scale (1.0; vampire.dll builds the run speeds from it)

struct Settings {
    int enabled = 1;
    char key[32] = "ALT";
    double factor = 1.6, sprint_seconds = 6.0, refill_seconds = 8.0, resume_at = 0.3;
} settings;

struct State {
    double base = -1;        // the game's running speed, read once (-1: not yet)
    bool sprinting = false;
    double stamina = 1.0;
    bool exhausted = false;
    LARGE_INTEGER last = {}; // the last simulated frame (0: none)
    int shown = -1;          // the drawn bar width in percent (-1: hidden)
} state;

// A setting from sprint.ini, written with its default if missing.
void text_setting(const char* key, char* out, size_t capacity, const char* fallback) {
    size_t size = 0;
    if (!host->ini_get(host->context, mod, section, key, out, capacity, &size) || !out[0]) {
        strncpy_s(out, capacity, fallback, _TRUNCATE);
        host->ini_set(host->context, mod, section, key, fallback);
    }
}
double number_setting(const char* key, double fallback) {
    char text[64];
    char written[64];
    sprintf_s(written, "%g", fallback);
    text_setting(key, text, sizeof(text), written);
    char* end = nullptr;
    const double v = std::strtod(text, &end);
    return end && *end == 0 && end != text ? v : fallback;
}
void load_settings() {
    settings.enabled = number_setting("enabled", 1) != 0;
    text_setting("key", settings.key, sizeof(settings.key), "ALT");
    // (The key's name is checked when it is set with sprint_key: input is not ready yet while plugins load.)
    settings.factor = number_setting("speed_factor", 1.6);
    settings.sprint_seconds = number_setting("sprint_seconds", 6.0);
    settings.refill_seconds = number_setting("refill_seconds", 8.0);
    settings.resume_at = number_setting("resume_at", 0.3);
    if (settings.sprint_seconds <= 0) settings.sprint_seconds = 1;
    if (settings.refill_seconds <= 0) settings.refill_seconds = 1;
    if (settings.resume_at < 0 || settings.resume_at > 1) settings.resume_at = 0.3;
}

double base_speed() {
    if (state.base < 0) {
        char value[64];
        size_t size = 0;
        if (host->cvar_get(host->context, speed_setting, value, sizeof(value), &size)) state.base = std::atof(value);
    }
    return state.base;
}

void set_sprinting(bool on) {
    if (on == state.sprinting || base_speed() <= 0) return;
    char value[64];
    sprintf_s(value, "%g", on ? state.base * settings.factor : state.base);
    host->cvar_set(host->context, speed_setting, value);
    state.sprinting = on;
}

void show_bar() {
    const int width = state.stamina >= 1.0 ? -1 : static_cast<int>(state.stamina * 100);
    if (width == state.shown) return;
    state.shown = width;
    if (width < 0) {
        host->hud_remove(host->context, "sprint_back");
        host->hud_remove(host->context, "sprint_fill");
        return;
    }
    host->hud_box(host->context, "sprint_back", 0.42f, 0.90f, 0.16f, 0.012f, 0x00000090u, 0);
    host->hud_box(host->context, "sprint_fill", 0.42f, 0.90f, static_cast<float>(0.16 * state.stamina), 0.012f,
                  state.exhausted ? 0xB03030E0u : 0xD8C070E0u, 0);
}

bool wants_to_sprint() {
    return settings.enabled && host->key_state(host->context, settings.key) == 1 && host->control_state(host->context, "+forward") == 1 &&
           host->control_state(host->context, "+duck") != 1 && host->control_state(host->context, "+speed") != 1;
}

void reset() {
    set_sprinting(false);
    state.stamina = 1.0;
    state.exhausted = false;
    state.last.QuadPart = 0;
    show_bar();
}

void BLSE_CALL on_frame(const char*, const void* payload, size_t size, void*) {
    if (size < 1 || static_cast<const char*>(payload)[0] != '1') { state.last.QuadPart = 0; return; } // paused
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    double dt = 1.0 / 30;
    if (state.last.QuadPart) {
        dt = static_cast<double>(now.QuadPart - state.last.QuadPart) / static_cast<double>(frequency.QuadPart);
        if (dt < 0 || dt > 0.5) dt = 1.0 / 30;
    }
    state.last = now;
    bool sprint = wants_to_sprint() && !state.exhausted;
    if (sprint) {
        state.stamina -= dt / settings.sprint_seconds;
        if (state.stamina <= 0) { state.stamina = 0; state.exhausted = true; sprint = false; }
    } else {
        state.stamina += dt / settings.refill_seconds;
        if (state.stamina > 1) state.stamina = 1;
        if (state.exhausted && state.stamina >= settings.resume_at) { state.exhausted = false; state.shown = -1; }
    }
    set_sprinting(sprint);
    show_bar();
}

void BLSE_CALL on_level_end(const char*, const void*, size_t, void*) { reset(); }

void print_status() {
    char line[256];
    sprintf_s(line, "sprint: %s, key %s, running speed scale %g, sprinting x%g, stamina %d%% (%gs, refill %gs)\n",
              settings.enabled ? "on" : "off", settings.key, base_speed(), settings.factor, static_cast<int>(state.stamina * 100),
              settings.sprint_seconds, settings.refill_seconds);
    host->console_print(host->context, line);
}

void BLSE_CALL cmd_sprint(int argc, const char* const* argv, const char*, void*) {
    const char* args = argc >= 2 ? argv[1] : nullptr;
    if (args && !std::strcmp(args, "on")) { settings.enabled = 1; host->ini_set(host->context, mod, section, "enabled", "1"); }
    else if (args && !std::strcmp(args, "off")) { settings.enabled = 0; host->ini_set(host->context, mod, section, "enabled", "0"); reset(); }
    else if (args && !std::strcmp(args, "reload")) { reset(); load_settings(); }
    print_status();
}

void BLSE_CALL cmd_key(int argc, const char* const* argv, const char*, void*) {
    char line[160];
    if (argc < 2) {
        sprintf_s(line, "sprint_key: the sprint key is %s\n", settings.key);
    } else if (host->key_state(host->context, argv[1]) < 0 || std::strlen(argv[1]) >= sizeof(settings.key)) {
        sprintf_s(line, "sprint_key: no key named %.64s\n", argv[1]);
    } else {
        strcpy_s(settings.key, argv[1]);
        host->ini_set(host->context, mod, section, "key", settings.key);
        sprintf_s(line, "sprint_key: the sprint key is now %s (saved in sprint.ini)\n", settings.key);
    }
    host->console_print(host->context, line);
}
}

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* h) {
    // Everything this plugin uses must be there (ini_get and ini_set came with b0.5.37).
    if (!h || h->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(h, ini_set) || !h->ini_get || !h->ini_set || !h->cvar_get ||
        !h->cvar_set || !h->key_state || !h->control_state || !h->hud_box || !h->hud_remove || !h->subscribe || !h->add_command ||
        !h->console_print || !h->log)
        return 0;
    host = h;
    load_settings();
    if (!host->subscribe(host->context, BLSE_MSG_GAME_FRAME, on_frame, nullptr) ||
        !host->subscribe(host->context, BLSE_MSG_LEVEL_SHUTDOWN, on_level_end, nullptr))
        return 0;
    host->add_command(host->context, "sprint", "Sprint mod: shows its settings; sprint on|off turns it on or off; sprint reload reads sprint.ini again.",
                      cmd_sprint, nullptr);
    host->add_command(host->context, "sprint_key", "Sprint mod: sets the key to hold for sprinting.", cmd_key, nullptr);
    char line[128];
    sprintf_s(line, "sprint plugin loaded (key %s, x%g)", settings.key, settings.factor);
    host->log(line);
    return 1;
}
