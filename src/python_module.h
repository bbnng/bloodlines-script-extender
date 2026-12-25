#ifndef BLSE_PYTHON_MODULE_H
#define BLSE_PYTHON_MODULE_H
#include "console.h"
#include "host_info.h"
#include "message_bus.h"
#include "python_api.h"
#include "script_host.h"
#include "damage.h"
#include "inventory.h"
#include "hud_text.h"
#include "hud_overlay.h"
#include "disciplines.h"
#include "dialog_control.h"
#include <string>
#include <memory>
#include <vector>
namespace blse {
// Topics whose Python subscribers are called at the next safe point (end of the server frame,
// before level events) instead of immediately: they are published from deep inside game code.
// Any message published while in_game_internals() is deferred the same way.
bool deferred_for_python(const char* topic);
constexpr std::size_t max_deferred = 4096;

// Owner ID used on the message bus for subscriptions made from Python.
constexpr Owner python_owner = ~static_cast<Owner>(0);

// The `blse` Python module:
//   blse.version() -> str
//   blse.build_id() -> str or None
//   blse.log(message)
//   blse.subscribe(topic, callable) -> int token; callable(topic, data) receives str arguments
//   blse.unsubscribe(token) -> 1 if removed, else 0
//   blse.publish(topic[, data]) -> 1 if accepted; data is a str (may contain NUL bytes)
//   blse.add_command(name, callable[, help]) -> 1; callable(name, args) runs for the console command
//   blse.console_print(text): prints text and a newline to the game console
//   blse.set_damage_multiplier(victim, factor[, attacker]) -> 1; blse.clear_damage_multipliers()
//   blse.inventory([name]) -> list of item classnames (the player's, or the named character's)
//   blse.show_text(text[, kind]) -> 1; kind 'center' (default), 'top' or 'console'
//   blse.hud_set(id, text, x, y[, color[, size]]) -> 1; blse.hud_remove(id) -> 1/0; blse.hud_clear()
//   blse.set_discipline_rule(discipline[, who[, allow[, cost]]]) -> 1; blse.clear_discipline_rules()
//   blse.hide_dialog_reply(file, line[, hidden]) -> 1; blse.set_dialog_text(file, line, text) -> 1;
//   blse.clear_dialog_rules()
//   blse.hud_box(id, x, y, w, h[, color[, border]]), blse.hud_image(id, material, x, y, w, h[, color]),
//   blse.hud_clickable(id[, on]), blse.hud_cursor([on]) (b0.5.24)
//   blse.is_key_down(key), blse.key_binding(key), blse.keys_for(command), blse.block_key(key[, blocked]),
//   blse.clear_blocked_keys(), blse.press_key(key[, mode]) (b0.5.24)
// and the `blse_native` module with the functions native plugins add (also reachable as
// __main__.blse_native, e.g. from dialogue conditions).
// One instance per process; all calls happen on the thread that created it.
class PythonModule final : public ScriptHost {
public:
    // `console` may be null (add_command then raises RuntimeError).
    PythonModule(const py::Api& api, MessageBus& bus, HostInfo info, void (*log)(const char*), ConsoleRegistry* console = nullptr);
    ~PythonModule();
    PythonModule(const PythonModule&) = delete;
    PythonModule& operator=(const PythonModule&) = delete;
    // Registers `blse` in sys.modules. Fails without side effects if the interpreter is not
    // ready, a Python error is pending, or another module named `blse` exists.
    bool install();
    // The game discarded sys.modules / __main__ (engine restart). Python subscriptions are
    // dropped and Python console commands lose their handlers, then the module is registered again. The old callables are deliberately not
    // released: they belong to the discarded interpreter state.
    // b0.5.40: Python's error output (tracebacks the game prints to its console) is also written to
    // blse.log, a line at a time ("[python] python error output: ..."). Once per Python start.
    // Also keeps Python's output pipe from filling up: see flush_output.
    void capture_error_output();
    // Shows what Python printed on the game console and empties the pipe it is in. The game does that
    // only after it ran Python itself; with 4 KB waiting, the next print would never return (the game
    // froze: a script that prints much, or an error that repeats). Main thread, any time.
    void flush_output();
    bool reinstall_after_restart();
    std::size_t python_subscriptions() const { return subs_.size(); }
    // Delivers queued messages (see deferred_for_python). Call only at safe points on the main thread.
    void flush_deferred();
    std::size_t deferred_count() const { return deferred_.size(); }
    // ScriptHost (native plugins running game Python). Main thread only.
    ExecResult exec(const char* code) override;
    bool eval(const char* expression, std::string& out) override;
    std::size_t queued_exec_count() const { return exec_queue_.size(); }
    // Optional: rules for blse.set_damage_multiplier (must outlive the module).
    void set_damage_rules(DamageRules* rules) { damage_ = rules; }
    // Optional: source for blse.inventory().
    void set_inventory_source(InventorySource source) { inventory_ = source; }
    // Optional: where blse.show_text() sends text.
    void set_text_sink(TextSink sink) { text_ = sink; }
    // Optional: the HUD overlay for blse.hud_set/hud_remove/hud_clear (must outlive the module).
    void set_hud(HudOverlay* hud) { hud_ = hud; }
    // Optional: rules for blse.set_discipline_rule (must outlive the module).
    void set_discipline_rules(DisciplineRules* rules) { disciplines_ = rules; }
    // Optional: dialogue control for blse.hide_dialog_reply / set_dialog_text (must outlive the module).
    void set_dialog_control(DialogControl* control) { dialogs_ = control; }
    // ScriptHost: functions in blse_native. They survive engine restarts (re-added on reinstall).
    AddFunction add_function(Owner owner, const char* name, const char* help, NativeFunction fn, void* user) override;
    void remove_functions(Owner owner) override;
    bool clear_pending_error() override;
    std::size_t function_count() const { return functions_.size(); }
private:
    struct Function { Owner owner; std::string name; NativeFunction fn; void* user; };
    // Method definitions are never freed: Python may keep a function object forever. A function
    // object finds its Function by name, so a removed one raises instead of calling freed state.
    struct Def { py::MethodDef def; std::string name, doc; };
    py::MethodDef* definition(const std::string& name, const char* help);
    bool publish_function(const Function& f);
    void publish_native_module();
    void ensure_main_reference();
    bool from_python(py::Object* o, ScriptValue& v);
    py::Object* to_python(const ScriptValue& v);
    static py::Object* m_native(py::Object* self, py::Object* args);
    struct Sub { PythonModule* owner; Subscription id; py::Object* callable; };
    struct Command { PythonModule* owner; std::string name; py::Object* callable; };
    struct Deferred { Subscription id; py::Object* callable; std::string topic, data; bool mirrored; };
    void call(py::Object* callable, const char* topic, const char* payload, std::size_t size);
    bool run_exec(const std::string& source);
    void report(const char* what);
    static PythonModule* active_;
    static py::Object* m_version(py::Object*, py::Object*);
    static py::Object* m_build_id(py::Object*, py::Object*);
    static py::Object* m_build_edited(py::Object*, py::Object*);
    static py::Object* m_log(py::Object*, py::Object*);
    static py::Object* m_subscribe(py::Object*, py::Object*);
    static py::Object* m_unsubscribe(py::Object*, py::Object*);
    static py::Object* m_publish(py::Object*, py::Object*);
    static py::Object* m_add_command(py::Object*, py::Object*);
    static py::Object* m_console_print(py::Object*, py::Object*);
    static py::Object* m_set_damage_multiplier(py::Object*, py::Object*);
    static py::Object* m_clear_damage_multipliers(py::Object*, py::Object*);
    static py::Object* m_inventory(py::Object*, py::Object*);
    static py::Object* m_show_text(py::Object*, py::Object*);
    static py::Object* m_hud_set(py::Object*, py::Object*);
    static py::Object* m_hud_remove(py::Object*, py::Object*);
    static py::Object* m_hud_clear(py::Object*, py::Object*);
    static py::Object* m_set_discipline_rule(py::Object*, py::Object*);
    static py::Object* m_clear_discipline_rules(py::Object*, py::Object*);
    static py::Object* m_hide_dialog_reply(py::Object*, py::Object*);
    static py::Object* m_set_dialog_text(py::Object*, py::Object*);
    static py::Object* m_clear_dialog_rules(py::Object*, py::Object*);
    static py::Object* m_hud_box(py::Object*, py::Object*);
    static py::Object* m_hud_image(py::Object*, py::Object*);
    static py::Object* m_hud_clickable(py::Object*, py::Object*);
    static py::Object* m_hud_cursor(py::Object*, py::Object*);
    static py::Object* m_is_key_down(py::Object*, py::Object*);
    static py::Object* m_key_binding(py::Object*, py::Object*);
    static py::Object* m_keys_for(py::Object*, py::Object*);
    static py::Object* m_block_key(py::Object*, py::Object*);
    static py::Object* m_clear_blocked_keys(py::Object*, py::Object*);
    static py::Object* m_press_key(py::Object*, py::Object*);
    static py::Object* m_hud_input(py::Object*, py::Object*);
    static py::Object* m_plugin_version(py::Object*, py::Object*);
    static py::Object* m_plugins(py::Object*, py::Object*);
    static py::Object* m_is_control_down(py::Object*, py::Object*);
    static py::Object* m_look_target(py::Object*, py::Object*);
    static py::Object* m_using_object(py::Object*, py::Object*);
    static py::Object* m_get_cvar(py::Object*, py::Object*);
    static py::Object* m_set_cvar(py::Object*, py::Object*);
    static py::Object* m_item_info(py::Object*, py::Object*);
    static py::Object* m_item_classes(py::Object*, py::Object*);
    static py::Object* m_block_input(py::Object*, py::Object*);
    static py::Object* m_clear_input_blocks(py::Object*, py::Object*);
    static py::Object* m_combat_state(py::Object*, py::Object*);
    static py::Object* m_stealth_state(py::Object*, py::Object*);
    static py::Object* m_player_crouched(py::Object*, py::Object*);
    static py::Object* m_open_menus(py::Object*, py::Object*);
    static py::Object* m_menu_panels(py::Object*, py::Object*);
    static py::Object* m_menu_set_text(py::Object*, py::Object*);
    static py::Object* m_menu_set_visible(py::Object*, py::Object*);
    static py::Object* m_menu_move(py::Object*, py::Object*);
    static py::Object* m_camera_mode(py::Object*, py::Object*);
    static py::Object* m_set_camera_mode(py::Object*, py::Object*);
    static py::Object* m_get_fov(py::Object*, py::Object*);
    static py::Object* m_set_fov(py::Object*, py::Object*);
    static py::Object* m_play_sound(py::Object*, py::Object*);
    static py::Object* m_stop_sound(py::Object*, py::Object*);
    static py::Object* m_menu_set_image(py::Object*, py::Object*);
    static py::Object* m_menu_press(py::Object*, py::Object*);
    static py::Object* m_menu_command(py::Object*, py::Object*);
    static py::Object* m_menu_hover(py::Object*, py::Object*);
    static py::Object* m_menu_add_label(py::Object*, py::Object*);
    static py::Object* m_menu_remove(py::Object*, py::Object*);
    static py::Object* m_camera_view(py::Object*, py::Object*);
    static py::Object* m_play_sound_at(py::Object*, py::Object*);
    static py::Object* m_play_sound_on(py::Object*, py::Object*);
    static py::Object* m_sound_length(py::Object*, py::Object*);
    static py::Object* m_menu_add_button(py::Object*, py::Object*);
    static py::Object* m_menu_add_image(py::Object*, py::Object*);
    static py::Object* m_set_camera_view(py::Object*, py::Object*);
    static py::Object* m_set_camera_angles(py::Object*, py::Object*);
    static py::Object* m_clear_camera_view(py::Object*, py::Object*);
    static py::Object* m_change_input(py::Object*, py::Object*);
    static py::Object* m_combat_npcs(py::Object*, py::Object*);
    static py::Object* m_set_item(py::Object*, py::Object*);
    static py::Object* m_reset_item(py::Object*, py::Object*);
    static py::Object* m_picker_target(py::Object*, py::Object*);
    static py::Object* m_cvars(py::Object*, py::Object*);
    static py::Object* m_read_file(py::Object*, py::Object*);
    static py::Object* m_find_files(py::Object*, py::Object*);
    static py::Object* m_item_files(py::Object*, py::Object*);
    static py::Object* m_window_create(py::Object*, py::Object*);
    static py::Object* m_window_show(py::Object*, py::Object*);
    static py::Object* m_window_remove(py::Object*, py::Object*);
    static py::Object* m_windows(py::Object*, py::Object*);
    static py::Object* m_menu_add_text_entry(py::Object*, py::Object*);
    static py::Object* m_hud_multiline(py::Object*, py::Object*);
    static py::Object* m_hud_hint(py::Object*, py::Object*);
    py::Object* string_list(const std::vector<std::string>& items);
    static py::Object* m_menu_set_colors(py::Object*, py::Object*);
    static py::Object* m_menu_set_font(py::Object*, py::Object*);
    static py::Object* m_menu_reset_style(py::Object*, py::Object*);
    static py::Object* m_menu_set_border(py::Object*, py::Object*);
    static py::Object* m_menu_set_hint(py::Object*, py::Object*);
    static py::Object* m_ini_get(py::Object*, py::Object*);
    static py::Object* m_ini_set(py::Object*, py::Object*);
    static py::Object* m_ini_sections(py::Object*, py::Object*);
    static py::Object* m_ini_keys(py::Object*, py::Object*);
    static py::Object* m_bones(py::Object*, py::Object*);
    static py::Object* m_bone_position(py::Object*, py::Object*);
    static py::Object* m_model_scale(py::Object*, py::Object*);
    static py::Object* m_set_model_scale(py::Object*, py::Object*);
    static py::Object* m_translate(py::Object*, py::Object*);
    static py::Object* m_translation_keys(py::Object*, py::Object*);
    static py::Object* m_language(py::Object*, py::Object*);
    static py::Object* m_frame_stats(py::Object*, py::Object*);
    static py::Object* m_model_scale_parts(py::Object*, py::Object*);
    static py::Object* m_entity_set(py::Object*, py::Object*);
    static py::Object* m_entity_get(py::Object*, py::Object*);
    static py::Object* m_entity_keys(py::Object*, py::Object*);
    static py::Object* m_entity_clear(py::Object*, py::Object*);
    static py::Object* m_entity_find(py::Object*, py::Object*);
    static py::Object* m_entity_position(py::Object*, py::Object*);
    static py::Object* m_find_entities(py::Object*, py::Object*);
    static py::Object* m_json_read(py::Object*, py::Object*);
    static py::Object* m_json_write(py::Object*, py::Object*);
    static py::Object* m_json_set(py::Object*, py::Object*);
    static py::Object* m_json_files(py::Object*, py::Object*);
    static py::Object* m_entity_box(py::Object*, py::Object*);
    static py::Object* m_damage_entity(py::Object*, py::Object*);
    static py::Object* m_entity_velocity(py::Object*, py::Object*);
    static py::Object* m_push_entity(py::Object*, py::Object*);
    static py::Object* m_console_command(py::Object*, py::Object*);
    static py::Object* m_db_get(py::Object*, py::Object*);
    static py::Object* m_db_set(py::Object*, py::Object*);
    static py::Object* m_db_keys(py::Object*, py::Object*);
    static py::Object* m_version_at_least(py::Object*, py::Object*);
    static py::Object* m_translate_text(py::Object*, py::Object*);
    // Mods' conversations (python_content.cpp).
    void install_content_helper();
    static py::Object* m_flush_output(py::Object*, py::Object*);
    static py::Object* m_add_dialog(py::Object*, py::Object*);
    static py::Object* m_extend_dialog(py::Object*, py::Object*);
    static py::Object* m_add_dialog_reply(py::Object*, py::Object*);
    static py::Object* m_remove_dialog(py::Object*, py::Object*);
    static py::Object* m_fire_input(py::Object*, py::Object*);
    static py::Object* m_set_relationship(py::Object*, py::Object*);
    static py::Object* m_relationship(py::Object*, py::Object*);
    static py::Object* m_set_enemy(py::Object*, py::Object*);
    static py::Object* m_npc_enemy(py::Object*, py::Object*);
    static py::Object* m_start_schedule(py::Object*, py::Object*);
    static py::Object* m_npc_schedule(py::Object*, py::Object*);
    static py::Object* m_npc_state(py::Object*, py::Object*);
    static py::Object* m_move_npc(py::Object*, py::Object*);
    static py::Object* m_move_npc_to(py::Object*, py::Object*);
    static py::Object* m_follow_npc(py::Object*, py::Object*);
    static py::Object* m_npc_senses(py::Object*, py::Object*);
    static py::Object* m_set_npc_sense(py::Object*, py::Object*);
    static py::Object* m_npc_leader(py::Object*, py::Object*);
    static py::Object* m_npc_conditions(py::Object*, py::Object*);
    static py::Object* m_npc_weapon(py::Object*, py::Object*);
    static py::Object* m_spawn_entity(py::Object*, py::Object*);
    static py::Object* m_teleport_entity(py::Object*, py::Object*);
    static py::Object* m_set_keyvalue(py::Object*, py::Object*);
    static py::Object* m_give_item(py::Object*, py::Object*);
    static py::Object* m_remove_item(py::Object*, py::Object*);
    static py::Object* m_item_count(py::Object*, py::Object*);
    static py::Object* m_equip_item(py::Object*, py::Object*);
    static py::Object* m_drop_item(py::Object*, py::Object*);
    static py::Object* m_move_item(py::Object*, py::Object*);
    static py::Object* m_menu_add_checkbox(py::Object*, py::Object*);
    static py::Object* m_menu_add_slider(py::Object*, py::Object*);
    static py::Object* m_menu_add_dropdown(py::Object*, py::Object*);
    static py::Object* m_menu_add_progress(py::Object*, py::Object*);
    static py::Object* m_menu_add_list(py::Object*, py::Object*);
    static py::Object* m_menu_list_add(py::Object*, py::Object*);
    static py::Object* m_menu_list_clear(py::Object*, py::Object*);
    static py::Object* m_menu_value(py::Object*, py::Object*);
    static py::Object* m_menu_set_value(py::Object*, py::Object*);
    static py::Object* m_menu_set_items(py::Object*, py::Object*);
    static py::Object* m_menu_block(py::Object*, py::Object*);
    static py::Object* m_hud_in_menus(py::Object*, py::Object*);
    // b0.5.47: appearance
    py::Object* set_bone_part(int entity, const char* bone, int what, const float* values, const char* options_text);
    static py::Object* m_bone_transform(py::Object*, py::Object*);
    static py::Object* m_set_bone_transform(py::Object*, py::Object*);
    static py::Object* m_set_bone_scale(py::Object*, py::Object*);
    static py::Object* m_set_bone_offset(py::Object*, py::Object*);
    static py::Object* m_set_bone_angles(py::Object*, py::Object*);
    static py::Object* m_reset_bones(py::Object*, py::Object*);
    static py::Object* m_modified_bones(py::Object*, py::Object*);
    static py::Object* m_flex_names(py::Object*, py::Object*);
    static py::Object* m_flex(py::Object*, py::Object*);
    static py::Object* m_flex_range(py::Object*, py::Object*);
    static py::Object* m_set_flex(py::Object*, py::Object*);
    static py::Object* m_release_flex(py::Object*, py::Object*);
    static py::Object* m_entity_skin(py::Object*, py::Object*);
    static py::Object* m_skin_count(py::Object*, py::Object*);
    static py::Object* m_set_entity_skin(py::Object*, py::Object*);
    static py::Object* m_body_groups(py::Object*, py::Object*);
    static py::Object* m_set_body_group(py::Object*, py::Object*);
    static py::Object* m_render_color(py::Object*, py::Object*);
    static py::Object* m_set_render_color(py::Object*, py::Object*);
    static py::Object* m_render_mode(py::Object*, py::Object*);
    static py::Object* m_set_render_mode(py::Object*, py::Object*);
    static py::Object* m_set_entity_material(py::Object*, py::Object*);
    static py::Object* m_clear_entity_materials(py::Object*, py::Object*);
    static py::Object* m_model_materials(py::Object*, py::Object*);
    static py::Object* m_entity_materials(py::Object*, py::Object*);
    static py::Object* m_set_companion(py::Object*, py::Object*);
    static py::Object* m_companions(py::Object*, py::Object*);
    static py::Object* m_companion_options(py::Object*, py::Object*);
    static py::Object* m_block_companion_map(py::Object*, py::Object*);
    // b0.5.49: HUD shapes, rotation and fonts.
    static py::Object* m_hud_line(py::Object*, py::Object*);
    static py::Object* m_screen_size(py::Object*, py::Object*);
    static py::Object* m_set_chargen_clan_rule(py::Object*, py::Object*);
    static py::Object* m_set_button_sound(py::Object*, py::Object*);
    static py::Object* m_button_sounds(py::Object*, py::Object*);
    static py::Object* m_play_ui_sound(py::Object*, py::Object*);
    static py::Object* m_hud_polygon(py::Object*, py::Object*);
    static py::Object* m_hud_strip(py::Object*, py::Object*);
    static py::Object* m_hud_circle(py::Object*, py::Object*);
    static py::Object* m_hud_ring(py::Object*, py::Object*);
    py::Object* hud_shape(py::Object* args, bool strip);
    static py::Object* m_hud_rotate(py::Object*, py::Object*);
    static py::Object* m_hud_font(py::Object*, py::Object*);
    // Interface building blocks (0.8)
    static py::Object* m_hud_z(py::Object*, py::Object*);
    static py::Object* m_hud_clip(py::Object*, py::Object*);
    static py::Object* m_hud_corner_radius(py::Object*, py::Object*);
    static py::Object* m_hud_text_arc(py::Object*, py::Object*);
    static py::Object* m_hud_gradient(py::Object*, py::Object*);
    static py::Object* m_hud_wrap(py::Object*, py::Object*);
    static py::Object* m_hud_measure_text(py::Object*, py::Object*);
    static py::Object* m_hud_sprite(py::Object*, py::Object*);
    static py::Object* m_hud_sprite_uv(py::Object*, py::Object*);
    static py::Object* m_hud_image_size(py::Object*, py::Object*);
    static py::Object* m_hud_cursor_pos(py::Object*, py::Object*);
    static py::Object* m_discipline_target(py::Object*, py::Object*);
    py::Object* target_result(py::Object* args, int kind, const char* format);
    static py::Object* m_hud_focus(py::Object*, py::Object*);
    static py::Object* m_hud_input_text(py::Object*, py::Object*);
    static py::Object* m_hud_align(py::Object*, py::Object*);
    static py::Object* m_hud_size(py::Object*, py::Object*);
    py::Object* hud_result(HudSet r);
    int key_argument(const char* name, bool while_starting = false);
    static void run_command(void* user, const CommandArgs& args);
    static void deliver(const char* topic, const void* payload, std::size_t size, void* user);
    static PythonModule* enter(); // returns the instance, or sets a Python exception
    py::Object* none();
    py::Object* integer(long value);
    py::Object* fail(py::Object** type, const char* message);
    const py::Api& api_;
    MessageBus& bus_;
    HostInfo info_;
    void (*log_)(const char*);
    DWORD thread_;
    std::vector<std::unique_ptr<Sub>> subs_;
    ConsoleRegistry* console_;
    std::vector<std::unique_ptr<Command>> commands_;
    std::vector<Deferred> deferred_;
    unsigned dropped_ = 0;
    bool error_reported_ = false;
    std::vector<std::string> exec_queue_; // python_exec calls from inside game internals
    DamageRules* damage_ = nullptr;
    InventorySource inventory_ = nullptr;
    TextSink text_ = nullptr;
    HudOverlay* hud_ = nullptr;
    DisciplineRules* disciplines_ = nullptr;
    DialogControl* dialogs_ = nullptr;
    std::vector<std::unique_ptr<Function>> functions_;
    std::vector<std::unique_ptr<Def>> defs_;
    py::Object* native_ = nullptr; // blse_native (borrowed: sys.modules owns it)
    py::Object* key_main_ = nullptr; // cached "__main__" string key for zero-alloc DictGetItem
    py::Object* key_blse_native_ = nullptr; // cached "blse_native" string key for zero-alloc DictGetItem
};
}
#endif
