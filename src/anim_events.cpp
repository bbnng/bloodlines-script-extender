#include "anim_events.h"
#include "animation.h"
#include "blse_api.h"
#include "entity_outputs.h"
#include "game_entities.h"
#include "game_events.h"
#include "module_check.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
namespace blse {
namespace {
MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
bool ready = false; // init_anim_events ran with animation available

constexpr std::size_t classname_offset = 0x11c, name_offset = 0x26c, sequence_offset = 0x6f0, layers_offset = 0x734, layer_size = 0x30,
                      layer_sequence = 8, handle_anim_event_slot = 0x40c;
constexpr int layer_count = 4;
constexpr std::uint32_t rva_dispatch = 0x91880, rva_layer_dispatch = 0x98cd0, rva_layer_thunk = 0x145ec;

// The analyzed build's code around the three calls (see anim_events.h); every byte but the call's
// own must match. The event struct's offsets (+0x28 event, +0x2c options, +0x30 cycle, +0x34 time,
// +0x38 entity on the stack) are in the checked instructions.
const unsigned char dispatch_site[113] = {
    0x89, 0x6C, 0x24, 0x38, 0x8B, 0x01, 0x89, 0x44, 0x24, 0x30, 0x8D, 0x71, 0x0C, 0xD9, 0x44, 0x24, 0x30, 0xD8, 0xA5, 0xF8, 0x06, 0x00, 0x00,
    0x8D, 0x7C, 0x24, 0x3C, 0x8D, 0x44, 0x24, 0x3C, 0xD8, 0x74, 0x24, 0x20, 0xD8, 0x85, 0x74, 0x01, 0x00, 0x00, 0xD9, 0x5C, 0x24, 0x34, 0x8B,
    0x51, 0x04, 0xB9, 0x10, 0x00, 0x00, 0x00, 0x89, 0x54, 0x24, 0x28, 0xF3, 0xA5, 0x89, 0x44, 0x24, 0x2C, 0x8B, 0x85, 0x24, 0x02, 0x00, 0x00,
    0x85, 0xC0, 0x79, 0x14, 0x8D, 0x4C, 0x24, 0x28, 0x51, 0x8B, 0xCD, 0xE8, 0x83, 0x9A, 0xF7, 0xFF, 0x50, 0x8B, 0xCD, 0xE8, 0xA0, 0x1B, 0xF7,
    0xFF, 0x8B, 0x8C, 0x24, 0x84, 0x00, 0x00, 0x00, 0x8D, 0x44, 0x24, 0x28, 0x50, 0x8B, 0x11, 0xFF, 0x92, 0x0C, 0x04, 0x00, 0x00};
const unsigned char layer_event_site[110] = {
    0x89, 0x5C, 0x24, 0x34, 0x8B, 0x01, 0x89, 0x44, 0x24, 0x2C, 0x8D, 0x7C, 0x24, 0x38, 0xD9, 0x44, 0x24, 0x2C, 0xD8, 0x66, 0x0C, 0x8D, 0x71,
    0x0C, 0x8D, 0x44, 0x24, 0x38, 0xD8, 0x74, 0x24, 0x14, 0xD8, 0x83, 0x74, 0x01, 0x00, 0x00, 0xD9, 0x5C, 0x24, 0x30, 0x8B, 0x51, 0x04, 0xB9,
    0x10, 0x00, 0x00, 0x00, 0x89, 0x54, 0x24, 0x24, 0xF3, 0xA5, 0x89, 0x44, 0x24, 0x28, 0x8B, 0x83, 0x24, 0x02, 0x00, 0x00, 0x85, 0xC0, 0x79,
    0x14, 0x8D, 0x4C, 0x24, 0x24, 0x51, 0x8B, 0xCB, 0xE8, 0xCA, 0x27, 0xF7, 0xFF, 0x50, 0x8B, 0xCB, 0xE8, 0xE7, 0xA8, 0xF6, 0xFF, 0x8B, 0x8C,
    0x24, 0x80, 0x00, 0x00, 0x00, 0x8D, 0x44, 0x24, 0x24, 0x50, 0x8B, 0x11, 0xFF, 0x92, 0x0C, 0x04, 0x00, 0x00};
// CBaseAnimatingOverlay::DispatchAnimEvents' loop: lea esi,[edi+734h] (the first layer); mov ebx,4 |
// mov ecx,[esp+14h]; push edi; push ebp; push ecx; mov ecx,esi (the layer); call the layer's
// DispatchAnimEvents (thunk 0x145ec -> 0x98cd0) | add esi,30h; dec ebx; jnz (review: the layers'
// offset, count and size BLSE reads are in the checked bytes)
const unsigned char layer_call_site[31] = {0x8D, 0xB7, 0x34, 0x07, 0x00, 0x00, 0xBB, 0x04, 0x00, 0x00, 0x00, 0x8B, 0x4C, 0x24, 0x14, 0x57,
                                           0x55, 0x51, 0x8B, 0xCE, 0xE8, 0x3E, 0xB9, 0xF7, 0xFF, 0x83, 0xC6, 0x30, 0x4B, 0x75, 0xEC};
// sub esp,6Ch; push ebp; push esi; mov ebp,ecx; xor esi,esi; cmp ebp,esi; push edi; jz
const unsigned char dispatch_code[14] = {0x83, 0xEC, 0x6C, 0x55, 0x56, 0x8B, 0xE9, 0x33, 0xF6, 0x3B, 0xEE, 0x57, 0x74, 0x11};
// sub esp,68h; push ebx; mov ebx,[esp+78h] (the entity); push ebp; push esi; mov esi,ecx (the layer); push edi; mov ecx,ebx;
// mov [esp+20h],esi; mov eax,[esi+8] (the layer's sequence, which BLSE reads too)
const unsigned char layer_dispatch_code[22] = {0x83, 0xEC, 0x68, 0x53, 0x8B, 0x5C, 0x24, 0x78, 0x55, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0xCB,
                                               0x89, 0x74, 0x24, 0x20, 0x8B, 0x46, 0x08};
const CallSite dispatch_call = {"model animation events (DispatchAnimEvents' HandleAnimEvent)", 0x91af5, dispatch_site, sizeof(dispatch_site), 0x6b, 6};
const CallSite layer_event_call = {"gesture layers' animation events (HandleAnimEvent)", 0x98db1, layer_event_site, sizeof(layer_event_site), 0x68, 6};
const CallSite layer_call = {"gesture layers' animation events (the layer loop)", 0x98c95, layer_call_site, sizeof(layer_call_site), 0x14, 5};

// animevent_t as VTMB builds it (20 bytes, no `type` field).
struct GameAnimEvent { int event; const char* options; float cycle; float time; void* source; };
typedef void(__fastcall* HandleFn)(void*, void*, void*);
typedef void(__fastcall* LayerDispatchFn)(void*, void*, int, void*, void*);

std::vector<AnimEventRule> rules;
struct Filter { Owner owner; AnimEventFilter fn; void* user; };
std::vector<Filter> filters;
// Made before init_anim_events ran for this engine start (see animation.cpp's early rules).
std::vector<AnimEventRule> early_rules;
std::vector<Filter> early_filters;
bool init_pending = true;
bool installed = false, tried = false, layers_installed = false;
void* layer_dispatch = nullptr;    // the thunk the patched layer call reached
const void* current_layer = nullptr; // the gesture layer whose events are dispatched now

bool wanted() { return bus && bus->subscriber_count(BLSE_MSG_ANIM_EVENT); }
bool active() { return !rules.empty() || !filters.empty() || wanted(); }

int read_int(const void* p, std::size_t o) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(p) + o); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
float read_float(const void* p, std::size_t o) {
    __try { return *reinterpret_cast<const float*>(static_cast<const unsigned char*>(p) + o); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void* read_pointer(const void* p, std::size_t o) {
    __try { return *reinterpret_cast<void* const*>(static_cast<const unsigned char*>(p) + o); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void copy_options(const char* p, char (&out)[64]) {
    out[0] = 0;
    __try {
        std::size_t i = 0;
        if (p) for (; i < sizeof(out) - 1 && p[i]; ++i) out[i] = p[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
}
bool set_event(GameAnimEvent* ev, int event, const char* options) {
    __try { ev->event = event; ev->options = options; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The game's own handler: handler->HandleAnimEvent(ev), as the patched call did.
void call_handler(void* handler, GameAnimEvent* ev) {
    void** vtable = *static_cast<void***>(handler);
    reinterpret_cast<HandleFn>(vtable[handle_anim_event_slot / sizeof(void*)])(handler, nullptr, ev);
}

void add(std::string& s, const char* field, bool last = false) {
    s += field ? field : "";
    if (!last) s.push_back('\0');
}

// Rules, filters and blse.anim_event for one event; then the game's handler, unless blocked.
void dispatch(void* handler, GameAnimEvent* ev, const void* layer) {
    if (!active() || !ev) { call_handler(handler, ev); return; }
    const int event = read_int(ev, 0);
    char options[64];
    copy_options(static_cast<const char*>(read_pointer(ev, 4)), options);
    const void* e = read_pointer(ev, 0x10);
    if (!e) e = handler;
    bool keep = true, changed = false;
    int new_event = event;
    char new_options[64];
    std::memcpy(new_options, options, sizeof(options));
    try {
        const std::uint32_t handle = entity_handle(e);
        int sequence = -1, layer_index = -1;
        if (layer) {
            sequence = read_int(layer, layer_sequence);
            const std::uintptr_t first = reinterpret_cast<std::uintptr_t>(e) + layers_offset, at = reinterpret_cast<std::uintptr_t>(layer);
            if (at >= first && (at - first) % layer_size == 0 && (at - first) / layer_size < layer_count) layer_index = static_cast<int>((at - first) / layer_size);
        } else {
            sequence = read_int(e, sequence_offset);
        }
        bool any = false;
        for (const auto& r : rules) any = any || r.event == event;
        if (any) {
            char cls[128], name[128], model[128];
            read_entity_string(e, classname_offset, cls);
            read_entity_string(e, name_offset, name);
            animation_model_name(e, model);
            if (const AnimEventRule* r = match_anim_event_rule(rules, event, handle, cls, name, model, animation_is_player(e))) {
                std::string text = new_options;
                keep = apply_anim_event_action(r->action, new_event, text);
                strncpy_s(new_options, text.c_str(), _TRUNCATE);
            }
        }
        if (keep && !filters.empty()) {
            AnimEventInfo info;
            info.event = new_event;
            info.cycle = read_float(ev, 8);
            info.sequence = sequence;
            info.layer = layer_index;
            std::memcpy(info.options, new_options, sizeof(info.options));
            const std::vector<Filter> copy = filters; // a filter may add or remove filters
            for (const auto& f : copy) {
                if (!f.fn(f.user, handle, info)) { keep = false; break; }
                info.options[sizeof(info.options) - 1] = 0;
            }
            if (keep) {
                new_event = info.event >= 0 && info.event <= max_anim_event ? info.event : new_event;
                std::memcpy(new_options, info.options, sizeof(new_options));
            }
        }
        changed = keep && (new_event != event || std::strcmp(new_options, options) != 0);
        if (wanted()) {
            std::string payload;
            char text[128];
            sprintf_s(text, "%lu", static_cast<unsigned long>(handle));
            add(payload, text);
            read_entity_string(e, classname_offset, text);
            add(payload, text);
            read_entity_string(e, name_offset, text);
            add(payload, text);
            sprintf_s(text, "%d", sequence);
            add(payload, text);
            animation_sequence_name(e, sequence, text);
            add(payload, text);
            sprintf_s(text, "%d", event);
            add(payload, text);
            add(payload, options);
            sprintf_s(text, "%.3f", static_cast<double>(read_float(ev, 8)));
            add(payload, text);
            add(payload, !keep ? "blocked" : changed ? "changed" : "kept", true);
            InternalsScope internals; // inside the game's think: Python gets it at the next safe point
            bus->publish(BLSE_MSG_ANIM_EVENT, payload.data(), payload.size());
        }
    } catch (...) {
        keep = true; // a failure in BLSE never loses the game's event
        changed = false;
    }
    if (!keep) return;
    if (!changed) { call_handler(handler, ev); return; }
    // The game's handler sees the changed event; the struct (on the game's stack) is put back after.
    const char* old_options = static_cast<const char*>(read_pointer(ev, 4));
    if (!set_event(ev, new_event, new_options)) { call_handler(handler, ev); return; }
    call_handler(handler, ev);
    set_event(ev, event, old_options);
}

void __fastcall event_main(void* handler, void*, GameAnimEvent* ev) { dispatch(handler, ev, nullptr); }
void __fastcall event_layer(void* handler, void*, GameAnimEvent* ev) { dispatch(handler, ev, current_layer); }
void __fastcall hook_layer_dispatch(void* layer, void* edx, int a, void* handler, void* entity) {
    const void* previous = current_layer;
    current_layer = layer;
    reinterpret_cast<LayerDispatchFn>(layer_dispatch)(layer, edx, a, handler, entity);
    current_layer = previous;
}

void install() {
    if (installed || tried) return;
    tried = true;
    unsigned char* base = animation_module_base();
    if (!base) return;
    if (!animation_code_is(rva_dispatch, dispatch_code, sizeof(dispatch_code)) ||
        !mentions_string(base + rva_dispatch, 0x60, "CBaseAnimating::DispatchAnimEvents ", GetModuleHandleW(L"vampire.dll"))) {
        if (log_fn) log_fn("animation: model animation events are unavailable (the game's DispatchAnimEvents differs)");
        return;
    }
    installed = redirect_call_site(dispatch_call, reinterpret_cast<void*>(&event_main), "model animation events");
    if (!installed) return;
    // Gesture layers: the loop's call first (so their events know their layer), then the handler call.
    if (call_site_target(layer_call) == rva_layer_thunk && thunk_jumps_to(rva_layer_thunk, rva_layer_dispatch) &&
        animation_code_is(rva_layer_dispatch, layer_dispatch_code, sizeof(layer_dispatch_code))) {
        layer_dispatch = base + rva_layer_thunk;
        layers_installed = redirect_call_site(layer_call, reinterpret_cast<void*>(&hook_layer_dispatch), "gesture layers' animation events") &&
                           redirect_call_site(layer_event_call, reinterpret_cast<void*>(&event_layer), "gesture layers' animation events");
    }
    if (!layers_installed && log_fn) log_fn("animation: gesture layers' animation events are not seen on this build (the entity's own are)");
    if (log_fn) log_fn(layers_installed ? "animation: model animation events hooked (sequences and gesture layers)" : "animation: model animation events hooked");
}

void on_level(const char*, const void*, std::size_t, void*) {
    // One entity's rules end with the level (its handle means nothing on the next one).
    for (std::size_t k = 0; k < rules.size();) {
        if (!rules[k].who.empty() && rules[k].who[0] == '#') rules.erase(rules.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
}
}

// ---------------------------------------------------------------- pure parts
bool parse_anim_event_action(const char* text, AnimEventAction& out) {
    out = AnimEventAction();
    if (!text) return false;
    while (*text == ' ' || *text == '\t') ++text;
    if (!_stricmp(text, "block")) { out.block = true; return true; }
    const char* p = text;
    if (*p == '*') ++p;
    else {
        if (*p < '0' || *p > '9') return false;
        long v = 0;
        for (; *p >= '0' && *p <= '9'; ++p) {
            v = v * 10 + (*p - '0');
            if (v > max_anim_event) return false;
        }
        out.event = static_cast<int>(v);
    }
    if (*p == 0) return out.event >= 0; // "*" alone changes nothing
    if (*p != ' ' && *p != '\t') return false;
    ++p;
    const std::size_t n = std::strlen(p);
    if (n == 0 || n > max_anim_event_options) return false;
    out.set_options = true;
    out.options = p;
    return true;
}

std::string describe_anim_event_action(const AnimEventAction& a) {
    if (a.block) return "block";
    std::string s = a.event >= 0 ? std::to_string(a.event) : std::string("*");
    if (a.set_options) s += " " + a.options;
    return s;
}

bool apply_anim_event_action(const AnimEventAction& a, int& event, std::string& options) {
    if (a.block) return false;
    if (a.event >= 0) event = a.event;
    if (a.set_options) options = a.options.substr(0, max_anim_event_options);
    return true;
}

const AnimEventRule* match_anim_event_rule(const std::vector<AnimEventRule>& list, int event, std::uint32_t handle, const char* classname,
                                           const char* name, const char* model, bool player) {
    for (const auto& r : list)
        if (r.event == event && animation_who_matches(r.who, handle, classname, name, model, player, true)) return &r;
    return nullptr;
}

// ---------------------------------------------------------------- runtime
void init_anim_events(MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    bus = &message_bus;
    main_thread = thread;
    log_fn = log;
    // Again after an engine restart (vampire.dll may have been reloaded): hooks go in again on use.
    installed = tried = layers_installed = false;
    current_layer = nullptr;
    ready = true;
    init_pending = false;
    anim_events_subscribe_level(message_bus); // normally done at BLSE's start (animation_subscribe_level)
    // Rules and filters made before this (in order; a later rule for the same who and event wins).
    std::vector<AnimEventRule> early;
    std::vector<Filter> early_f;
    early.swap(early_rules);
    early_f.swap(early_filters);
    if (early.empty() && early_f.empty()) return;
    install();
    if (!installed) {
        if (log_fn) {
            char line[200];
            sprintf_s(line, "animation: %u event rule(s) and %u event filter(s) made at startup are dropped (model animation events are unavailable)",
                      static_cast<unsigned>(early.size()), static_cast<unsigned>(early_f.size()));
            log_fn(line);
        }
        return;
    }
    try {
        for (auto& r : early) {
            for (std::size_t k = 0; k < rules.size(); ++k) {
                if (rules[k].event == r.event && !_stricmp(rules[k].who.c_str(), r.who.c_str())) {
                    rules.erase(rules.begin() + static_cast<std::ptrdiff_t>(k));
                    break;
                }
            }
            if (!r.action.remove) rules.push_back(std::move(r));
        }
        for (const auto& f : early_f) filters.push_back(f);
    } catch (...) {}
}

void anim_events_set_main_thread(DWORD thread) { main_thread = thread; }

bool anim_events_subscribe_level(MessageBus& message_bus) {
    static bool subscribed = false;
    if (subscribed) return false;
    subscribed = true;
    message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_INIT, on_level, nullptr);
    return true;
}

void anim_events_init_failed() {
    init_pending = false;
    early_rules.clear();
    early_filters.clear();
}

void anim_events_engine_restart() {
    ready = false;
    init_pending = true;
}

bool anim_events_installed() { return installed; }

void anim_events_tick() {
    if (ready && !installed && !tried && GetCurrentThreadId() == main_thread && active()) install();
}

void anim_events_remove_owner(Owner owner) {
    for (std::size_t k = 0; k < rules.size();) {
        if (rules[k].owner == owner) rules.erase(rules.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
    for (std::size_t k = 0; k < filters.size();) {
        if (filters[k].owner == owner) filters.erase(filters.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
    for (std::size_t k = 0; k < early_rules.size();) {
        if (early_rules[k].owner == owner) early_rules.erase(early_rules.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
    for (std::size_t k = 0; k < early_filters.size();) {
        if (early_filters[k].owner == owner) early_filters.erase(early_filters.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
}

bool set_anim_event_rule(Owner owner, const char* who, int event, const char* action) {
    if (!ready && init_pending) { // before init_anim_events: kept and applied by it
        if ((!main_thread || GetCurrentThreadId() != main_thread) || !who || !*who || std::strlen(who) > 200 || event < 0 || event > max_anim_event)
            return false;
        try {
            AnimEventRule r;
            r.owner = owner;
            r.who = who;
            r.event = event;
            r.action.remove = !action || !*action;
            if (!r.action.remove && !parse_anim_event_action(action, r.action)) return false;
            for (std::size_t k = 0; k < early_rules.size(); ++k) {
                if (early_rules[k].event == event && !_stricmp(early_rules[k].who.c_str(), who)) {
                    early_rules.erase(early_rules.begin() + static_cast<std::ptrdiff_t>(k));
                    break;
                }
            }
            early_rules.push_back(std::move(r));
            return true;
        } catch (...) { return false; }
    }
    if (!ready || GetCurrentThreadId() != main_thread || !who || !*who || std::strlen(who) > 200 || event < 0 || event > max_anim_event) return false;
    try {
        AnimEventAction parsed;
        const bool remove = !action || !*action;
        if (!remove && !parse_anim_event_action(action, parsed)) return false;
        for (std::size_t k = 0; k < rules.size(); ++k) {
            if (rules[k].event == event && !_stricmp(rules[k].who.c_str(), who)) {
                rules.erase(rules.begin() + static_cast<std::ptrdiff_t>(k));
                break;
            }
        }
        if (remove) return true;
        install();
        if (!installed) return false;
        AnimEventRule r;
        r.owner = owner;
        r.who = who;
        r.event = event;
        r.action = parsed;
        rules.push_back(std::move(r));
        return true;
    } catch (...) { return false; }
}

std::vector<AnimEventRule> anim_event_rules() { return rules; }

bool add_anim_event_filter(Owner owner, AnimEventFilter filter, void* user) {
    if (!ready && init_pending) {
        if ((!main_thread || GetCurrentThreadId() != main_thread) || !filter) return false;
        try { early_filters.push_back(Filter{owner, filter, user}); return true; }
        catch (...) { return false; }
    }
    if (!ready || GetCurrentThreadId() != main_thread || !filter) return false;
    install();
    if (!installed) return false;
    try { filters.push_back(Filter{owner, filter, user}); return true; }
    catch (...) { return false; }
}
}
