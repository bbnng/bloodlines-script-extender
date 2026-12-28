#include "plugin_manager.h"
#include "chargen.h"
#include "menu_sounds.h"
#include "model_anims.h"
#include "item_classes.h"
#include "outfits.h"
#include "mod_files.h"
#include "dialog_content.h"
#include "game_entities.h"
#include "npc_ai.h"
#include "world.h"
#include "menus.h"
#include "console_ui.h"
#include "terminal.h"
#include "gameplay_events.h"
#include "input.h"
#include "saveload.h"
#include "patch_registry.h"
#include "signature.h"
#include "cvars.h"
#include "gameplay_events.h"
#include "items.h"
#include "game_events.h"
#include "game_files.h"
#include "ini_files.h"
#include "menus.h"
#include "menu_contents.h"
#include "camera_sound.h"
#include "hud_overlay.h"
#include "hud_d3d9.h"
#include "models.h"
#include "appearance.h"
#include "translations.h"
#include "frame_stats.h"
#include "entity_data.h"
#include "json_files.h"
#include "shared_db.h"
#include "damage.h"
#include "companions.h"
#include "animation.h"
#include "anim_events.h"
#include "draw_callbacks.h"
#include "scene_view.h"
#include "fx.h"
#include "fx_screen.h"
#include "skill_attempts.h"
#include "time_scale.h"
#include "game_hud.h"
#include "weapon_select.h"
#include "dialog_hud.h"
#include "subtitle_hud.h"
#include "inventory.h"
#include "sign_hud.h"
#include "barter_hud.h"
#include "player_trait.h"
#include "fx_screen.h"
#include "screen_backdrop.h"
#include "split_link.h"
#include "split_bridge.h"
#include "log.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
namespace blse {
namespace {
// Owners are unique across all managers so log lines can be attributed unambiguously. The last
// value before the Python owner (~0) is never reached in practice.
Owner next_owner = 1;
struct Named { Owner owner; const std::string* name; BLSE_LogFn sink; const std::atomic<bool>* crashed; const PluginMeta* meta; };
std::vector<Named>& named() { static std::vector<Named> v; return v; } // live sessions
BLSE_LogFn fallback_sink = nullptr;
}

const char* PluginManager::plugin_name(Owner owner) {
    for (const auto& n : named()) if (n.owner == owner) return n.name->c_str();
    return nullptr;
}

Owner PluginManager::owner_of(const char* name) {
    if (!name || !*name) return 0;
    for (const auto& n : named()) {
        if (n.crashed && *n.crashed) continue;
        if (n.name && !_stricmp(n.name->c_str(), name)) return n.owner;
    }
    return 0;
}

const PluginMeta* PluginManager::own_plugin(const char* name) const {
    if (!name || !*name) return nullptr;
    for (const auto& x : sessions_)
        if (!x->crashed && (!_stricmp(x->meta.name.c_str(), name) || !_stricmp(x->meta.file.c_str(), name))) return &x->meta;
    return nullptr;
}

const PluginMeta* PluginManager::find_plugin(const char* name) {
    if (!name || !*name) return nullptr;
    for (const auto& n : named()) {
        if (n.crashed && *n.crashed) continue;
        if (n.meta && (!_stricmp(n.meta->name.c_str(), name) || !_stricmp(n.meta->file.c_str(), name))) return n.meta;
    }
    return nullptr;
}

void PluginManager::for_each_meta(void (*fn)(const PluginMeta& meta, bool crashed, void* context), void* context) {
    if (!fn) return;
    for (const auto& n : named()) if (n.meta) fn(*n.meta, n.crashed && *n.crashed, context);
}

void PluginManager::for_each_plugin(void (*fn)(const char* name, bool crashed, void* context), void* context) {
    if (!fn) return;
    for (const auto& n : named()) fn(n.name->c_str(), n.crashed && *n.crashed, context);
}

void BLSE_CALL PluginManager::plugin_log(const char* message) {
    if (!message) return;
    // current_owner() is 0 on other threads, and the list is only read on the main thread (where it
    // is also modified), so a plugin logging from its own thread never races with plugin loading.
    const Owner owner = current_owner();
    if (owner) for (const auto& n : named()) {
        if (n.owner != owner) continue;
        char line[1200];
        sprintf_s(line, "[%.64s] %.1100s", n.name->c_str(), message);
        n.sink(line);
        return;
    }
    // Not attributable (another thread, or called outside a BLSE callback).
    if (fallback_sink) {
        char line[1200];
        sprintf_s(line, "[plugin] %.1100s", message);
        fallback_sink(line);
    }
}

namespace {
constexpr unsigned all_endings = PluginManager::ending_declined | PluginManager::ending_crashed | PluginManager::ending_shutdown;
constexpr unsigned unload_or_crash = PluginManager::ending_declined | PluginManager::ending_crashed;
constexpr unsigned unload_or_shutdown = PluginManager::ending_declined | PluginManager::ending_shutdown;
// The reasons the table gives for skipping a step.
const char* const passed_in = "an object passed in to the manager, which may be destroyed before it";
const char* const game_state = "plain data with no pointer into the manager; undoing it touches the game (keys, menus, "
                               "camera, item data, conversations), which goes away with the process";
const char* const own_records = "the manager's own records, destroyed with it";
const char* const keep_saved = "data that calls no plugin code, and saves may name it: an item of a removed class crashes "
                               "the game on load (audit3), a removed outfit takes the player's clothes off. It ends when the "
                               "plugin declines to load or its manager goes";
const char* const still_running = "the game may be running inside its patches (plugins/hooks-and-crashes.md); its detours "
                                  "keep being called";
}

// The one cleanup table (audit follow-up 2026-11-12: there were three hand-kept lists that had
// drifted apart). Global registries come before the manager's records they point at (clan, draw,
// input and animation filters).
const std::vector<PluginManager::Release>& PluginManager::releases() {
    static const std::vector<Release> table = {
        {{"message subscriptions", unload_or_crash, nullptr, passed_in},
         [](PluginManager& m, Session& s) { m.bus_.remove_owner(s.owner); }},
        {{"native subscription records", unload_or_crash, nullptr, own_records},
         [](PluginManager& m, Session& s) { m.forget(s.owner); }},
        {{"console commands", unload_or_crash, nullptr, passed_in}, // must not call into an unloaded DLL
         [](PluginManager& m, Session& s) { if (m.console_) m.console_->clear_handlers(s.owner); }},
        {{"damage filters", unload_or_crash, nullptr, passed_in},
         [](PluginManager& m, Session& s) { if (m.damage_) m.damage_->remove_owner(s.owner); }},
        {{"Python functions", unload_or_crash, nullptr, passed_in},
         [](PluginManager& m, Session& s) { if (m.scripts_) m.scripts_->remove_functions(s.owner); }},
        {{"HUD elements", unload_or_crash, nullptr, passed_in},
         [](PluginManager& m, Session& s) { if (m.hud_) m.hud_->remove_owner(s.owner); }},
        {{"key blocks, cursor requests, held keys", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { remove_input_owner(s.owner); }},
        {{"animation rules and filters", all_endings, nullptr, nullptr},
         [](PluginManager&, Session& s) { animation_remove_owner(s.owner); }},
        {{"clan rules and filters", all_endings, nullptr, nullptr},
         [](PluginManager&, Session& s) { chargen_remove_owner(s.owner); }},
        {{"button sounds", all_endings, nullptr, nullptr},
         [](PluginManager&, Session& s) { blse::clear_button_sounds(s.owner); }},
        {{"draw and device callbacks", all_endings, nullptr, nullptr},
         [](PluginManager&, Session& s) { draw_remove_owner(s.owner); }},
        {{"client bone callbacks", all_endings, nullptr, nullptr},
         [](PluginManager&, Session& s) { client_bone_remove_owner(s.owner); }},
        {{"model animations", all_endings, nullptr, nullptr}, // loaded models keep them until reloaded
         [](PluginManager&, Session& s) { model_anims_remove_owner(s.owner); }},
        {{"item classes", unload_or_shutdown, keep_saved, nullptr},
         [](PluginManager&, Session& s) { item_classes_remove_owner(s.owner); }},
        {{"outfits", unload_or_shutdown, keep_saved, nullptr},
         [](PluginManager&, Session& s) { outfits_remove_owner(s.owner); }},
        {{"Discipline filters", unload_or_crash, nullptr, passed_in},
         [](PluginManager& m, Session& s) { if (m.disciplines_) m.disciplines_->remove_owner(s.owner); }},
        {{"dialogue filters", unload_or_crash, nullptr, passed_in},
         [](PluginManager& m, Session& s) { if (m.dialogs_) m.dialogs_->remove_owner(s.owner); }},
        {{"file and map filters", all_endings, nullptr, nullptr},
         [](PluginManager&, Session& s) { mod_remove_filters(s.owner); }},
        {{"dialogue content", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { dialog_content().clear(s.owner); }},
        {{"input filters", all_endings, nullptr, nullptr},
         [](PluginManager&, Session& s) { input_control().remove_owner(s.owner); }},
        {{"menu labels and styles", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { remove_menu_labels(s.owner); }},
        {{"camera view", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { clear_camera_view_of(s.owner); clear_camera_shift_of(s.owner); }},
        {{"music over the paused game", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { music_while_paused_remove_owner(s.owner); }},
        {{"particle effects and screen overlays", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { fx_remove_owner(s.owner); }},
        {{"skill attempt take-overs (an attempt it holds ends without a result)", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { skill_attempts_remove_owner(s.owner); }},
        {{"game speed request (the speed is set again without it)", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { try { time_scale_remove_owner(s.owner); } catch (...) {} }},
        {{"game HUD hide request (the HUD comes back without it)", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { try { game_hud_remove_owner(s.owner); } catch (...) {} }},
        {{"main menu / loading screen backdrop", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { try { menu_backdrop_remove_owner(s.owner); transition_defer_remove_owner(s.owner); console_ui_remove_owner(s.owner); } catch (...) {} }},
        {{"item data changes", unload_or_crash, nullptr, game_state},
         [](PluginManager&, Session& s) { try { reset_items_of(s.owner); } catch (...) {} }},
        // Only when the DLL is unloaded: these point into it.
        {{"trampoline records", PluginManager::ending_declined,
          "they refuse calls once the session is marked crashed, and DamageFilters::run may still hold them", own_records},
         [](PluginManager& m, Session& s) {
             const Session* gone = &s;
             auto mine = [gone](const auto& record) { return record->session == gone; };
             auto drop = [&mine](auto& v) { v.erase(std::remove_if(v.begin(), v.end(), mine), v.end()); };
             drop(m.commands_); drop(m.filters_); drop(m.discipline_filters_); drop(m.dialog_filters_);
             drop(m.text_filters_); drop(m.functions_); drop(m.input_filters_); drop(m.animation_filters_); drop(m.animation_filters_ex_); drop(m.anim_event_filters_);
             drop(m.clan_filters_); drop(m.draws_); drop(m.device_listeners_); drop(m.client_bones_);
         }},
        {{"game patches", PluginManager::ending_declined, still_running, own_records},
         [](PluginManager& m, Session& s) {
             if (const std::size_t undone = m.undo_patches(s.owner)) {
                 char line[200];
                 sprintf_s(line, "plugin %.100s: %u game patch(es) undone (it declined to load)", s.name.c_str(),
                           static_cast<unsigned>(undone));
                 m.log_(line);
             }
         }},
        {{"queued tasks", PluginManager::ending_declined, "run_tasks skips a crashed plugin's tasks", own_records},
         [](PluginManager& m, Session& s) {
             const Session* gone = &s;
             std::lock_guard<std::mutex> lock(m.tasks_lock_);
             m.tasks_.erase(std::remove_if(m.tasks_.begin(), m.tasks_.end(), [gone](const Task& t) { return t.session == gone; }),
                            m.tasks_.end());
         }},
    };
    return table;
}

std::vector<PluginManager::CleanupStep> PluginManager::cleanup_plan() {
    std::vector<CleanupStep> plan;
    for (const auto& r : releases()) plan.push_back(r.step);
    return plan;
}

void PluginManager::release(Session& s, Ending why) {
    for (const auto& r : releases()) if (r.step.endings & why) r.run(*this, s);
}

PluginManager::~PluginManager() {
    // Global registries must not keep pointers to its records, and C32/C33 data goes too (audit2);
    // the table says what runs here.
    for (const auto& s : sessions_) release(*s, ending_shutdown);
    auto& v = named();
    v.erase(std::remove_if(v.begin(), v.end(), [this](const Named& n) {
        for (const auto& s : sessions_) if (s->owner == n.owner) return true;
        return false;
    }), v.end());
    if (fallback_sink == log_) fallback_sink = nullptr;
}
const char* describe(LoadResult result) {
    switch (result) {
    case LoadResult::loaded: return "loaded";
    case LoadResult::invalid_path: return "invalid path";
    case LoadResult::already_loaded: return "already loaded";
    case LoadResult::open_failed: return "could not be opened (missing dependency or not a 32-bit DLL?)";
    case LoadResult::entry_missing: return "no BLSE_PluginLoad export; skipped";
    case LoadResult::rejected: return "declined to load (BLSE_PluginLoad returned 0)";
    case LoadResult::crashed: return "crashed while loading and was disabled (see the line above)";
    case LoadResult::refused: return "not loaded (its requirements are not met)";
    }
    return "unknown result";
}

PluginManager::PluginManager(MessageBus& bus, BLSE_LogFn log, HostInfo info, SaveStore* saves, ConsoleRegistry* console,
                             ScriptHost* scripts)
    : bus_(bus), log_(log), info_(info), saves_(saves), console_(console), scripts_(scripts), thread_(GetCurrentThreadId()) {
    fallback_sink = log;
}

// For host functions documented to work from any thread (translations, frame figures, JSON files:
// their modules lock themselves).
PluginManager::Session* PluginManager::any_thread(void* context) {
    auto* s = static_cast<Session*>(context);
    return s && !s->crashed ? s : nullptr;
}

PluginManager::Session* PluginManager::session(void* context) {
    auto* s = static_cast<Session*>(context);
    return (s && !s->crashed && s->manager->on_thread()) ? s : nullptr;
}

void PluginManager::disable(Session& s, const char* where, const Fault& fault, const Checkpoint& before) {
    before.globals.restore();
    bus_.restore_depth(before.bus_depth);
    disable(s, where, fault);
}

void PluginManager::disable(Session& s, const char* where, const Fault& fault) {
    if (s.crashed) return;
    s.crashed = true;
    ++crashed_;
    release(s, ending_crashed); // item classes, outfits and game patches stay: see the table
    char what[512];
    describe_fault(fault, what, sizeof(what));
    // Inside a BLSE function it called (b0.5.37): say which; if that ran Python, a Python error it
    // left pending is cleared (the interpreter's frame was put back by the checkpoint).
    char inside[160] = "";
    if (fault.host_call) {
        sprintf_s(inside, " (inside BLSE's %.64s, which it called)", fault.host_call);
        if (scripts_ && (!std::strcmp(fault.host_call, "python_exec") || !std::strcmp(fault.host_call, "python_eval")) &&
            scripts_->clear_pending_error())
            strcat_s(inside, "; a pending Python error was cleared");
    }
    char line[1400];
    sprintf_s(line, "plugin %.64s crashed in %.200s%s: %s. The plugin is disabled (its message handlers, commands, damage "
                    "filters, Discipline and dialogue filters and Python functions no longer run). The game may be unstable now: save to a new slot and restart.",
              s.name.c_str(), where, inside, what);
    log_(line);
    if (console_) { console_->print(line); console_->print("\n"); }
}

void PluginManager::forget(Owner owner) {
    subs_.erase(std::remove_if(subs_.begin(), subs_.end(), [=](const std::unique_ptr<NativeSub>& n) { return n->session->owner == owner; }),
                subs_.end());
    // filters_ entries are kept: DamageFilters::run may still hold them in its snapshot.
}

void PluginManager::deliver(const char* topic, const void* payload, std::size_t size, void* user) {
    const auto* n = static_cast<const NativeSub*>(user);
    // Copy first: the callback may unsubscribe, which frees `n`.
    Session* s = n->session;
    const BLSE_MessageFn callback = n->callback;
    void* const data = n->user;
    if (s->crashed) return;
    auto call = [&] { callback(topic, payload, size, data); };
    const Checkpoint before = s->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) {
        char where[200];
        sprintf_s(where, "its handler for '%.128s'", topic ? topic : "");
        s->manager->disable(*s, where, fault, before);
    }
}

void BLSE_CALL PluginManager::run_filter(BLSE_Damage* damage, void* user) {
    const auto* n = static_cast<const NativeFilter*>(user);
    if (n->session->crashed) return;
    auto call = [&] { n->filter(damage, n->user); };
    const Checkpoint before = n->session->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) n->session->manager->disable(*n->session, "its damage filter", fault, before);
}

uint64_t BLSE_CALL PluginManager::subscribe(void* ctx, const char* topic, BLSE_MessageFn callback, void* user) {
    HostCallScope host_call_("subscribe");
    auto* s = session(ctx);
    if (!s) return 0;
    if (!callback) return 0;
    try {
        PluginManager& m = *s->manager;
        m.subs_.reserve(m.subs_.size() + 1);
        auto n = std::make_unique<NativeSub>(NativeSub{callback, user, s, 0});
        n->id = m.bus_.subscribe(s->owner, topic, deliver, n.get());
        if (!n->id) return 0;
        const Subscription id = n->id;
        m.subs_.push_back(std::move(n));
        return id;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::unsubscribe(void* ctx, uint64_t token) {
    HostCallScope host_call_("unsubscribe");
    auto* s = session(ctx);
    if (!s || !s->manager->bus_.unsubscribe(s->owner, token)) return 0;
    auto& subs = s->manager->subs_;
    subs.erase(std::remove_if(subs.begin(), subs.end(), [=](const std::unique_ptr<NativeSub>& n) { return n->session == s && n->id == token; }),
               subs.end());
    return 1;
}

int BLSE_CALL PluginManager::publish(void* ctx, const char* topic, const void* payload, size_t size) {
    HostCallScope host_call_("publish");
    auto* s = session(ctx);
    if (!s || !topic || reserved_topic(topic) || (size && !payload)) return 0;
    try {
        const std::string copy(size ? static_cast<const char*>(payload) : "", size); // read here, inside the publisher's call
        if (std::strcmp(topic, "console_ui.overhaul") == 0) {
            bool on = false;
            if (!copy.empty()) {
                const unsigned char b = static_cast<unsigned char>(copy[0]);
                on = (b == '1' || b == 1);
            }
            console_ui_set_overhaul(s->owner, on);
            return 1;
        }
        return s->manager->bus_.publish(topic, copy.data(), copy.size()) ? 1 : 0;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::save_set(void* ctx, const char* key, const void* data, size_t size) {
    HostCallScope host_call_("save_set");
    auto* s = session(ctx);
    if (!s || !s->manager->saves_) return 0;
    if (split_refuse_world_feature("saved data", "kept by the world process of the split; not saved here")) return 0;
    try { return s->manager->saves_->set(key, data, size) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::save_get(void* ctx, const char* key, void* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("save_get");
    auto* s = session(ctx);
    if (size) *size = 0;
    if (!s || !s->manager->saves_ || split_refuse_world_feature(nullptr, nullptr)) return 0;
    try {
        std::string value;
        if (!s->manager->saves_->get(key, value)) return 0;
        if (size) *size = value.size();
        if (buffer) std::memcpy(buffer, value.data(), value.size() < capacity ? value.size() : capacity);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::save_set_versioned(void* ctx, const char* key, uint32_t version, const void* data, size_t size) {
    HostCallScope host_call_("save_set_versioned");
    auto* s = session(ctx);
    if (!s || !s->manager->saves_) return 0;
    if (split_refuse_world_feature("saved data", "kept by the world process of the split; not saved here")) return 0;
    try {
        const std::string vkey = version_key(key);
        if (vkey.empty()) return 0;
        if ((data || size) && !save_key_fits_line(vkey.c_str())) return 0; // checked first: the value is not stored without its version
        SaveStore& store = *s->manager->saves_;
        if (!data && !size) return store.set(key, nullptr, 0) && store.set_reserved(vkey.c_str(), nullptr, 0) ? 1 : 0;
        unsigned char v[4];
        std::memcpy(v, &version, 4);
        return store.set(key, data, size) && store.set_reserved(vkey.c_str(), v, 4) ? 1 : 0;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::save_get_versioned(void* ctx, const char* key, void* buffer, size_t capacity, size_t* size, uint32_t* version) {
    HostCallScope host_call_("save_get_versioned");
    if (version) *version = 0;
    if (!save_get(ctx, key, buffer, capacity, size)) return 0;
    auto* s = session(ctx);
    try {
        const std::string vkey = version_key(key);
        std::string v;
        if (version && !vkey.empty() && s->manager->saves_->get_reserved(vkey.c_str(), v) && v.size() == 4) std::memcpy(version, v.data(), 4);
    } catch (...) {}
    return 1;
}

void PluginManager::run_command(void* user, const CommandArgs& a) {
    auto* c = static_cast<NativeCommand*>(user);
    if (c->session->crashed) return;
    auto call = [&] { c->callback(a.argc, a.argv, a.args, c->user); };
    const Checkpoint before = c->session->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) {
        char where[120];
        sprintf_s(where, "its console command '%.63s'", a.argc > 0 && a.argv[0] ? a.argv[0] : "?");
        c->session->manager->disable(*c->session, where, fault, before);
    }
}

int BLSE_CALL PluginManager::add_command(void* ctx, const char* name, const char* help, BLSE_CommandFn callback, void* user) {
    HostCallScope host_call_("add_command");
    auto* s = session(ctx);
    if (!s || !s->manager->console_ || !callback) return 0;
    try {
        PluginManager& m = *s->manager;
        m.commands_.reserve(m.commands_.size() + 1);
        auto c = std::make_unique<NativeCommand>(NativeCommand{callback, user, s});
        const AddCommand r = m.console_->add(s->owner, name, help, run_command, c.get());
        if (r != AddCommand::ok) {
            char line[200];
            sprintf_s(line, "console: command '%.63s' not added: %s", name ? name : "", describe(r));
            m.log_(line);
            return 0;
        }
        m.commands_.push_back(std::move(c));
        return 1;
    } catch (...) { return 0; }
}

void BLSE_CALL PluginManager::console_print(void* ctx, const char* text) {
    HostCallScope host_call_("console_print");
    auto* s = session(ctx);
    if (s && s->manager->console_ && text) s->manager->console_->print(text);
}

int BLSE_CALL PluginManager::python_exec(void* ctx, const char* code) {
    HostCallScope host_call_("python_exec");
    auto* s = session(ctx);
    if (!s || !s->manager->scripts_ || !code) return 0;
    try {
        switch (s->manager->scripts_->exec(code)) {
        case ExecResult::ran: return 1;
        case ExecResult::queued: return 2;
        case ExecResult::failed: return 0;
        }
    } catch (...) {}
    return 0;
}

int BLSE_CALL PluginManager::python_eval(void* ctx, const char* expression, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("python_eval");
    auto* s = session(ctx);
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!s || !s->manager->scripts_ || !expression) return 0;
    try {
        std::string value;
        if (!s->manager->scripts_->eval(expression, value)) return 0;
        if (size) *size = value.size();
        if (buffer && capacity) {
            const size_t n = value.size() < capacity - 1 ? value.size() : capacity - 1;
            std::memcpy(buffer, value.data(), n);
            buffer[n] = 0;
        }
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::add_damage_filter(void* ctx, BLSE_DamageFilterFn filter, void* user) {
    HostCallScope host_call_("add_damage_filter");
    auto* s = session(ctx);
    if (!s || !s->manager->damage_) return 0;
    if (!filter) return 0;
    try {
        PluginManager& m = *s->manager;
        m.filters_.reserve(m.filters_.size() + 1);
        auto n = std::make_unique<NativeFilter>(NativeFilter{filter, user, s});
        if (!m.damage_->add(s->owner, run_filter, n.get())) return 0;
        m.filters_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::add_python_function(void* ctx, const char* name, const char* help, BLSE_PythonFunctionFn fn, void* user) {
    HostCallScope host_call_("add_python_function");
    auto* s = session(ctx);
    if (!s || !s->manager->scripts_ || !fn) return 0;
    try {
        PluginManager& m = *s->manager;
        m.functions_.reserve(m.functions_.size() + 1);
        auto n = std::make_unique<NativePyFunction>(NativePyFunction{fn, user, s, name ? name : ""});
        const AddFunction r = m.scripts_->add_function(s->owner, name, help, call_function, n.get());
        if (r != AddFunction::ok) {
            char line[220];
            sprintf_s(line, "python: function '%.63s' not added: %s", name ? name : "", describe(r));
            m.log_(line);
            return 0;
        }
        m.functions_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::list_inventory(void* ctx, const char* name, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("list_inventory");
    auto* s = session(ctx);
    if (size) *size = 0;
    if (!s || !s->manager->inventory_) return 0;
    try {
        std::vector<std::string> items;
        if (!s->manager->inventory_(name ? name : "", items)) return 0;
        std::string all;
        for (const auto& i : items) all.append(i).push_back('\0');
        if (size) *size = all.size();
        if (buffer && capacity) std::memcpy(buffer, all.data(), all.size() < capacity ? all.size() : capacity);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::add_discipline_filter(void* ctx, BLSE_DisciplineFilterFn filter, void* user) {
    HostCallScope host_call_("add_discipline_filter");
    auto* s = session(ctx);
    if (!s || !s->manager->disciplines_ || !filter) return 0;
    try {
        PluginManager& m = *s->manager;
        m.discipline_filters_.reserve(m.discipline_filters_.size() + 1);
        auto n = std::make_unique<NativeDisciplineFilter>(NativeDisciplineFilter{filter, user, s});
        if (!m.disciplines_->add(s->owner, run_discipline_filter, n.get())) return 0;
        m.discipline_filters_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}

void BLSE_CALL PluginManager::run_discipline_filter(BLSE_Discipline* d, void* user) {
    const auto* n = static_cast<const NativeDisciplineFilter*>(user);
    if (n->session->crashed) return;
    auto call = [&] { n->filter(d, n->user); };
    const Checkpoint before = n->session->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) n->session->manager->disable(*n->session, "its Discipline filter", fault, before);
}

int BLSE_CALL PluginManager::add_dialog_filter(void* ctx, BLSE_DialogFilterFn filter, void* user) {
    HostCallScope host_call_("add_dialog_filter");
    auto* s = session(ctx);
    if (!s || !s->manager->dialogs_ || !filter) return 0;
    try {
        PluginManager& m = *s->manager;
        m.dialog_filters_.reserve(m.dialog_filters_.size() + 1);
        auto n = std::make_unique<NativeDialogFilter>(NativeDialogFilter{filter, user, s});
        if (!m.dialogs_->add_filter(s->owner, run_dialog_filter, n.get())) return 0;
        m.dialog_filters_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}

void BLSE_CALL PluginManager::run_dialog_filter(BLSE_DialogLine* d, void* user) {
    const auto* n = static_cast<const NativeDialogFilter*>(user);
    if (n->session->crashed) return;
    auto call = [&] { n->filter(d, n->user); };
    const Checkpoint before = n->session->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) n->session->manager->disable(*n->session, "its dialogue filter", fault, before);
}

namespace {
bool refuse_world_hud() {
    return split_refuse_window_feature("HUD overlay", "this is the world process of the split; the HUD is drawn by the game window's process");
}
bool refuse_world_input() {
    return split_refuse_window_feature("input", "this is the world process of the split; input is handled by the game window's process");
}
bool refuse_world_menus() {
    return split_refuse_window_feature("menus", "this is the world process of the split; menus live in the game window's process");
}
}

int BLSE_CALL PluginManager::hud_set(void* ctx, const char* id, const char* text, float x, float y, uint32_t color, int size) {
    HostCallScope host_call_("hud_set");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set(s->owner, id, text, x, y, color, size) == HudSet::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::hud_remove(void* ctx, const char* id) {
    HostCallScope host_call_("hud_remove");
    auto* s = session(ctx);
    return s && s->manager->hud_ && !refuse_world_hud() && s->manager->hud_->remove(s->owner, id) ? 1 : 0;
}

int BLSE_CALL PluginManager::hud_box(void* ctx, const char* id, float x, float y, float w, float h, uint32_t color, uint32_t border) {
    HostCallScope host_call_("hud_box");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_box(s->owner, id, x, y, w, h, color, border) == HudSet::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::hud_image(void* ctx, const char* id, const char* material, float x, float y, float w, float h, uint32_t color) {
    HostCallScope host_call_("hud_image");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_image(s->owner, id, material, x, y, w, h, color) == HudSet::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::hud_clickable(void* ctx, const char* id, int clickable) {
    HostCallScope host_call_("hud_clickable");
    auto* s = session(ctx);
    return s && s->manager->hud_ && !refuse_world_hud() && s->manager->hud_->set_clickable(s->owner, id, clickable != 0) ? 1 : 0;
}

int BLSE_CALL PluginManager::hud_cursor(void* ctx, int on) {
    HostCallScope host_call_("hud_cursor");
    auto* s = session(ctx);
    if (!s || refuse_world_hud()) return 0;
    return set_cursor_mode(s->owner, on != 0) ? 1 : 0;
}

int BLSE_CALL PluginManager::key_state(void* ctx, const char* key) {
    HostCallScope host_call_("key_state");
    auto* s = session(ctx);
    const int k = s && key ? key_from_name(key) : -1;
    return k < 0 ? -1 : blse::key_state(k);
}

int BLSE_CALL PluginManager::key_binding(void* ctx, const char* key, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("key_binding");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    auto* s = session(ctx);
    const int k = s && key ? key_from_name(key) : -1;
    std::string binding;
    try { if (k < 0 || !blse::key_binding(k, binding)) return 0; } catch (...) { return 0; }
    if (size) *size = binding.size();
    if (buffer && capacity) {
        const std::size_t n = (std::min)(binding.size(), capacity - 1);
        std::memcpy(buffer, binding.data(), n);
        buffer[n] = '\0';
    }
    return 1;
}

int BLSE_CALL PluginManager::block_key(void* ctx, const char* key, int blocked) {
    HostCallScope host_call_("block_key");
    auto* s = session(ctx);
    if (!s || refuse_world_input()) return 0;
    const int k = key ? key_from_name(key) : -1;
    if (k < 0 || (!input_available() && !input_pending())) return 0;
    try { key_blocks().set(s->owner, k, blocked != 0); } catch (...) { return 0; }
    return 1;
}

int BLSE_CALL PluginManager::hud_input(void* ctx, const char* id, float x, float y, float w, float h, const char* text, int size,
                                       int max_chars, uint32_t background, uint32_t border, uint32_t text_color) {
    HostCallScope host_call_("hud_input");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_input(s->owner, id, x, y, w, h, text, size, max_chars, background, border, text_color) == HudSet::ok ? 1 : 0; }
    catch (...) { return 0; }
}

int BLSE_CALL PluginManager::hud_focus(void* ctx, const char* id) {
    HostCallScope host_call_("hud_focus");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    HudOverlay& hud = *s->manager->hud_;
    if (!id || !*id) {
        const HudElement* f = hud.focused();
        if (f && f->owner == s->owner) hud.clear_focus(); // only its own
        return 1;
    }
    return hud.focus(s->owner, id) ? 1 : 0;
}

int BLSE_CALL PluginManager::hud_input_text(void* ctx, const char* id, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("hud_input_text");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    auto* s = session(ctx);
    const HudElement* e = s && s->manager->hud_ && !refuse_world_hud() ? s->manager->hud_->find(s->owner, id) : nullptr;
    if (!e || e->kind != HudKind::input) return 0;
    std::string text;
    try { text = narrow(e->text); } catch (...) { return 0; }
    if (size) *size = text.size();
    if (buffer && capacity) {
        const std::size_t n = (std::min)(text.size(), capacity - 1);
        std::memcpy(buffer, text.data(), n);
        buffer[n] = 0;
    }
    return 1;
}

int BLSE_CALL PluginManager::hud_align(void* ctx, const char* id, int align) {
    HostCallScope host_call_("hud_align");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud() || align < 0 || align > 2) return 0;
    return s->manager->hud_->set_align(s->owner, id, static_cast<HudAlign>(align)) ? 1 : 0;
}

int BLSE_CALL PluginManager::hud_size(void* ctx, const char* id, float* w, float* h) {
    HostCallScope host_call_("hud_size");
    auto* s = session(ctx);
    float fw = 0, fh = 0;
    if (!s || !s->manager->hud_ || refuse_world_hud() || !s->manager->hud_->size_of(s->owner, id, fw, fh)) return 0;
    if (w) *w = fw;
    if (h) *h = fh;
    return 1;
}

int BLSE_CALL PluginManager::press_key(void* ctx, const char* key, int mode) {
    HostCallScope host_call_("press_key");
    auto* s = session(ctx);
    if (!s || refuse_world_input()) return 0;
    const int k = key ? key_from_name(key) : -1;
    return k >= 0 && blse::press_key(k, mode, s->owner) ? 1 : 0;
}

int BLSE_CALL PluginManager::show_text(void* ctx, const char* text, int kind) {
    HostCallScope host_call_("show_text");
    auto* s = session(ctx);
    if (!s || !s->manager->text_ || !text || kind < BLSE_TEXT_CONSOLE || kind > BLSE_TEXT_CENTER) return 0;
    return s->manager->text_(static_cast<TextKind>(kind), text) ? 1 : 0;
}

bool PluginManager::call_function(void* user, const std::vector<ScriptValue>& args, ScriptValue& result, std::string& error) {
    auto* n = static_cast<NativePyFunction*>(user);
    Session* s = n->session;
    if (s->crashed) { error = "its plugin was disabled after a crash"; return false; }
    std::vector<BLSE_Value> in(args.size());
    for (std::size_t i = 0; i < args.size(); ++i) {
        const ScriptValue& a = args[i];
        BLSE_Value& v = in[i];
        switch (a.type) {
        case ScriptValue::none: v.type = BLSE_VALUE_NONE; break;
        case ScriptValue::integer: v.type = BLSE_VALUE_INT; v.i = static_cast<int32_t>(a.i); break;
        case ScriptValue::real: v.type = BLSE_VALUE_FLOAT; v.f = a.f; break;
        case ScriptValue::string: v.type = BLSE_VALUE_STRING; v.s = a.s.c_str(); v.size = a.s.size(); break;
        }
    }
    BLSE_Value out = {};
    out.type = BLSE_VALUE_NONE;
    int returned = 0;
    ScriptValue copy;
    // The result is copied inside the guard: a bad string pointer from the plugin is its crash.
    auto call = [&] {
        returned = n->fn(in.data(), static_cast<int>(in.size()), &out, n->user);
        switch (out.type) {
        case BLSE_VALUE_INT: copy.type = ScriptValue::integer; copy.i = out.i; break;
        case BLSE_VALUE_FLOAT: copy.type = ScriptValue::real; copy.f = out.f; break;
        case BLSE_VALUE_STRING: copy.type = ScriptValue::string; if (out.s) copy.s.assign(out.s, out.size); break;
        default: copy.type = ScriptValue::none; break;
        }
    };
    Fault fault;
    bool ok;
    {
        OwnerScope scope(s->owner);
        const Checkpoint inside = s->manager->checkpoint();
        ok = guarded(call, fault);
        if (!ok) { inside.globals.restore(); s->manager->bus_.restore_depth(inside.bus_depth); }
    }
    if (!ok) {
        char where[120];
        sprintf_s(where, "its Python function '%.63s'", n->name.c_str());
        s->manager->disable(*s, where, fault);
        error = "its plugin crashed and was disabled (see the BLSE log)";
        return false;
    }
    if (!returned) {
        error = copy.type == ScriptValue::string ? copy.s : std::string();
        return false;
    }
    result = std::move(copy);
    return true;
}

LoadResult PluginManager::load(const std::wstring& path, DWORD* system_error) {
    if (system_error) *system_error = ERROR_SUCCESS;
    const bool drive = path.size() >= 4 && iswalpha(path[0]) && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
    if (!on_thread() || !drive || !log_ || next_owner >= ~static_cast<Owner>(0) - 1) return LoadResult::invalid_path;
    std::vector<wchar_t> full(32768);
    const DWORD count = GetFullPathNameW(path.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
    if (!count || count >= full.size()) {
        if (system_error) *system_error = count ? ERROR_INSUFFICIENT_BUFFER : GetLastError();
        return LoadResult::invalid_path;
    }
    std::wstring normalized(full.data());
    if (std::any_of(paths_.begin(), paths_.end(), [&](const std::wstring& p) { return _wcsicmp(p.c_str(), normalized.c_str()) == 0; }))
        return LoadResult::already_loaded;
    // Reserve first so recording a successful load cannot fail after plugin code ran.
    paths_.reserve(paths_.size() + 1);
    sessions_.reserve(sessions_.size() + 1);
    auto& live = named();
    live.reserve(live.size() + 1);
    const std::size_t slash = normalized.find_last_of(L"\\/");
    std::wstring stem = normalized.substr(slash == std::wstring::npos ? 0 : slash + 1);
    if (stem.size() > 4 && !_wcsicmp(stem.c_str() + stem.size() - 4, L".dll")) stem.resize(stem.size() - 4);
    char name[256];
    if (!WideCharToMultiByte(CP_UTF8, 0, stem.c_str(), -1, name, sizeof(name), nullptr, nullptr)) strcpy_s(name, "plugin");
    auto s = std::make_unique<Session>();
    s->manager = this;
    s->owner = next_owner++;
    s->name = name;
    HMODULE module = LoadLibraryExW(normalized.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) { if (system_error) *system_error = GetLastError(); return LoadResult::open_failed; }
    auto entry = reinterpret_cast<BLSE_PluginLoadFn>(GetProcAddress(module, "BLSE_PluginLoad"));
    if (!entry) { FreeLibrary(module); return LoadResult::entry_missing; }
    // Its declared information and requirements (b0.5.26), checked against the plugins loaded so far.
    {
        std::string error;
        if (!read_plugin_info(reinterpret_cast<const BLSE_PluginInfo*>(GetProcAddress(module, "BLSE_Plugin")), s->name, s->meta, error)) {
            last_reason_ = "its BLSE_Plugin information is invalid: " + error;
            FreeLibrary(module);
            return LoadResult::refused;
        }
        last_reason_ = check_blse_requirement(s->meta, info_.version);
        if (last_reason_.empty() && own_plugin(s->meta.name.c_str())) last_reason_ = "a plugin named '" + s->meta.name + "' is already loaded";
        for (const auto& d : s->meta.dependencies) {
            if (!last_reason_.empty()) break;
            const PluginMeta* dep = own_plugin(d.name.c_str());
            if (!dep) last_reason_ = "needs the plugin '" + d.name + "', which is not loaded";
            else if (!d.min_version.empty() && compare_versions(dep->version.c_str(), d.min_version.c_str()) < 0)
                last_reason_ = "needs '" + d.name + "' " + d.min_version + " or newer (loaded: " + (dep->version.empty() ? std::string("no version") : dep->version) + ")";
        }
        if (!last_reason_.empty()) { FreeLibrary(module); return LoadResult::refused; }
    }
    live.push_back({s->owner, &s->name, log_, &s->crashed, &s->meta});
    s->api = {sizeof(BLSE_HostAPI), BLSE_API_VERSION, plugin_log, s.get(), subscribe, unsubscribe, publish,
              info_.version, info_.build_profile, save_set, save_get, add_command, console_print,
              python_exec, python_eval, add_damage_filter, add_python_function, list_inventory, show_text,
              hud_set, hud_remove, add_discipline_filter, add_dialog_filter, hud_box, hud_image, hud_clickable,
              hud_cursor, key_state, key_binding, block_key, press_key, hud_input, hud_focus, hud_input_text, hud_align, hud_size,
              save_set_versioned, save_get_versioned, plugin_version, list_plugins, hud_valign, control_state,
              add_task, player_target, hook_function, hook_call, hook_pointer, unhook, find_pattern,
              cvar_get, cvar_set, item_info, list_items, add_input_filter,
              open_menus, menu_panels, menu_set_text, menu_set_visible, menu_move, camera_get, camera_set, play_sound, stop_sound,
              menu_set_image, menu_press, menu_command, menu_add_label, menu_remove, camera_view, play_sound_at, play_sound_on,
              stop_sound_on, sound_length, menu_add_button, menu_add_image, camera_override,
              combat_npcs, item_set, item_reset, cvar_list, read_file, find_files, item_files,
              window_create, window_show, window_remove, menu_add_text_entry, hud_multiline, hud_hint,
              menu_set_colors, menu_set_font, menu_reset_style, menu_set_hint, ini_get, ini_set, menu_set_border,
              bone_names, bone_position, model_scale, set_model_scale, translate, translation_language, frame_stats,
              entity_data_set, entity_data_get, entity_data_keys, entity_data_find, entity_position, find_entities, json_get, json_set,
              damage_entity, entity_velocity, push_entity, fix_state, console_command, db_get, db_set, translate_text,
              fire_input, set_relationship, relationship, set_enemy, npc_enemy, start_schedule, npc_schedule, npc_state,
              move_npc, follow_npc, npc_senses, set_npc_sense, npc_leader,
              spawn_entity, teleport_entity, give_item, remove_item, item_count, equip_item, drop_item, move_item,
              menu_add_checkbox, menu_add_slider, menu_add_dropdown, menu_add_progress, menu_add_list, menu_list_add,
              menu_list_clear, menu_value, menu_set_value, menu_set_items, menu_block, hud_in_menus,
              bone_transform, set_bone_transform, reset_bones, modified_bones, flex_names, flex_value, set_flex, release_flex,
              entity_skin, set_entity_skin, body_groups, set_body_group, render_color, set_render_color, set_render_mode,
              set_entity_material, model_materials, entity_materials,
              provide_file, add_file_filter, add_map_filter, list_mods, mod_file_owner,
              add_dialog, extend_dialog, add_dialog_reply, set_keyvalue,
              set_companion, list_companions, block_companion_map, npc_conditions, npc_weapon, mod_info,
              hud_line, hud_polygon, hud_rotate, hud_font,
              list_sequences, lookup_sequence, play_animation, stop_animation, animation_state, set_animation_rule,
              add_animation_filter, activity_id, activity_name, screen_size, set_chargen_clan_rule, add_chargen_clan_filter,
              set_button_sound, clear_button_sounds, play_ui_sound,
              add_draw_callback, remove_draw_callback, d3d9_device, add_device_callback,
              add_model_animations, model_animations, add_item_class, list_item_classes,
              add_outfit, wear_outfit, worn_outfit, list_outfits, set_player_model, player_model, info_.build_edited,
              add_animation_filter_ex, set_anim_event_rule, add_anim_event_filter,
              scene_set, scene_camera, scene_projection, scene_light, scene_color, scene_model, scene_animate, scene_cycle,
              scene_state, scene_skin, scene_body_group, scene_visible, scene_remove, scene_sequences, scene_available,
              scene_world_light, scene_world_light_state,
              fx_start, fx_move, fx_options, fx_stop, fx_list, precache_particle, view_model, screen_effect, screen_effect_alpha,
              fx_available,
              take_skill_attempts, skill_info, skill_result, hud_cursor_pointer, time_scale, time_scale_current,
              camera_override_ex, hide_game_hud, game_hud_hidden, split_role, split_linked, split_send,
              add_client_bone_callback, remove_client_bone_callback,
              hud_circle, hud_ring,
              hud_z, hud_clip, hud_corner_radius, hud_gradient, hud_wrap, hud_measure_text, hud_sprite, hud_sprite_uv,
              hud_image_size, hud_cursor_pos, hide_game_hud_parts, weapon_selection, selected_discipline,
              player_stealth, dialog_state, dialog_pick, menu_backdrop, loading_progress, menu_hover,
              terminal_state, terminal_set_input, terminal_screen, terminal_commands, terminal_block_key,
              menu_set_alignment, subtitle_state, menu_set_model_center_x,
              transition_defer, transition_commit, game_hud_suppressed, chargen_can_accept, menu_input_flags,
              hud_cursor_image, player_name, sign_state, barter_state, barter_action, hud_live_state,
              fx_prop_highlight, menu_block_key, close_sign, set_inventory_cap, music_while_paused, weapon_ammo,
              hud_prepare_image, camera_shift, player_motion, hud_text_arc, player_trait,
              discipline_list, hide_discipline_list, camera_turn};
    const BLSE_HostAPI* api = &s->api;
    int accepted = 0;
    bool ok = true;
    Fault fault;
    try {
        OwnerScope scope(s->owner);
        MirroredScope mirrored;
        const Checkpoint inside = checkpoint();
        auto call = [&] { accepted = entry(api); };
        ok = guarded(call, fault);
        if (!ok) { inside.globals.restore(); bus_.restore_depth(inside.bus_depth); }
        if (!ok && fault.code == cpp_exception_code) { ok = true; accepted = 0; } // a C++ exception: declined (unloaded)
    } catch (...) { accepted = 0; }
    if (!ok) {
        // Keep the DLL and the session: its code may already run elsewhere (threads, hooks) and may
        // still hold the context, which host functions now refuse.
        disable(*s, "BLSE_PluginLoad", fault);
        paths_.push_back(std::move(normalized));
        sessions_.push_back(std::move(s));
        return LoadResult::crashed;
    }
    if (!accepted) {
        live.pop_back();
        release(*s, ending_declined); // everything: the DLL is unloaded next
        FreeLibrary(module);
        return LoadResult::rejected;
    }
    paths_.push_back(std::move(normalized));
    sessions_.push_back(std::move(s));
    ++loaded_;
    return LoadResult::loaded;
}

void PluginManager::load_directory(const std::wstring& directory) { load_directories({{directory, std::string()}}); }

void PluginManager::load_directories(const std::vector<PluginFolder>& folders) {
    // Every DLL of every folder: folders in the order given, names in case-insensitive order inside each.
    std::vector<std::wstring> paths, names;
    std::vector<std::string> labels;
    for (const auto& folder : folders) {
        std::wstring base = folder.path;
        if (!base.empty() && base.back() != L'\\' && base.back() != L'/') base += L'\\';
        WIN32_FIND_DATAW data = {};
        HANDLE search = FindFirstFileW((base + L"*.dll").c_str(), &data);
        if (search == INVALID_HANDLE_VALUE) continue;
        std::vector<std::wstring> found;
        do { if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) found.push_back(data.cFileName); } while (FindNextFileW(search, &data));
        FindClose(search);
        std::sort(found.begin(), found.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
        for (const auto& name : found) { paths.push_back(base + name); names.push_back(name); labels.push_back(folder.label); }
    }
    // Read every plugin's declared information first, without running its code (the image is mapped
    // without DllMain or imports and released again), to order dependencies before dependents.
    std::vector<PluginMeta> metas(names.size());
    std::vector<std::string> invalid(names.size());
    std::vector<std::string> utf8(names.size());
    std::vector<char> shadowed(names.size(), 0); // a later folder has the same file name
    for (std::size_t i = 0; i < names.size(); ++i) {
        char u[1024];
        if (!WideCharToMultiByte(CP_UTF8, 0, names[i].c_str(), -1, u, sizeof(u), nullptr, nullptr)) strcpy_s(u, "<unprintable name>");
        std::string stem = u;
        if (stem.size() > 4 && !_stricmp(stem.c_str() + stem.size() - 4, ".dll")) stem.resize(stem.size() - 4);
        metas[i].file = metas[i].name = stem;
        utf8[i] = labels[i].empty() ? std::string(u) : labels[i] + ": " + u; // the log names the mod folder
    }
    for (std::size_t i = 0; i < names.size(); ++i) {
        // The same file name in a later folder wins (a later mod in the load order).
        for (std::size_t j = i + 1; j < names.size(); ++j)
            if (!_wcsicmp(names[i].c_str(), names[j].c_str())) {
                invalid[i] = utf8[j] + " has the same file name and comes later in the load order";
                shadowed[i] = 1;
                break;
            }
        if (!invalid[i].empty()) continue;
        HMODULE peek = LoadLibraryExW(paths[i].c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
        if (!peek) continue; // load() reports why
        std::string error;
        if (!read_plugin_info(reinterpret_cast<const BLSE_PluginInfo*>(GetProcAddress(peek, "BLSE_Plugin")), metas[i].file, metas[i], error))
            invalid[i] = "its BLSE_Plugin information is invalid: " + error;
        FreeLibrary(peek);
    }
    // Plan the order without the skipped copies (they would clash by name with the copy that wins).
    std::vector<std::size_t> kept;
    std::vector<PluginMeta> kept_metas;
    for (std::size_t i = 0; i < names.size(); ++i)
        if (!shadowed[i]) { kept.push_back(i); kept_metas.push_back(metas[i]); }
    std::vector<std::size_t> planned;
    std::vector<std::string> planned_refused;
    plan_load_order(kept_metas, info_.version, planned, planned_refused);
    std::vector<std::size_t> order;
    std::vector<std::string> refused(names.size());
    for (const std::size_t k : planned) order.push_back(kept[k]);
    for (std::size_t k = 0; k < kept.size(); ++k) refused[kept[k]] = planned_refused[k];
    for (std::size_t i = 0; i < names.size(); ++i) {
        const std::string& why = !invalid[i].empty() ? invalid[i] : refused[i];
        if (why.empty()) continue;
        char line[1400];
        sprintf_s(line, "plugin %.300s: not loaded: %.1000s", utf8[i].c_str(), why.c_str());
        log_(line);
    }
    for (const std::size_t i : order) {
        if (!invalid[i].empty()) continue;
        DWORD error = ERROR_SUCCESS;
        const LoadResult result = load(paths[i], &error);
        const PluginMeta* meta = result == LoadResult::loaded ? own_plugin(metas[i].name.c_str()) : nullptr;
        char line[1400];
        if (error != ERROR_SUCCESS) sprintf_s(line, "plugin %.300s: %s (Windows error %lu)", utf8[i].c_str(), describe(result), error);
        else if (result == LoadResult::refused) sprintf_s(line, "plugin %.300s: not loaded: %.1000s", utf8[i].c_str(), last_reason_.c_str());
        else if (meta && meta->declared)
            sprintf_s(line, "plugin %.300s: loaded (%.63s %.31s%s%.120s)", utf8[i].c_str(), meta->name.c_str(),
                      meta->version.empty() ? "(no version)" : meta->version.c_str(), meta->author.empty() ? "" : " by ", meta->author.c_str());
        else sprintf_s(line, "plugin %.300s: %s", utf8[i].c_str(), describe(result));
        log_(line);
    }
}

namespace {
void copy_out(const std::string& text, char* buffer, size_t capacity, size_t* size) {
    if (size) *size = text.size();
    if (buffer && capacity) {
        const std::size_t n = text.size() < capacity - 1 ? text.size() : capacity - 1;
        std::memcpy(buffer, text.data(), n);
        buffer[n] = 0;
    }
}
}

// Any thread: the context is the plugin's own session (valid for the process lifetime).
int BLSE_CALL PluginManager::add_task(void* ctx, BLSE_TaskFn task, void* user) {
    auto* s = static_cast<Session*>(ctx);
    if (!s || !task || s->crashed) return 0;
    try {
        std::lock_guard<std::mutex> lock(s->manager->tasks_lock_);
        if (s->manager->tasks_.size() >= 4096) return 0;
        s->manager->tasks_.push_back({s, task, user});
        s->manager->has_tasks_.store(true, std::memory_order_release);
    } catch (...) { return 0; }
    return 1;
}

std::size_t PluginManager::queued_tasks() {
    std::lock_guard<std::mutex> lock(tasks_lock_);
    return tasks_.size();
}

void PluginManager::run_tasks() {
    if (!has_tasks_.load(std::memory_order_acquire) || !on_thread()) return;
    std::vector<Task> batch;
    try {
        std::lock_guard<std::mutex> lock(tasks_lock_);
        if (tasks_.empty()) {
            has_tasks_.store(false, std::memory_order_release);
            return;
        }
        batch.swap(tasks_); // tasks added while these run wait for the next frame
        has_tasks_.store(false, std::memory_order_release);
    } catch (...) { return; }
    for (const Task& t : batch) {
        if (t.session->crashed) continue;
        auto call = [&] { t.fn(t.user); };
        Fault fault;
        bool ok;
        {
            OwnerScope scope(t.session->owner);
            const Checkpoint inside = checkpoint();
            ok = guarded(call, fault);
            if (!ok) { inside.globals.restore(); bus_.restore_depth(inside.bus_depth); }
        }
        if (!ok) disable(*t.session, "a main-thread task", fault);
    }
}

int BLSE_CALL PluginManager::player_target(void* ctx, int kind, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("player_target");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx) || kind < 0 || kind > 3) return 0;
    TargetInfo t;
    try {
        if (!blse::player_target(static_cast<TargetKind>(kind), t)) return 0;
        copy_out(target_payload(t), buffer, capacity, size);
    } catch (...) { return 0; }
    return 1;
}

int BLSE_CALL PluginManager::hud_valign(void* ctx, const char* id, int valign) {
    HostCallScope host_call_("hud_valign");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud() || valign < 0 || valign > 2) return 0;
    return s->manager->hud_->set_valign(s->owner, id, static_cast<HudVAlign>(valign)) ? 1 : 0;
}

int BLSE_CALL PluginManager::control_state(void* ctx, const char* command) {
    HostCallScope host_call_("control_state");
    if (!session(ctx) || !input_available()) return -1;
    return control_active(command) ? 1 : 0;
}

int BLSE_CALL PluginManager::plugin_version(void* ctx, const char* name, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("plugin_version");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    const PluginMeta* meta = find_plugin(name);
    if (!meta) return 0;
    try { copy_out(meta->version, buffer, capacity, size); } catch (...) { return 0; }
    return 1;
}

int BLSE_CALL PluginManager::list_plugins(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("list_plugins");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    try {
        std::string all;
        for_each_meta([](const PluginMeta& m, bool crashed, void* context) {
            if (crashed) return;
            auto& out = *static_cast<std::string*>(context);
            if (!out.empty()) out.push_back('\n');
            out += m.name;
            out.push_back(' ');
            out += m.version;
        }, &all);
        copy_out(all, buffer, capacity, size);
    } catch (...) { return 0; }
    return 1;
}

// ---------------------------------------------------------------- Hooks for plugins (b0.5.28)
namespace {
// "engine.dll+0x1234" or the plain address, for log lines.
std::string where_is(const void* address) {
    char out[160];
    HMODULE module = nullptr;
    char name[MAX_PATH] = {};
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<const char*>(address), &module) && module && GetModuleFileNameA(module, name, sizeof(name))) {
        const char* file = std::strrchr(name, '\\');
        sprintf_s(out, "%.100s+0x%x", file ? file + 1 : name,
                  static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(address) - reinterpret_cast<std::uintptr_t>(module)));
    } else {
        sprintf_s(out, "0x%08x", static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(address)));
    }
    return out;
}
// Copies `n` bytes from possibly unreadable memory; false if it faults.
bool read_bytes(const void* from, void* to, std::size_t n) {
    __try { std::memcpy(to, from, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// True if a plugin's call or pointer patch is still what it wrote (prerelease-a). BLSE chains its own
// pointer hooks over whatever is in a slot (game events), so a slot can hold BLSE's hook on top of a
// plugin's: writing the plugin's original back would silently remove BLSE's.
bool still_written(const Patch& p) {
    if (p.patched.empty()) return true; // nothing recorded: undone as before
    unsigned char now[16];
    return p.patched.size() <= sizeof(now) && read_bytes(reinterpret_cast<const void*>(p.address), now, p.patched.size()) &&
           std::memcmp(now, p.patched.data(), p.patched.size()) == 0;
}
// Matches of a pattern in a module's executable sections: 0, 1 (`found` set) or 2 (more); -1 if
// the image cannot be read.
int scan_code(const std::uint8_t* base, const std::uint8_t* bytes, const std::uint8_t* mask, std::size_t n, const std::uint8_t*& found) {
    int matches = 0;
    __try {
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections && matches < 2; ++i, ++section) {
            if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            const Match r = find_unique(base + section->VirtualAddress, section->Misc.VirtualSize, bytes, mask, n);
            if (r.status == MatchStatus::unique) { found = base + section->VirtualAddress + r.offset; ++matches; }
            else if (r.status == MatchStatus::ambiguous) matches = 2;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return matches;
}
// "8B 0D ?? ?? 8B 01" -> bytes and mask (0xFF exact, 0 wildcard); false if malformed.
bool parse_pattern(const char* text, std::vector<std::uint8_t>& bytes, std::vector<std::uint8_t>& mask) {
    bytes.clear();
    mask.clear();
    if (!text) return false;
    auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (const char* s = text; *s;) {
        if (*s == ' ' || *s == '\t') { ++s; continue; }
        if (s[0] == '?') {
            bytes.push_back(0);
            mask.push_back(0);
            s += s[1] == '?' ? 2 : 1;
            continue;
        }
        const int hi = hex(s[0]), lo = s[1] ? hex(s[1]) : -1;
        if (hi < 0 || lo < 0) return false;
        bytes.push_back(static_cast<std::uint8_t>(hi * 16 + lo));
        mask.push_back(0xFF);
        s += 2;
        if (bytes.size() > 256) return false;
    }
    return !bytes.empty();
}
}

void PluginManager::log_patch(const Session& s, const char* what, const void* address, const char* result) {
    char line[400];
    sprintf_s(line, "plugin %.100s: %s at %.160s: %.100s", s.name.c_str(), what, where_is(address).c_str(), result);
    log_(line);
}

int BLSE_CALL PluginManager::hook_function(void* ctx, void* target, const unsigned char* expected, size_t size, void* detour, void** original) {
    HostCallScope host_call_("hook_function");
    auto* s = session(ctx);
    if (original) *original = nullptr;
    if (!s || s->crashed || !target || !expected || !detour || !original || size < 5 || size > 16) return BLSE_HOOK_INVALID;
    try {
        PluginManager& m = *s->manager;
        for (auto it = m.hooks_.begin(); it != m.hooks_.end(); ++it) { // the same plugin hooking the same function again: the first hook
            if (it->session != s || it->hook->target() != target) continue;
            // Hooked anew only when the original bytes are back (an engine restart loaded the DLL again at
            // the same address); with another hook on top of it, the first one still runs through that.
            unsigned char now[16];
            const bool back = !it->hook->in_place() && read_bytes(target, now, size) && std::memcmp(now, expected, size) == 0;
            if (!back) { *original = it->hook->original(); return BLSE_HOOK_OK; }
            it->hook->uninstall(); // writes nothing (not in place); drops the old record
            m.hooks_.erase(it);
            break;
        }
        m.hooks_.reserve(m.hooks_.size() + 1); // no allocation after the code is patched
        auto hook = std::make_unique<InlineHook>();
        const HookResult r = hook->install(target, expected, size, detour, s->owner, s->meta.name.c_str());
        if (r == HookResult::installed) {
            *original = hook->original();
            m.hooks_.push_back({s, std::move(hook)});
            m.log_patch(*s, "hooked a function", target, "ok");
            return BLSE_HOOK_OK;
        }
        if (r == HookResult::conflict) {
            const std::string why = "refused: it overlaps a patch of " + hook->conflict();
            m.log_patch(*s, "hook", target, why.c_str());
            return BLSE_HOOK_CONFLICT;
        }
        m.log_patch(*s, "hook", target, describe(r));
        if (r == HookResult::bytes_differ) return BLSE_HOOK_BYTES_DIFFER;
        if (r == HookResult::bad_arguments) return BLSE_HOOK_INVALID;
        return BLSE_HOOK_FAILED;
    } catch (...) { return BLSE_HOOK_FAILED; }
}

int BLSE_CALL PluginManager::hook_call(void* ctx, void* call_site, void* detour, void** original) {
    HostCallScope host_call_("hook_call");
    auto* s = session(ctx);
    if (original) *original = nullptr;
    if (!s || s->crashed || !call_site || !detour || !original) return BLSE_HOOK_INVALID;
    auto* site = static_cast<unsigned char*>(call_site);
    unsigned char code[5];
    if (!read_bytes(site, code, 5)) return BLSE_HOOK_INVALID;
    if (code[0] != 0xE8) { s->manager->log_patch(*s, "call hook", site, "not a call instruction"); return BLSE_HOOK_BYTES_DIFFER; }
    if (const Patch* p = patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(site), 5)) {
        if (p->owner != s->owner || p->address != reinterpret_cast<std::uintptr_t>(site) ||
            p->size != 5 || p->kind != PatchKind::call || p->original.size() != 5 ||
            (!still_written(*p) && std::memcmp(code, p->original.data(), 5) != 0))
            return BLSE_HOOK_CONFLICT;
    }
    // Its own call hook here already: the call now goes to its earlier detour, so the original is
    // the target recorded when it first hooked (else the new detour would call itself).
    if (const Patch* mine = patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(site), 5))
        if (mine->owner == s->owner && mine->address == reinterpret_cast<std::uintptr_t>(site) && mine->kind == PatchKind::call &&
            mine->original.size() == 5)
            std::memcpy(code, mine->original.data(), 5);
    std::int32_t rel = 0;
    std::memcpy(&rel, code + 1, 4);
    try {
        Patch p;
        p.address = reinterpret_cast<std::uintptr_t>(site);
        p.size = 5;
        p.owner = s->owner;
        p.kind = PatchKind::call;
        p.label = s->meta.name;
        p.original.assign(code, code + 5);
        unsigned char patched[5] = {0xE8};
        const std::int32_t to_detour = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(detour) - reinterpret_cast<std::intptr_t>(site + 5));
        std::memcpy(patched + 1, &to_detour, 4);
        p.patched.assign(patched, patched + 5);
        std::string conflict;
        const bool again = patch_registry().overlapping(p.address, 5) != nullptr; // its own (others conflict below)
        if (again) patch_registry().release(p.address, s->owner); // recorded anew with what is written now
        if (!patch_registry().claim(p, &conflict)) {
            s->manager->log_patch(*s, "call hook", site, ("refused: it overlaps a patch of " + conflict).c_str());
            return BLSE_HOOK_CONFLICT;
        }
        if (!write_protected(site, patched, 5)) {
            if (!again) patch_registry().release(p.address, s->owner);
            return BLSE_HOOK_FAILED;
        }
        *original = site + 5 + rel;
        s->manager->log_patch(*s, "hooked a call", site, "ok");
        return BLSE_HOOK_OK;
    } catch (...) { return BLSE_HOOK_FAILED; }
}

int BLSE_CALL PluginManager::hook_pointer(void* ctx, void** slot, void* detour, void** original) {
    HostCallScope host_call_("hook_pointer");
    auto* s = session(ctx);
    if (original) *original = nullptr;
    if (!s || s->crashed || !slot || !detour || !original) return BLSE_HOOK_INVALID;
    void* old = nullptr;
    if (!read_bytes(slot, &old, sizeof(old))) return BLSE_HOOK_INVALID;
    if (const Patch* p = patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(slot), sizeof(old))) {
        if (p->owner != s->owner || p->address != reinterpret_cast<std::uintptr_t>(slot) ||
            p->size != sizeof(old) || p->kind != PatchKind::pointer || p->original.size() != sizeof(old) ||
            (!still_written(*p) && std::memcmp(&old, p->original.data(), sizeof(old)) != 0))
            return BLSE_HOOK_CONFLICT;
    }
    // Its own pointer hook here already: the original is the pointer recorded the first time.
    if (const Patch* mine = patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(slot), sizeof(void*)))
        if (mine->owner == s->owner && mine->address == reinterpret_cast<std::uintptr_t>(slot) && mine->kind == PatchKind::pointer &&
            mine->original.size() == sizeof(old))
            std::memcpy(&old, mine->original.data(), sizeof(old));
    try {
        Patch p;
        p.address = reinterpret_cast<std::uintptr_t>(slot);
        p.size = sizeof(void*);
        p.owner = s->owner;
        p.kind = PatchKind::pointer;
        p.label = s->meta.name;
        p.original.assign(reinterpret_cast<const unsigned char*>(&old), reinterpret_cast<const unsigned char*>(&old) + sizeof(old));
        p.patched.assign(reinterpret_cast<const unsigned char*>(&detour), reinterpret_cast<const unsigned char*>(&detour) + sizeof(detour));
        std::string conflict;
        const bool again = patch_registry().overlapping(p.address, sizeof(void*)) != nullptr;
        if (again) patch_registry().release(p.address, s->owner); // recorded anew with what is written now
        if (!patch_registry().claim(p, &conflict)) {
            s->manager->log_patch(*s, "pointer hook", slot, ("refused: it overlaps a patch of " + conflict).c_str());
            return BLSE_HOOK_CONFLICT;
        }
        if (!write_protected(slot, &detour, sizeof(detour))) {
            if (!again) patch_registry().release(p.address, s->owner);
            return BLSE_HOOK_FAILED;
        }
        *original = old;
        s->manager->log_patch(*s, "hooked a pointer", slot, "ok");
        return BLSE_HOOK_OK;
    } catch (...) { return BLSE_HOOK_FAILED; }
}

int BLSE_CALL PluginManager::unhook(void* ctx, void* target) {
    HostCallScope host_call_("unhook");
    auto* s = session(ctx);
    if (!s || !target) return 0;
    PluginManager& m = *s->manager;
    for (auto it = m.hooks_.begin(); it != m.hooks_.end(); ++it) {
        if (it->session != s || it->hook->target() != target) continue;
        const bool ok = it->hook->uninstall();
        if (ok) m.hooks_.erase(it); // the trampoline itself stays allocated
        if (ok) m.log_patch(*s, "removed its hook", target, "ok");
        return ok ? 1 : 0;
    }
    Patch p;
    const auto address = reinterpret_cast<std::uintptr_t>(target);
    const Patch* found = patch_registry().overlapping(address, 1);
    if (!found || found->owner != s->owner || found->address != address || found->kind == PatchKind::inline_hook) return 0;
    p = *found;
    if (!still_written(p)) { // another hook was put over it (BLSE chains): writing back would remove that one too
        patch_registry().release(address, s->owner);
        m.log_patch(*s, "unhook", target, "left in place: another hook now goes through it");
        return 0;
    }
    if (!write_protected(target, p.original.data(), p.original.size())) return 0;
    patch_registry().release(address, s->owner);
    m.log_patch(*s, "removed its hook", target, "ok");
    return 1;
}

std::size_t PluginManager::undo_patches(Owner owner) {
    std::size_t undone = 0;
    for (auto it = hooks_.begin(); it != hooks_.end();) {
        if (it->session->owner != owner) { ++it; continue; }
        if (it->hook->uninstall()) ++undone;
        it = hooks_.erase(it);
    }
    for (const Patch& p : patch_registry().owned_by(owner)) {
        if (p.kind == PatchKind::inline_hook || p.original.empty()) continue;
        if (still_written(p) && write_protected(reinterpret_cast<void*>(p.address), p.original.data(), p.original.size())) ++undone;
        patch_registry().release(p.address, owner);
    }
    return undone;
}

int BLSE_CALL PluginManager::find_pattern(void* ctx, const char* module, const char* pattern, void** address) {
    HostCallScope host_call_("find_pattern");
    if (address) *address = nullptr;
    if (!session(ctx) || !address) return BLSE_HOOK_INVALID;
    std::vector<std::uint8_t> bytes, mask;
    try { if (!parse_pattern(pattern, bytes, mask)) return BLSE_HOOK_INVALID; } catch (...) { return BLSE_HOOK_INVALID; }
    bool any_exact = false;
    for (const auto b : mask) any_exact = any_exact || b != 0;
    if (!any_exact) return BLSE_HOOK_INVALID;
    HMODULE m = GetModuleHandleA(module); // NULL: the exe
    if (!m) return BLSE_HOOK_INVALID;
    const std::uint8_t* found = nullptr;
    const int matches = scan_code(reinterpret_cast<const std::uint8_t*>(m), bytes.data(), mask.data(), bytes.size(), found);
    if (matches < 0) return BLSE_HOOK_INVALID;
    if (matches != 1) return matches; // 0 none, 2 several: a longer pattern is needed
    *address = const_cast<std::uint8_t*>(found);
    return 1;
}
// ---------------------------------------------------------------- Cvars, items, input filters (b0.5.29)
int BLSE_CALL PluginManager::cvar_get(void* ctx, const char* name, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("cvar_get");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    try {
        CvarInfo info;
        if (!blse::cvar_get(name, info)) return 0;
        copy_out(info.value, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::cvar_set(void* ctx, const char* name, const char* value) {
    HostCallScope host_call_("cvar_set");
    if (!session(ctx)) return 0;
    return blse::cvar_set(name, value) ? 1 : 0;
}

int BLSE_CALL PluginManager::item_info(void* ctx, const char* classname, BLSE_ItemInfo* out) {
    HostCallScope host_call_("item_info");
    if (!session(ctx) || !out || out->struct_size < sizeof(BLSE_ItemInfo)) return 0;
    try {
        ItemInfo info;
        if (!blse::item_info(classname, info) && !item_file_info(classname, info)) return 0; // b0.5.35: also unloaded items
        strncpy_s(out->name, info.name.c_str(), _TRUNCATE);
        strncpy_s(out->type, info.type.c_str(), _TRUNCATE);
        strncpy_s(out->model, info.model.c_str(), _TRUNCATE);
        strncpy_s(out->description, info.description.c_str(), _TRUNCATE);
        out->price = info.price;
        out->sell_price = info.sell_price;
        out->weight = info.weight;
        out->flags = info.flags;
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::list_items(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("list_items");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    try {
        std::string all;
        for (const auto& c : item_classes()) {
            if (!all.empty()) all.push_back('\n');
            all += c;
        }
        copy_out(all, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::add_input_filter(void* ctx, BLSE_InputFilterFn filter, void* user) {
    HostCallScope host_call_("add_input_filter");
    auto* s = session(ctx);
    if (!s || s->crashed || !filter) return 0;
    try {
        PluginManager& m = *s->manager;
        m.input_filters_.reserve(m.input_filters_.size() + 1);
        auto n = std::make_unique<NativeInputFilter>(NativeInputFilter{filter, user, s});
        if (!input_control().add_filter(s->owner, run_input_filter, n.get())) return 0;
        m.input_filters_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}

void BLSE_CALL PluginManager::run_input_filter(BLSE_Input* input, void* user) {
    const auto* n = static_cast<const NativeInputFilter*>(user);
    if (n->session->crashed) return;
    auto call = [&] { n->filter(input, n->user); };
    const Checkpoint before = n->session->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) n->session->manager->disable(*n->session, "its input filter", fault, before);
}
// ---------------------------------------------------------------- Menus' contents, camera, sounds (b0.5.30)
int BLSE_CALL PluginManager::open_menus(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("open_menus");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx) || refuse_world_menus()) return 0;
    try {
        std::string all;
        for (const auto& n : open_screen_names()) {
            if (!all.empty()) all.push_back('\n');
            all += n;
        }
        copy_out(all, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_panels(void* ctx, const char* screen, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("menu_panels");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx) || refuse_world_menus()) return 0;
    try {
        std::vector<MenuPanel> panels;
        if (!blse::menu_panels(screen, panels)) return 0;
        std::string all;
        char numbers[96];
        // The separators cannot appear inside a field (a label's text could hold them).
        auto field = [&all](const std::string& v) {
            for (char c : v) all.push_back(c == '\x1e' || c == '\x1f' ? ' ' : c);
        };
        for (const auto& p : panels) {
            if (!all.empty()) all.push_back('\x1e');
            field(p.path);
            all.push_back('\x1f');
            field(p.cls);
            sprintf_s(numbers, "\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f", p.visible ? 1 : 0, p.x, p.y, p.w, p.h, p.label ? 1 : 0);
            all += numbers;
            field(p.text);
            all.push_back('\x1f');
            field(p.kind);
            all.push_back('\x1f');
            field(p.image);
            all.push_back('\x1f');
            field(p.command);
        }
        copy_out(all, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_set_text(void* ctx, const char* screen, const char* path, const char* text) {
    HostCallScope host_call_("menu_set_text");
    if (!session(ctx) || !text || refuse_world_menus()) return 0;
    return blse::menu_set_text(screen, path, text) == MenuResult::ok ? 1 : 0;
}

int BLSE_CALL PluginManager::menu_set_visible(void* ctx, const char* screen, const char* path, int visible) {
    HostCallScope host_call_("menu_set_visible");
    if (!session(ctx) || refuse_world_menus()) return 0;
    return blse::menu_set_visible(screen, path, visible != 0) == MenuResult::ok ? 1 : 0;
}

int BLSE_CALL PluginManager::menu_move(void* ctx, const char* screen, const char* path, int x, int y, int w, int h) {
    HostCallScope host_call_("menu_move");
    if (!session(ctx) || refuse_world_menus()) return 0;
    return blse::menu_move(screen, path, x, y, w, h) == MenuResult::ok ? 1 : 0;
}

int BLSE_CALL PluginManager::camera_get(void* ctx, int* third_person, int* fov) {
    HostCallScope host_call_("camera_get");
    if (!session(ctx)) return 0;
    const int third = camera_third_person(), degrees = player_fov();
    if (third_person) *third_person = third;
    if (fov) *fov = degrees;
    return third >= 0 || degrees >= 0 ? 1 : 0;
}

int BLSE_CALL PluginManager::camera_set(void* ctx, int third_person, int fov) {
    HostCallScope host_call_("camera_set");
    if (!session(ctx)) return 0;
    bool ok = true;
    if (third_person >= 0) ok = set_camera_third_person(third_person != 0) && ok;
    if (fov >= 0) ok = set_player_fov(fov) && ok;
    return ok ? 1 : 0;
}

int BLSE_CALL PluginManager::play_sound(void* ctx, const char* file, float volume, int pitch) {
    HostCallScope host_call_("play_sound");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    return blse::play_sound(file, volume, pitch, s->owner) ? 1 : 0;
}

int BLSE_CALL PluginManager::stop_sound(void* ctx, const char* file) {
    HostCallScope host_call_("stop_sound");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    return blse::stop_sound(file, 0, s->owner) ? 1 : 0;
}

// ---------------------------------------------------------------- More menus, camera view, positional sounds (b0.5.31)
int BLSE_CALL PluginManager::menu_set_image(void* ctx, const char* screen, const char* path, const char* image) {
    HostCallScope host_call_("menu_set_image");
    if (!session(ctx) || refuse_world_menus()) return 0;
    return blse::menu_set_image(screen, path, image) == MenuResult::ok ? 1 : 0;
}

int BLSE_CALL PluginManager::menu_press(void* ctx, const char* screen, const char* path) {
    HostCallScope host_call_("menu_press");
    if (!session(ctx) || refuse_world_menus()) return 0;
    return blse::menu_press(screen, path) == MenuResult::ok ? 1 : 0;
}

int BLSE_CALL PluginManager::menu_command(void* ctx, const char* screen, const char* path, const char* command) {
    HostCallScope host_call_("menu_command");
    if (!session(ctx) || refuse_world_menus()) return 0;
    return blse::menu_command(screen, path, command) == MenuResult::ok ? 1 : 0;
}

int BLSE_CALL PluginManager::menu_add_label(void* ctx, const char* screen, const char* parent_path, const char* name, const char* text,
                                            int x, int y, int w, int h) {
    HostCallScope host_call_("menu_add_label");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_add_label(s->owner, screen, parent_path, name, text, x, y, w, h) == MenuResult::ok ? 1 : 0; }
    catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_remove(void* ctx, const char* screen, const char* path) {
    HostCallScope host_call_("menu_remove");
    auto* s = session(ctx);
    if (!s) return 0;
    return blse::menu_remove(s->owner, screen, path) == MenuResult::ok ? 1 : 0;
}

int BLSE_CALL PluginManager::camera_view(void* ctx, float origin[3], float angles[3]) {
    HostCallScope host_call_("camera_view");
    if (!session(ctx) || !origin || !angles) return 0;
    float o[3], a[3];
    if (!blse::camera_view(o, a)) return 0;
    for (int i = 0; i < 3; ++i) { origin[i] = o[i]; angles[i] = a[i]; }
    return 1;
}

int BLSE_CALL PluginManager::play_sound_at(void* ctx, const char* file, const float origin[3], float volume, int pitch, float attenuation) {
    HostCallScope host_call_("play_sound_at");
    auto* s = session(ctx);
    if (!s || s->crashed || !origin) return 0;
    const float o[3] = {origin[0], origin[1], origin[2]};
    return blse::play_sound_at(file, o, volume, pitch, attenuation, s->owner) ? 1 : 0;
}

int BLSE_CALL PluginManager::play_sound_on(void* ctx, const char* file, uint32_t entity, float volume, int pitch, float attenuation) {
    HostCallScope host_call_("play_sound_on");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    return blse::play_sound_on(file, static_cast<int>(entity & 0x1fff), volume, pitch, attenuation, s->owner) ? 1 : 0;
}

int BLSE_CALL PluginManager::stop_sound_on(void* ctx, const char* file, uint32_t entity) {
    HostCallScope host_call_("stop_sound_on");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    return blse::stop_sound(file, static_cast<int>(entity & 0x1fff), s->owner) ? 1 : 0;
}

int BLSE_CALL PluginManager::sound_length(void* ctx, const char* file, float* seconds) {
    HostCallScope host_call_("sound_length");
    if (seconds) *seconds = 0;
    if (!session(ctx)) return 0;
    const double length = blse::sound_length(file);
    if (length < 0) return 0;
    if (seconds) *seconds = static_cast<float>(length);
    return 1;
}

// ---------------------------------------------------------------- Added buttons and images, camera override (b0.5.32)
int BLSE_CALL PluginManager::menu_add_button(void* ctx, const char* screen, const char* parent_path, const char* name, const char* text,
                                             int x, int y, int w, int h) {
    HostCallScope host_call_("menu_add_button");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_add_button(s->owner, screen, parent_path, name, text, x, y, w, h) == MenuResult::ok ? 1 : 0; }
    catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_add_image(void* ctx, const char* screen, const char* parent_path, const char* name, const char* image,
                                            int x, int y, int w, int h) {
    HostCallScope host_call_("menu_add_image");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_add_image(s->owner, screen, parent_path, name, image, x, y, w, h) == MenuResult::ok ? 1 : 0; }
    catch (...) { return 0; }
}

int BLSE_CALL PluginManager::camera_override(void* ctx, const float* origin, const float* angles) {
    HostCallScope host_call_("camera_override");
    auto* s = session(ctx);
    if (!s) return 0;
    if (!origin && !angles) { clear_camera_view_of(s->owner); return 1; } // only its own
    return set_camera_view(s->owner, origin, angles) ? 1 : 0;
}

// ---------------------------------------------------------------- NPC fights, item changes (b0.5.33)
int BLSE_CALL PluginManager::combat_npcs(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("combat_npcs");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx) || !world_level_running()) return 0;
    try {
        std::string all;
        char number[16];
        auto field = [&all](const std::string& v) {
            for (char c : v) all.push_back(c == '' || c == '' ? ' ' : c);
        };
        for (const auto& f : blse::combat_npcs()) {
            if (!all.empty()) all.push_back('');
            sprintf_s(number, "%u", static_cast<unsigned>(f.npc));
            all += number;
            all.push_back('');
            field(f.npc_class);
            all.push_back('');
            field(f.npc_name);
            all.push_back('');
            sprintf_s(number, "%u", static_cast<unsigned>(f.target));
            all += number;
            all.push_back('');
            field(f.target_class);
            all.push_back('');
            field(f.target_name);
        }
        copy_out(all, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::item_set(void* ctx, const char* classname, const char* field, const char* value) {
    HostCallScope host_call_("item_set");
    auto* s = session(ctx);
    if (!s) return 0;
    try {
        const int r = blse::set_item(s->owner, classname, field, value);
        return r == 1 ? 1 : r == 0 ? 2 : 0;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::item_reset(void* ctx, const char* classname) {
    HostCallScope host_call_("item_reset");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::reset_item(s->owner, classname) ? 1 : 0; } catch (...) { return 0; }
}

// ---------------------------------------------------------------- Settings, files, items not loaded yet (b0.5.35)
namespace {
std::string joined(const std::vector<std::string>& names) {
    std::string all;
    for (const auto& n : names) {
        if (!all.empty()) all.push_back('\n');
        all += n;
    }
    return all;
}
}

int BLSE_CALL PluginManager::cvar_list(void* ctx, int commands, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("cvar_list");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx) || !cvar_list_available()) return 0;
    try { copy_out(joined(cvar_names(commands != 0)), buffer, capacity, size); return 1; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::read_file(void* ctx, const char* path, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("read_file");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    try {
        std::string text;
        if (!read_game_file(path, text, 4u << 20)) return 0;
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::find_files(void* ctx, const char* wildcard, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("find_files");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    try {
        std::vector<std::string> names;
        if (!find_game_files(wildcard, names)) return 0;
        copy_out(joined(names), buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

// ---------------------------------------------------------------- Windows and text fields (b0.5.36)
int BLSE_CALL PluginManager::window_create(void* ctx, const char* name, const char* title, int x, int y, int w, int h) {
    HostCallScope host_call_("window_create");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::window_create(s->owner, name, title, x, y, w, h) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::window_show(void* ctx, const char* name, int visible) {
    HostCallScope host_call_("window_show");
    auto* s = session(ctx);
    if (!s) return 0;
    return blse::window_show(s->owner, name, visible != 0) == MenuResult::ok ? 1 : 0;
}

int BLSE_CALL PluginManager::window_remove(void* ctx, const char* name) {
    HostCallScope host_call_("window_remove");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::window_remove(s->owner, name) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_add_text_entry(void* ctx, const char* screen, const char* parent_path, const char* name, const char* text,
                                                 int x, int y, int w, int h, int multiline) {
    HostCallScope host_call_("menu_add_text_entry");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_add_text_entry(s->owner, screen, parent_path, name, text, x, y, w, h, multiline != 0) == MenuResult::ok ? 1 : 0; }
    catch (...) { return 0; }
}

int BLSE_CALL PluginManager::hud_multiline(void* ctx, const char* id, int multiline) {
    HostCallScope host_call_("hud_multiline");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    return s->manager->hud_->set_multiline(s->owner, id, multiline != 0) ? 1 : 0;
}

int BLSE_CALL PluginManager::hud_hint(void* ctx, const char* id, const char* hint) {
    HostCallScope host_call_("hud_hint");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_hint(s->owner, id, hint) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::item_files(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("item_files");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx) || !game_files_available()) return 0;
    try { copy_out(joined(blse::item_files()), buffer, capacity, size); return 1; } catch (...) { return 0; }
}

// ---------------------------------------------------------------- Restyling, settings files (b0.5.37)
int BLSE_CALL PluginManager::menu_set_colors(void* ctx, const char* screen, const char* path, const char* fg, const char* bg) {
    HostCallScope host_call_("menu_set_colors");
    auto* s = session(ctx);
    if (!s) return 0;
    std::uint32_t f = 0, b = 0;
    if ((fg && !parse_color(fg, f)) || (bg && !parse_color(bg, b))) return 0;
    try { return blse::menu_set_colors(s->owner, screen, path, fg ? &f : nullptr, bg ? &b : nullptr) == MenuResult::ok ? 1 : 0; }
    catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_set_font(void* ctx, const char* screen, const char* path, const char* face, int size, int weight) {
    HostCallScope host_call_("menu_set_font");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_set_font(s->owner, screen, path, face, size, weight) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_set_border(void* ctx, const char* screen, const char* path, int visible) {
    HostCallScope host_call_("menu_set_border");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_set_border(s->owner, screen, path, visible != 0) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_reset_style(void* ctx, const char* screen, const char* path) {
    HostCallScope host_call_("menu_reset_style");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_reset_style(s->owner, screen, path) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_set_hint(void* ctx, const char* screen, const char* path, const char* hint) {
    HostCallScope host_call_("menu_set_hint");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_set_hint(s->owner, screen, path, hint ? hint : "") == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::ini_get(void* ctx, const char* mod, const char* section, const char* key, char* buffer, size_t capacity,
                                     size_t* size) {
    HostCallScope host_call_("ini_get");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    try {
        std::string value;
        if (!blse::ini_get(mod, section, key, value)) return 0;
        copy_out(value, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::ini_set(void* ctx, const char* mod, const char* section, const char* key, const char* value) {
    HostCallScope host_call_("ini_set");
    if (!session(ctx)) return 0;
    try { return blse::ini_set(mod, section, key, value) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::bone_names(void* ctx, uint32_t entity, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("bone_names");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    try {
        std::vector<std::string> names;
        if (!blse::bone_names(entity, names)) return 0;
        std::string text;
        for (const auto& n : names) { text += n; text += '\n'; }
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::bone_position(void* ctx, uint32_t entity, const char* bone, float* origin, float* angles) {
    HostCallScope host_call_("bone_position");
    if (!session(ctx) || !origin || !angles) return 0;
    try {
        float o[3], a[3];
        if (!blse::bone_position(entity, bone, o, a)) return 0;
        for (int i = 0; i < 3; ++i) { origin[i] = o[i]; angles[i] = a[i]; }
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::model_scale(void* ctx, uint32_t entity, float* scale, unsigned* parts) {
    HostCallScope host_call_("model_scale");
    if (parts) *parts = 0;
    if (!session(ctx) || !scale) return 0;
    float v = 0;
    unsigned p = 0;
    try { if (!blse::model_scale(entity, v, &p)) return 0; } catch (...) { return 0; }
    *scale = v;
    if (parts) *parts = p;
    return 1;
}

int BLSE_CALL PluginManager::set_model_scale(void* ctx, uint32_t entity, float scale, unsigned parts) {
    HostCallScope host_call_("set_model_scale");
    if (!session(ctx)) return 0;
    try { return blse::set_model_scale(entity, scale, parts) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::translate(void* ctx, const char* mod, const char* key, char* buffer, size_t capacity, size_t* size) {
    // Any thread (documented): no HostCallScope, which is the main thread's.
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!any_thread(ctx)) return 0;
    try {
        std::string text;
        if (!blse::translate(mod, key, text)) return 0;
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::translation_language(void* ctx, char* buffer, size_t capacity, size_t* size) {
    // Any thread (documented): no HostCallScope, which is the main thread's.
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!any_thread(ctx)) return 0;
    try { copy_out(blse::translation_language(), buffer, capacity, size); return 1; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::frame_stats(void* ctx, BLSE_FrameStats* out) {
    // Any thread (documented): no HostCallScope, which is the main thread's.
    if (!any_thread(ctx) || !out || out->struct_size < sizeof(BLSE_FrameStats)) return 0;
    FrameStats f;
    if (!blse::frame_stats(f)) return 0;
    out->fps = f.fps;
    out->last_ms = f.last_ms;
    out->average_ms = f.average_ms;
    out->worst_ms = f.worst_ms;
    out->frames = f.frames;
    return 1;
}

int BLSE_CALL PluginManager::entity_data_set(void* ctx, uint32_t entity, const char* key, const char* value) {
    HostCallScope host_call_("entity_data_set");
    if (!session(ctx)) return 0;
    try {
        if (!value) return blse::entity_data_set(entity, key, nullptr) ? 1 : 0;
        const std::string typed = std::string("s:") + value;
        return blse::entity_data_set(entity, key, &typed) ? 1 : 0;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::entity_data_get(void* ctx, uint32_t entity, const char* key, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("entity_data_get");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    try {
        std::string typed;
        if (!blse::entity_data_get(entity, key, typed)) return 0;
        copy_out(typed.size() >= 2 ? typed.substr(2) : std::string(), buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::entity_data_keys(void* ctx, uint32_t entity, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("entity_data_keys");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    try {
        std::vector<std::string> keys;
        if (!blse::entity_data_keys(entity, keys)) return 0;
        std::string text;
        for (const auto& k : keys) { text += k; text += '\n'; }
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::entity_data_find(void* ctx, const char* key, uint32_t* handles, size_t capacity, size_t* count) {
    HostCallScope host_call_("entity_data_find");
    if (count) *count = 0;
    if (!session(ctx)) return 0;
    try {
        std::vector<std::uint32_t> found;
        if (!blse::entity_data_find(key, found)) return 0;
        if (count) *count = found.size();
        for (std::size_t k = 0; handles && k < found.size() && k < capacity; ++k) handles[k] = found[k];
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::entity_position(void* ctx, uint32_t entity, float* origin) {
    HostCallScope host_call_("entity_position");
    if (!session(ctx) || !origin) return 0;
    float o[3];
    if (!blse::entity_position(entity, o)) return 0;
    for (int k = 0; k < 3; ++k) origin[k] = o[k];
    return 1;
}

int BLSE_CALL PluginManager::find_entities(void* ctx, const float* center, float radius, const char* classname, unsigned flags, uint32_t* handles,
                                           size_t capacity, size_t* count) {
    HostCallScope host_call_("find_entities");
    if (count) *count = 0;
    if (!session(ctx) || !center) return 0;
    try {
        const float c[3] = {center[0], center[1], center[2]};
        std::vector<FoundEntity> found;
        if (!blse::find_entities(c, radius, classname ? classname : "", flags & 7u, 512, found)) return 0;
        if (count) *count = found.size();
        for (std::size_t k = 0; handles && k < found.size() && k < capacity; ++k) handles[k] = found[k].handle;
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::json_get(void* ctx, const char* file, const char* path, char* buffer, size_t capacity, size_t* size) {
    // Any thread (documented): no HostCallScope, which is the main thread's.
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!any_thread(ctx) || !file) return 0;
    try {
        Json doc;
        std::string error;
        if (blse::json_read_file(file, doc, error) != JsonRead::ok) return 0;
        const Json* at = json_path_get(doc, path ? path : "");
        if (!at) return 0;
        std::string text = json_dump(*at, false);
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::json_set(void* ctx, const char* file, const char* path, const char* json) {
    // Any thread (documented): no HostCallScope, which is the main thread's.
    if (!any_thread(ctx) || !file || !valid_json_name(file) || !json_path_valid(path ? path : "")) return 0;
    try {
        Json doc;
        std::string error;
        if (blse::json_read_file(file, doc, error) == JsonRead::invalid) return 0;
        if (!json) {
            json_path_remove(doc, path ? path : "");
        } else {
            Json v;
            if (!json_parse(json, v, error) || json_depth(v) > json_max_value_depth || !json_path_set(doc, path ? path : "", v)) return 0;
        }
        return blse::json_write_file(file, doc, true) ? 1 : 0;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::damage_entity(void* ctx, uint32_t entity, float amount, uint32_t attacker, int type_bits) {
    HostCallScope host_call_("damage_entity");
    if (!session(ctx) || !(amount >= 0) || amount > 1000000.0f) return 0;
    void* victim = const_cast<void*>(entity_from_ref(entity));
    void* from = attacker == BLSE_NO_ENTITY ? nullptr : const_cast<void*>(entity_from_ref(attacker));
    if (!victim || (attacker != BLSE_NO_ENTITY && !from)) return 0;
    return deal_damage(victim, from, amount, type_bits) ? 1 : 0;
}

int BLSE_CALL PluginManager::entity_velocity(void* ctx, uint32_t entity, float* velocity) {
    HostCallScope host_call_("entity_velocity");
    if (!session(ctx) || !velocity) return 0;
    float v[3];
    if (!blse::entity_velocity(entity, v)) return 0;
    for (int k = 0; k < 3; ++k) velocity[k] = v[k];
    return 1;
}

int BLSE_CALL PluginManager::push_entity(void* ctx, uint32_t entity, const float* velocity, int add) {
    HostCallScope host_call_("push_entity");
    if (!session(ctx) || !velocity) return 0;
    const float v[3] = {velocity[0], velocity[1], velocity[2]};
    return blse::push_entity(entity, v, add != 0) ? 1 : 0;
}

int BLSE_CALL PluginManager::fix_state(void*, const char*) {
    return -1; // b0.5.49: BLSE applies no game fixes (they belong to a separate fixes mod)
}

int BLSE_CALL PluginManager::console_command(void* ctx, const char* line) {
    HostCallScope host_call_("console_command");
    auto* s = session(ctx);
    if (!s || !line) return 0;
    return s->manager->console_ && s->manager->console_->execute(line) ? 1 : 0;
}

int BLSE_CALL PluginManager::db_get(void* ctx, const char* path, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("db_get");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx) || !path) return 0;
    try {
        Json v;
        if (!blse::db_get(path, v)) return 0;
        copy_out(json_dump(v, false), buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::db_set(void* ctx, const char* path, const char* json) {
    HostCallScope host_call_("db_set");
    if (!session(ctx) || !path) return 0;
    try {
        if (!json) return blse::db_set(path, nullptr) ? 1 : 0;
        Json v;
        std::string error;
        return json_parse(json, v, error) && json_depth(v) <= json_max_value_depth && blse::db_set(path, &v) ? 1 : 0;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::translate_text(void* ctx, const char* text, char* buffer, size_t capacity, size_t* size) {
    // Any thread (documented): no HostCallScope, which is the main thread's.
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!any_thread(ctx) || !text) return 0;
    try { copy_out(ui_text(text), buffer, capacity, size); return 1; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::fire_input(void* ctx, uint32_t entity, const char* input, const char* value, uint32_t activator) {
    HostCallScope host_call_("fire_input");
    if (!session(ctx) || !input) return 0;
    return blse::fire_input(entity, input, value, activator) ? 1 : 0;
}
int BLSE_CALL PluginManager::set_relationship(void* ctx, uint32_t npc, uint32_t target, int disposition, int priority) {
    HostCallScope host_call_("set_relationship");
    if (!session(ctx)) return 0;
    return blse::set_relationship(npc, target, disposition, priority) ? 1 : 0;
}
int BLSE_CALL PluginManager::relationship(void* ctx, uint32_t npc, uint32_t target, int* disposition, int* priority) {
    HostCallScope host_call_("relationship");
    if (!session(ctx)) return 0;
    int d = 0, p = 0;
    if (!blse::relationship(npc, target, d, p)) return 0;
    if (disposition) *disposition = d;
    if (priority) *priority = p;
    return 1;
}
int BLSE_CALL PluginManager::set_enemy(void* ctx, uint32_t npc, uint32_t target) {
    HostCallScope host_call_("set_enemy");
    if (!session(ctx)) return 0;
    return blse::set_enemy(npc, target) ? 1 : 0;
}
uint32_t BLSE_CALL PluginManager::npc_enemy(void* ctx, uint32_t npc) {
    HostCallScope host_call_("npc_enemy");
    if (!session(ctx)) return BLSE_NO_ENTITY;
    return blse::npc_enemy(npc);
}
int BLSE_CALL PluginManager::start_schedule(void* ctx, uint32_t npc, const char* schedule) {
    HostCallScope host_call_("start_schedule");
    if (!session(ctx) || !schedule) return 0;
    return blse::start_schedule(npc, schedule) ? 1 : 0;
}
int BLSE_CALL PluginManager::npc_schedule(void* ctx, uint32_t npc, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("npc_schedule");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx)) return 0;
    try {
        std::string name;
        if (!blse::npc_schedule(npc, name)) return 0;
        copy_out(name, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::npc_state(void* ctx, uint32_t npc) {
    HostCallScope host_call_("npc_state");
    if (!session(ctx)) return -1;
    return blse::npc_state(npc);
}
int BLSE_CALL PluginManager::move_npc(void* ctx, uint32_t npc, uint32_t goal, const float* position, int run) {
    HostCallScope host_call_("move_npc");
    if (!session(ctx)) return 0;
    if (goal != BLSE_NO_ENTITY) return blse::move_npc(npc, goal, run != 0) ? 1 : 0;
    if (!position) return 0;
    const float p[3] = {position[0], position[1], position[2]};
    return blse::move_npc_to(npc, p, run != 0) ? 1 : 0;
}
int BLSE_CALL PluginManager::follow_npc(void* ctx, uint32_t npc, uint32_t leader) {
    HostCallScope host_call_("follow_npc");
    if (!session(ctx)) return 0;
    return blse::follow_npc(npc, leader) ? 1 : 0;
}
uint32_t BLSE_CALL PluginManager::npc_leader(void* ctx, uint32_t npc) {
    HostCallScope host_call_("npc_leader");
    if (!session(ctx)) return BLSE_NO_ENTITY;
    return blse::npc_leader(npc);
}
int BLSE_CALL PluginManager::npc_senses(void* ctx, uint32_t npc, float* values) {
    HostCallScope host_call_("npc_senses");
    if (!session(ctx) || !values) return 0;
    NpcSenses s;
    if (!blse::npc_senses(npc, s)) return 0;
    values[0] = s.sight;
    values[1] = s.fov;
    values[2] = s.vision;
    values[3] = s.hearing;
    values[4] = static_cast<float>(s.inspection);
    return 1;
}
int BLSE_CALL PluginManager::set_npc_sense(void* ctx, uint32_t npc, const char* sense, float value) {
    HostCallScope host_call_("set_npc_sense");
    if (!session(ctx) || !sense) return 0;
    return blse::set_npc_sense(npc, sense, value) ? 1 : 0;
}

namespace {
std::vector<std::string> strings_of(const char* const* items, size_t count) {
    std::vector<std::string> out;
    if (count > 4096) return out; // a garbage count (callers then fail: no items)
    for (size_t i = 0; items && i < count; ++i) out.push_back(items[i] ? items[i] : "");
    return out;
}
}
uint32_t BLSE_CALL PluginManager::spawn_entity(void* ctx, const char* cls, const float* origin, float yaw, const char* const* pairs, size_t pair_count) {
    HostCallScope host_call_("spawn_entity");
    if (!session(ctx) || !cls || !origin || pair_count > 256 || (pair_count && !pairs)) return BLSE_NO_ENTITY;
    try {
        KeyValuePairs kv;
        for (size_t i = 0; i < pair_count; ++i) kv.push_back({pairs[2 * i] ? pairs[2 * i] : "", pairs[2 * i + 1] ? pairs[2 * i + 1] : ""});
        const float p[3] = {origin[0], origin[1], origin[2]};
        std::string error;
        return blse::spawn_entity(cls, p, yaw, kv, error);
    } catch (...) { return BLSE_NO_ENTITY; }
}
int BLSE_CALL PluginManager::teleport_entity(void* ctx, uint32_t entity, const float* origin, const float* angles) {
    HostCallScope host_call_("teleport_entity");
    return session(ctx) && blse::teleport_entity(entity, origin, angles) ? 1 : 0;
}
int BLSE_CALL PluginManager::give_item(void* ctx, uint32_t owner, const char* cls) {
    HostCallScope host_call_("give_item");
    return session(ctx) && cls && blse::give_item(owner, cls) ? 1 : 0;
}
int BLSE_CALL PluginManager::remove_item(void* ctx, uint32_t owner, const char* cls, int count) {
    HostCallScope host_call_("remove_item");
    return session(ctx) && cls ? blse::remove_item(owner, cls, count) : 0;
}
int BLSE_CALL PluginManager::item_count(void* ctx, uint32_t owner, const char* cls) {
    HostCallScope host_call_("item_count");
    if (!session(ctx) || !cls) return -1;
    try { return blse::item_count(owner, cls); } catch (...) { return -1; }
}
int BLSE_CALL PluginManager::equip_item(void* ctx, uint32_t owner, const char* cls) {
    HostCallScope host_call_("equip_item");
    return session(ctx) && cls && blse::equip_item(owner, cls) ? 1 : 0;
}
int BLSE_CALL PluginManager::drop_item(void* ctx, uint32_t owner, const char* cls) {
    HostCallScope host_call_("drop_item");
    if (!session(ctx) || !cls) return 0;
    try { return blse::drop_item(owner, cls) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::move_item(void* ctx, uint32_t from, uint32_t to, const char* cls) {
    HostCallScope host_call_("move_item");
    return session(ctx) && cls && blse::move_item(from, to, cls) ? 1 : 0;
}
int BLSE_CALL PluginManager::menu_add_checkbox(void* ctx, const char* screen, const char* parent, const char* name, const char* text, int checked,
                                               int x, int y, int w, int h) {
    HostCallScope host_call_("menu_add_checkbox");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_add_checkbox(s->owner, screen, parent, name, text, checked != 0, x, y, w, h) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::menu_add_slider(void* ctx, const char* screen, const char* parent, const char* name, int minimum, int maximum, int value,
                                             int x, int y, int w, int h) {
    HostCallScope host_call_("menu_add_slider");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_add_slider(s->owner, screen, parent, name, minimum, maximum, value, x, y, w, h) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::menu_add_dropdown(void* ctx, const char* screen, const char* parent, const char* name, const char* const* items,
                                               size_t count, const char* selected, int x, int y, int w, int h) {
    HostCallScope host_call_("menu_add_dropdown");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_add_dropdown(s->owner, screen, parent, name, strings_of(items, count), selected, x, y, w, h) == MenuResult::ok ? 1 : 0; }
    catch (...) { return 0; }
}
int BLSE_CALL PluginManager::menu_add_progress(void* ctx, const char* screen, const char* parent, const char* name, float value, int x, int y, int w, int h) {
    HostCallScope host_call_("menu_add_progress");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_add_progress(s->owner, screen, parent, name, value, x, y, w, h) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::menu_add_list(void* ctx, const char* screen, const char* parent, const char* name, int x, int y, int w, int h) {
    HostCallScope host_call_("menu_add_list");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_add_list(s->owner, screen, parent, name, x, y, w, h) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::menu_list_add(void* ctx, const char* screen, const char* list, const char* row, const char* text, int height) {
    HostCallScope host_call_("menu_list_add");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_list_add(s->owner, screen, list, row, text, height) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::menu_list_clear(void* ctx, const char* screen, const char* list) {
    HostCallScope host_call_("menu_list_clear");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_list_clear(s->owner, screen, list) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::menu_value(void* ctx, const char* screen, const char* path, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("menu_value");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    if (!session(ctx) || refuse_world_menus()) return 0;
    try {
        std::string v;
        if (blse::menu_value(screen, path, v) != MenuResult::ok) return 0;
        copy_out(v, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::menu_set_value(void* ctx, const char* screen, const char* path, const char* value) {
    HostCallScope host_call_("menu_set_value");
    if (!session(ctx) || !value || refuse_world_menus()) return 0;
    try { return blse::menu_set_value(screen, path, value) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::menu_set_items(void* ctx, const char* screen, const char* path, const char* const* items, size_t count) {
    HostCallScope host_call_("menu_set_items");
    auto* s = session(ctx);
    if (!s) return 0;
    try { return blse::menu_set_items(s->owner, screen, path, strings_of(items, count)) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::menu_block(void* ctx, const char* screen, int blocked) {
    HostCallScope host_call_("menu_block");
    auto* s = session(ctx);
    return s && blse::menu_block(s->owner, screen, blocked != 0) ? 1 : 0;
}
int BLSE_CALL PluginManager::hud_in_menus(void* ctx, const char* id, int on) {
    HostCallScope host_call_("hud_in_menus");
    auto* s = session(ctx);
    return s && s->manager->hud_ && !refuse_world_hud() && s->manager->hud_->set_in_menus(s->owner, id, on != 0) ? 1 : 0;
}

// ---- appearance (b0.5.47)
namespace {
int names_out(const std::vector<std::string>& names, char* buffer, size_t capacity, size_t* size) {
    std::string text;
    for (const auto& n : names) { text += n; text += '\n'; }
    copy_out(text, buffer, capacity, size);
    return 1;
}
void clear_out(char* buffer, size_t capacity, size_t* size) {
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
}
}
int BLSE_CALL PluginManager::bone_transform(void* ctx, uint32_t entity, const char* bone, BLSE_BoneTransform* t) {
    HostCallScope host_call_("bone_transform");
    if (!session(ctx) || !t || !bone) return 0;
    try {
        BoneMod m;
        if (!blse::bone_transform(entity, bone, m)) return 0;
        for (int k = 0; k < 3; ++k) { t->scale[k] = m.scale[k]; t->offset[k] = m.offset[k]; t->angles[k] = m.angles[k]; }
        t->flags = m.options;
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::set_bone_transform(void* ctx, uint32_t entity, const char* bone, const BLSE_BoneTransform* t) {
    HostCallScope host_call_("set_bone_transform");
    if (!session(ctx) || !t || !bone) return 0;
    try {
        BoneMod m;
        for (int k = 0; k < 3; ++k) { m.scale[k] = t->scale[k]; m.offset[k] = t->offset[k]; m.angles[k] = t->angles[k]; }
        m.options = t->flags;
        return blse::set_bone_transform(entity, bone, m) ? 1 : 0;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::reset_bones(void* ctx, uint32_t entity, const char* bone) {
    HostCallScope host_call_("reset_bones");
    if (!session(ctx)) return 0;
    try { return blse::reset_bones(entity, bone) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::modified_bones(void* ctx, uint32_t entity, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("modified_bones");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        std::vector<std::string> names;
        return blse::modified_bones(entity, names) ? names_out(names, buffer, capacity, size) : 0;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::flex_names(void* ctx, uint32_t entity, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("flex_names");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        std::vector<std::string> names;
        return blse::flex_names(entity, names) ? names_out(names, buffer, capacity, size) : 0;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::flex_value(void* ctx, uint32_t entity, const char* name, float* value, float* minimum, float* maximum, int* held) {
    HostCallScope host_call_("flex_value");
    if (!session(ctx) || !name) return 0;
    try {
        float v = 0, lo = 0, hi = 0;
        bool h = false;
        if (!blse::flex_value(entity, name, v, &lo, &hi, &h)) return 0;
        if (value) *value = v;
        if (minimum) *minimum = lo;
        if (maximum) *maximum = hi;
        if (held) *held = h ? 1 : 0;
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::set_flex(void* ctx, uint32_t entity, const char* name, float value, unsigned flags) {
    HostCallScope host_call_("set_flex");
    if (!session(ctx) || !name) return 0;
    try { return blse::set_flex(entity, name, value, flags) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::release_flex(void* ctx, uint32_t entity, const char* name) {
    HostCallScope host_call_("release_flex");
    if (!session(ctx)) return 0;
    try { return blse::release_flex(entity, name) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::entity_skin(void* ctx, uint32_t entity, int* skin, int* count) {
    HostCallScope host_call_("entity_skin");
    if (!session(ctx) || !skin) return 0;
    int s = 0, c = 0;
    if (!blse::entity_skin(entity, s, &c)) return 0;
    *skin = s;
    if (count) *count = c;
    return 1;
}
int BLSE_CALL PluginManager::set_entity_skin(void* ctx, uint32_t entity, int skin, unsigned flags) {
    HostCallScope host_call_("set_entity_skin");
    if (!session(ctx)) return 0;
    try { return blse::set_entity_skin(entity, skin, flags) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::body_groups(void* ctx, uint32_t entity, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("body_groups");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        std::vector<BodyGroup> groups;
        if (!blse::body_groups(entity, groups)) return 0;
        std::string text;
        for (const auto& g : groups) text += g.name + '\t' + std::to_string(g.count) + '\t' + std::to_string(g.value) + '\n';
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::set_body_group(void* ctx, uint32_t entity, const char* group, int value, unsigned flags) {
    HostCallScope host_call_("set_body_group");
    if (!session(ctx) || !group) return 0;
    try { return blse::set_body_group(entity, group, value, flags) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::render_color(void* ctx, uint32_t entity, int* rgba, int* mode, int* fx) {
    HostCallScope host_call_("render_color");
    if (!session(ctx) || !rgba) return 0;
    int c[4], m = 0, f = 0;
    if (!blse::render_color(entity, c, &m, &f)) return 0;
    for (int k = 0; k < 4; ++k) rgba[k] = c[k];
    if (mode) *mode = m;
    if (fx) *fx = f;
    return 1;
}
int BLSE_CALL PluginManager::set_render_color(void* ctx, uint32_t entity, int r, int g, int b, int a, unsigned flags) {
    HostCallScope host_call_("set_render_color");
    if (!session(ctx)) return 0;
    try { return blse::set_render_color(entity, r, g, b, a, flags) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::set_entity_material(void* ctx, uint32_t entity, const char* original, const char* replacement, unsigned flags) {
    HostCallScope host_call_("set_entity_material");
    if (!session(ctx)) return 0;
    try {
        if (!replacement) return blse::remove_entity_material(entity, original) ? 1 : 0;
        return original && blse::set_entity_material(entity, original, replacement, flags) ? 1 : 0;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::model_materials(void* ctx, uint32_t entity, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("model_materials");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        std::vector<std::string> names;
        return blse::model_materials(entity, names) ? names_out(names, buffer, capacity, size) : 0;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::entity_materials(void* ctx, uint32_t entity, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("entity_materials");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        std::vector<std::pair<std::string, std::string>> swaps;
        if (!blse::entity_materials(entity, swaps)) return 0;
        std::string text;
        for (const auto& s : swaps) text += s.first + '\t' + s.second + '\n';
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
// Companions.
int BLSE_CALL PluginManager::set_companion(void* ctx, uint32_t npc, int on, const char* options) {
    HostCallScope host_call_("set_companion");
    if (!session(ctx)) return 0;
    try { return blse::set_companion(npc, on != 0, options) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::list_companions(void* ctx, int all_maps, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("list_companions");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        std::vector<CompanionInfo> found;
        if (!blse::list_companions(all_maps != 0, found)) return 0;
        std::string text;
        for (const auto& c : found)
            text += (c.handle == 0xFFFFFFFFu ? std::string() : std::to_string(c.handle)) + '\t' + c.map + '\t' + c.classname + '\t' + c.name + '\t' + c.options + '\n';
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::npc_conditions(void* ctx, uint32_t npc, int* ids, size_t capacity, size_t* count) {
    HostCallScope host_call_("npc_conditions");
    if (count) *count = 0;
    if (!session(ctx)) return 0;
    try {
        std::vector<int> found;
        if (!blse::npc_conditions(npc, found)) return 0;
        for (std::size_t i = 0; ids && i < found.size() && i < capacity; ++i) ids[i] = found[i];
        if (count) *count = found.size();
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::npc_weapon(void* ctx, uint32_t npc, char* classname, size_t capacity, size_t* size, int* clip) {
    HostCallScope host_call_("npc_weapon");
    clear_out(classname, capacity, size);
    if (clip) *clip = 0;
    if (!session(ctx)) return 0;
    try {
        std::string cls;
        int rounds = 0;
        if (!blse::npc_weapon(npc, cls, rounds)) return 0;
        copy_out(cls, classname, capacity, size);
        if (clip) *clip = rounds;
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_line(void* ctx, const char* id, float x0, float y0, float x1, float y1, uint32_t color, int width) {
    HostCallScope host_call_("hud_line");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_line(s->owner, id, x0, y0, x1, y1, color, width) == HudSet::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_polygon(void* ctx, const char* id, const float* xy, size_t count, uint32_t color, uint32_t border, int strip) {
    HostCallScope host_call_("hud_polygon");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud() || count > static_cast<size_t>(max_shape_points)) return 0;
    try { return s->manager->hud_->set_polygon(s->owner, id, xy, static_cast<int>(count), color, border, strip != 0) == HudSet::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_rotate(void* ctx, const char* id, float degrees) {
    HostCallScope host_call_("hud_rotate");
    auto* s = session(ctx);
    return s && s->manager->hud_ && !refuse_world_hud() && s->manager->hud_->set_rotation(s->owner, id, degrees) ? 1 : 0;
}
int BLSE_CALL PluginManager::hud_font(void* ctx, const char* id, const char* face, int weight, int flags) {
    HostCallScope host_call_("hud_font");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_font(s->owner, id, face, weight, flags) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::screen_size(void* ctx, int* width, int* height) {
    HostCallScope host_call_("screen_size");
    int w = 0, h = 0;
    const bool ok = session(ctx) && hud_overlay().screen_size(w, h);
    if (width) *width = ok ? w : 0;
    if (height) *height = ok ? h : 0;
    return ok ? 1 : 0;
}
int BLSE_CALL PluginManager::mod_info(void* ctx, const char* folder, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("mod_info");
    clear_out(buffer, capacity, size);
    if (!session(ctx) || !folder) return 0;
    try {
        std::vector<std::pair<std::string, std::string>> fields;
        if (!blse::mod_info(folder, fields)) return 0;
        std::string text;
        for (const auto& f : fields) text += f.first + '\t' + f.second + '\n';
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::block_companion_map(void* ctx, const char* map, int block) {
    HostCallScope host_call_("block_companion_map");
    if (!session(ctx)) return 0;
    try { return blse::block_companion_map(map, block != 0) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::set_render_mode(void* ctx, uint32_t entity, int mode, int fx, unsigned flags) {
    HostCallScope host_call_("set_render_mode");
    if (!session(ctx)) return 0;
    try { return blse::set_render_mode(entity, mode, fx, flags) ? 1 : 0; } catch (...) { return 0; }
}

// ---------------------------------------------------------------- mod folders (b0.5.48)
int BLSE_CALL PluginManager::provide_file(void* ctx, const char* path, const void* data, size_t size) {
    HostCallScope host_call_("provide_file");
    if (!session(ctx) || !path) return 0;
    try { return mod_provide_file(path, static_cast<const char*>(data), data ? size : 0) ? 1 : 0; } catch (...) { return 0; }
}
namespace {
void BLSE_CALL set_bytes(void* set_context, const char* data, size_t size) {
    auto* out = static_cast<std::pair<std::string, bool>*>(set_context);
    if (!out || (!data && size)) return;
    try { out->first.assign(data ? data : "", size); out->second = true; } catch (...) {}
}
}
bool PluginManager::run_text_filter(void* user, const char* name, std::string& data) {
    const auto* n = static_cast<const NativeTextFilter*>(user);
    if (n->session->crashed) return false;
    std::pair<std::string, bool> out;
    auto call = [&] { n->filter(n->user, name, data.data(), data.size(), set_bytes, &out); };
    const Checkpoint before = n->session->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) { n->session->manager->disable(*n->session, "its file or map filter", fault, before); return false; }
    if (!out.second) return false;
    data.swap(out.first);
    return true;
}
int BLSE_CALL PluginManager::add_file_filter(void* ctx, const char* path, BLSE_TextFilterFn filter, void* user) {
    HostCallScope host_call_("add_file_filter");
    auto* s = session(ctx);
    if (!s || !path || !filter) return 0;
    try {
        PluginManager& m = *s->manager;
        m.text_filters_.reserve(m.text_filters_.size() + 1);
        auto n = std::make_unique<NativeTextFilter>(NativeTextFilter{filter, user, s});
        if (!mod_add_file_filter(s->owner, path, run_text_filter, n.get())) return 0;
        m.text_filters_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::add_map_filter(void* ctx, BLSE_TextFilterFn filter, void* user) {
    HostCallScope host_call_("add_map_filter");
    auto* s = session(ctx);
    if (!s || !filter) return 0;
    try {
        PluginManager& m = *s->manager;
        m.text_filters_.reserve(m.text_filters_.size() + 1);
        auto n = std::make_unique<NativeTextFilter>(NativeTextFilter{filter, user, s});
        if (!mod_add_map_filter(s->owner, run_text_filter, n.get())) return 0;
        m.text_filters_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::list_mods(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("list_mods");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        std::string text;
        for (const auto& m : mod_list()) text += m.name + '\t' + m.dir_ansi + '\n';
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::mod_file_owner(void* ctx, const char* path, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("mod_file_owner");
    clear_out(buffer, capacity, size);
    if (!session(ctx) || !path) return 0;
    try {
        const std::string owner = blse::mod_file_owner(path);
        if (owner.empty()) return 0;
        copy_out(owner, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
// ---------------------------------------------------------------- conversations from mods
namespace {
int content_result(const std::string& plugin, BLSE_LogFn log, bool ok, const std::string& error, const char* what) {
    if (!ok && log) {
        const std::string line = "plugin " + plugin + ": " + what + ": " + error;
        log(line.c_str());
    }
    return ok ? 1 : 0;
}
}
int BLSE_CALL PluginManager::add_dialog(void* ctx, const char* name, const char* rows) {
    HostCallScope host_call_("add_dialog");
    auto* s = session(ctx);
    if (!s || !name || !rows) return 0;
    try {
        std::string e;
        const bool ok = dialog_content().define(s->owner, name, rows, e);
        return content_result(s->name, s->manager->log_, ok, e, "add_dialog");
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::extend_dialog(void* ctx, const char* file, const char* rows) {
    HostCallScope host_call_("extend_dialog");
    auto* s = session(ctx);
    if (!s || !file || !rows) return 0;
    try {
        std::string e;
        const bool ok = dialog_content().extend(s->owner, file, rows, e);
        return content_result(s->name, s->manager->log_, ok, e, "extend_dialog");
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::add_dialog_reply(void* ctx, const char* file, int npc_line, const char* row, int first) {
    HostCallScope host_call_("add_dialog_reply");
    auto* s = session(ctx);
    if (!s || !file || !row) return 0;
    try {
        std::string e;
        const bool ok = dialog_content().add_reply(s->owner, file, npc_line, row, first != 0, e);
        return content_result(s->name, s->manager->log_, ok, e, "add_dialog_reply");
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::set_keyvalue(void* ctx, uint32_t entity, const char* key, const char* value) {
    HostCallScope host_call_("set_keyvalue");
    if (!session(ctx) || !key || !value) return 0;
    try { return blse::set_keyvalue(entity, key, value) ? 1 : 0; } catch (...) { return 0; }
}

// ---------------------------------------------------------------- Animation (b0.5.49)
int BLSE_CALL PluginManager::list_sequences(void* ctx, uint32_t entity, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("list_sequences");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        std::vector<SequenceInfo> list;
        if (!blse::list_sequences(entity, list)) return 0;
        std::string text;
        char line[320];
        for (const auto& q : list) {
            sprintf_s(line, "%d\t%.127s\t%.127s\t%d\t%.3f\n", q.index, q.name.c_str(), q.activity_name.c_str(), (q.flags & 1) ? 1 : 0,
                      static_cast<double>(q.duration));
            text += line;
        }
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::lookup_sequence(void* ctx, uint32_t entity, const char* sequence) {
    HostCallScope host_call_("lookup_sequence");
    if (!session(ctx)) return -1;
    try { return blse::lookup_sequence(entity, sequence); } catch (...) { return -1; }
}
int BLSE_CALL PluginManager::play_animation(void* ctx, uint32_t entity, const char* sequence, float rate, unsigned flags) {
    HostCallScope host_call_("play_animation");
    if (!session(ctx) || (flags & ~(BLSE_ANIM_LOOP | BLSE_ANIM_STILL))) return 0;
    try { return blse::play_animation(entity, sequence, rate, flags) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::stop_animation(void* ctx, uint32_t entity) {
    HostCallScope host_call_("stop_animation");
    if (!session(ctx)) return 0;
    try { return blse::stop_animation(entity) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::animation_state(void* ctx, uint32_t entity, BLSE_Animation* out) {
    HostCallScope host_call_("animation_state");
    if (!session(ctx) || !out || out->struct_size < sizeof(BLSE_Animation)) return 0;
    try {
        AnimationState a;
        if (!blse::animation_state(entity, a)) return 0;
        BLSE_Animation r = {};
        r.struct_size = sizeof(BLSE_Animation);
        r.sequence = a.sequence;
        r.activity = a.activity;
        r.npc_activity = a.npc_activity;
        r.ideal_activity = a.ideal_activity;
        r.cycle = a.cycle;
        r.rate = a.rate;
        r.loops = a.loops ? 1 : 0;
        r.finished = a.finished ? 1 : 0;
        r.held = a.held ? 1 : 0;
        strncpy_s(r.name, a.name.c_str(), _TRUNCATE);
        strncpy_s(r.activity_name, a.activity_name.c_str(), _TRUNCATE);
        *out = r;
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::set_animation_rule(void* ctx, const char* who, const char* activity, const char* sequences) {
    HostCallScope host_call_("set_animation_rule");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return blse::set_animation_rule(s->owner, who, activity, sequences) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::add_animation_filter(void* ctx, BLSE_AnimationFilterFn filter, void* user) {
    HostCallScope host_call_("add_animation_filter");
    auto* s = session(ctx);
    if (!s || s->crashed || !filter) return 0;
    try {
        PluginManager& m = *s->manager;
        m.animation_filters_.reserve(m.animation_filters_.size() + 1);
        auto n = std::make_unique<NativeAnimationFilter>(NativeAnimationFilter{filter, user, s});
        if (!blse::add_animation_filter(s->owner, run_animation_filter, n.get())) return 0;
        m.animation_filters_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}
int PluginManager::run_animation_filter(void* user, uint32_t entity, int activity, int translated, int sequence) {
    const auto* n = static_cast<const NativeAnimationFilter*>(user);
    if (n->session->crashed) return sequence;
    int result = sequence;
    auto call = [&] { result = n->filter(n->user, entity, activity, translated, sequence); };
    const Checkpoint before = n->session->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) {
        n->session->manager->disable(*n->session, "its animation filter", fault, before);
        return sequence;
    }
    return result;
}
// ---------------------------------------------------------------- More animation choices (C18b), model animation events (C35)
int BLSE_CALL PluginManager::add_animation_filter_ex(void* ctx, BLSE_AnimationFilterExFn filter, void* user, unsigned kinds) {
    HostCallScope host_call_("add_animation_filter_ex");
    auto* s = session(ctx);
    if (!s || s->crashed || !filter || !kinds || (kinds & ~BLSE_ANIM_PICK_ALL)) return 0;
    try {
        PluginManager& m = *s->manager;
        m.animation_filters_ex_.reserve(m.animation_filters_ex_.size() + 1);
        auto n = std::make_unique<NativeAnimationFilterEx>(NativeAnimationFilterEx{filter, user, s});
        if (!blse::add_animation_filter_ex(s->owner, run_animation_filter_ex, n.get(), kinds)) return 0;
        m.animation_filters_ex_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}
int PluginManager::run_animation_filter_ex(void* user, uint32_t entity, int activity, int translated, int sequence, int kind) {
    const auto* n = static_cast<const NativeAnimationFilterEx*>(user);
    if (n->session->crashed) return sequence;
    int result = sequence;
    auto call = [&] { result = n->filter(n->user, entity, activity, translated, sequence, kind); };
    const Checkpoint before = n->session->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) {
        n->session->manager->disable(*n->session, "its animation filter", fault, before);
        return sequence;
    }
    return result;
}
int BLSE_CALL PluginManager::set_anim_event_rule(void* ctx, const char* who, int event, const char* action) {
    HostCallScope host_call_("set_anim_event_rule");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return blse::set_anim_event_rule(s->owner, who, event, action) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::add_anim_event_filter(void* ctx, BLSE_AnimEventFilterFn filter, void* user) {
    HostCallScope host_call_("add_anim_event_filter");
    auto* s = session(ctx);
    if (!s || s->crashed || !filter) return 0;
    try {
        PluginManager& m = *s->manager;
        m.anim_event_filters_.reserve(m.anim_event_filters_.size() + 1);
        auto n = std::make_unique<NativeAnimEventFilter>(NativeAnimEventFilter{filter, user, s});
        if (!blse::add_anim_event_filter(s->owner, run_anim_event_filter, n.get())) return 0;
        m.anim_event_filters_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}
// The plugin sees a BLSE_AnimEvent copy; its event number and options come back if it keeps the event.
bool PluginManager::run_anim_event_filter(void* user, uint32_t entity, AnimEventInfo& event) {
    const auto* n = static_cast<const NativeAnimEventFilter*>(user);
    if (n->session->crashed) return true;
    BLSE_AnimEvent e = {};
    e.struct_size = sizeof(BLSE_AnimEvent);
    e.event = event.event;
    e.cycle = event.cycle;
    e.sequence = event.sequence;
    e.layer = event.layer;
    std::memcpy(e.options, event.options, sizeof(e.options));
    int keep = 1;
    auto call = [&] { keep = n->filter(n->user, entity, &e); };
    const Checkpoint before = n->session->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) {
        n->session->manager->disable(*n->session, "its animation event filter", fault, before);
        return true;
    }
    if (!keep) return false;
    e.options[sizeof(e.options) - 1] = 0;
    event.event = e.event;
    std::memcpy(event.options, e.options, sizeof(event.options));
    return true;
}
int BLSE_CALL PluginManager::add_model_animations(void* ctx, const char* target, const char* anim, uint32_t flags) {
    HostCallScope host_call_("add_model_animations");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return blse::add_model_animations(s->owner, target, anim, flags, plugin_name(s->owner)); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::model_animations(void* ctx, const char* filter, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("model_animations");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        copy_out(model_anims_report(filter), buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::add_item_class(void* ctx, const char* classname, const char* template_class) {
    HostCallScope host_call_("add_item_class");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try {
        std::string why;
        const int r = blse::add_item_class(s->owner, classname, template_class, plugin_name(s->owner), &why);
        if (r == 0) plugin_log(("add_item_class refused: " + why).c_str()); // attributed to the calling plugin
        return r;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::list_item_classes(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("item_classes");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        copy_out(item_classes_report(), buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::add_outfit(void* ctx, const char* id, const char* fields) {
    HostCallScope host_call_("add_outfit");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try {
        std::string why;
        const int r = blse::register_outfit_text(s->owner, id, fields, plugin_name(s->owner), &why);
        if (r == 0) plugin_log(("add_outfit refused: " + why).c_str());
        return r;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::wear_outfit(void* ctx, const char* id) {
    HostCallScope host_call_("wear_outfit");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try {
        if (!id || !*id) {
            if (!blse::outfits_available()) return -1;
            blse::take_off_outfit();
            return 1;
        }
        std::string why;
        const int r = blse::wear_outfit(id, &why);
        if (r == 0) plugin_log(("wear_outfit refused: " + why).c_str());
        return r;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::worn_outfit(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("worn_outfit");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try { copy_out(blse::worn_outfit(), buffer, capacity, size); return 1; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::list_outfits(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("list_outfits");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try { copy_out(blse::outfits_report(), buffer, capacity, size); return 1; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::set_player_model(void* ctx, const char* model, unsigned options) {
    HostCallScope host_call_("set_player_model");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try {
        std::string why;
        const int r = blse::set_player_model(model, options, &why);
        if (r == 0) plugin_log(("set_player_model refused: " + why).c_str());
        return r;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::player_model(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("player_model");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try { copy_out(blse::player_model(), buffer, capacity, size); return 1; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::set_chargen_clan_rule(void* ctx, const char* clan, const char* replacement) {
    HostCallScope host_call_("set_chargen_clan_rule");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return blse::set_chargen_clan_rule(s->owner, clan, replacement) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::add_chargen_clan_filter(void* ctx, BLSE_ChargenClanFilterFn filter, void* user) {
    HostCallScope host_call_("add_chargen_clan_filter");
    auto* s = session(ctx);
    if (!s || s->crashed || !filter) return 0;
    try {
        PluginManager& m = *s->manager;
        m.clan_filters_.reserve(m.clan_filters_.size() + 1);
        auto n = std::make_unique<NativeClanFilter>(NativeClanFilter{filter, user, s});
        if (!blse::add_chargen_clan_filter(s->owner, run_clan_filter, n.get())) return 0;
        m.clan_filters_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::set_button_sound(void* ctx, const char* screen, const char* button, const char* kind, const char* file,
                                              float volume, int pitch) {
    HostCallScope host_call_("set_button_sound");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    return blse::set_button_sound(s->owner, screen, button, kind, file, volume, pitch) ? 1 : 0;
}
int BLSE_CALL PluginManager::clear_button_sounds(void* ctx) {
    HostCallScope host_call_("clear_button_sounds");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    blse::clear_button_sounds(s->owner);
    return 1;
}
int BLSE_CALL PluginManager::play_ui_sound(void* ctx, const char* file, float volume, int pitch) {
    HostCallScope host_call_("play_ui_sound");
    auto* s = session(ctx);
    if (!s) return 0;
    return blse::play_ui_sound(file, volume, pitch, s->owner) ? 1 : 0;
}
int PluginManager::run_clan_filter(void* user, int clan, const char* clan_name, int old_clan) {
    const auto* n = static_cast<const NativeClanFilter*>(user);
    if (n->session->crashed) return clan;
    BLSE_ChargenClan c = {clan, clan_name, old_clan, 0};
    auto call = [&] { n->filter(&c, n->user); };
    const Checkpoint before = n->session->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) {
        n->session->manager->disable(*n->session, "its clan filter", fault, before);
        return clan;
    }
    return c.block ? -1 : c.clan;
}
int BLSE_CALL PluginManager::activity_id(void* ctx, const char* name) {
    HostCallScope host_call_("activity_id");
    if (!session(ctx)) return -1;
    try { return blse::activity_id(name); } catch (...) { return -1; }
}
int BLSE_CALL PluginManager::activity_name(void* ctx, int activity, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("activity_name");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        const std::string name = blse::activity_name(activity);
        if (name.empty()) return 0;
        copy_out(name, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

// ---------------------------------------------------------------- drawing with Direct3D 9 (b0.5.49, C31)
int BLSE_CALL PluginManager::add_draw_callback(void* ctx, int when, BLSE_DrawFn callback, void* user) {
    HostCallScope host_call_("add_draw_callback");
    auto* s = session(ctx);
    if (!s || !callback || (when != BLSE_DRAW_BEFORE_OVERLAY && when != BLSE_DRAW_AFTER_OVERLAY)) return 0;
    try {
        PluginManager& m = *s->manager;
        for (const auto& d : m.draws_)
            if (d->session == s && d->when == when && d->callback == callback && d->user == user) return 0; // already added
        m.draws_.reserve(m.draws_.size() + 1);
        auto n = std::make_unique<NativeDraw>(NativeDraw{when, callback, user, s});
        if (!blse::add_draw_callback(s->owner, when, run_draw, n.get())) return 0;
        m.draws_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::remove_draw_callback(void* ctx, int when, BLSE_DrawFn callback, void* user) {
    HostCallScope host_call_("remove_draw_callback");
    auto* s = session(ctx);
    if (!s) return 0;
    auto& v = s->manager->draws_;
    for (auto it = v.begin(); it != v.end(); ++it) {
        const NativeDraw& d = **it;
        if (d.session != s || d.when != when || d.callback != callback || d.user != user) continue;
        blse::remove_draw_callback(s->owner, when, run_draw, it->get()); // skipped from now on, even mid-frame
        v.erase(it);
        return 1;
    }
    return 0;
}
void* BLSE_CALL PluginManager::d3d9_device(void* ctx) {
    HostCallScope host_call_("d3d9_device");
    if (!session(ctx)) return nullptr;
    try { return blse::d3d9_device(); } catch (...) { return nullptr; }
}
int BLSE_CALL PluginManager::add_device_callback(void* ctx, BLSE_DeviceEventFn callback, void* user) {
    HostCallScope host_call_("add_device_callback");
    auto* s = session(ctx);
    if (!s || !callback) return 0;
    try {
        PluginManager& m = *s->manager;
        for (const auto& d : m.device_listeners_)
            if (d->session == s && d->callback == callback && d->user == user) return 0;
        m.device_listeners_.reserve(m.device_listeners_.size() + 1);
        auto n = std::make_unique<NativeDeviceListener>(NativeDeviceListener{callback, user, s});
        if (!blse::add_device_callback(s->owner, run_device_event, n.get())) return 0;
        m.device_listeners_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}
void PluginManager::run_draw(void* user, const DrawFrame& frame) {
    // Copies first: the callback may remove itself, which frees the record.
    const auto* n = static_cast<const NativeDraw*>(user);
    Session* s = n->session;
    const BLSE_DrawFn callback = n->callback;
    void* const data = n->user;
    if (s->crashed) return;
    BLSE_DrawFrame f = {};
    f.struct_size = sizeof(BLSE_DrawFrame);
    f.when = frame.when;
    f.width = frame.width;
    f.height = frame.height;
    f.flags = frame.flags;
    f.overlay_alpha = frame.overlay_alpha;
    f.device = frame.device;
    f.frame = frame.frame;
    OwnerScope scope(s->owner);
    auto call = [&] { callback(&f, data); };
    const Checkpoint before = s->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) s->manager->disable(*s, "its draw callback", fault, before);
}
void PluginManager::run_device_event(void* user, int event, void* device) {
    const auto* n = static_cast<const NativeDeviceListener*>(user);
    Session* s = n->session;
    const BLSE_DeviceEventFn callback = n->callback;
    void* const data = n->user;
    if (s->crashed) return;
    OwnerScope scope(s->owner);
    auto call = [&] { callback(event, device, data); };
    const Checkpoint before = s->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) s->manager->disable(*s, event == BLSE_DEVICE_LOST ? "its device-lost callback" : "its device-reset callback", fault, before);
}

// ---------------------------------------------------------------- 3D scenes (phase 2a; scene_view.h)
namespace {
int scene_ok(SceneResult r) { return r == SceneResult::ok ? 1 : 0; }
}
int BLSE_CALL PluginManager::scene_set(void* ctx, const char* id, float x, float y, float w, float h) {
    HostCallScope host_call_("scene_set");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return scene_ok(blse::scene_set(s->owner, id, x, y, w, h)); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_camera(void* ctx, const char* id, const float* position, const float* angles) {
    HostCallScope host_call_("scene_camera");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return scene_ok(scene_store().set_camera(s->owner, id, position, angles)); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_projection(void* ctx, const char* id, float fov, float ortho, float znear, float zfar) {
    HostCallScope host_call_("scene_projection");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return scene_ok(scene_store().set_projection(s->owner, id, fov, ortho, znear, zfar)); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_light(void* ctx, const char* id, int n, const float* position, uint32_t color, float range, float intensity) {
    HostCallScope host_call_("scene_light");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return scene_ok(scene_store().set_light(s->owner, id, n, position, color, range, intensity)); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_color(void* ctx, const char* id, int what, uint32_t color) {
    HostCallScope host_call_("scene_color");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try {
        SceneStore& store = scene_store();
        switch (what) {
        case BLSE_SCENE_AMBIENT: return scene_ok(store.set_ambient(s->owner, id, color));
        case BLSE_SCENE_CLEAR: return scene_ok(store.set_clear(s->owner, id, true, color));
        case BLSE_SCENE_CLEAR_OFF: return scene_ok(store.set_clear(s->owner, id, false, color));
        case BLSE_SCENE_TINT: return scene_ok(store.set_tint(s->owner, id, color));
        default: return 0;
        }
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_model(void* ctx, const char* id, const char* object, const char* model, const float* origin, const float* angles,
                                         float scale) {
    HostCallScope host_call_("scene_model");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try {
        const SceneObject* existing = scene_store().object(s->owner, id, object);
        if (!(scale > 0)) scale = existing ? existing->scale : 1.0f;
        return scene_ok(blse::scene_model(s->owner, id, object, model, origin, angles, scale));
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_animate(void* ctx, const char* id, const char* object, const char* sequence, float rate, float cycle, int mode) {
    HostCallScope host_call_("scene_animate");
    auto* s = session(ctx);
    if (!s || s->crashed || mode < BLSE_SCENE_MODEL || mode > BLSE_SCENE_HOLD) return 0;
    try { return scene_ok(blse::scene_animate(s->owner, id, object, sequence, rate, cycle, static_cast<SceneLoop>(mode))); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_cycle(void* ctx, const char* id, const char* object, float cycle) {
    HostCallScope host_call_("scene_cycle");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return scene_ok(scene_store().set_cycle(s->owner, id, object, cycle)); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_state(void* ctx, const char* id, const char* object, BLSE_SceneState* out) {
    HostCallScope host_call_("scene_state");
    auto* s = session(ctx);
    if (!s || s->crashed || !out || out->struct_size < sizeof(BLSE_SceneState)) return 0;
    try {
        float cycle = 0;
        int sequence = 0;
        bool finished = false;
        std::string name;
        if (blse::scene_object_state(s->owner, id, object, cycle, sequence, name, finished) != SceneResult::ok) return 0;
        const SceneObject* o = scene_store().object(s->owner, id, object);
        if (!o) return 0;
        const uint32_t size = out->struct_size;
        std::memset(out, 0, sizeof(BLSE_SceneState));
        out->struct_size = size;
        out->sequence = sequence;
        out->cycle = cycle;
        out->rate = o->rate;
        out->mode = static_cast<int>(o->loop);
        out->finished = finished ? 1 : 0;
        out->skin = o->skin;
        out->body = o->body;
        out->scale = o->scale;
        out->visible = o->visible ? 1 : 0;
        out->loaded = o->native ? 1 : 0;
        strncpy_s(out->name, name.c_str(), _TRUNCATE);
        strncpy_s(out->model, o->model.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_skin(void* ctx, const char* id, const char* object, int skin, int body) {
    HostCallScope host_call_("scene_skin");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return scene_ok(blse::scene_skin(s->owner, id, object, skin, body)); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_body_group(void* ctx, const char* id, const char* object, const char* group, int value) {
    HostCallScope host_call_("scene_body_group");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return scene_ok(blse::scene_body_group(s->owner, id, object, group, value)); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_visible(void* ctx, const char* id, const char* object, int visible) {
    HostCallScope host_call_("scene_visible");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return scene_ok(scene_store().set_visible(s->owner, id, object, visible != 0)); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_remove(void* ctx, const char* id, const char* object) {
    HostCallScope host_call_("scene_remove");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return scene_ok(blse::scene_remove(s->owner, id, object)); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_sequences(void* ctx, const char* model, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("scene_sequences");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        std::vector<SceneSequence> list;
        if (blse::scene_sequences(model, list) != SceneResult::ok) return 0;
        std::string text;
        char line[200];
        for (const auto& q : list) {
            sprintf_s(line, "%d\t%.127s\t%.3f\t%d\n", q.index, q.name.c_str(), static_cast<double>(q.duration), q.loops ? 1 : 0);
            text += line;
        }
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_available(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("scene_available");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        const char* reason = "";
        const bool ok = scenes_available(&reason);
        copy_out(reason ? reason : "", buffer, capacity, size);
        return ok ? 1 : 0;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_world_light(void* ctx, const char* id, int source, uint32_t entity, const float* point, float mix, float scale,
                                               float rate, int turn) {
    HostCallScope host_call_("scene_world_light");
    auto* s = session(ctx);
    if (!s || s->crashed || source < BLSE_SCENE_WORLD_OFF || source > BLSE_SCENE_WORLD_POINT || (turn != BLSE_SCENE_TURN_VIEW && turn != BLSE_SCENE_TURN_WORLD))
        return 0;
    try {
        return scene_ok(scene_store().set_world_light(s->owner, id, static_cast<SceneWorldSource>(source), entity, point, mix, scale, rate,
                                                      static_cast<SceneWorldTurn>(turn)));
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::scene_world_light_state(void* ctx, const char* id, BLSE_SceneWorldLightState* out) {
    HostCallScope host_call_("scene_world_light_state");
    auto* s = session(ctx);
    if (!s || s->crashed || !out || out->struct_size < sizeof(BLSE_SceneWorldLightState)) return 0;
    try {
        const Scene* scene = scene_store().find(s->owner, id);
        if (!scene) return 0;
        const SceneWorldLight& w = scene->world;
        const uint32_t size = out->struct_size;
        std::memset(out, 0, sizeof(BLSE_SceneWorldLightState));
        out->struct_size = size;
        out->source = static_cast<int>(w.source);
        out->entity = w.entity;
        out->mix = w.mix; out->scale = w.scale; out->rate = w.rate;
        out->turn = static_cast<int>(w.turn);
        out->active = w.source != SceneWorldSource::off && w.active ? 1 : 0;
        std::memcpy(out->cube, w.shown_set ? w.shown : w.cube, sizeof(out->cube));
        out->lights = out->active ? w.light_count : 0;
        out->brightness = out->active ? world_brightness(w.shown_set ? w.shown : w.cube, w.lights, w.light_count) : 0.0f;
        std::memcpy(out->point, w.where, sizeof(out->point));
        const char* status = w.source == SceneWorldSource::off ? "off" : w.status.c_str();
        const char* why = nullptr;
        if (w.source != SceneWorldSource::off && !scene_world_light_available(&why) && why && *why) status = why;
        strncpy_s(out->status, status, _TRUNCATE);
        return 1;
    } catch (...) { return 0; }
}

// ---------------------------------------------------------------- particle effects (fx.h, fx_screen.h)
namespace {
bool fx_place_of(const BLSE_FxPlace* in, FxPlace& out) {
    if (!in || in->struct_size < sizeof(BLSE_FxPlace)) return false;
    if (in->kind < BLSE_FX_WORLD || in->kind > BLSE_FX_SCREEN || in->attach < BLSE_FX_ORIGIN || in->attach > BLSE_FX_TREE_COLORS ||
        in->screen < BLSE_FX_CENTER || in->screen > BLSE_FX_RANDOM)
        return false;
    out.kind = static_cast<FxPlaceKind>(in->kind);
    for (int i = 0; i < 3; ++i) { out.position[i] = in->position[i]; out.angles[i] = in->angles[i]; }
    out.entity = in->entity;
    out.attach = static_cast<FxAttach>(in->attach);
    out.name = in->name ? in->name : "";
    out.screen = static_cast<FxScreen>(in->screen);
    return true;
}
bool fx_options_of(const BLSE_FxOptions* in, FxOptions& out) {
    if (!in) return true;
    if (in->struct_size < sizeof(BLSE_FxOptions)) return false;
    out.rate_set = (in->set & BLSE_FX_SET_RATE) != 0;
    out.size_set = (in->set & BLSE_FX_SET_SIZE) != 0;
    out.alpha_set = (in->set & BLSE_FX_SET_ALPHA) != 0;
    out.color_set = (in->set & BLSE_FX_SET_COLOR) != 0;
    if (out.rate_set) out.rate = in->rate;
    if (out.size_set) out.size = in->size;
    if (out.alpha_set) out.alpha = in->alpha;
    if (out.color_set) out.rgb = in->rgb;
    out.third_person = in->third_person != 0;
    out.life = in->life;
    out.until_death = in->until_death != 0;
    return valid_fx_options(out);
}
int fx_ok(FxResult r, const char* fn, const char* id) {
    if (r == FxResult::ok) return 1;
    log::writef("fx: %s('%s'): %s", fn, id ? id : "", describe(r));
    return 0;
}
}
int BLSE_CALL PluginManager::fx_start(void* ctx, const char* id, const char* definition, const BLSE_FxPlace* place, const BLSE_FxOptions* options) {
    HostCallScope host_call_("fx_start");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try {
        FxPlace p;
        FxOptions o;
        if (!fx_place_of(place, p) || !fx_options_of(options, o)) return 0;
        return fx_ok(blse::fx_start(s->owner, id, definition, p, o), "fx_start", id);
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::fx_move(void* ctx, const char* id, const BLSE_FxPlace* place) {
    HostCallScope host_call_("fx_move");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try {
        FxPlace p;
        if (!fx_place_of(place, p)) return 0;
        return fx_ok(blse::fx_move(s->owner, id, p), "fx_move", id);
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::fx_options(void* ctx, const char* id, const BLSE_FxOptions* options) {
    HostCallScope host_call_("fx_options");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try {
        FxOptions o;
        if (!fx_options_of(options, o)) return 0;
        return fx_ok(blse::fx_set_options(s->owner, id, o), "fx_options", id);
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::fx_stop(void* ctx, const char* id, int now) {
    HostCallScope host_call_("fx_stop");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return blse::fx_stop(s->owner, id, now != 0) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::fx_list(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("fx_list");
    clear_out(buffer, capacity, size);
    auto* s = session(ctx);
    if (!s) return 0;
    try {
        std::string text;
        for (const auto& id : blse::fx_list(s->owner)) { text += id; text += '\n'; }
        for (const auto& id : screen_overlay_ids(s->owner)) { text += "overlay:"; text += id; text += '\n'; }
        copy_out(text, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::precache_particle(void* ctx, const char* definition) {
    HostCallScope host_call_("precache_particle");
    if (!session(ctx)) return 0;
    try { return fx_ok(fx_precache(definition), "precache_particle", definition); } catch (...) { return 0; }
}
uint32_t BLSE_CALL PluginManager::view_model(void* ctx, int index) {
    HostCallScope host_call_("view_model");
    if (!session(ctx)) return 0;
    try { return fx_view_model(index); } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::screen_effect(void* ctx, const char* id, const char* material, float alpha, float blur, float expand, uint32_t rgb, int frame,
                                           int order) {
    HostCallScope host_call_("screen_effect");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try {
        const OverlayResult r = screen_overlay_set(s->owner, id, material, alpha, blur, expand, rgb, frame, order);
        if (r != OverlayResult::ok) log::writef("fx: screen_effect('%s'): %s", id ? id : "", describe(r));
        return r == OverlayResult::ok ? 1 : 0;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::screen_effect_alpha(void* ctx, const char* id, float alpha) {
    HostCallScope host_call_("screen_effect_alpha");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return screen_overlay_alpha(s->owner, id, alpha) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::fx_available(void* ctx, int kind, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("fx_available");
    clear_out(buffer, capacity, size);
    if (!session(ctx)) return 0;
    try {
        const char* reason = "";
        bool ok = false;
        if (kind == BLSE_FX_OVERLAY) ok = screen_overlays_available(&reason);
        else if (kind >= BLSE_FX_WORLD && kind <= BLSE_FX_SCREEN) ok = blse::fx_available(static_cast<FxPlaceKind>(kind), &reason);
        else reason = "unknown kind";
        copy_out(reason ? reason : "", buffer, capacity, size);
        return ok ? 1 : 0;
    } catch (...) { return 0; }
}

// Skill attempts (0.7)
namespace {
void copy_field(char* out, std::size_t capacity, const std::string& text) {
    std::size_t n = text.size() < capacity - 1 ? text.size() : capacity - 1;
    std::memcpy(out, text.data(), n);
    out[n] = 0;
}
std::string skill_owner_name(Owner owner) {
    const char* n = PluginManager::plugin_name(owner);
    return n ? n : "";
}
}

int BLSE_CALL PluginManager::take_skill_attempts(void* ctx, const char* classes) {
    HostCallScope host_call_("take_skill_attempts");
    auto* s = session(ctx);
    if (!s) return 0;
    try {
        set_skill_owner_namer(skill_owner_name);
        std::string why;
        if (blse::take_skill_attempts(s->owner, split_class_list(classes), &why)) return 1;
        if (why == "not available for this game build") return -1;
        plugin_log(("take_skill_attempts refused: " + why).c_str());
    } catch (...) {}
    return 0;
}

int BLSE_CALL PluginManager::skill_info(void* ctx, uint32_t entity, BLSE_SkillInfo* out) {
    HostCallScope host_call_("skill_info");
    if (!session(ctx) || !out) return 0;
    if (!skill_attempts_available()) return -1;
    std::memset(out, 0, sizeof(*out));
    try {
        SkillInfo i;
        if (!blse::skill_info(entity, i)) return 0;
        out->handle = i.handle;
        out->difficulty = i.difficulty;
        out->skill = i.skill;
        out->roll = i.roll;
        out->attempts = i.attempts;
        out->locked = i.locked;
        out->requires_key = i.requires_key;
        out->has_key = i.has_key;
        out->active = i.active;
        out->taken = i.taken;
        copy_field(out->classname, sizeof(out->classname), i.classname);
        copy_field(out->name, sizeof(out->name), i.name);
        copy_field(out->model, sizeof(out->model), i.model);
        copy_field(out->key, sizeof(out->key), i.key);
        copy_field(out->taken_by, sizeof(out->taken_by), i.taken_by);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::skill_result(void* ctx, uint32_t entity, const char* result) {
    HostCallScope host_call_("skill_result");
    if (!session(ctx)) return 0;
    if (!skill_attempts_available()) return -1;
    try {
        std::string why;
        if (blse::skill_result(entity, result, &why)) return 1;
        plugin_log(("skill_result refused: " + why).c_str());
    } catch (...) {}
    return 0;
}

int BLSE_CALL PluginManager::hud_cursor_pointer(void* ctx, int shown) {
    HostCallScope host_call_("hud_cursor_pointer");
    auto* s = session(ctx);
    if (!s || refuse_world_hud()) return 0;
    return set_cursor_pointer(s->owner, shown != 0) ? 1 : 0;
}

int BLSE_CALL PluginManager::time_scale(void* ctx, float scale) {
    HostCallScope host_call_("time_scale");
    auto* s = session(ctx);
    if (!s) return 0;
    try {
        std::string why;
        if (set_time_scale(s->owner, scale, &why)) return 1;
        plugin_log(("time_scale refused: " + why).c_str());
    } catch (...) {}
    return 0;
}

float BLSE_CALL PluginManager::time_scale_current(void* ctx) {
    HostCallScope host_call_("time_scale_current");
    if (!session(ctx)) return 1.0f;
    try { return blse::time_scale_current(); } catch (...) { return 1.0f; }
}

// ---------------------------------------------------------------- camera hold in first person, the game's HUD (0.7)
int BLSE_CALL PluginManager::camera_override_ex(void* ctx, const float* origin, const float* angles, int flags) {
    HostCallScope host_call_("camera_override_ex");
    auto* s = session(ctx);
    if (!s || (flags & ~BLSE_CAMERA_KEEP_MODE)) return 0;
    if (!origin && !angles) { clear_camera_view_of(s->owner); return 1; } // only its own
    try { return set_camera_view(s->owner, origin, angles, (flags & BLSE_CAMERA_KEEP_MODE) != 0) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::camera_shift(void* ctx, const float* move, const float* turn, const float* hands_move, const float* hands_turn) {
    HostCallScope host_call_("camera_shift");
    auto* s = session(ctx);
    if (!s || s->crashed) return 0;
    try { return set_camera_shift(s->owner, move, turn, hands_move, hands_turn) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::player_motion(void* ctx, BLSE_PlayerMotion* motion, size_t size) {
    HostCallScope host_call_("player_motion");
    if (!session(ctx) || !motion || size < sizeof(BLSE_PlayerMotion)) return 0;
    blse::PlayerMotion m{};
    if (!blse::player_motion(m)) { *motion = BLSE_PlayerMotion{}; return 0; }
    for (int i = 0; i < 3; ++i) motion->velocity[i] = m.velocity[i];
    motion->frame_time = m.frame_time;
    motion->flags = m.flags;
    return 1;
}

int BLSE_CALL PluginManager::hide_game_hud(void* ctx, int hide) {
    HostCallScope host_call_("hide_game_hud");
    auto* s = session(ctx);
    if (!s) return 0;
    try {
        std::string why;
        if (set_game_hud_hidden(s->owner, hide != 0, &why)) return 1;
        plugin_log(("hide_game_hud refused: " + why).c_str());
    } catch (...) {}
    return 0;
}

int BLSE_CALL PluginManager::game_hud_hidden(void* ctx) {
    HostCallScope host_call_("game_hud_hidden");
    if (!session(ctx)) return 0;
    return blse::game_hud_hidden() ? 1 : 0;
}

int BLSE_CALL PluginManager::hide_game_hud_parts(void* ctx, int parts) {
    HostCallScope host_call_("hide_game_hud_parts");
    auto* s = session(ctx);
    if (!s) return 0;
    try {
        const int request = game_hud_parts_request(parts);
        if (parts != 0 && !request) { plugin_log("hide_game_hud_parts refused: the mask names no known HUD part"); return 0; }
        std::string why;
        if (set_game_hud_request(s->owner, request, &why)) return 1;
        plugin_log(("hide_game_hud_parts refused: " + why).c_str());
    } catch (...) {}
    return 0;
}

// 0.8: the game's weapon selection list and the selected Discipline (weapon_select.cpp)
int BLSE_CALL PluginManager::weapon_selection(void* ctx, BLSE_WeaponSelection* out) {
    HostCallScope host_call_("weapon_selection");
    auto* s = session(ctx);
    if (!s || !out || out->struct_size < sizeof(BLSE_WeaponSelection) || !s->manager->on_thread() || refuse_world_hud()) return 0;
    try { return read_weapon_selection(*out) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::selected_discipline(void* ctx, char* name, size_t capacity, int* level) {
    HostCallScope host_call_("selected_discipline");
    auto* s = session(ctx);
    if (!s || !name || !capacity || !s->manager->on_thread() || refuse_world_hud()) return 0;
    int lv = 0;
    bool ok = false;
    try { ok = read_selected_discipline(name, capacity, lv); } catch (...) {}
    if (level) *level = ok ? lv : 0;
    return ok ? 1 : 0;
}

int BLSE_CALL PluginManager::player_stealth(void* ctx, int* level, int* meter, int* crouched) {
    HostCallScope host_call_("player_stealth");
    auto* s = session(ctx);
    if (level) *level = 0;
    if (meter) *meter = 0;
    if (crouched) *crouched = 0;
    if (!s || !s->manager->on_thread()) return 0;
    int v = -1, c = -1;
    try { v = blse::player_stealth(); c = blse::player_crouched(); } catch (...) { return 0; }
    if (v < 0 || c < 0) return 0;
    if (level) *level = v >> 8;
    if (meter) *meter = v & 0xFF;
    if (crouched) *crouched = c;
    return 1;
}

// 0.8: the game's dialogue box (dialog_hud.cpp)
int BLSE_CALL PluginManager::dialog_state(void* ctx, BLSE_DialogState* out) {
    HostCallScope host_call_("dialog_state");
    auto* s = session(ctx);
    if (!s || !out || out->struct_size < sizeof(BLSE_DialogState) || !s->manager->on_thread() || refuse_world_hud()) return 0;
    try { return read_dialog_state(*out) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_backdrop(void* ctx, const char* screen, const char* image) {
    HostCallScope host_call_("menu_backdrop");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try {
        std::string why;
        if (set_menu_backdrop(s->owner, screen, image, &why)) return 1;
        plugin_log(("menu_backdrop refused: " + why).c_str());
    } catch (...) {}
    return 0;
}

int BLSE_CALL PluginManager::menu_hover(void* ctx, const char* screen, const char* path, int entered) {
    HostCallScope host_call_("menu_hover");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_menus()) return 0;
    try { return blse::menu_hover(screen, path, entered != 0) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::loading_progress(void* ctx) {
    HostCallScope host_call_("loading_progress");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_hud()) return -1;
    try { return blse::loading_progress(); } catch (...) { return -1; }
}

int BLSE_CALL PluginManager::dialog_pick(void* ctx, int index) {
    HostCallScope host_call_("dialog_pick");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_hud()) return 0;
    try { return pick_dialog_reply(index) ? 1 : 0; } catch (...) { return 0; }
}

// ---------------------------------------------------------------- In-game computer terminals (0.8; terminal.cpp)
int BLSE_CALL PluginManager::terminal_state(void* ctx, BLSE_TerminalState* out) {
    HostCallScope host_call_("terminal_state");
    auto* s = session(ctx);
    if (!s || !out || out->struct_size < sizeof(BLSE_TerminalState) || !s->manager->on_thread() || refuse_world_hud()) return 0;
    try { return read_terminal_state(*out) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::terminal_set_input(void* ctx, const char* text, int caret) {
    HostCallScope host_call_("terminal_set_input");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_hud()) return 0;
    try { return set_terminal_input(text, caret) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::terminal_screen(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("terminal_screen");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_hud()) return 0;
    try {
        std::vector<std::string> lines;
        if (!read_terminal_screen(lines)) return 0;
        std::string all;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (i) all.push_back('\n');
            all += lines[i];
        }
        copy_out(all, buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::terminal_commands(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("terminal_commands");
    if (size) *size = 0;
    if (buffer && capacity) buffer[0] = 0;
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try {
        std::vector<TerminalCommand> cmds;
        if (!read_terminal_commands(cmds)) return 0;
        copy_out(terminal_format_commands(cmds), buffer, capacity, size);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::terminal_block_key(void* ctx, const char* key, int blocked) {
    HostCallScope host_call_("terminal_block_key");
    auto* s = session(ctx);
    if (!s || refuse_world_input()) return 0;
    const int k = key ? key_from_name(key) : -1;
    if (k < 0 || (!input_available() && !input_pending())) return 0;
    try { terminal_key_blocks().set(s->owner, k, blocked != 0); } catch (...) { return 0; }
    return 1;
}

int BLSE_CALL PluginManager::menu_set_alignment(void* ctx, const char* screen, const char* path, int align) {
    HostCallScope host_call_("menu_set_alignment");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try { return blse::menu_set_alignment(s->owner, screen, path, align) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::subtitle_state(void* ctx, BLSE_SubtitleState* out) {
    HostCallScope host_call_("subtitle_state");
    auto* s = session(ctx);
    if (!s || !out || !s->manager->on_thread() || refuse_world_input()) return 0;
    try { return read_subtitle_state(*out) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_set_model_center_x(void* ctx, const char* screen, const char* path, float center_x_norm) {
    HostCallScope host_call_("menu_set_model_center_x");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try { return blse::menu_set_model_center_x(s->owner, screen, path, center_x_norm) == MenuResult::ok ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::transition_defer(void* ctx, int enabled) {
    HostCallScope host_call_("transition_defer");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try { blse::transition_defer_set(s->owner, enabled != 0); return 1; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::transition_commit(void* ctx) {
    HostCallScope host_call_("transition_commit");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try { return blse::transition_commit() ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::game_hud_suppressed(void* ctx) {
    HostCallScope host_call_("game_hud_suppressed");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try { return blse::game_hud_suppressed(); } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::chargen_can_accept(void* ctx) {
    HostCallScope host_call_("chargen_can_accept");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try { return blse::chargen_can_accept() ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_input_flags(void* ctx) {
    HostCallScope host_call_("menu_input_flags");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try { return blse::menu_input_flags(); } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::hud_cursor_image(void* ctx, const char* path) {
    HostCallScope host_call_("hud_cursor_image");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_input()) return 0;
    try { return blse::set_cursor_image(s->owner, path) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::player_name(void* ctx, char* buffer, size_t capacity, size_t* size) {
    HostCallScope host_call_("player_name");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try {
        const std::string name = game_text_utf8(blse::player_character_name());
        if (name.empty()) {
            if (size) *size = 0;
            if (buffer && capacity) buffer[0] = '\0';
            return 0;
        }
        if (size) *size = name.size();
        copy_utf8(name, buffer, capacity);
        return 1;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::sign_state(void* ctx, BLSE_SignState* out) {
    HostCallScope host_call_("sign_state");
    auto* s = session(ctx);
    if (!s || !out || !s->manager->on_thread() || refuse_world_input()) return 0;
    try { return read_sign_state(*out) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::barter_state(void* ctx, BLSE_BarterState* out) {
    HostCallScope host_call_("barter_state");
    auto* s = session(ctx);
    if (!s || !out || !s->manager->on_thread() || refuse_world_input()) return 0;
    try { return read_barter_state(*out) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::barter_action(void* ctx, int action, int entity_index) {
    HostCallScope host_call_("barter_action");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_input()) return 0;
    try { return run_barter_action(action, entity_index) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::player_trait(void* ctx, const char* trait, int rank, BLSE_PlayerTrait* out) {
    HostCallScope host_call_("player_trait");
    auto* s = session(ctx);
    if (!s || !out || !s->manager->on_thread()) return 0; // in the split both processes have an answer
    try { return read_player_trait(trait, rank, *out) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::discipline_list(void* ctx, BLSE_DisciplineList* out) {
    HostCallScope host_call_("discipline_list");
    auto* s = session(ctx);
    if (!s || !out || !s->manager->on_thread() || out->struct_size < sizeof(BLSE_DisciplineList)) return 0;
    try { return read_discipline_list(*out) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hide_discipline_list(void* ctx, int hide) {
    HostCallScope host_call_("hide_discipline_list");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try { return set_discipline_list_hidden(s->owner, hide != 0) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::camera_turn(void* ctx, float delta_yaw, float delta_pitch) {
    HostCallScope host_call_("camera_turn");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_input()) return 0;
    try { return blse::camera_turn(delta_yaw, delta_pitch) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_live_state(void* ctx, BLSE_HudLiveState* out) {
    HostCallScope host_call_("hud_live_state");
    auto* s = session(ctx);
    if (!s || !out || !s->manager->on_thread() || refuse_world_input()) return 0;
    try { return read_hud_live_state(*out) ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::fx_prop_highlight(void* ctx, const BLSE_PropHighlight* options) {
    HostCallScope host_call_("fx_prop_highlight");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_input()) return 0;
    try {
        if (!options) {
            fx_prop_highlight_remove_owner(s->owner);
            return 1;
        }
        if (options->struct_size < offsetof(BLSE_PropHighlight, flags)) return 0;
        const std::uint32_t flags = (options->struct_size >= offsetof(BLSE_PropHighlight, flags) + sizeof(options->flags)) ? options->flags : 0u;
        const float pickup_int = (options->struct_size >= offsetof(BLSE_PropHighlight, pickup_intensity) + sizeof(options->pickup_intensity)) ? options->pickup_intensity : -1.0f;
        const std::uint32_t lock_rgb = (options->struct_size >= offsetof(BLSE_PropHighlight, lock_rgb) + sizeof(options->lock_rgb)) ? options->lock_rgb : 0u;
        return fx_prop_highlight_set(s->owner, options->intensity, options->loot_rgb, options->grab_rgb, options->material, flags, pickup_int, lock_rgb) ? 1 : 0;
    } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::menu_block_key(void* ctx, const char* key, int blocked) {
    HostCallScope host_call_("menu_block_key");
    auto* s = session(ctx);
    if (!s || refuse_world_input()) return 0;
    const int k = key ? key_from_name(key) : -1;
    if (k < 0 || (!input_available() && !input_pending())) return 0;
    try { menu_key_blocks().set(s->owner, k, blocked != 0); } catch (...) { return 0; }
    return 1;
}

int BLSE_CALL PluginManager::close_sign(void* ctx) {
    HostCallScope host_call_("close_sign");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_input()) return 0;
    try { return blse::close_sign() ? 1 : 0; } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::set_inventory_cap(void* ctx, int slots_per_section) {
    HostCallScope host_call_("set_inventory_cap");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread()) return 0;
    try { return blse::set_inventory_cap(slots_per_section); } catch (...) { return 0; }
}

int BLSE_CALL PluginManager::music_while_paused(void* ctx, int on) {
    HostCallScope host_call_("music_while_paused");
    auto* s = session(ctx);
    if (!s || !s->manager->on_thread() || refuse_world_input()) return 0;
    try { return blse::music_while_paused(s->owner, on != 0) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::weapon_ammo(void* ctx, const char* classname, BLSE_WeaponAmmo* out) {
    HostCallScope host_call_("weapon_ammo");
    auto* s = session(ctx);
    if (!s || !out || out->struct_size < sizeof(BLSE_WeaponAmmo) || !s->manager->on_thread() || refuse_world_input()) return 0;
    try { return read_weapon_ammo(classname, *out) ? 1 : 0; } catch (...) { return 0; }
}
// ---------------------------------------------------------------- Memory Expansion's process split (split_link.cpp)
int BLSE_CALL PluginManager::split_role(void* ctx) {
    HostCallScope host_call_("split_role");
    if (!session(ctx)) return 0;
    return blse::split_role();
}

int BLSE_CALL PluginManager::split_linked(void* ctx) {
    HostCallScope host_call_("split_linked");
    if (!session(ctx)) return 0;
    return blse::split_linked() ? 1 : 0;
}

int BLSE_CALL PluginManager::split_send(void* ctx, const char* topic, const void* payload, size_t size) {
    HostCallScope host_call_("split_send");
    if (!session(ctx) || !topic || reserved_topic(topic) || (size && !payload)) return 0;
    return blse::split_send(topic, payload, size) ? 1 : 0;
}

// ---------------------------------------------------------------- client-side bone callbacks (0.7.1; appearance.cpp)
int BLSE_CALL PluginManager::add_client_bone_callback(void* ctx, BLSE_ClientBonesFn callback, void* user) {
    HostCallScope host_call_("add_client_bone_callback");
    auto* s = session(ctx);
    if (!s || !callback) return 0;
    try {
        PluginManager& m = *s->manager;
        for (const auto& b : m.client_bones_)
            if (b->session == s && b->callback == callback && b->user == user) return 0; // already added
        m.client_bones_.reserve(m.client_bones_.size() + 1);
        auto n = std::make_unique<NativeClientBone>(NativeClientBone{callback, user, s});
        if (!blse::add_client_bone_callback(s->owner, run_client_bone, n.get())) return 0;
        m.client_bones_.push_back(std::move(n));
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::remove_client_bone_callback(void* ctx, BLSE_ClientBonesFn callback, void* user) {
    HostCallScope host_call_("remove_client_bone_callback");
    auto* s = session(ctx);
    if (!s) return 0;
    auto& v = s->manager->client_bones_;
    for (auto it = v.begin(); it != v.end(); ++it) {
        const NativeClientBone& b = **it;
        if (b.session != s || b.callback != callback || b.user != user) continue;
        blse::remove_client_bone_callback(s->owner, run_client_bone, it->get());
        v.erase(it);
        return 1;
    }
    return 0;
}
void PluginManager::run_client_bone(void* user, const ClientBones& bones) {
    const auto* n = static_cast<const NativeClientBone*>(user);
    Session* s = n->session;
    const BLSE_ClientBonesFn callback = n->callback;
    void* const data = n->user;
    if (s->crashed) return;
    BLSE_ClientBones b = {};
    b.struct_size = sizeof(BLSE_ClientBones);
    b.entity_index = bones.entity_index;
    b.entity_handle = bones.entity_handle;
    b.client_entity = bones.client_entity;
    b.studio_hdr = bones.studio_hdr;
    b.bones = bones.bones;
    b.bone_count = bones.bone_count;
    b.computed_bits = bones.computed_bits;
    OwnerScope scope(s->owner);
    auto call = [&] { callback(&b, data); };
    const Checkpoint before = s->manager->checkpoint();
    Fault fault;
    if (!guarded(call, fault)) s->manager->disable(*s, "its client bone callback", fault, before);
}
int BLSE_CALL PluginManager::hud_circle(void* ctx, const char* id, float cx, float cy, float radius, uint32_t color, uint32_t border) {
    HostCallScope host_call_("hud_circle");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_circle(s->owner, id, cx, cy, radius, color, border) == HudSet::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_ring(void* ctx, const char* id, float cx, float cy, float radius, float inner_radius, uint32_t color,
                                      uint32_t border, float start_angle, float end_angle) {
    HostCallScope host_call_("hud_ring");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try {
        return s->manager->hud_->set_ring(s->owner, id, cx, cy, radius, inner_radius, color, border, start_angle, end_angle) == HudSet::ok ? 1 : 0;
    } catch (...) { return 0; }
}
// Interface building blocks (0.8).
int BLSE_CALL PluginManager::hud_z(void* ctx, const char* id, int z) {
    HostCallScope host_call_("hud_z");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_z(s->owner, id, z) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_clip(void* ctx, const char* id, float x, float y, float w, float h) {
    HostCallScope host_call_("hud_clip");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try {
        if (!(w > 0.0f) || !(h > 0.0f)) return s->manager->hud_->clear_clip(s->owner, id) ? 1 : 0;
        return s->manager->hud_->set_clip(s->owner, id, x, y, w, h) ? 1 : 0;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_text_arc(void* ctx, const char* id, float radius, float angle, float spacing, int flags) {
    HostCallScope host_call_("hud_text_arc");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud() || (flags & ~BLSE_ARC_INSIDE)) return 0;
    try { return s->manager->hud_->set_text_arc(s->owner, id, radius, angle, spacing, (flags & BLSE_ARC_INSIDE) != 0) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_corner_radius(void* ctx, const char* id, float radius) {
    HostCallScope host_call_("hud_corner_radius");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_corner_radius(s->owner, id, radius) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_gradient(void* ctx, const char* id, uint32_t color2, int direction) {
    HostCallScope host_call_("hud_gradient");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud() || direction < BLSE_GRADIENT_NONE || direction > BLSE_GRADIENT_VERTICAL) return 0;
    try { return s->manager->hud_->set_gradient(s->owner, id, static_cast<HudGradient>(direction), color2) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_wrap(void* ctx, const char* id, float max_width, float line_spacing) {
    HostCallScope host_call_("hud_wrap");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_wrap(s->owner, id, max_width, line_spacing == 0.0f ? 1.0f : line_spacing) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_measure_text(void* ctx, const char* text, int size, const char* face, int weight, int flags, float max_width,
                                              float line_spacing, float* w, float* h) {
    HostCallScope host_call_("hud_measure_text");
    auto* s = session(ctx);
    if (w) *w = 0;
    if (h) *h = 0;
    int sw = 0, sh = 0;
    // Main thread only: measuring shares the renderer's GDI surface and glyph atlas.
    if (!s || !s->manager->hud_ || !s->manager->on_thread() || blse::split_role() == split_world || !w || !h ||
        !(max_width >= 0.0f && max_width <= 1.0f) || !s->manager->hud_->screen_size(sw, sh))
        return 0;
    try {
        int pw = 0, ph = 0;
        if (!blse::hud_measure_text(text, size, face, weight, flags, static_cast<int>(max_width * sw), line_spacing == 0.0f ? 1.0f : line_spacing, pw, ph))
            return 0;
        *w = static_cast<float>(pw) / static_cast<float>(sw);
        *h = static_cast<float>(ph) / static_cast<float>(sh);
        return 1;
    } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_sprite(void* ctx, const char* id, const char* path, float x, float y, float w, float h, uint32_t color) {
    HostCallScope host_call_("hud_sprite");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_sprite(s->owner, id, path, x, y, w, h, color) == HudSet::ok ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_sprite_uv(void* ctx, const char* id, float u0, float v0, float u1, float v1) {
    HostCallScope host_call_("hud_sprite_uv");
    auto* s = session(ctx);
    if (!s || !s->manager->hud_ || refuse_world_hud()) return 0;
    try { return s->manager->hud_->set_sprite_uv(s->owner, id, u0, v0, u1, v1) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_image_size(void* ctx, const char* path, int* w, int* h) {
    HostCallScope host_call_("hud_image_size");
    if (w) *w = 0;
    if (h) *h = 0;
    auto* s = session(ctx);
    if (!s || !w || !h || !s->manager->on_thread()) return 0; // main thread: the game's file system and the cache
    try { return hud_image_file_size(path, *w, *h) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_prepare_image(void* ctx, const char* path) {
    HostCallScope host_call_("hud_prepare_image");
    auto* s = session(ctx);
    if (!s || !path || !s->manager->on_thread() || refuse_world_hud()) return 0;
    try { return hud_prepare_image_file(path) ? 1 : 0; } catch (...) { return 0; }
}
int BLSE_CALL PluginManager::hud_cursor_pos(void* ctx, float* x, float* y) {
    HostCallScope host_call_("hud_cursor_pos");
    if (x) *x = 0;
    if (y) *y = 0;
    if (!session(ctx) || !x || !y || blse::split_role() == split_world) return 0;
    return cursor_position(*x, *y) ? 1 : 0;
}
}
