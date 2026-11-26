// Game speed shared by mods: see time_scale.h.
#include "time_scale.h"
#include "blse_api.h"
#include "cvars.h"
#include "python_module.h"
#include "split_bridge.h"
#include "split_link.h"
#include <cstdio>
namespace blse {
namespace {
const char* const variable = "host_timescale";
TimeScales requests;
float remote_scale = 1.0f;  // 0.7.2: slowest scale requested in the other split process
MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
bool subscribed = false;
std::string saved;          // host_timescale before the first request ("" = none taken yet)
bool applied_once = false;  // BLSE set the variable since the last restore

void logf(const std::string& line) { if (log_fn) log_fn(line.c_str()); }

void send_own_speed() {
    if (split_role() == split_none) return;
    LinkWriter w;
    w.f32(requests.applied());
    split_bridge_send("speed", w);
}

// Writes the slowest request, or the saved value when there are none.
void apply() {
    const float remote = split_role() == split_none ? 1.0f : remote_scale;
    const bool active = time_scale_is_active(requests.active(), remote);
    if (!active) {
        if (!applied_once) return;
        const std::string value = saved.empty() ? "1" : saved;
        if (!cvar_set(variable, value.c_str())) { logf("time scale: could not set host_timescale back to " + value); return; } // tried again later
        applied_once = false;
        saved.clear();
        logf("time scale: back to " + value);
        return;
    }
    if (!applied_once) {
        CvarInfo info;
        saved = cvar_get(variable, info) ? info.value : "1"; // the player's own value, put back later
        applied_once = true;
    }
    const std::string value = format_time_scale(combined_time_scale(requests.applied(), remote));
    if (!cvar_set(variable, value.c_str())) logf("time scale: could not set host_timescale to " + value);
}

void on_speed_msg(LinkReader& r) {
    if (split_role() == split_none) return;
    const float s = r.f32();
    if (!r.at_end() || !(s >= time_scale_min && s <= time_scale_max)) return;
    remote_scale = s;
    try { apply(); } catch (...) {}
}

void on_speed_link_up() {
    if (split_role() != split_none && requests.active()) send_own_speed();
}

void on_speed_link_down() {
    if (split_role() == split_none) return;
    if (remote_scale != 1.0f) {
        remote_scale = 1.0f;
        try { apply(); } catch (...) {}
    }
}

void on_level_end(const char*, const void*, std::size_t, void*) {
    if (!requests.active() && !applied_once) return; // (applied_once alone: an earlier restore failed)
    const float before = requests.applied();
    requests.clear();
    try { apply(); } catch (...) {}
    if (requests.applied() != before) send_own_speed();
}
}

float combined_time_scale(float own, float remote) {
    if (own == 1.0f) return remote;
    if (remote == 1.0f) return own;
    return own < remote ? own : remote;
}
bool time_scale_is_active(bool own_active, float remote) { return own_active || remote != 1.0f; }

bool TimeScales::set(Owner owner, float scale) {
    if (!(scale >= time_scale_min && scale <= time_scale_max)) return false; // also refuses NaN
    if (scale == 1.0f) { remove_owner(owner); return true; }
    for (auto& r : requests_)
        if (r.first == owner) { r.second = scale; return true; }
    requests_.push_back({owner, scale});
    return true;
}
void TimeScales::remove_owner(Owner owner) {
    for (std::size_t i = 0; i < requests_.size(); ++i)
        if (requests_[i].first == owner) { requests_.erase(requests_.begin() + static_cast<std::ptrdiff_t>(i)); return; }
}
float TimeScales::applied() const {
    float s = 1.0f;
    bool any = false;
    for (const auto& r : requests_)
        if (!any || r.second < s) { s = r.second; any = true; }
    return s;
}
float TimeScales::of(Owner owner) const {
    for (const auto& r : requests_)
        if (r.first == owner) return r.second;
    return 1.0f;
}

std::string format_time_scale(float scale) {
    char text[32];
    sprintf_s(text, "%g", static_cast<double>(scale));
    return text;
}

void init_time_scale(MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    bus = &message_bus;
    main_thread = thread;
    log_fn = log;
    // Requests end with the engine. One still applied (an engine start with no level end before it, e.g.
    // _restart from the main menu while a plugin asked for a speed) is undone first: an engine that is not
    // loaded again keeps host_timescale. If the console variables are not bound yet, the next
    // call (attach_console runs until they are) or the next level end tries again.
    const float before = requests.applied();
    requests.clear();
    if (applied_once) {
        try { apply(); } catch (...) {}
    }
    if (requests.applied() != before) send_own_speed();
    if (!subscribed) {
        subscribed = true;
        message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, on_level_end, nullptr);
        split_bridge_on("speed", on_speed_msg);
        split_bridge_on_link(on_speed_link_up, on_speed_link_down);
    }
}

bool set_time_scale(Owner owner, float scale, std::string* why) {
    if (GetCurrentThreadId() != main_thread) { if (why) *why = "not on the main thread"; return false; }
    if (!cvars_available()) { if (why) *why = "console variables are not available yet"; return false; }
    const float before = requests.applied();
    if (!requests.set(owner, scale)) {
        if (why) *why = "the speed must be between 0.001 and 10 (1 = normal)";
        return false;
    }
    apply();
    if (requests.applied() != before) send_own_speed();
    return true;
}

float time_scale_current() {
    CvarInfo info;
    if (GetCurrentThreadId() != main_thread || !cvar_get(variable, info)) return 1.0f;
    return info.number;
}

float time_scale_of(Owner owner) { return requests.of(owner); }

void time_scale_remove_owner(Owner owner) {
    const float before = requests.applied();
    const bool had = requests.of(owner) != 1.0f;
    requests.remove_owner(owner);
    if (had && GetCurrentThreadId() == main_thread) {
        try { apply(); } catch (...) {}
        if (requests.applied() != before) send_own_speed();
    }
}

// --- Python ---
namespace {
const py::Api* api = nullptr;

py::Object* m_time_scale(py::Object*, py::Object* args) {
    py::Object* arg = nullptr;
    if (!api->ArgParseTuple(args, "|O:time_scale", &arg)) return nullptr;
    if (!arg || arg == api->None) return api->FloatFromDouble(time_scale_current());
    double scale = 0;
    if (arg->type == api->FloatType) scale = api->FloatAsDouble(arg);
    else if (arg->type == api->IntType) scale = static_cast<double>(api->IntAsLong(arg));
    else { api->ErrSetString(*api->ExcTypeError, "time_scale(scale): a number (1 = normal, 0.3 slow, 0.001 nearly stopped)"); return nullptr; }
    std::string why;
    bool ok = false;
    try { ok = set_time_scale(python_owner, static_cast<float>(scale), &why); } catch (...) {}
    if (!ok && why.find("between") != std::string::npos) { api->ErrSetString(*api->ExcValueError, ("time_scale: " + why).c_str()); return nullptr; }
    if (!ok) logf("time scale: time_scale refused: " + why);
    return api->IntFromLong(ok ? 1 : 0);
}

py::MethodDef methods[] = {
    {"time_scale", m_time_scale, py::meth_varargs, "time_scale([scale]) -> with scale: 1 or 0. Asks for a game speed (0.3 slow motion, 0.001 nearly stopped, 1 = withdraw the request); the slowest request of all mods applies, and requests end at the level's end. Without: the speed the game runs at now (a float)."},
    {nullptr, nullptr, 0, nullptr},
};
}

void install_time_scale_python(const py::Api& a, void (*logf_)(const char*)) {
    api = &a;
    time_scale_remove_owner(python_owner); // the previous Python start's request
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf_) logf_("time scale: the blse module is missing; time_scale is not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf_) logf_("time scale: time_scale could not be added"); }
        py::decref(fn);
    }
}
}
