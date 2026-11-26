#ifndef BLSE_TIME_SCALE_H
#define BLSE_TIME_SCALE_H
// Game speed (0.7; docs/python/world.md "Game speed", docs/plugins/world-and-data.md): slow motion
// and a near stop, shared by mods.
//
// engine.dll scales every frame's time by the console variable host_timescale (registered with flags 0,
// no cheat flag; applied when it is above 0 and the game has one player, which Bloodlines always has).
// 0 is ignored by the engine, so the smallest speed is 0.001.
// The whole world slows: thinking, physics, animation, timers, NPCs. The HUD overlay, BLSE scenes and
// sounds keep real speed; blse.game_frame keeps coming (each frame simulates less time).
//
// Each owner (Python, each plugin) asks for one speed; the slowest one applies. When the last request
// goes, the value from before the first one is set again. Requests end when their owner goes (a plugin
// unloads or crashes, Python starts again) and at every level end.
#include "message_bus.h"
#include "python_api.h"
#include <windows.h>
#include <string>
#include <utility>
#include <vector>
namespace blse {
constexpr float time_scale_min = 0.001f, time_scale_max = 10.0f;

// The requests. Pure, for tests.
class TimeScales {
public:
    // scale 1 withdraws the owner's request; false (nothing changed) outside time_scale_min..max.
    bool set(Owner owner, float scale);
    void remove_owner(Owner owner);
    void clear() { requests_.clear(); }
    bool active() const { return !requests_.empty(); }
    float applied() const; // the slowest request; 1 if none
    float of(Owner owner) const; // 1 if none
private:
    std::vector<std::pair<Owner, float>> requests_;
};
// The value written to host_timescale ("0.01", "0.3", "2"). Exposed for tests.
std::string format_time_scale(float scale);
// 0.7.2 split bridge helpers (pure, for tests).
float combined_time_scale(float own, float remote);
bool time_scale_is_active(bool own_active, float remote);

// Once per engine start: watches level ends; requests from before are dropped (the engine starts at 1).
void init_time_scale(MessageBus& bus, DWORD main_thread, void (*log)(const char*));
// Main thread only. False (and `why`) if refused.
bool set_time_scale(Owner owner, float scale, std::string* why = nullptr);
// The speed the game runs at: host_timescale's value (1 if it cannot be read).
float time_scale_current();
float time_scale_of(Owner owner);
// Its request goes (the speed is applied again).
void time_scale_remove_owner(Owner owner);

// Python: blse.time_scale([scale]). At each Python start; Python's previous request goes.
void install_time_scale_python(const py::Api& api, void (*log)(const char*));
}
#endif
