#ifndef BLSE_PLUGIN_MANAGER_H
#define BLSE_PLUGIN_MANAGER_H
#include "blse_api.h"
#include "host_info.h"
#include "message_bus.h"
#include "console.h"
#include "save_store.h"
#include "script_host.h"
#include "damage.h"
#include "inventory.h"
#include "hud_text.h"
#include "hud_overlay.h"
#include "disciplines.h"
#include "dialog_control.h"
#include "plugin_guard.h"
#include "plugin_info.h"
#include "inline_hook.h"
#include "anim_events.h"
#include <windows.h>
#include <memory>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
namespace blse {
struct DrawFrame; // draw_callbacks.h
struct ClientBones; // appearance.h
enum class LoadResult { loaded, invalid_path, already_loaded, open_failed, entry_missing, rejected, crashed, refused };
const char* describe(LoadResult result);

// Loads trusted native plugins on the constructing thread. Successfully loaded plugins
// stay loaded for the process lifetime, so the manager and bus must outlive them
// (in the runtime they are intentionally never destroyed).
//
// Every call into a plugin runs under a crash guard (plugin_guard.h). A plugin that crashes is
// disabled: its message subscriptions and damage filters are removed, its console commands
// answer "not available", the crash is logged, and the game continues. Its DLL stays loaded.
class PluginManager {
public:
    // `saves` and `console` may be null (those host functions then fail); they must outlive the manager.
    PluginManager(MessageBus& bus, BLSE_LogFn log, HostInfo info, SaveStore* saves = nullptr, ConsoleRegistry* console = nullptr,
                  ScriptHost* scripts = nullptr);
    ~PluginManager();
    // Optional: damage filters for host->add_damage_filter (must outlive the manager).
    void set_damage_filters(DamageFilters* filters) { damage_ = filters; }
    // Optional: source for host->list_inventory.
    void set_inventory_source(InventorySource source) { inventory_ = source; }
    // Optional: where host->show_text sends text.
    void set_text_sink(TextSink sink) { text_ = sink; }
    // Optional: the HUD overlay for host->hud_set / hud_remove.
    void set_hud(HudOverlay* hud) { hud_ = hud; }
    // Optional: filters for host->add_discipline_filter (must outlive the manager).
    void set_discipline_filters(DisciplineFilters* filters) { disciplines_ = filters; }
    // Optional: dialogue control for host->add_dialog_filter (must outlive the manager).
    void set_dialog_control(DialogControl* control) { dialogs_ = control; }
    PluginManager(const PluginManager&) = delete;
    PluginManager& operator=(const PluginManager&) = delete;
    // `path` must be absolute (drive-letter form).
    LoadResult load(const std::wstring& path, DWORD* system_error = nullptr);
    // Loads every *.dll in `directory` in case-insensitive name order and logs each result.
    void load_directory(const std::wstring& directory);
    // A folder of plugins and how the log names it ("" for the loose plugins folder, else the mod).
    struct PluginFolder { std::wstring path; std::string label; };
    // Loads the plugins of several folders as one set, in the same order as one folder (dependencies
    // first, otherwise by file name). When two folders hold a DLL of the same file name, the later
    // folder's is loaded (the load order rule of mod folders) and the other is logged as not loaded.
    void load_directories(const std::vector<PluginFolder>& folders);
    std::size_t loaded_count() const { return loaded_; }
    bool on_thread() const { return GetCurrentThreadId() == thread_; }
    // The plugin name (file name without .dll) for an owner, or nullptr.
    static const char* plugin_name(Owner owner);
    // The owner for a loaded plugin name (case-insensitive), or 0 (0.7.2: split owner matching).
    static Owner owner_of(const char* name);
    // Every loaded plugin (all managers), with whether it was disabled after a crash. Allocates nothing.
    static void for_each_plugin(void (*fn)(const char* name, bool crashed, void* context), void* context);
    // A loaded, not disabled plugin by declared or file name (any case), or nullptr (b0.5.26).
    static const PluginMeta* find_plugin(const char* name);
    static void for_each_meta(void (*fn)(const PluginMeta& meta, bool crashed, void* context), void* context);
    // One of this manager's loaded, not disabled plugins (names and dependencies are per manager).
    const PluginMeta* own_plugin(const char* name) const;
    // Runs the queued main-thread tasks (b0.5.27). Call at every frame, on the main thread.
    void run_tasks();
    std::size_t queued_tasks();
    // Why the last load() returned LoadResult::refused.
    const std::string& last_reason() const { return last_reason_; }
    // Number of plugins disabled after a crash (including crashes in BLSE_PluginLoad).
    std::size_t crashed_count() const { return crashed_; }
    // How a plugin's registrations end. One table serves all three endings, so a new feature is added
    // in one place and every ending it skips says why:
    //   declined: BLSE_PluginLoad returned 0 and the DLL is unloaded, so everything goes;
    //   crashed:  the DLL stays loaded and its records refuse calls (Session::crashed);
    //   shutdown: the manager is destroyed (tests; in the game it lives as long as the process).
    enum Ending : unsigned { ending_declined = 1, ending_crashed = 2, ending_shutdown = 4 };
    struct CleanupStep {
        const char* what;
        unsigned endings;              // Ending bits
        const char* kept_on_crash;     // why the step does not run on a crash (nullptr: it runs)
        const char* kept_at_shutdown;  // why it does not run at shutdown (nullptr: it runs)
    };
    static std::vector<CleanupStep> cleanup_plan(); // the table, in the order it runs (for tests)
private:
    // The host API given to the plugin lives here, so plugins may keep the pointer (b0.5.6).
    struct Session { PluginManager* manager; Owner owner; std::string name; std::atomic<bool> crashed{false}; BLSE_HostAPI api = {}; PluginMeta meta; };
    // The `log` function given to plugins: prefixes the line with the name of the plugin BLSE is
    // currently running (load function, message callback, console command).
    static void BLSE_CALL plugin_log(const char* message);
    static uint64_t BLSE_CALL subscribe(void*, const char*, BLSE_MessageFn, void*);
    static int BLSE_CALL unsubscribe(void*, uint64_t);
    static int BLSE_CALL publish(void*, const char*, const void*, size_t);
    static int BLSE_CALL save_set(void*, const char*, const void*, size_t);
    static int BLSE_CALL save_get(void*, const char*, void*, size_t, size_t*);
    static int BLSE_CALL save_set_versioned(void*, const char*, uint32_t, const void*, size_t);
    static int BLSE_CALL save_get_versioned(void*, const char*, void*, size_t, size_t*, uint32_t*);
    static int BLSE_CALL add_command(void*, const char*, const char*, BLSE_CommandFn, void*);
    static void BLSE_CALL console_print(void*, const char*);
    static int BLSE_CALL python_exec(void*, const char*);
    static int BLSE_CALL python_eval(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL add_damage_filter(void*, BLSE_DamageFilterFn, void*);
    static int BLSE_CALL add_python_function(void*, const char*, const char*, BLSE_PythonFunctionFn, void*);
    static int BLSE_CALL list_inventory(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL show_text(void*, const char*, int);
    static int BLSE_CALL hud_set(void*, const char*, const char*, float, float, uint32_t, int);
    static int BLSE_CALL hud_remove(void*, const char*);
    static int BLSE_CALL hud_box(void*, const char*, float, float, float, float, uint32_t, uint32_t);
    static int BLSE_CALL hud_image(void*, const char*, const char*, float, float, float, float, uint32_t);
    static int BLSE_CALL hud_clickable(void*, const char*, int);
    static int BLSE_CALL hud_cursor(void*, int);
    static int BLSE_CALL key_state(void*, const char*);
    static int BLSE_CALL key_binding(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL block_key(void*, const char*, int);
    static int BLSE_CALL press_key(void*, const char*, int);
    static int BLSE_CALL hud_input(void*, const char*, float, float, float, float, const char*, int, int, uint32_t, uint32_t, uint32_t);
    static int BLSE_CALL hud_focus(void*, const char*);
    static int BLSE_CALL hud_input_text(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL hud_align(void*, const char*, int);
    static int BLSE_CALL hud_size(void*, const char*, float*, float*);
    static int BLSE_CALL add_discipline_filter(void*, BLSE_DisciplineFilterFn, void*);
    struct NativeDisciplineFilter { BLSE_DisciplineFilterFn filter; void* user; Session* session; };
    static void BLSE_CALL run_discipline_filter(BLSE_Discipline* d, void* user);
    static int BLSE_CALL add_dialog_filter(void*, BLSE_DialogFilterFn, void*);
    struct NativeDialogFilter { BLSE_DialogFilterFn filter; void* user; Session* session; };
    static void BLSE_CALL run_dialog_filter(BLSE_DialogLine* d, void* user);
    struct NativeCommand { BLSE_CommandFn callback; void* user; Session* session; };
    struct NativeSub { BLSE_MessageFn callback; void* user; Session* session; Subscription id; };
    struct NativeFilter { BLSE_DamageFilterFn filter; void* user; Session* session; };
    struct NativePyFunction { BLSE_PythonFunctionFn fn; void* user; Session* session; std::string name; };
    static bool call_function(void* user, const std::vector<ScriptValue>& args, ScriptValue& result, std::string& error);
    static void run_command(void* user, const CommandArgs& args);
    static void deliver(const char* topic, const void* payload, std::size_t size, void* user);
    static void BLSE_CALL run_filter(BLSE_Damage* damage, void* user);
    static Session* session(void* context);
    static Session* any_thread(void* context);
    // Global state taken before a guarded call into a plugin, restored if it crashes.
    struct Checkpoint { FaultCheckpoint globals; unsigned bus_depth; };
    Checkpoint checkpoint() const { return {FaultCheckpoint(), bus_.depth()}; }
    // Restores `before`, logs the crash and disables the plugin. `where` describes the call.
    void disable(Session& s, const char* where, const Fault& fault, const Checkpoint& before);
    void disable(Session& s, const char* where, const Fault& fault); // no state to restore
    void forget(Owner owner); // drops the trampolines of `owner`
    struct Release { CleanupStep step; void (*run)(PluginManager& m, Session& s); };
    static const std::vector<Release>& releases();
    void release(Session& s, Ending why); // runs every step of the table that `why` includes
    MessageBus& bus_;
    BLSE_LogFn log_;
    HostInfo info_;
    SaveStore* saves_;
    ConsoleRegistry* console_;
    ScriptHost* scripts_;
    DamageFilters* damage_ = nullptr;
    InventorySource inventory_ = nullptr;
    TextSink text_ = nullptr;
    HudOverlay* hud_ = nullptr;
    DisciplineFilters* disciplines_ = nullptr;
    std::vector<std::unique_ptr<NativeDisciplineFilter>> discipline_filters_; // kept like filters_
    DialogControl* dialogs_ = nullptr;
    std::vector<std::unique_ptr<NativeDialogFilter>> dialog_filters_; // kept like filters_
    std::vector<std::unique_ptr<NativeCommand>> commands_; // kept for the process lifetime
    std::vector<std::unique_ptr<NativeSub>> subs_;         // until unsubscribed or disabled
    std::vector<std::unique_ptr<NativeFilter>> filters_;   // until the plugin is disabled
    std::vector<std::unique_ptr<NativePyFunction>> functions_; // kept for the process lifetime
    std::size_t crashed_ = 0;
    std::size_t loaded_ = 0;
    DWORD thread_;
    std::vector<std::wstring> paths_;
    std::string last_reason_;
    static int BLSE_CALL plugin_version(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL list_plugins(void*, char*, size_t, size_t*);
    static int BLSE_CALL hud_valign(void*, const char*, int);
    static int BLSE_CALL add_task(void*, BLSE_TaskFn, void*);
    static int BLSE_CALL player_target(void*, int, char*, size_t, size_t*);
    struct Task { Session* session; BLSE_TaskFn fn; void* user; };
    std::mutex tasks_lock_;
    std::vector<Task> tasks_; // guarded by tasks_lock_
    std::atomic<bool> has_tasks_{false};
    static int BLSE_CALL control_state(void*, const char*);
    // Hooks for plugins (b0.5.28).
    static int BLSE_CALL hook_function(void*, void*, const unsigned char*, size_t, void*, void**);
    static int BLSE_CALL hook_call(void*, void*, void*, void**);
    static int BLSE_CALL hook_pointer(void*, void**, void*, void**);
    static int BLSE_CALL unhook(void*, void*);
    static int BLSE_CALL find_pattern(void*, const char*, const char*, void**);
    // Console variables, items, input filters (b0.5.29).
    static int BLSE_CALL cvar_get(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL cvar_set(void*, const char*, const char*);
    static int BLSE_CALL item_info(void*, const char*, BLSE_ItemInfo*);
    static int BLSE_CALL list_items(void*, char*, size_t, size_t*);
    static int BLSE_CALL add_input_filter(void*, BLSE_InputFilterFn, void*);
    // Menus' contents, camera, sounds (b0.5.30).
    static int BLSE_CALL open_menus(void*, char*, size_t, size_t*);
    static int BLSE_CALL menu_panels(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL menu_set_text(void*, const char*, const char*, const char*);
    static int BLSE_CALL menu_set_visible(void*, const char*, const char*, int);
    static int BLSE_CALL menu_move(void*, const char*, const char*, int, int, int, int);
    static int BLSE_CALL camera_get(void*, int*, int*);
    static int BLSE_CALL camera_set(void*, int, int);
    static int BLSE_CALL play_sound(void*, const char*, float, int);
    static int BLSE_CALL stop_sound(void*, const char*);
    // More menus, camera view, positional sounds (b0.5.31).
    static int BLSE_CALL menu_set_image(void*, const char*, const char*, const char*);
    static int BLSE_CALL menu_press(void*, const char*, const char*);
    static int BLSE_CALL menu_command(void*, const char*, const char*, const char*);
    static int BLSE_CALL menu_add_label(void*, const char*, const char*, const char*, const char*, int, int, int, int);
    static int BLSE_CALL menu_remove(void*, const char*, const char*);
    static int BLSE_CALL camera_view(void*, float*, float*);
    static int BLSE_CALL play_sound_at(void*, const char*, const float*, float, int, float);
    static int BLSE_CALL play_sound_on(void*, const char*, uint32_t, float, int, float);
    static int BLSE_CALL stop_sound_on(void*, const char*, uint32_t);
    static int BLSE_CALL sound_length(void*, const char*, float*);
    // Added buttons and images, camera override (b0.5.32).
    static int BLSE_CALL menu_add_button(void*, const char*, const char*, const char*, const char*, int, int, int, int);
    static int BLSE_CALL menu_add_image(void*, const char*, const char*, const char*, const char*, int, int, int, int);
    static int BLSE_CALL camera_override(void*, const float*, const float*);
    // NPC fights, item changes (b0.5.33).
    static int BLSE_CALL combat_npcs(void*, char*, size_t, size_t*);
    static int BLSE_CALL item_set(void*, const char*, const char*, const char*);
    static int BLSE_CALL item_reset(void*, const char*);
    // Settings, files, items not loaded yet (b0.5.35).
    static int BLSE_CALL cvar_list(void*, int, char*, size_t, size_t*);
    static int BLSE_CALL read_file(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL find_files(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL item_files(void*, char*, size_t, size_t*);
    // Windows and text fields (b0.5.36).
    static int BLSE_CALL window_create(void*, const char*, const char*, int, int, int, int);
    static int BLSE_CALL window_show(void*, const char*, int);
    static int BLSE_CALL window_remove(void*, const char*);
    static int BLSE_CALL menu_add_text_entry(void*, const char*, const char*, const char*, const char*, int, int, int, int, int);
    static int BLSE_CALL hud_multiline(void*, const char*, int);
    static int BLSE_CALL hud_hint(void*, const char*, const char*);
    // Restyling, settings files (b0.5.37).
    static int BLSE_CALL menu_set_colors(void*, const char*, const char*, const char*, const char*);
    static int BLSE_CALL menu_set_font(void*, const char*, const char*, const char*, int, int);
    static int BLSE_CALL menu_reset_style(void*, const char*, const char*);
    static int BLSE_CALL menu_set_border(void*, const char*, const char*, int);
    static int BLSE_CALL menu_set_hint(void*, const char*, const char*, const char*);
    static int BLSE_CALL ini_get(void*, const char*, const char*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL ini_set(void*, const char*, const char*, const char*, const char*);
    // Models, translations, frame rate (b0.5.38).
    static int BLSE_CALL bone_names(void*, uint32_t, char*, size_t, size_t*);
    static int BLSE_CALL bone_position(void*, uint32_t, const char*, float*, float*);
    static int BLSE_CALL model_scale(void*, uint32_t, float*, unsigned*);
    static int BLSE_CALL set_model_scale(void*, uint32_t, float, unsigned);
    static int BLSE_CALL translate(void*, const char*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL translation_language(void*, char*, size_t, size_t*);
    static int BLSE_CALL frame_stats(void*, BLSE_FrameStats*);
    // Values on entities, finding entities, JSON files (b0.5.40).
    static int BLSE_CALL entity_data_set(void*, uint32_t, const char*, const char*);
    static int BLSE_CALL entity_data_get(void*, uint32_t, const char*, char*, size_t, size_t*);
    static int BLSE_CALL entity_data_keys(void*, uint32_t, char*, size_t, size_t*);
    static int BLSE_CALL entity_data_find(void*, const char*, uint32_t*, size_t, size_t*);
    static int BLSE_CALL entity_position(void*, uint32_t, float*);
    static int BLSE_CALL find_entities(void*, const float*, float, const char*, unsigned, uint32_t*, size_t, size_t*);
    static int BLSE_CALL json_get(void*, const char*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL json_set(void*, const char*, const char*, const char*);
    // Damage, velocity, fixes (b0.5.41).
    static int BLSE_CALL damage_entity(void*, uint32_t, float, uint32_t, int);
    static int BLSE_CALL entity_velocity(void*, uint32_t, float*);
    static int BLSE_CALL push_entity(void*, uint32_t, const float*, int);
    static int BLSE_CALL fix_state(void*, const char*);
    static int BLSE_CALL console_command(void*, const char*);
    // The shared database (b0.5.42).
    static int BLSE_CALL db_get(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL db_set(void*, const char*, const char*);
    static int BLSE_CALL translate_text(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL fire_input(void*, uint32_t, const char*, const char*, uint32_t);
    static int BLSE_CALL set_relationship(void*, uint32_t, uint32_t, int, int);
    static int BLSE_CALL relationship(void*, uint32_t, uint32_t, int*, int*);
    static int BLSE_CALL set_enemy(void*, uint32_t, uint32_t);
    static uint32_t BLSE_CALL npc_enemy(void*, uint32_t);
    static int BLSE_CALL start_schedule(void*, uint32_t, const char*);
    static int BLSE_CALL npc_schedule(void*, uint32_t, char*, size_t, size_t*);
    static int BLSE_CALL npc_state(void*, uint32_t);
    static int BLSE_CALL move_npc(void*, uint32_t, uint32_t, const float*, int);
    static int BLSE_CALL follow_npc(void*, uint32_t, uint32_t);
    static int BLSE_CALL npc_senses(void*, uint32_t, float*);
    static int BLSE_CALL set_npc_sense(void*, uint32_t, const char*, float);
    static uint32_t BLSE_CALL npc_leader(void*, uint32_t);
    static uint32_t BLSE_CALL spawn_entity(void*, const char*, const float*, float, const char* const*, size_t);
    static int BLSE_CALL teleport_entity(void*, uint32_t, const float*, const float*);
    static int BLSE_CALL give_item(void*, uint32_t, const char*);
    static int BLSE_CALL remove_item(void*, uint32_t, const char*, int);
    static int BLSE_CALL item_count(void*, uint32_t, const char*);
    static int BLSE_CALL equip_item(void*, uint32_t, const char*);
    static int BLSE_CALL drop_item(void*, uint32_t, const char*);
    static int BLSE_CALL move_item(void*, uint32_t, uint32_t, const char*);
    static int BLSE_CALL menu_add_checkbox(void*, const char*, const char*, const char*, const char*, int, int, int, int, int);
    static int BLSE_CALL menu_add_slider(void*, const char*, const char*, const char*, int, int, int, int, int, int, int);
    static int BLSE_CALL menu_add_dropdown(void*, const char*, const char*, const char*, const char* const*, size_t, const char*, int, int, int, int);
    static int BLSE_CALL menu_add_progress(void*, const char*, const char*, const char*, float, int, int, int, int);
    static int BLSE_CALL menu_add_list(void*, const char*, const char*, const char*, int, int, int, int);
    static int BLSE_CALL menu_list_add(void*, const char*, const char*, const char*, const char*, int);
    static int BLSE_CALL menu_list_clear(void*, const char*, const char*);
    static int BLSE_CALL menu_value(void*, const char*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL menu_set_value(void*, const char*, const char*, const char*);
    static int BLSE_CALL menu_set_items(void*, const char*, const char*, const char* const*, size_t);
    static int BLSE_CALL menu_block(void*, const char*, int);
    static int BLSE_CALL hud_in_menus(void*, const char*, int);
    // b0.5.47: appearance
    static int BLSE_CALL bone_transform(void*, uint32_t, const char*, BLSE_BoneTransform*);
    static int BLSE_CALL set_bone_transform(void*, uint32_t, const char*, const BLSE_BoneTransform*);
    static int BLSE_CALL reset_bones(void*, uint32_t, const char*);
    static int BLSE_CALL modified_bones(void*, uint32_t, char*, size_t, size_t*);
    static int BLSE_CALL flex_names(void*, uint32_t, char*, size_t, size_t*);
    static int BLSE_CALL flex_value(void*, uint32_t, const char*, float*, float*, float*, int*);
    static int BLSE_CALL set_flex(void*, uint32_t, const char*, float, unsigned);
    static int BLSE_CALL release_flex(void*, uint32_t, const char*);
    static int BLSE_CALL entity_skin(void*, uint32_t, int*, int*);
    static int BLSE_CALL set_entity_skin(void*, uint32_t, int, unsigned);
    static int BLSE_CALL body_groups(void*, uint32_t, char*, size_t, size_t*);
    static int BLSE_CALL set_body_group(void*, uint32_t, const char*, int, unsigned);
    static int BLSE_CALL render_color(void*, uint32_t, int*, int*, int*);
    static int BLSE_CALL set_render_color(void*, uint32_t, int, int, int, int, unsigned);
    static int BLSE_CALL set_render_mode(void*, uint32_t, int, int, unsigned);
    static int BLSE_CALL set_entity_material(void*, uint32_t, const char*, const char*, unsigned);
    static int BLSE_CALL model_materials(void*, uint32_t, char*, size_t, size_t*);
    static int BLSE_CALL entity_materials(void*, uint32_t, char*, size_t, size_t*);
    // mod folders (b0.5.48)
    static int BLSE_CALL provide_file(void*, const char*, const void*, size_t);
    static int BLSE_CALL add_file_filter(void*, const char*, BLSE_TextFilterFn, void*);
    static int BLSE_CALL add_map_filter(void*, BLSE_TextFilterFn, void*);
    static int BLSE_CALL list_mods(void*, char*, size_t, size_t*);
    static int BLSE_CALL mod_file_owner(void*, const char*, char*, size_t, size_t*);
    struct NativeTextFilter { BLSE_TextFilterFn filter; void* user; Session* session; };
    static bool run_text_filter(void* user, const char* name, std::string& data);
    std::vector<std::unique_ptr<NativeTextFilter>> text_filters_;
    // Conversations from mods (dialog_content.h) and keyvalues (world.h).
    static int BLSE_CALL add_dialog(void*, const char*, const char*);
    static int BLSE_CALL extend_dialog(void*, const char*, const char*);
    static int BLSE_CALL add_dialog_reply(void*, const char*, int, const char*, int);
    static int BLSE_CALL set_keyvalue(void*, uint32_t, const char*, const char*);
    static int BLSE_CALL set_companion(void*, uint32_t, int, const char*);
    static int BLSE_CALL list_companions(void*, int, char*, size_t, size_t*);
    static int BLSE_CALL block_companion_map(void*, const char*, int);
    static int BLSE_CALL npc_conditions(void*, uint32_t, int*, size_t, size_t*);
    static int BLSE_CALL npc_weapon(void*, uint32_t, char*, size_t, size_t*, int*);
    static int BLSE_CALL mod_info(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL screen_size(void*, int*, int*);
    static int BLSE_CALL set_chargen_clan_rule(void*, const char*, const char*);
    static int BLSE_CALL add_chargen_clan_filter(void*, BLSE_ChargenClanFilterFn, void*);
    static int BLSE_CALL set_button_sound(void*, const char*, const char*, const char*, const char*, float, int); // C33
    static int BLSE_CALL clear_button_sounds(void*);
    static int BLSE_CALL play_ui_sound(void*, const char*, float, int);
    static int BLSE_CALL add_model_animations(void*, const char*, const char*, uint32_t);
    static int BLSE_CALL model_animations(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL add_item_class(void*, const char*, const char*);
    static int BLSE_CALL list_item_classes(void*, char*, size_t, size_t*); // the API's item_classes
    static int BLSE_CALL add_outfit(void*, const char*, const char*);
    static int BLSE_CALL wear_outfit(void*, const char*);
    static int BLSE_CALL worn_outfit(void*, char*, size_t, size_t*);
    static int BLSE_CALL list_outfits(void*, char*, size_t, size_t*);
    static int BLSE_CALL set_player_model(void*, const char*, unsigned);
    static int BLSE_CALL player_model(void*, char*, size_t, size_t*);
    struct NativeClanFilter { BLSE_ChargenClanFilterFn filter; void* user; Session* session; };
    static int run_clan_filter(void* user, int clan, const char* clan_name, int old_clan);
    std::vector<std::unique_ptr<NativeClanFilter>> clan_filters_;
    static int BLSE_CALL hud_line(void*, const char*, float, float, float, float, uint32_t, int);
    static int BLSE_CALL hud_polygon(void*, const char*, const float*, size_t, uint32_t, uint32_t, int);
    static int BLSE_CALL hud_rotate(void*, const char*, float);
    static int BLSE_CALL hud_font(void*, const char*, const char*, int, int);
    // Animation (b0.5.49)
    static int BLSE_CALL list_sequences(void*, uint32_t, char*, size_t, size_t*);
    static int BLSE_CALL lookup_sequence(void*, uint32_t, const char*);
    static int BLSE_CALL play_animation(void*, uint32_t, const char*, float, unsigned);
    static int BLSE_CALL stop_animation(void*, uint32_t);
    static int BLSE_CALL animation_state(void*, uint32_t, BLSE_Animation*);
    static int BLSE_CALL set_animation_rule(void*, const char*, const char*, const char*);
    static int BLSE_CALL add_animation_filter(void*, BLSE_AnimationFilterFn, void*);
    static int BLSE_CALL activity_id(void*, const char*);
    static int BLSE_CALL activity_name(void*, int, char*, size_t, size_t*);
    struct NativeAnimationFilter { BLSE_AnimationFilterFn filter; void* user; Session* session; };
    static int run_animation_filter(void* user, uint32_t entity, int activity, int translated, int sequence);
    std::vector<std::unique_ptr<NativeAnimationFilter>> animation_filters_;
    // More animation choices (C18b) and model animation events (C35)
    static int BLSE_CALL add_animation_filter_ex(void*, BLSE_AnimationFilterExFn, void*, unsigned);
    static int BLSE_CALL set_anim_event_rule(void*, const char*, int, const char*);
    static int BLSE_CALL add_anim_event_filter(void*, BLSE_AnimEventFilterFn, void*);
    struct NativeAnimationFilterEx { BLSE_AnimationFilterExFn filter; void* user; Session* session; };
    static int run_animation_filter_ex(void* user, uint32_t entity, int activity, int translated, int sequence, int kind);
    std::vector<std::unique_ptr<NativeAnimationFilterEx>> animation_filters_ex_;
    struct NativeAnimEventFilter { BLSE_AnimEventFilterFn filter; void* user; Session* session; };
    static bool run_anim_event_filter(void* user, uint32_t entity, AnimEventInfo& event);
    std::vector<std::unique_ptr<NativeAnimEventFilter>> anim_event_filters_;
    // 3D scenes in the HUD overlay (phase 2a; scene_view.h)
    static int BLSE_CALL scene_set(void*, const char*, float, float, float, float);
    static int BLSE_CALL scene_camera(void*, const char*, const float*, const float*);
    static int BLSE_CALL scene_projection(void*, const char*, float, float, float, float);
    static int BLSE_CALL scene_light(void*, const char*, int, const float*, uint32_t, float, float);
    static int BLSE_CALL scene_color(void*, const char*, int, uint32_t);
    static int BLSE_CALL scene_model(void*, const char*, const char*, const char*, const float*, const float*, float);
    static int BLSE_CALL scene_animate(void*, const char*, const char*, const char*, float, float, int);
    static int BLSE_CALL scene_cycle(void*, const char*, const char*, float);
    static int BLSE_CALL scene_state(void*, const char*, const char*, BLSE_SceneState*);
    static int BLSE_CALL scene_skin(void*, const char*, const char*, int, int);
    static int BLSE_CALL scene_body_group(void*, const char*, const char*, const char*, int);
    static int BLSE_CALL scene_visible(void*, const char*, const char*, int);
    static int BLSE_CALL scene_remove(void*, const char*, const char*);
    static int BLSE_CALL scene_sequences(void*, const char*, char*, size_t, size_t*);
    static int BLSE_CALL scene_available(void*, char*, size_t, size_t*);
    static int BLSE_CALL scene_world_light(void*, const char*, int, uint32_t, const float*, float, float, float, int);
    static int BLSE_CALL scene_world_light_state(void*, const char*, BLSE_SceneWorldLightState*);
    // Particle effects and screen overlays (fx.h, fx_screen.h)
    static int BLSE_CALL fx_start(void*, const char*, const char*, const BLSE_FxPlace*, const BLSE_FxOptions*);
    static int BLSE_CALL fx_move(void*, const char*, const BLSE_FxPlace*);
    static int BLSE_CALL fx_options(void*, const char*, const BLSE_FxOptions*);
    static int BLSE_CALL fx_stop(void*, const char*, int);
    static int BLSE_CALL fx_list(void*, char*, size_t, size_t*);
    static int BLSE_CALL precache_particle(void*, const char*);
    static uint32_t BLSE_CALL view_model(void*, int);
    static int BLSE_CALL screen_effect(void*, const char*, const char*, float, float, float, uint32_t, int, int);
    static int BLSE_CALL screen_effect_alpha(void*, const char*, float);
    static int BLSE_CALL fx_available(void*, int, char*, size_t, size_t*);
    // Skill attempts (0.7, skill_attempts.h) and the cursor pointer
    static int BLSE_CALL take_skill_attempts(void*, const char*);
    static int BLSE_CALL skill_info(void*, uint32_t, BLSE_SkillInfo*);
    static int BLSE_CALL skill_result(void*, uint32_t, const char*);
    static int BLSE_CALL hud_cursor_pointer(void*, int);
    static int BLSE_CALL time_scale(void*, float);
    static float BLSE_CALL time_scale_current(void*);
    static int BLSE_CALL camera_override_ex(void*, const float*, const float*, int);
    static int BLSE_CALL hide_game_hud(void*, int);
    static int BLSE_CALL game_hud_hidden(void*);
    static int BLSE_CALL split_role(void*);
    static int BLSE_CALL split_linked(void*);
    static int BLSE_CALL split_send(void*, const char*, const void*, size_t);
    // Client-side bone callbacks (0.7.1; appearance.h)
    static int BLSE_CALL add_client_bone_callback(void*, BLSE_ClientBonesFn, void*);
    static int BLSE_CALL remove_client_bone_callback(void*, BLSE_ClientBonesFn, void*);
    // Anti-aliased HUD circles and rings (hud_overlay.h)
    static int BLSE_CALL hud_circle(void*, const char*, float, float, float, uint32_t, uint32_t);
    static int BLSE_CALL hud_ring(void*, const char*, float, float, float, float, uint32_t, uint32_t, float, float);
    // Interface building blocks (hud_overlay.h, hud_d3d9.h, input.h)
    static int BLSE_CALL hud_z(void*, const char*, int);
    static int BLSE_CALL hud_clip(void*, const char*, float, float, float, float);
    static int BLSE_CALL hud_corner_radius(void*, const char*, float);
    static int BLSE_CALL hud_gradient(void*, const char*, uint32_t, int);
    static int BLSE_CALL hud_wrap(void*, const char*, float, float);
    static int BLSE_CALL hud_measure_text(void*, const char*, int, const char*, int, int, float, float, float*, float*);
    static int BLSE_CALL hud_sprite(void*, const char*, const char*, float, float, float, float, uint32_t);
    static int BLSE_CALL hud_sprite_uv(void*, const char*, float, float, float, float);
    static int BLSE_CALL hud_image_size(void*, const char*, int*, int*);
    static int BLSE_CALL hud_cursor_pos(void*, float*, float*);
    static int BLSE_CALL hide_game_hud_parts(void*, int);
    static int BLSE_CALL weapon_selection(void*, BLSE_WeaponSelection*);
    static int BLSE_CALL selected_discipline(void*, char*, size_t, int*);
    static int BLSE_CALL player_stealth(void*, int*, int*, int*);
    static int BLSE_CALL dialog_state(void*, BLSE_DialogState*);
    static int BLSE_CALL dialog_pick(void*, int);
    static int BLSE_CALL menu_backdrop(void*, const char*, const char*);
    static int BLSE_CALL loading_progress(void*);
    static int BLSE_CALL menu_hover(void*, const char*, const char*, int);
    // In-game computer terminals (0.8; terminal.h)
    static int BLSE_CALL terminal_state(void*, BLSE_TerminalState*);
    static int BLSE_CALL terminal_set_input(void*, const char*, int);
    static int BLSE_CALL terminal_screen(void*, char*, size_t, size_t*);
    static int BLSE_CALL terminal_commands(void*, char*, size_t, size_t*);
    static int BLSE_CALL terminal_block_key(void*, const char*, int);
    static int BLSE_CALL menu_set_alignment(void*, const char*, const char*, int);
    static int BLSE_CALL subtitle_state(void*, BLSE_SubtitleState*);
    static int BLSE_CALL menu_set_model_center_x(void*, const char*, const char*, float);
    static int BLSE_CALL transition_defer(void*, int);
    static int BLSE_CALL transition_commit(void*);
    static int BLSE_CALL game_hud_suppressed(void*);
    static int BLSE_CALL chargen_can_accept(void*);
    static int BLSE_CALL menu_input_flags(void*);
    static int BLSE_CALL hud_cursor_image(void*, const char*);
    static int BLSE_CALL player_name(void*, char*, size_t, size_t*);
    static int BLSE_CALL sign_state(void*, BLSE_SignState*);
    static int BLSE_CALL barter_state(void*, BLSE_BarterState*);
    static int BLSE_CALL barter_action(void*, int, int);
    static int BLSE_CALL hud_live_state(void*, BLSE_HudLiveState*);
    static int BLSE_CALL fx_prop_highlight(void*, const BLSE_PropHighlight*);
    static int BLSE_CALL menu_block_key(void*, const char*, int);
    static int BLSE_CALL close_sign(void*);
    static int BLSE_CALL set_inventory_cap(void*, int);
    static int BLSE_CALL music_while_paused(void*, int);
    static int BLSE_CALL weapon_ammo(void*, const char*, BLSE_WeaponAmmo*);
    static int BLSE_CALL hud_prepare_image(void*, const char*);
    static int BLSE_CALL camera_shift(void*, const float*, const float*, const float*, const float*);
    static int BLSE_CALL player_motion(void*, BLSE_PlayerMotion*, size_t);
    static int BLSE_CALL hud_text_arc(void*, const char*, float, float, float, int);
    static int BLSE_CALL player_trait(void*, const char*, int, BLSE_PlayerTrait*);
    static int BLSE_CALL discipline_list(void*, BLSE_DisciplineList*);
    static int BLSE_CALL hide_discipline_list(void*, int);
    static int BLSE_CALL camera_turn(void*, float, float);
    struct NativeClientBone { BLSE_ClientBonesFn callback; void* user; Session* session; };
    static void run_client_bone(void* user, const ClientBones& bones);
    std::vector<std::unique_ptr<NativeClientBone>> client_bones_;
    // Drawing with Direct3D 9 (b0.5.49, C31; draw_callbacks.h)
    static int BLSE_CALL add_draw_callback(void*, int, BLSE_DrawFn, void*);
    static int BLSE_CALL remove_draw_callback(void*, int, BLSE_DrawFn, void*);
    static void* BLSE_CALL d3d9_device(void*);
    static int BLSE_CALL add_device_callback(void*, BLSE_DeviceEventFn, void*);
    struct NativeDraw { int when; BLSE_DrawFn callback; void* user; Session* session; };
    struct NativeDeviceListener { BLSE_DeviceEventFn callback; void* user; Session* session; };
    static void run_draw(void* user, const DrawFrame& frame);
    static void run_device_event(void* user, int event, void* device);
    std::vector<std::unique_ptr<NativeDraw>> draws_;
    std::vector<std::unique_ptr<NativeDeviceListener>> device_listeners_;
    struct NativeInputFilter { BLSE_InputFilterFn filter; void* user; Session* session; };
    static void BLSE_CALL run_input_filter(BLSE_Input* input, void* user);
    std::vector<std::unique_ptr<NativeInputFilter>> input_filters_;
    struct PluginHook { const Session* session; std::unique_ptr<InlineHook> hook; };
    std::vector<PluginHook> hooks_;
    // Undoes every patch of `owner` (a plugin that declined to load). Returns how many.
    std::size_t undo_patches(Owner owner);
    void log_patch(const Session& s, const char* what, const void* address, const char* result);
    std::vector<std::unique_ptr<Session>> sessions_;
};
}
#endif
