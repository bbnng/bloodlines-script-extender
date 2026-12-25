#include "python_module.h"
#include "chargen.h"
#include "menu_sounds.h"
#include "npc_ai.h"
#include "companions.h"
#include "world.h"
#include "blse_api.h"
#include "input.h"
#include "plugin_manager.h"
#include "saveload.h"
#include "cvars.h"
#include "gameplay_events.h"
#include "items.h"
#include "menus.h"
#include "menu_contents.h"
#include "camera_sound.h"
#include "script_loader.h"
#include "game_files.h"
#include "ini_files.h"
#include "models.h"
#include "appearance.h"
#include "translations.h"
#include "frame_stats.h"
#include "entity_data.h"
#include "json_files.h"
#include "shared_db.h"
#include "plugin_info.h"
#include "host_info.h"
#include "damage.h"
#include "dialog_content.h"
#include "split_link.h"
#include "split_bridge.h"
#include "hud_d3d9.h"
#include "scene_view.h"
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
namespace blse {
PythonModule* PythonModule::active_ = nullptr;

namespace {
py::MethodDef methods[] = {
    {"version", nullptr, py::meth_varargs, "version() -> str. BLSE runtime version."},
    {"build_id", nullptr, py::meth_varargs, "build_id() -> str or None. Recognized game binary profile."},
    {"build_edited", nullptr, py::meth_varargs, "build_edited() -> str or None. None on an unknown build; '' when the game DLLs are files BLSE knows; otherwise the DLLs a patch edited in place, comma-separated ('vampire.dll')."},
    {"log", nullptr, py::meth_varargs, "log(message). Write a line to the BLSE log."},
    {"subscribe", nullptr, py::meth_varargs, "subscribe(topic, callable) -> token. callable(topic, data) is called for each message."},
    {"unsubscribe", nullptr, py::meth_varargs, "unsubscribe(token) -> 1 if removed, else 0."},
    {"publish", nullptr, py::meth_varargs, "publish(topic[, data]) -> 1 if accepted. Delivers synchronously to native and Python subscribers."},
    {"add_command", nullptr, py::meth_varargs, "add_command(name, callable[, help]) -> 1. Adds a console command; callable(name, args) runs when it is entered."},
    {"console_print", nullptr, py::meth_varargs, "console_print(text). Prints a line to the game console (print does not reach it)."},
    {"set_damage_multiplier", nullptr, py::meth_varargs, "set_damage_multiplier(victim, factor[, attacker]) -> 1. Multiplies damage to victim (classname, targetname or '*') from attacker (default '*'); factor 1 removes the rule."},
    {"clear_damage_multipliers", nullptr, py::meth_varargs, "clear_damage_multipliers(). Removes every rule set from Python."},
    {"inventory", nullptr, py::meth_varargs, "inventory([name]) -> list of str. Item classnames carried by the player, or by the character with that targetname."},
    {"hud_set", nullptr, py::meth_varargs, "hud_set(id, text, x, y[, color[, size[, align[, valign]]]]) -> 1. Shows or updates a HUD text element: x, y are fractions of the screen (0..1), color '#RRGGBB' or '#RRGGBBAA' (default white), size the font height in pixels (8..96, default 24), align 'left'/'center'/'right', valign 'top'/'middle'/'bottom' (omitted: unchanged, left/top for a new element)."},
    {"hud_remove", nullptr, py::meth_varargs, "hud_remove(id) -> 1 if removed, else 0."},
    {"hud_clear", nullptr, py::meth_varargs, "hud_clear(). Removes every HUD element set from Python."},
    {"set_discipline_rule", nullptr, py::meth_varargs, "set_discipline_rule(discipline[, who[, allow[, cost]]]) -> 1. Blocks (allow=0) a Discipline or scales its blood cost (cost: 0 free, 2 double) for who: '*' (default), 'player', a classname or a targetname. discipline is a stats.txt name ('potence') or '*'. allow=1, cost=1 removes the rule."},
    {"clear_discipline_rules", nullptr, py::meth_varargs, "clear_discipline_rules(). Removes every Discipline rule set from Python."},
    {"show_text", nullptr, py::meth_varargs, "show_text(text[, kind]) -> 1. Shows text to the player; kind is 'center' (default, middle of the screen), 'top' (top-left line) or 'console'."},
    {"hide_dialog_reply", nullptr, py::meth_varargs, "hide_dialog_reply(file, line[, hidden]) -> 1. Hides the player's reply `line` of the dialogue file (e.g. 'jack_tutorial.dlg', or '*' for any); hidden=0 shows it again. The last visible reply is never hidden."},
    {"set_dialog_text", nullptr, py::meth_varargs, "set_dialog_text(file, line, text) -> 1. Shows text instead of line `line` (an NPC line or a reply) of the dialogue file; None or '' removes the replacement. Up to 1000 bytes."},
    {"clear_dialog_rules", nullptr, py::meth_varargs, "clear_dialog_rules(). Removes every dialogue rule set from Python."},
    {"hud_box", nullptr, py::meth_varargs, "hud_box(id, x, y, w, h[, color[, border]]) -> 1. Shows or updates a filled box: x, y, w, h are fractions of the screen; color '#RRGGBB' or '#RRGGBBAA' (default '#00000080'); border the color of a 1-pixel outline (default none)."},
    {"hud_image", nullptr, py::meth_varargs, "hud_image(id, material, x, y, w, h[, color]) -> 1. Shows or updates an image: material is a path under materials/ without '.vmt' (e.g. 'interface/mainmenu/vtm_title'); color tints it (default white)."},
    {"hud_clickable", nullptr, py::meth_varargs, "hud_clickable(id[, on]) -> 1 if the element exists. Clicks on clickable elements are reported as blse.hud_click while cursor mode is on."},
    {"hud_cursor", nullptr, py::meth_varargs, "hud_cursor([on[, pointer]]) -> 1. Cursor mode: frees the mouse from looking around, shows a pointer (pointer=0: none) and reports clicks (blse.hud_click). Ends at level changes."},
    {"is_key_down", nullptr, py::meth_varargs, "is_key_down(key) -> 1 if the key is held, else 0. key is a key name as in the bind command: 'a', '5', 'F5', 'SPACE', 'MOUSE1', 'KP_ENTER', ..."},
    {"key_binding", nullptr, py::meth_varargs, "key_binding(key) -> str. The command bound to the key ('' if none)."},
    {"keys_for", nullptr, py::meth_varargs, "keys_for(command) -> list of key names bound to command (e.g. '+jump')."},
    {"block_key", nullptr, py::meth_varargs, "block_key(key[, blocked]) -> 1. While blocked, pressing the key in play does not reach the game (blse.key_down is still sent). blocked=0 unblocks."},
    {"clear_blocked_keys", nullptr, py::meth_varargs, "clear_blocked_keys(). Unblocks every key blocked from Python."},
    {"hud_input", nullptr, py::meth_varargs, "hud_input(id, x, y, w, h[, text[, size[, max]]]) -> 1. A text entry field: clicking it in cursor mode lets the player type (Enter: blse.hud_text_submit, Escape: blse.hud_text_cancel, each change: blse.hud_text_changed). text None keeps the current text; size 8..96 (default 20); max 1..1023 characters (default 64)."},
    {"hud_focus", nullptr, py::meth_varargs, "hud_focus([id]) -> 1 if focused. Gives the input `id` the keyboard; no id (or '') ends text entry."},
    {"hud_input_text", nullptr, py::meth_varargs, "hud_input_text(id) -> str. The current text of an input."},
    {"hud_align", nullptr, py::meth_varargs, "hud_align(id, align[, valign]) -> 1 if it is a text element. align: 'left' (x is the left edge), 'center' or 'right'; valign: 'top' (y is the top edge), 'middle' or 'bottom'."},
    {"hud_size", nullptr, py::meth_varargs, "hud_size(id) -> (w, h) as fractions of the screen, or None. Text elements report their size as last drawn."},
    {"press_key", nullptr, py::meth_varargs, "press_key(key[, mode]) -> 1. Simulates the key: mode 'tap' (default: press, release after the next game frame), 'down' (press and hold) or 'up' (release)."},
    {"plugin_version", nullptr, py::meth_varargs, "plugin_version(name) -> str or None. The version of a loaded native plugin (by its declared or file name, any case); '' if it declares none; None if it is not loaded."},
    {"plugins", nullptr, py::meth_varargs, "plugins() -> list of (name, version). The loaded native plugins."},
    {"look_target", nullptr, py::meth_varargs, "look_target() -> (classname, name, handle) or None. The entity under the crosshair (the one whose name the game shows)."},
    {"using_object", nullptr, py::meth_varargs, "using_object() -> (classname, name, handle) or None. What the player is in the middle of using."},
    {"discipline_target", nullptr, py::meth_varargs, "discipline_target() -> (classname, name, handle) or None. The target for Disciplines."},
    {"is_control_down", nullptr, py::meth_varargs, "is_control_down(command) -> 1 while a key whose press ran command (e.g. '+jump') is held, else 0."},
    {"get_cvar", nullptr, py::meth_varargs, "get_cvar(name) -> str or None. The value of a console variable (None if there is none)."},
    {"set_cvar", nullptr, py::meth_varargs, "set_cvar(name, value) -> 1 or 0. Sets a console variable as the console would (value is text: str(5)); 0 if there is no such variable."},
    {"item_info", nullptr, py::meth_varargs, "item_info(classname) -> (name, description, type, price, sell_price, weight, flags, model) or None."},
    {"item_classes", nullptr, py::meth_varargs, "item_classes() -> list of the item classnames the game has loaded."},
    {"block_input", nullptr, py::meth_varargs, "block_input(input[, target[, blocked]]) -> 1. While blocked, entities (any, or target by classname or name) ignore the input; blocked=0 unblocks."},
    {"clear_input_blocks", nullptr, py::meth_varargs, "clear_input_blocks(). Removes every input block made from Python."},
    {"combat_state", nullptr, py::meth_varargs, "combat_state() -> 'combat', 'alert', 'normal' or '' (none announced yet in this level)."},
    {"stealth_state", nullptr, py::meth_varargs, "stealth_state() -> (level, meter) or None. level 0 unseen, 1 noticed, 2 detected; meter 0..100 as the HUD shows it. None outside a level."},
    {"player_crouched", nullptr, py::meth_varargs, "player_crouched() -> 1 while the player is crouched, 0 standing, None outside a level or in the game window's process of the split."},
    {"open_menus", nullptr, py::meth_varargs, "open_menus() -> list of the open game screens ('inventory', 'character', 'game_menu', ...)."},
    {"menu_panels", nullptr, py::meth_varargs, "menu_panels(screen) -> list of (path, class, visible, x, y, w, h, text, kind, image, command) for the screen and every panel in it (text: labels, buttons and text fields, else None; kind: 'label', 'button', 'text_entry', 'image', 'panel' or ''; image: an image panel's image, else None; command: the command a button sends, else None), or None if the screen is not open."},
    {"menu_set_text", nullptr, py::meth_varargs, "menu_set_text(screen, path, text) -> 1 or 0. Changes the text of a label, button or text field in an open screen."},
    {"menu_set_visible", nullptr, py::meth_varargs, "menu_set_visible(screen, path, visible) -> 1 or 0. Shows or hides a panel of an open screen."},
    {"menu_move", nullptr, py::meth_varargs, "menu_move(screen, path, x, y[, w, h]) -> 1 or 0. Moves (and resizes) a panel of an open screen, in pixels."},
    {"camera_mode", nullptr, py::meth_varargs, "camera_mode() -> 'first', 'third' or None."},
    {"set_camera_mode", nullptr, py::meth_varargs, "set_camera_mode(mode) -> 1 or 0. 'first' or 'third' person, through the game's own camera toggle."},
    {"get_fov", nullptr, py::meth_varargs, "get_fov() -> the player's field of view in degrees (0: the game's default), or None outside a level."},
    {"set_fov", nullptr, py::meth_varargs, "set_fov(degrees) -> 1 or 0. Sets the player's field of view (1..179; 0 restores the default)."},
    {"play_sound", nullptr, py::meth_varargs, "play_sound(file[, volume[, pitch]]) -> 1 or 0. Plays a sound below sound/ ('player/pl_wade2.wav') without position; volume 0..1 (default 1), pitch 100 normal."},
    {"stop_sound", nullptr, py::meth_varargs, "stop_sound(file[, entity]) -> 1 or 0. Stops a sound started with play_sound or play_sound_at, or with play_sound_on on that entity."},
    {"menu_set_image", nullptr, py::meth_varargs, "menu_set_image(screen, path, image) -> 1 or 0. Shows another image in an image panel (a name below materials/vgui/, as in the game's .res files)."},
    {"menu_press", nullptr, py::meth_varargs, "menu_press(screen, path) -> 1 or 0. Presses a button, as a mouse click does."},
    {"menu_command", nullptr, py::meth_varargs, "menu_command(screen, path, command) -> 1 or 0. Gives a panel (usually the screen itself, path '') a command, the way its buttons do."},
    {"menu_hover", nullptr, py::meth_varargs, "menu_hover(screen, path[, entered]) -> 1 or 0. Tells a panel the mouse came over it (entered 1, the default) or left it (0); some game controls act on hover (the character sheet's dots buy only after it)."},
    {"menu_add_label", nullptr, py::meth_varargs, "menu_add_label(screen, parent_path, name, text, x, y, w, h) -> 1 or 0. Adds a label to an open screen (or updates the one added before with that name)."},
    {"menu_remove", nullptr, py::meth_varargs, "menu_remove(screen, path) -> 1 or 0. Removes a label, button or image added from Python."},
    {"camera_view", nullptr, py::meth_varargs, "camera_view() -> (x, y, z, pitch, yaw, roll) the view is rendered from, or None outside a level."},
    {"play_sound_at", nullptr, py::meth_varargs, "play_sound_at(file, x, y, z[, volume[, pitch[, attenuation]]]) -> 1 or 0. Plays a sound from a point in the world; attenuation 0.8 is normal (default), 0 heard everywhere."},
    {"play_sound_on", nullptr, py::meth_varargs, "play_sound_on(file, entity[, volume[, pitch[, attenuation]]]) -> 1 or 0. Plays a sound from an entity (handle or index), following it."},
    {"sound_length", nullptr, py::meth_varargs, "sound_length(file) -> seconds, or None if the file is not found or not a WAV or MP3 file."},
    {"menu_add_button", nullptr, py::meth_varargs, "menu_add_button(screen, parent_path, name, text, x, y, w, h) -> 1 or 0. Adds a button to an open screen; clicking it sends blse.menu_button (screen, path)."},
    {"menu_add_image", nullptr, py::meth_varargs, "menu_add_image(screen, parent_path, name, image, x, y, w, h) -> 1 or 0. Adds an image panel showing image (below materials/vgui/)."},
    {"set_camera_view", nullptr, py::meth_varargs, "set_camera_view(x, y, z[, pitch, yaw, roll[, keep_mode]]) -> 1 or 0. Renders the game from this point (and with these angles) until clear_camera_view() or the level ends; the player still moves and aims as before. BLSE switches to third person meanwhile, unless keep_mode is 1."},
    {"set_camera_angles", nullptr, py::meth_varargs, "set_camera_angles(pitch, yaw, roll) -> 1 or 0. Renders with these angles from the player's own view point."},
    {"clear_camera_view", nullptr, py::meth_varargs, "clear_camera_view(). The game's own view again."},
    {"change_input", nullptr, py::meth_varargs, "change_input(input, target, value[, when]) -> 1. Entities (any if target is '', else by classname or name) get the input with value instead of its own (only when its own is when, if given); value None removes the change. Inputs without a value cannot be changed."},
    {"combat_npcs", nullptr, py::meth_varargs, "combat_npcs() -> list of (npc_handle, classname, name, target_handle, target_classname, target_name) for the NPCs fighting now."},
    {"set_item", nullptr, py::meth_varargs, "set_item(classname, field, value) -> 1 or 0. Changes an item's 'name', 'description', 'price', 'sell_price', 'weight', or a weapon's 'ammo_name', 'ammo_description', 'ammo_price', for the rest of the session; 0: the item is not loaded yet and gets the value when it is."},
    {"picker_target", nullptr, py::meth_varargs, "picker_target() -> (classname, name, handle) or None. The console's !picker: the entity straight ahead, else the one nearest the crosshair (any entity, also ones the game does not name)."},
    {"cvars", nullptr, py::meth_varargs, "cvars([commands]) -> list of the console variables' names (with commands=1 the commands' too)."},
    {"read_file", nullptr, py::meth_varargs, "read_file(path) -> the file's contents as a string, or None. Found the way the game finds its files (its folders and .vpk packs), e.g. 'cfg/config.cfg'; at most 4 MB."},
    {"find_files", nullptr, py::meth_varargs, "find_files(wildcard) -> list of the names matching it, e.g. find_files('vdata/items/*.txt'), or None if unavailable."},
    {"item_files", nullptr, py::meth_varargs, "item_files() -> list of every item there is a file for (classnames), loaded or not; item_info() answers for all of them."},
    {"window_create", nullptr, py::meth_varargs, "window_create(name, title, x, y, w, h) -> 1 or 0. A window of the game's own kind (title bar, close button; it takes the mouse and keyboard while shown), shown; again: new title, position and size. Its name works as the screen for menu_add_label/button/image/text_entry and the other menu_ functions."},
    {"window_show", nullptr, py::meth_varargs, "window_show(name, visible) -> 1 or 0. Shows or hides a window made from Python."},
    {"window_remove", nullptr, py::meth_varargs, "window_remove(name) -> 1 or 0. Deletes a window made from Python, with what is in it."},
    {"windows", nullptr, py::meth_varargs, "windows() -> list of the mods' windows' names."},
    {"menu_add_text_entry", nullptr, py::meth_varargs, "menu_add_text_entry(screen, parent_path, name, text, x, y, w, h[, multiline]) -> 1 or 0. Adds a text field (several lines if multiline=1); read its text with menu_panels, change it with menu_set_text."},
    {"hud_multiline", nullptr, py::meth_varargs, "hud_multiline(id[, on]) -> 1 or 0. A HUD input with several lines: words wrap, Enter starts a new line, Ctrl+Enter submits."},
    {"hud_hint", nullptr, py::meth_varargs, "hud_hint(id, hint) -> 1 or 0. A hint shown faintly in a HUD input while it is empty ('' for none)."},
    {"reset_item", nullptr, py::meth_varargs, "reset_item(classname) -> 1 or 0. The game's own values again for the fields changed from Python."},
    {"menu_set_colors", nullptr, py::meth_varargs, "menu_set_colors(screen, path, fg[, bg]) -> 1 or 0. The text color and the background ('#RRGGBB' or '#RRGGBBAA'; None keeps it; alpha 00: no background) of a game panel or a mod's. Kept while the panel exists."},
    {"menu_set_font", nullptr, py::meth_varargs, "menu_set_font(screen, path, face, size[, weight]) -> 1 or 0. A font (a Windows or game font face, size in pixels 6-128, weight 100-900, default 400) for a label, button or text field."},
    {"menu_reset_style", nullptr, py::meth_varargs, "menu_reset_style(screen, path) -> 1 or 0. The game's own colors and font again for a panel restyled from Python."},
    {"menu_set_hint", nullptr, py::meth_varargs, "menu_set_hint(screen, path, hint) -> 1 or 0. A hint shown faintly while a text field added from Python is empty ('' for none)."},
    {"menu_set_border", nullptr, py::meth_varargs, "menu_set_border(screen, path, visible) -> 1 or 0. Whether a panel draws its outline (a window's frame lines)."},
    {"ini_get", nullptr, py::meth_varargs, "ini_get(mod, section, key[, default]) -> the value from <mod>.ini (in the mod folder of that name, else Bin/loader/blse/config/), or default (None). With a number as default, the value is converted to its type (default if it is not a number)."},
    {"ini_set", nullptr, py::meth_varargs, "ini_set(mod, section, key, value) -> 1 or 0. Writes the value (a string or a number; None removes the key) into <mod>.ini, keeping the rest of the file."},
    {"ini_sections", nullptr, py::meth_varargs, "ini_sections(mod) -> list of the sections in <mod>.ini, or None if there is no such file."},
    {"ini_keys", nullptr, py::meth_varargs, "ini_keys(mod, section) -> list of the keys of a section in <mod>.ini, or None if there is no such file."},
    {"bones", nullptr, py::meth_varargs, "bones(entity) -> list of the bone names of an entity's model (index or handle), or None if it has none."},
    {"bone_position", nullptr, py::meth_varargs, "bone_position(entity, bone) -> (x, y, z, pitch, yaw, roll) of a bone in the world, or None."},
    {"model_scale", nullptr, py::meth_varargs, "model_scale(entity) -> the scale of an entity's model (1.0 normal), or None if it has none."},
    {"set_model_scale", nullptr, py::meth_varargs, "set_model_scale(entity, scale[, parts]) -> 1 or 0. Draws the model larger or smaller (0.05-8). parts, optional: 'view' (eye height), 'hitboxes', 'collision' or 'all', also scaled until the level ends; '' (default) the picture only. Until the level ends (saves hold the size from before); with 'keep' everything is applied again after loads and level changes."},
    {"translate", nullptr, py::meth_varargs, "translate(mod, key) -> the text for key from translations/<mod>_<language>.txt (or _english.txt), else the key."},
    {"translation_keys", nullptr, py::meth_varargs, "translation_keys(mod) -> list of the keys in the mod's translation file for the current language (or English)."},
    {"language", nullptr, py::meth_varargs, "language() -> the language translations use: 'english', 'german', ..."},
    {"frame_stats", nullptr, py::meth_varargs, "frame_stats() -> (fps, last_ms, average_ms, worst_ms, frames) over the last second, or None before two frames were drawn."},
    {"model_scale_parts", nullptr, py::meth_varargs, "model_scale_parts(entity) -> the parts scaled with the model ('view hitboxes collision', '' for the picture only), or None if it has no model."},
    {"entity_set", nullptr, py::meth_varargs, "entity_set(entity, key, value) -> 1 or 0. Stores a value (a string or a number; None removes it) on an entity (index or handle), saved with the game and readable by every mod."},
    {"entity_get", nullptr, py::meth_varargs, "entity_get(entity, key[, default]) -> the value stored on an entity, or default (None)."},
    {"entity_keys", nullptr, py::meth_varargs, "entity_keys(entity) -> list of the keys stored on an entity, or None if there is no such entity."},
    {"entity_clear", nullptr, py::meth_varargs, "entity_clear(entity[, prefix]) -> how many values were removed from an entity (those whose key starts with prefix)."},
    {"entity_find", nullptr, py::meth_varargs, "entity_find(key) -> list of the handles of this level's entities (and the player) that have a value for key."},
    {"entity_position", nullptr, py::meth_varargs, "entity_position(entity) -> (x, y, z) of an entity, or None."},
    {"find_entities", nullptr, py::meth_varargs, "find_entities(x, y, z, radius[, classname[, flags[, limit]]]) -> list of (handle, classname, name, distance), nearest first. classname: '' any, 'npc_*' a prefix, or a class. flags: 'characters', 'alive', 'noplayer'."},
    {"json_read", nullptr, py::meth_varargs, "json_read(file[, path]) -> the contents of data/<file>.json (or the value at path) as dicts, lists, strings and numbers; None if missing. ValueError for a broken file."},
    {"json_write", nullptr, py::meth_varargs, "json_write(file, value[, pretty]) -> 1 or 0. Writes dicts, lists, tuples, strings, numbers and None to data/<file>.json."},
    {"json_set", nullptr, py::meth_varargs, "json_set(file, path, value) -> 1 or 0. Sets one value in data/<file>.json ('a.b', 'list[2]'), keeping the rest of the file; None removes it."},
    {"json_files", nullptr, py::meth_varargs, "json_files([folder]) -> list of the JSON files (without .json) in data/ or a folder of it."},
    {"entity_box", nullptr, py::meth_varargs, "entity_box(entity) -> (min_x, min_y, min_z, max_x, max_y, max_z): the entity's collision box around its origin, or None."},
    {"damage_entity", nullptr, py::meth_varargs, "damage_entity(entity, amount[, attacker[, type]]) -> 1 or 0. Hurts an entity through the game's own damage (the victim reacts to the attacker; damage rules and events apply). attacker: an entity or -1 (none); type: damage type bits (0 generic)."},
    {"entity_velocity", nullptr, py::meth_varargs, "entity_velocity(entity) -> (x, y, z) units a second, or None."},
    {"push_entity", nullptr, py::meth_varargs, "push_entity(entity, x, y, z[, add]) -> 1 or 0. Adds the velocity to the entity's (add 1, the default) or sets it (add 0); a z of 300 or more lifts a character off the ground."},
    {"console_command", nullptr, py::meth_varargs, "console_command(line) -> 1 or 0. Runs a console command line as if typed in the console (queued: it runs before the next frame)."},
    {"db_get", nullptr, py::meth_varargs, "db_get(path[, default]) -> the value at path ('mymod.settings.speed', '' all) in the database shared by every mod and saved with the game, or default (None)."},
    {"db_set", nullptr, py::meth_varargs, "db_set(path, value) -> 1 or 0. Sets a value (dicts, lists, strings, numbers; None removes it) in the shared, saved database."},
    {"db_keys", nullptr, py::meth_varargs, "db_keys([path]) -> list of the keys of the object at path in the shared database, or None."},
    {"version_at_least", nullptr, py::meth_varargs, "version_at_least(version) -> 1 if this BLSE is that version or newer ('b0.5.42'), else 0."},
    {"translate_text", nullptr, py::meth_varargs, "translate_text(text) -> text with a '$KEY' (and its {placeholders}) translated from any mod's translation files, or the text as given."},
    {"fire_input", nullptr, py::meth_varargs, "fire_input(entity, input[, value[, activator]]) -> 1 if the entity handled the input, else 0. Sends an input as the map's I/O does (input rules and blse.entity_input see it). activator: an entity, or -1 (the default) for the player."},
    {"set_relationship", nullptr, py::meth_varargs, "set_relationship(npc, target, disposition[, priority]) -> 1 or 0. How the NPC feels about one entity: 'hate', 'fear', 'like' or 'neutral' (saved with the game). priority: higher wins among enemies (default 0)."},
    {"relationship", nullptr, py::meth_varargs, "relationship(npc, target) -> (disposition, priority), e.g. ('hate', 0), or None."},
    {"set_enemy", nullptr, py::meth_varargs, "set_enemy(npc, target) -> 1 or 0. Makes target the NPC's enemy and tells it where the target is. -1 clears it and calms the NPC (back to idle). The NPC keeps an enemy only while it hates it."},
    {"npc_enemy", nullptr, py::meth_varargs, "npc_enemy(npc) -> the handle of the NPC's enemy, or None."},
    {"start_schedule", nullptr, py::meth_varargs, "start_schedule(npc, schedule) -> 1 or 0. Runs one of the NPC's schedules once ('SCHED_TROIKA_FLEE' or 'TROIKA_FLEE'), then its AI carries on; 0 if its kind has no such schedule."},
    {"npc_schedule", nullptr, py::meth_varargs, "npc_schedule(npc) -> the name of the schedule the NPC runs now ('' if none), or None."},
    {"npc_state", nullptr, py::meth_varargs, "npc_state(npc) -> the NPC's state: 'idle', 'alert', 'combat', 'fleeing', 'dead', ... or None."},
    {"move_npc", nullptr, py::meth_varargs, "move_npc(npc, goal[, run]) -> 1 or 0. Sends the NPC to an entity (walking, or running with run 1)."},
    {"move_npc_to", nullptr, py::meth_varargs, "move_npc_to(npc, x, y, z[, run]) -> 1 or 0. Sends the NPC to a point (walking, or running with run 1)."},
    {"follow_npc", nullptr, py::meth_varargs, "follow_npc(npc, leader) -> 1 or 0. The NPC follows the leader (any entity) until it dies, the level ends, follow_npc(npc, -1) or a move; it is not kept in saves."},
    {"npc_leader", nullptr, py::meth_varargs, "npc_leader(npc) -> the handle of the entity the NPC follows, or None."},
    {"npc_conditions", nullptr, py::meth_varargs, "npc_conditions(npc) -> list of the AI condition ids set now (64 no ammo, 79 can fire, 99 a friend in the line of fire, ...), or None."},
    {"npc_weapon", nullptr, py::meth_varargs, "npc_weapon(npc) -> (classname, rounds in the clip) of the weapon in its hands, or None."},
    {"spawn_entity", nullptr, py::meth_varargs, "spawn_entity(classname, x, y, z[, yaw[, keyvalues]]) -> the new entity's handle, or None. keyvalues: a dict of the map's keys ('model', 'targetname', ...)."},
    {"teleport_entity", nullptr, py::meth_varargs, "teleport_entity(entity, x, y, z[, yaw]) -> 1 or 0. Puts an entity (the player too) somewhere at once, optionally turned."},
    {"set_keyvalue", nullptr, py::meth_varargs, "set_keyvalue(entity, key, value) -> 1 or 0. Sets one of the entity's keyvalues as a map does ('targetname' renames it, 'dialogname' gives an NPC another conversation); keys read only when an entity spawns change nothing later."},
    {"give_item", nullptr, py::meth_varargs, "give_item(owner, classname) -> 1 or 0. Gives an item to the player, an NPC or a container."},
    {"remove_item", nullptr, py::meth_varargs, "remove_item(owner, classname[, count]) -> how many were removed (from stacks first)."},
    {"item_count", nullptr, py::meth_varargs, "item_count(owner, classname) -> how many the owner has (stacks counted), or None if it has no inventory."},
    {"equip_item", nullptr, py::meth_varargs, "equip_item(owner, classname) -> 1 or 0. Switches the character to that item (a weapon in its hands)."},
    {"drop_item", nullptr, py::meth_varargs, "drop_item(owner, classname) -> 1 or 0. Drops one into the world, as the inventory screen does; 0 for items that may not be dropped."},
    {"move_item", nullptr, py::meth_varargs, "move_item(from, to, classname) -> 1 or 0. Moves the item (a whole stack) between inventories: the player, NPCs, containers."},
    {"menu_add_checkbox", nullptr, py::meth_varargs, "menu_add_checkbox(screen, parent_path, name, text, checked, x, y, w, h) -> 1 or 0. The game's checkbox; changes by the player send blse.menu_changed."},
    {"menu_add_slider", nullptr, py::meth_varargs, "menu_add_slider(screen, parent_path, name, minimum, maximum, value, x, y, w, h) -> 1 or 0. The game's slider (whole numbers)."},
    {"menu_add_dropdown", nullptr, py::meth_varargs, "menu_add_dropdown(screen, parent_path, name, items, selected, x, y, w, h) -> 1 or 0. The game's drop-down list; its value is the chosen text."},
    {"menu_add_progress", nullptr, py::meth_varargs, "menu_add_progress(screen, parent_path, name, value, x, y, w, h) -> 1 or 0. The game's progress bar (0 to 1)."},
    {"menu_add_list", nullptr, py::meth_varargs, "menu_add_list(screen, parent_path, name, x, y, w, h) -> 1 or 0. A scrolling list; add rows with menu_list_add."},
    {"menu_list_add", nullptr, py::meth_varargs, "menu_list_add(screen, list_path, row, text[, height]) -> 1 or 0. A row (a button: clicks are blse.menu_button with '<list>/<row>'); an existing row gets the text."},
    {"menu_list_clear", nullptr, py::meth_varargs, "menu_list_clear(screen, list_path) -> 1 or 0. Removes every row."},
    {"menu_value", nullptr, py::meth_varargs, "menu_value(screen, path) -> a control's value as text ('1'/'0', a slider's number, a progress bar's fraction, a drop-down's text), also the game's own; None otherwise."},
    {"menu_set_value", nullptr, py::meth_varargs, "menu_set_value(screen, path, value) -> 1 or 0. Sets a checkbox, slider, progress bar or drop-down (the game's own too)."},
    {"menu_set_items", nullptr, py::meth_varargs, "menu_set_items(screen, path, items) -> 1 or 0. New choices for a drop-down this mod added."},
    {"menu_block", nullptr, py::meth_varargs, "menu_block(screen[, on]) -> 1 or 0. Keeps a game screen ('inventory', 'character', 'map', 'game_menu', ...) from opening; blse.menu_blocked tells when the game tried."},
    {"hud_in_menus", nullptr, py::meth_varargs, "hud_in_menus(id[, on]) -> 1 if the element exists. It is also drawn over game screens, the game's menu and the main menu."},
    {"bone_transform", nullptr, py::meth_varargs, "bone_transform(entity, bone) -> (sx, sy, sz, ox, oy, oz, pitch, yaw, roll, options) of the bone's modifier (1 1 1 0 0 0 0 0 0 '' if it has none), or None without the model or bone."},
    {"set_bone_transform", nullptr, py::meth_varargs, "set_bone_transform(entity, bone, sx, sy, sz, ox, oy, oz, pitch, yaw, roll[, options]) -> 1 or 0. The bone's whole modifier, in its own space: scale 0.05-8, offset -256..256 units, angles in degrees; children follow. 1 1 1 0 0 0 0 0 0 removes it. options: 'hitboxes' (hits and attachments too), 'alone' (children keep their size and place), 'keep' (applied again after loads and level changes); None or omitted keeps the bone's options."},
    {"set_bone_scale", nullptr, py::meth_varargs, "set_bone_scale(entity, bone, scale[, options]) -> 1 or 0. Scales a bone (0.05-8) and the bones below it, keeping its offset and angles. options as set_bone_transform."},
    {"set_bone_offset", nullptr, py::meth_varargs, "set_bone_offset(entity, bone, x, y, z[, options]) -> 1 or 0. Moves a bone (-256..256 units along its own axes), keeping its scale and angles."},
    {"set_bone_angles", nullptr, py::meth_varargs, "set_bone_angles(entity, bone, pitch, yaw, roll[, options]) -> 1 or 0. Turns a bone (degrees, in its own frame), keeping its scale and offset."},
    {"reset_bones", nullptr, py::meth_varargs, "reset_bones(entity[, bone]) -> 1 or 0. Removes a bone's modifier, or all of the entity's."},
    {"modified_bones", nullptr, py::meth_varargs, "modified_bones(entity) -> list of the bones with modifiers, or None without a model."},
    {"flex_names", nullptr, py::meth_varargs, "flex_names(entity) -> list of the model's flex controllers (facial expressions), or None if it has none."},
    {"flex", nullptr, py::meth_varargs, "flex(entity, name) -> a flex controller's value in its own units, or None."},
    {"flex_range", nullptr, py::meth_varargs, "flex_range(entity, name) -> (minimum, maximum) of a flex controller, or None."},
    {"set_flex", nullptr, py::meth_varargs, "set_flex(entity, name, value[, options]) -> 1 or 0. Holds a flex controller at a value (clamped to its range) against the game's expressions until release_flex or the level ends; 'keep': kept in the save."},
    {"release_flex", nullptr, py::meth_varargs, "release_flex(entity[, name]) -> 1 or 0. The game's expressions again for one controller, or all of the entity's."},
    {"entity_skin", nullptr, py::meth_varargs, "entity_skin(entity) -> the skin number of the entity's model, or None."},
    {"skin_count", nullptr, py::meth_varargs, "skin_count(entity) -> how many skins the entity's model has, or None."},
    {"set_entity_skin", nullptr, py::meth_varargs, "set_entity_skin(entity, skin[, options]) -> 1 or 0. options: 'fade' (the game's cross-fade), 'keep' (applied again after loads and level changes)."},
    {"body_groups", nullptr, py::meth_varargs, "body_groups(entity) -> list of (name, count, value) of the model's body groups, or None."},
    {"set_body_group", nullptr, py::meth_varargs, "set_body_group(entity, group, value[, options]) -> 1 or 0. Picks a sub-model (0 to count-1) of a body group by name; 'keep'."},
    {"render_color", nullptr, py::meth_varargs, "render_color(entity) -> (r, g, b, a) the entity is tinted and faded with (0-255), or None."},
    {"set_render_color", nullptr, py::meth_varargs, "set_render_color(entity, r, g, b[, a[, options]]) -> 1 or 0. Tints (255 255 255 is none) and fades the entity (-1 keeps a value); alpha below 255 makes it see-through; 'keep'."},
    {"render_mode", nullptr, py::meth_varargs, "render_mode(entity) -> (mode, fx), the entity's render mode and effect, or None."},
    {"set_entity_material", nullptr, py::meth_varargs, "set_entity_material(entity, original, replacement[, options]) -> 1 or 0. Draws one entity's model with another material in place of one of its own (a path from model_materials, or its name in the model); replacement: a material path (a .vmt under materials/), '' hides those meshes, None removes the replacement. Other entities with the model are unaffected. 'keep'."},
    {"clear_entity_materials", nullptr, py::meth_varargs, "clear_entity_materials(entity) -> 1 or 0. The entity's own materials again."},
    {"model_materials", nullptr, py::meth_varargs, "model_materials(entity) -> list of the material paths the entity's model draws with, or None."},
    {"entity_materials", nullptr, py::meth_varargs, "entity_materials(entity) -> list of (original, replacement) BLSE draws the entity with, or None."},
    {"set_render_mode", nullptr, py::meth_varargs, "set_render_mode(entity, mode[, fx[, options]]) -> 1 or 0. Render mode and effect, 0-255 (-1 keeps); 'keep'."},
    {"npc_senses", nullptr, py::meth_varargs, "npc_senses(npc) -> {'sight', 'fov', 'vision', 'hearing', 'vision_set', 'hearing_set', 'inspection'}, or None."},
    {"set_npc_sense", nullptr, py::meth_varargs, "set_npc_sense(npc, sense, value) -> 1 or 0. sense: 'sight' (units), 'fov' (degrees 1-360), 'vision' or 'hearing' (stealth multipliers 0-100; -1 gives the game's own back)."},
    // Mods' conversations (python_content.cpp; add_dialog, extend_dialog and add_dialog_reply are Python wrappers of the _ forms).
    {"_flush_output", nullptr, py::meth_varargs, "_flush_output() -> None. BLSE's own: shows what Python printed on the game console (see capture_error_output)."},
    {"_add_dialog", nullptr, py::meth_varargs, "_add_dialog(name, dlg_text) -> 1. A conversation under a virtual dialogue name (see blse.add_dialog)."},
    {"_extend_dialog", nullptr, py::meth_varargs, "_extend_dialog(file, dlg_text) -> 1. Rows (numbers from 10000 on) added to a conversation."},
    {"_add_dialog_reply", nullptr, py::meth_varargs, "_add_dialog_reply(file, npc_line, dlg_row[, first]) -> 1. A reply offered under an NPC line of a conversation."},
    {"remove_dialog", nullptr, py::meth_varargs, "remove_dialog(name) -> 1 if this script's virtual conversation was removed."},
    // Companions.
    {"set_companion", nullptr, py::meth_varargs, "set_companion(npc, on[, options]) -> 1 or 0. on 1: the NPC goes with the player through level changes with its whole state (kept in the save); 0 ends it. options: 'follow' (follows the player on every level and after loads), 'stay' (does not go along), 'range=<units>'."},
    {"companions", nullptr, py::meth_varargs, "companions([all_maps]) -> list of (handle, map, class, name, options) of this level's companions; all_maps 1 adds those left on other maps (handle None)."},
    {"companion_options", nullptr, py::meth_varargs, "companion_options(npc) -> the companion's options ('' for none), or None if it is not one."},
    {"block_companion_map", nullptr, py::meth_varargs, "block_companion_map(map[, block]) -> 1 or 0. No companion goes to that map (cutscenes, scripted scenes); block 0 ends it. Not saved."},
    {"hud_line", nullptr, py::meth_varargs, "hud_line(id, x0, y0, x1, y1[, color[, width]]) -> 1. A line between two points (fractions of the screen, -1..2), color '#RRGGBB' or '#RRGGBBAA' (default white), width 1..32 pixels (default 1)."},
    {"hud_polygon", nullptr, py::meth_varargs, "hud_polygon(id, points[, color[, border]]) -> 1. A filled convex polygon: points a list of (x, y) pairs (3..128, fractions of the screen, -1..2); color the fill (default white, alpha 00 = none), border a 1-pixel outline (default none)."},
    {"hud_strip", nullptr, py::meth_varargs, "hud_strip(id, points[, color[, border]]) -> 1. A strip of quads (rings, arcs, thick curves): points as hud_polygon, an even count 4..128, taken in pairs (outer, inner); each two pairs make a quad."},
    {"hud_circle", nullptr, py::meth_varargs, "hud_circle(id, cx, cy, radius[, color[, border]]) -> 1. An anti-aliased circle at (cx, cy) (screen fractions, -1..2) with radius as a fraction of screen height (0..2); color default white, border optional 1-pixel outline."},
    {"hud_ring", nullptr, py::meth_varargs, "hud_ring(id, cx, cy, radius, inner_radius[, color[, border[, start_angle[, end_angle]]]]) -> 1. An anti-aliased ring or arc at (cx, cy); radii are fractions of screen height (0 < inner < outer <= 2); angles in degrees (0 = up, clockwise; default 0..360)."},
    {"hud_rotate", nullptr, py::meth_varargs, "hud_rotate(id, degrees) -> 1 if it is a box, image, sprite or text. Turns it around its centre, clockwise; 0 upright again. Kept when the element is set again."},
    {"hud_font", nullptr, py::meth_varargs, "hud_font(id, face[, weight[, options]]) -> 1 if it is a text element or input. A Windows or game font face ('Georgia'), weight 100..900 (default 400), options 'italic', 'underline', 'strikeout' (space-separated). face None or '' gives the default font back. Size stays the element's size."},
    {"hud_z", nullptr, py::meth_varargs, "hud_z(id, z) -> 1 or 0. The element's drawing layer (-10000..10000, default 0): higher layers are drawn on top and clicked first; within a layer, creation order. Kept when the element is set again."},
    {"hud_clip", nullptr, py::meth_varargs, "hud_clip(id[, x, y, w, h]) -> 1 or 0. Only the part of the element inside the rectangle (fractions of the screen) is drawn and clicked (scrolling lists); without a rectangle the clip is removed."},
    {"hud_text_arc", nullptr, py::meth_varargs, "hud_text_arc(id, radius[, angle[, spacing[, inside]]]) -> 1 if it is a text. Lays it along a circle round its x, y: radius a fraction of the screen height (0 straight again), angle clockwise from the top, spacing extra room between letters as a part of the letter size, inside 1: heads to the centre."},
    {"hud_corner_radius", nullptr, py::meth_varargs, "hud_corner_radius(id, radius) -> 1 or 0. Rounded corners for a box or input: radius as a fraction of screen height (0..0.5; 0 square). Anti-aliased; clicks follow the shape."},
    {"hud_gradient", nullptr, py::meth_varargs, "hud_gradient(id, color2[, direction]) -> 1 or 0. A box's fill blends from its color (top or left) to color2 (bottom or right); direction 'vertical' (default) or 'horizontal'; color2 None or '' removes the gradient."},
    {"hud_wrap", nullptr, py::meth_varargs, "hud_wrap(id, max_width[, line_spacing]) -> 1 or 0. A text element wraps at word boundaries to max_width (fraction of the screen width; 0 only at line breaks); line_spacing 0.5..4 (default 1)."},
    {"hud_measure_text", nullptr, py::meth_varargs, "hud_measure_text(text[, size[, face[, weight[, options[, max_width[, line_spacing]]]]]]) -> (w, h) as fractions of the screen, or None before the first drawn frame. The size a text element would have (as hud_set, hud_font and hud_wrap), for layouts."},
    {"hud_sprite", nullptr, py::meth_varargs, "hud_sprite(id, path, x, y, w, h[, color]) -> 1. An image file (.png .bmp .jpg .jpeg .gif .tif .tiff .tga) from the game's file system (mod folders first) drawn with Direct3D 9, mipmapped; color tints it (default white)."},
    {"hud_sprite_uv", nullptr, py::meth_varargs, "hud_sprite_uv(id, u0, v0, u1, v1) -> 1 or 0. The part of a sprite's image drawn, as fractions of the image (icon sheets; u1 < u0 mirrors)."},
    {"hud_image_size", nullptr, py::meth_varargs, "hud_image_size(path) -> (w, h) in pixels, or None if the file is missing or not an image."},
    {"hud_cursor_pos", nullptr, py::meth_varargs, "hud_cursor_pos() -> (x, y), the mouse in the game window as fractions (also outside cursor mode), or None."},
    {"screen_size", nullptr, py::meth_varargs, "screen_size() -> (width, height) in pixels as the HUD overlay last drew, or None before the first frame."},
    {"set_chargen_clan_rule", nullptr, py::meth_varargs, "set_chargen_clan_rule(clan, replacement) -> 1 or 0. While a character is made, picking the clan gives the replacement instead; None blocks it, '' removes the rule."},
    {"set_button_sound", nullptr, py::meth_varargs, "set_button_sound(screen, button, kind, file[, volume[, pitch]]) -> 1 or 0. A sound for buttons: screen a name ('game_menu', 'options', 'character', a window) or pattern; button a path or name as menu_panels shows it, '*' and '?' wildcards; kind 'hover', 'leave', 'press' or 'click'; file below sound/, '' or None removes the rule; volume 0..1 (default 1), pitch 100 normal. An exact button beats a wildcard, else the later rule wins."},
    {"button_sounds", nullptr, py::meth_varargs, "button_sounds([screen]) -> [(screen, button, kind, file, volume, pitch, mine), ...]: every mod's button sound rules (those for that screen), oldest first; mine is 1 for Python's."},
    {"play_ui_sound", nullptr, py::meth_varargs, "play_ui_sound(file[, volume[, pitch]]) -> 1 or 0. Plays an interface sound below sound/ the way the game's main menu plays its own: also on the main menu with no level loaded and over the paused Esc menu."},
    {nullptr, nullptr, 0, nullptr}};
const char module_doc[] = "Bloodlines Script Extender.";
}

namespace {
// The interpreter's current frame and recursion depth (b0.5.37): plugin crash checkpoints keep them,
// so a crash inside Python code that a plugin ran (python_exec) does not leave Python inside frames
// that no longer run. Python 2.1 PyThreadState: +8 frame, +0xc recursion_depth.
void** thread_state_current = nullptr;
DWORD python_thread = 0;
std::uintptr_t read_ts(std::size_t offset) {
    if (!thread_state_current || GetCurrentThreadId() != python_thread) return 0;
    __try {
        const auto* ts = static_cast<const unsigned char*>(*thread_state_current);
        return ts ? *reinterpret_cast<const std::uintptr_t*>(ts + offset) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
void write_ts(std::size_t offset, std::uintptr_t value) {
    if (!thread_state_current || GetCurrentThreadId() != python_thread) return;
    __try {
        auto* ts = static_cast<unsigned char*>(*thread_state_current);
        if (ts) *reinterpret_cast<std::uintptr_t*>(ts + offset) = value;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
const bool python_state_registered =
    register_fault_state([]() -> std::uintptr_t { return read_ts(8); }, [](std::uintptr_t v) { write_ts(8, v); }) &&
    register_fault_state([]() -> std::uintptr_t { return read_ts(0xc); }, [](std::uintptr_t v) { write_ts(0xc, v); });
}

bool PythonModule::clear_pending_error() {
    if (GetCurrentThreadId() != thread_ || !api_.ErrOccurred || !api_.ErrOccurred()) return false;
    api_.ErrClear();
    return true;
}

PythonModule::PythonModule(const py::Api& api, MessageBus& bus, HostInfo info, void (*log)(const char*), ConsoleRegistry* console)
    : api_(api), bus_(bus), info_(info), log_(log), thread_(GetCurrentThreadId()), console_(console) {
    thread_state_current = api.ThreadStateCurrent;
    python_thread = thread_;
    // Every function bound by name (all of them since b0.5.49: by index, an entry added or removed
    // in the middle of the table moved the others).
    auto bind = [this](const char* name, py::CFunction fn) {
        for (py::MethodDef* m = methods; m->name; ++m)
            if (std::strcmp(m->name, name) == 0) { m->method = fn; return; }
        log_("internal error: a blse method is missing from the table");
    };
    bind("version", m_version);
    bind("build_id", m_build_id);
    bind("build_edited", m_build_edited);
    bind("log", m_log);
    bind("subscribe", m_subscribe);
    bind("unsubscribe", m_unsubscribe);
    bind("publish", m_publish);
    bind("add_command", m_add_command);
    bind("console_print", m_console_print);
    bind("set_damage_multiplier", m_set_damage_multiplier);
    bind("clear_damage_multipliers", m_clear_damage_multipliers);
    bind("inventory", m_inventory);
    bind("hud_set", m_hud_set);
    bind("hud_remove", m_hud_remove);
    bind("hud_clear", m_hud_clear);
    bind("set_discipline_rule", m_set_discipline_rule);
    bind("clear_discipline_rules", m_clear_discipline_rules);
    bind("show_text", m_show_text);
    bind("hide_dialog_reply", m_hide_dialog_reply);
    bind("set_dialog_text", m_set_dialog_text);
    bind("clear_dialog_rules", m_clear_dialog_rules);
    bind("hud_box", m_hud_box);
    bind("hud_image", m_hud_image);
    bind("hud_clickable", m_hud_clickable);
    bind("hud_cursor", m_hud_cursor);
    bind("is_key_down", m_is_key_down);
    bind("key_binding", m_key_binding);
    bind("keys_for", m_keys_for);
    bind("block_key", m_block_key);
    bind("clear_blocked_keys", m_clear_blocked_keys);
    bind("hud_input", m_hud_input);
    bind("hud_focus", m_hud_focus);
    bind("hud_input_text", m_hud_input_text);
    bind("hud_align", m_hud_align);
    bind("hud_size", m_hud_size);
    bind("press_key", m_press_key);
    bind("plugin_version", m_plugin_version);
    bind("plugins", m_plugins);
    bind("look_target", m_look_target);
    bind("using_object", m_using_object);
    bind("discipline_target", m_discipline_target);
    bind("is_control_down", m_is_control_down);
    bind("get_cvar", m_get_cvar);
    bind("set_cvar", m_set_cvar);
    bind("item_info", m_item_info);
    bind("item_classes", m_item_classes);
    bind("block_input", m_block_input);
    bind("clear_input_blocks", m_clear_input_blocks);
    bind("combat_state", m_combat_state);
    bind("stealth_state", m_stealth_state);
    bind("player_crouched", m_player_crouched);
    bind("open_menus", m_open_menus);
    bind("menu_panels", m_menu_panels);
    bind("menu_set_text", m_menu_set_text);
    bind("menu_set_visible", m_menu_set_visible);
    bind("menu_move", m_menu_move);
    bind("camera_mode", m_camera_mode);
    bind("set_camera_mode", m_set_camera_mode);
    bind("get_fov", m_get_fov);
    bind("set_fov", m_set_fov);
    bind("play_sound", m_play_sound);
    bind("stop_sound", m_stop_sound);
    bind("menu_set_image", m_menu_set_image);
    bind("menu_press", m_menu_press);
    bind("menu_command", m_menu_command);
    bind("menu_hover", m_menu_hover);
    bind("menu_add_label", m_menu_add_label);
    bind("menu_remove", m_menu_remove);
    bind("camera_view", m_camera_view);
    bind("play_sound_at", m_play_sound_at);
    bind("play_sound_on", m_play_sound_on);
    bind("sound_length", m_sound_length);
    bind("menu_add_button", m_menu_add_button);
    bind("menu_add_image", m_menu_add_image);
    bind("set_camera_view", m_set_camera_view);
    bind("set_camera_angles", m_set_camera_angles);
    bind("clear_camera_view", m_clear_camera_view);
    bind("change_input", m_change_input);
    bind("combat_npcs", m_combat_npcs);
    bind("set_item", m_set_item);
    bind("picker_target", m_picker_target);
    bind("cvars", m_cvars);
    bind("read_file", m_read_file);
    bind("find_files", m_find_files);
    bind("item_files", m_item_files);
    bind("window_create", m_window_create);
    bind("window_show", m_window_show);
    bind("window_remove", m_window_remove);
    bind("windows", m_windows);
    bind("menu_add_text_entry", m_menu_add_text_entry);
    bind("hud_multiline", m_hud_multiline);
    bind("hud_hint", m_hud_hint);
    bind("reset_item", m_reset_item);
    bind("menu_set_colors", m_menu_set_colors);
    bind("menu_set_font", m_menu_set_font);
    bind("menu_reset_style", m_menu_reset_style);
    bind("menu_set_hint", m_menu_set_hint);
    bind("ini_get", m_ini_get);
    bind("menu_set_border", m_menu_set_border);
    bind("ini_set", m_ini_set);
    bind("ini_sections", m_ini_sections);
    bind("ini_keys", m_ini_keys);
    bind("bones", m_bones);
    bind("bone_position", m_bone_position);
    bind("model_scale", m_model_scale);
    bind("set_model_scale", m_set_model_scale);
    bind("translate", m_translate);
    bind("translation_keys", m_translation_keys);
    bind("language", m_language);
    bind("frame_stats", m_frame_stats);
    bind("model_scale_parts", m_model_scale_parts);
    bind("entity_set", m_entity_set);
    bind("entity_get", m_entity_get);
    bind("entity_keys", m_entity_keys);
    bind("entity_clear", m_entity_clear);
    bind("entity_find", m_entity_find);
    bind("entity_position", m_entity_position);
    bind("find_entities", m_find_entities);
    bind("json_read", m_json_read);
    bind("json_write", m_json_write);
    bind("json_set", m_json_set);
    bind("json_files", m_json_files);
    bind("entity_box", m_entity_box);
    bind("damage_entity", m_damage_entity);
    bind("entity_velocity", m_entity_velocity);
    bind("push_entity", m_push_entity);
    bind("console_command", m_console_command);
    bind("db_get", m_db_get);
    bind("db_set", m_db_set);
    bind("db_keys", m_db_keys);
    bind("version_at_least", m_version_at_least);
    bind("translate_text", m_translate_text);
    bind("fire_input", m_fire_input);
    bind("set_relationship", m_set_relationship);
    bind("relationship", m_relationship);
    bind("set_enemy", m_set_enemy);
    bind("npc_enemy", m_npc_enemy);
    bind("start_schedule", m_start_schedule);
    bind("npc_schedule", m_npc_schedule);
    bind("npc_state", m_npc_state);
    bind("move_npc", m_move_npc);
    bind("move_npc_to", m_move_npc_to);
    bind("follow_npc", m_follow_npc);
    bind("npc_senses", m_npc_senses);
    bind("set_npc_sense", m_set_npc_sense);
    bind("npc_leader", m_npc_leader);
    bind("npc_conditions", m_npc_conditions);
    bind("npc_weapon", m_npc_weapon);
    bind("spawn_entity", m_spawn_entity);
    bind("teleport_entity", m_teleport_entity);
    bind("set_keyvalue", m_set_keyvalue);
    bind("give_item", m_give_item);
    bind("remove_item", m_remove_item);
    bind("item_count", m_item_count);
    bind("equip_item", m_equip_item);
    bind("drop_item", m_drop_item);
    bind("move_item", m_move_item);
    bind("menu_add_checkbox", m_menu_add_checkbox);
    bind("menu_add_slider", m_menu_add_slider);
    bind("menu_add_dropdown", m_menu_add_dropdown);
    bind("menu_add_progress", m_menu_add_progress);
    bind("menu_add_list", m_menu_add_list);
    bind("menu_list_add", m_menu_list_add);
    bind("menu_list_clear", m_menu_list_clear);
    bind("menu_value", m_menu_value);
    bind("menu_set_value", m_menu_set_value);
    bind("menu_set_items", m_menu_set_items);
    bind("menu_block", m_menu_block);
    bind("hud_in_menus", m_hud_in_menus);
    bind("bone_transform", m_bone_transform);
    bind("set_bone_transform", m_set_bone_transform);
    bind("set_bone_scale", m_set_bone_scale);
    bind("set_bone_offset", m_set_bone_offset);
    bind("set_bone_angles", m_set_bone_angles);
    bind("reset_bones", m_reset_bones);
    bind("modified_bones", m_modified_bones);
    bind("flex_names", m_flex_names);
    bind("flex", m_flex);
    bind("flex_range", m_flex_range);
    bind("set_flex", m_set_flex);
    bind("release_flex", m_release_flex);
    bind("entity_skin", m_entity_skin);
    bind("skin_count", m_skin_count);
    bind("set_entity_skin", m_set_entity_skin);
    bind("body_groups", m_body_groups);
    bind("set_body_group", m_set_body_group);
    bind("render_color", m_render_color);
    bind("set_render_color", m_set_render_color);
    bind("render_mode", m_render_mode);
    bind("set_render_mode", m_set_render_mode);
    bind("set_entity_material", m_set_entity_material);
    bind("clear_entity_materials", m_clear_entity_materials);
    bind("model_materials", m_model_materials);
    bind("entity_materials", m_entity_materials);
    bind("_flush_output", m_flush_output);
    bind("_add_dialog", m_add_dialog);
    bind("_extend_dialog", m_extend_dialog);
    bind("_add_dialog_reply", m_add_dialog_reply);
    bind("remove_dialog", m_remove_dialog);
    bind("set_companion", m_set_companion);
    bind("companions", m_companions);
    bind("companion_options", m_companion_options);
    bind("block_companion_map", m_block_companion_map);
    bind("hud_line", m_hud_line);
    bind("screen_size", m_screen_size);
    bind("set_chargen_clan_rule", m_set_chargen_clan_rule);
    bind("set_button_sound", m_set_button_sound);
    bind("button_sounds", m_button_sounds);
    bind("play_ui_sound", m_play_ui_sound);
    bind("hud_polygon", m_hud_polygon);
    bind("hud_strip", m_hud_strip);
    bind("hud_circle", m_hud_circle);
    bind("hud_ring", m_hud_ring);
    bind("hud_rotate", m_hud_rotate);
    bind("hud_font", m_hud_font);
    bind("hud_z", m_hud_z);
    bind("hud_clip", m_hud_clip);
    bind("hud_corner_radius", m_hud_corner_radius);
    bind("hud_text_arc", m_hud_text_arc);
    bind("hud_gradient", m_hud_gradient);
    bind("hud_wrap", m_hud_wrap);
    bind("hud_measure_text", m_hud_measure_text);
    bind("hud_sprite", m_hud_sprite);
    bind("hud_sprite_uv", m_hud_sprite_uv);
    bind("hud_image_size", m_hud_image_size);
    bind("hud_cursor_pos", m_hud_cursor_pos);
    for (const py::MethodDef* m = methods; m->name; ++m) if (!m->method) log_("internal error: a blse method has no function");
    active_ = this;
}

PythonModule::~PythonModule() {
    for (auto& s : subs_) { bus_.unsubscribe(python_owner, s->id); py::decref(s->callable); }
    if (console_) console_->clear_handlers(python_owner);
    for (auto& c : commands_) py::decref(c->callable);
    for (auto& d : deferred_) py::decref(d.callable);
    py::decref(key_main_);
    py::decref(key_blse_native_);
    key_main_ = nullptr;
    key_blse_native_ = nullptr;
    if (active_ == this) active_ = nullptr;
}

bool PythonModule::install() {
    if (!api_.IsInitialized()) { log_("Python: interpreter not initialized; blse module not installed"); return false; }
    if (api_.ErrOccurred()) { log_("Python: an error is already pending; blse module not installed"); return false; }
    py::Object* table = api_.ImportGetModuleDict();
    if (!table) { api_.ErrClear(); log_("Python: sys.modules unavailable; blse module not installed"); return false; }
    if (api_.DictGetItemString(table, "blse")) { log_("Python: a module named 'blse' already exists; not replaced"); return false; }
    if (api_.ErrOccurred()) { api_.ErrClear(); log_("Python: sys.modules lookup failed; blse module not installed"); return false; }
    if (!api_.InitModule4("blse", methods, module_doc, nullptr, py::api_version)) {
        api_.ErrClear();
        if (api_.DictGetItemString(table, "blse") && api_.DictDelItemString(table, "blse") != 0) log_("Python: could not remove partially created module");
        api_.ErrClear();
        log_("Python: blse module registration failed");
        return false;
    }
    publish_native_module();
    install_content_helper(); // blse.add_dialog and friends (python_content.cpp)
    return true;
}

bool PythonModule::reinstall_after_restart() {
    for (auto& s : subs_) bus_.unsubscribe(python_owner, s->id); // callables intentionally leaked
    subs_.clear();
    if (console_) console_->clear_handlers(python_owner);
    commands_.clear(); // callables intentionally leaked as above
    deferred_.clear();
    dropped_ = 0;
    exec_queue_.clear(); // queued code was meant for the discarded Python state
    if (damage_) damage_->clear(python_owner); // scripts set their rules again when they run
    if (hud_) { hud_->remove_owner(python_owner); hud_bridge_clear(python_owner); }
    scene_store().remove_owner(python_owner);
    scene_bridge_clear(python_owner);
    remove_input_owner(python_owner);
    input_control().clear_rules(python_owner);
    remove_menu_labels(python_owner); // scripts add them again when they run
    clear_camera_view_of(python_owner);
    try { reset_items_of(python_owner); } catch (...) {}
    if (disciplines_) disciplines_->clear(python_owner);
    if (dialogs_) dialogs_->clear(python_owner);
    dialog_content().clear(python_owner); // scripts add their conversations again
    chargen_remove_owner(python_owner);   // and their clan rules
    clear_button_sounds(python_owner);    // and their button sounds
    native_ = nullptr; // the old module went with sys.modules; plugin functions are added again
    key_main_ = nullptr; // old interpreter objects discarded on restart
    key_blse_native_ = nullptr;
    return install();
}

PythonModule* PythonModule::enter() {
    PythonModule* self = active_;
    if (!self) return nullptr; // cannot raise without an Api; never happens while installed
    if (GetCurrentThreadId() != self->thread_) {
        self->api_.ErrSetString(*self->api_.ExcRuntimeError, "blse functions must be called on the game's main thread");
        return nullptr;
    }
    return self;
}

py::Object* PythonModule::none() { py::incref(api_.None); return api_.None; }
py::Object* PythonModule::integer(long value) { return api_.BuildValue("i", static_cast<int>(value)); }
py::Object* PythonModule::fail(py::Object** type, const char* message) { api_.ErrSetString(*type, message); return nullptr; }

py::Object* PythonModule::m_version(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":version")) return nullptr;
    return self->api_.StringFromString(self->info_.version);
}

py::Object* PythonModule::m_build_id(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":build_id")) return nullptr;
    return self->info_.build_profile ? self->api_.StringFromString(self->info_.build_profile) : self->none();
}

py::Object* PythonModule::m_build_edited(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":build_edited")) return nullptr;
    return self->info_.build_edited ? self->api_.StringFromString(self->info_.build_edited) : self->none();
}

py::Object* PythonModule::m_log(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* message = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:log", &message)) return nullptr;
    char line[1100];
    sprintf_s(line, "[python] %.1024s", message);
    self->log_(line);
    return self->none();
}

py::Object* PythonModule::m_subscribe(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* topic = nullptr;
    py::Object* callable = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sO:subscribe", &topic, &callable)) return nullptr;
    if (!valid_topic(topic)) return self->fail(self->api_.ExcValueError, "topic must be 1 to 128 characters");
    if (!self->api_.CallableCheck(callable)) return self->fail(self->api_.ExcTypeError, "subscribe() requires a callable");
    try {
        auto sub = std::make_unique<Sub>(Sub{self, 0, callable});
        self->subs_.reserve(self->subs_.size() + 1);
        const Subscription id = self->bus_.subscribe(python_owner, topic, deliver, sub.get());
        if (!id || id > static_cast<Subscription>(INT_MAX)) {
            if (id) self->bus_.unsubscribe(python_owner, id);
            return self->fail(self->api_.ExcRuntimeError, "subscription failed");
        }
        sub->id = id;
        py::incref(callable);
        self->subs_.push_back(std::move(sub));
        // a script that subscribes inside a level event adds a subscription at every load,
        // and each message then runs its function that many times (the game gets slower load by load).
        const std::size_t n = self->subs_.size();
        if (n >= 256 && (n & (n - 1)) == 0) {
            char line[200];
            sprintf_s(line, "Python: %u subscriptions now (the last to '%.80s'); a script may subscribe again at every load", static_cast<unsigned>(n), topic);
            self->log_(line);
        }
        return self->integer(static_cast<long>(id));
    } catch (...) {
        return self->fail(self->api_.ExcRuntimeError, "subscription failed (out of memory)");
    }
}

py::Object* PythonModule::m_unsubscribe(py::Object*, py::Object* args) {
    auto* self = enter();
    int token = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:unsubscribe", &token)) return nullptr;
    for (auto it = self->subs_.begin(); it != self->subs_.end(); ++it) {
        if ((*it)->id != static_cast<Subscription>(token) || token <= 0) continue;
        self->bus_.unsubscribe(python_owner, (*it)->id);
        py::Object* callable = (*it)->callable;
        self->subs_.erase(it);
        py::decref(callable); // a running delivery holds its own reference
        return self->integer(1);
    }
    return self->integer(0);
}

py::Object* PythonModule::m_publish(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* topic = nullptr;
    const char* data = "";
    int size = 0;
    if (!self || !self->api_.ArgParseTuple(args, "s|s#:publish", &topic, &data, &size)) return nullptr;
    if (!valid_topic(topic)) return self->fail(self->api_.ExcValueError, "topic must be 1 to 128 characters");
    if (reserved_topic(topic)) return self->fail(self->api_.ExcValueError, "topics starting with 'blse.' are reserved");
    bool ok = false;
    try { ok = self->bus_.publish(topic, data, static_cast<std::size_t>(size)); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "a native subscriber raised a C++ exception"); }
    // A subscriber may have left a Python error set only if it ran Python code itself and failed
    // to clear it; deliver() always clears, so any error here is a real failure of this call.
    if (self->api_.ErrOccurred()) return nullptr;
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_add_command(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    py::Object* callable = nullptr;
    const char* help = "";
    if (!self || !self->api_.ArgParseTuple(args, "sO|s:add_command", &name, &callable, &help)) return nullptr;
    if (!self->api_.CallableCheck(callable)) return self->fail(self->api_.ExcTypeError, "add_command() requires a callable");
    if (!self->console_) return self->fail(self->api_.ExcRuntimeError, "the console is not available");
    try {
        Command* existing = nullptr;
        for (auto& c : self->commands_) if (!_stricmp(c->name.c_str(), name)) existing = c.get();
        std::unique_ptr<Command> fresh;
        if (!existing) { self->commands_.reserve(self->commands_.size() + 1); fresh = std::make_unique<Command>(Command{self, name, nullptr}); }
        Command* target = existing ? existing : fresh.get();
        const AddCommand r = self->console_->add(python_owner, name, help, run_command, target);
        if (r == AddCommand::invalid_name) return self->fail(self->api_.ExcValueError, describe(r));
        if (r != AddCommand::ok) return self->fail(self->api_.ExcRuntimeError, describe(r));
        py::incref(callable);
        py::Object* old = target->callable;
        target->callable = callable;
        if (fresh) self->commands_.push_back(std::move(fresh));
        py::decref(old); // a running command holds its own reference
        return self->integer(1);
    } catch (...) {
        return self->fail(self->api_.ExcRuntimeError, "add_command failed (out of memory)");
    }
}

py::Object* PythonModule::m_console_print(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* text = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:console_print", &text)) return nullptr;
    if (self->console_) {
        self->console_->print(text);
        self->console_->print("\n");
    }
    return self->none();
}

py::Object* PythonModule::m_set_damage_multiplier(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* victim = nullptr;
    const char* attacker = "*";
    float factor = 1.0f;
    if (!self || !self->api_.ArgParseTuple(args, "sf|s:set_damage_multiplier", &victim, &factor, &attacker)) return nullptr;
    if (!self->damage_) return self->fail(self->api_.ExcRuntimeError, "damage hooks are not available for this game build");
    try {
        if (!self->damage_->set(python_owner, victim, attacker, factor))
            return self->fail(self->api_.ExcValueError, "names must be 1-63 characters and the factor 0 or more");
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(1);
}

py::Object* PythonModule::m_clear_damage_multipliers(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":clear_damage_multipliers")) return nullptr;
    if (self->damage_) self->damage_->clear(python_owner);
    return self->none();
}

py::Object* PythonModule::m_inventory(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = "";
    if (!self || !self->api_.ArgParseTuple(args, "|s:inventory", &name)) return nullptr;
    if (!self->inventory_) return self->fail(self->api_.ExcRuntimeError, "inventories are not available for this game build");
    std::vector<std::string> items;
    try {
        if (!self->inventory_(name, items))
            return self->fail(self->api_.ExcValueError, *name ? "no character with that name (or no level running)" : "no player (no level running)");
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& item : items) {
        py::Object* s = self->api_.StringFromString(item.c_str());
        const bool ok = s && self->api_.ListAppend(list, s) == 0;
        py::decref(s);
        if (!ok) { py::decref(list); return nullptr; }
    }
    return list;
}

py::Object* PythonModule::m_hud_set(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    const char* text = nullptr;
    float x = 0, y = 0;
    const char* color_text = "#FFFFFF";
    int size = 24;
    const char* align_text = nullptr; // omitted: keep the element's alignment (left/top for a new one)
    const char* valign_text = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ssff|sizz:hud_set", &id, &text, &x, &y, &color_text, &size, &align_text, &valign_text)) return nullptr;
    if (!self->hud_) return self->fail(self->api_.ExcRuntimeError, "the HUD overlay is not available");
    std::uint32_t color = 0;
    if (!parse_color(color_text, color)) return self->fail(self->api_.ExcValueError, "color must be '#RRGGBB' or '#RRGGBBAA'");
    HudAlign align = HudAlign::left;
    if (align_text && !parse_align(align_text, align)) return self->fail(self->api_.ExcValueError, "align must be 'left', 'center' or 'right'");
    HudVAlign valign = HudVAlign::top;
    if (valign_text && !parse_valign(valign_text, valign)) return self->fail(self->api_.ExcValueError, "valign must be 'top', 'middle' or 'bottom'");
    HudSet r;
    try { r = self->hud_->set(python_owner, id, text, x, y, color, size); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (r == HudSet::invalid) return self->fail(self->api_.ExcValueError, describe(r));
    if (r != HudSet::ok) return self->fail(self->api_.ExcRuntimeError, describe(r));
    if (align_text) self->hud_->set_align(python_owner, id, align);
    if (valign_text) self->hud_->set_valign(python_owner, id, valign);
    hud_bridge_sync_element(*self->hud_, python_owner, id, true);
    return self->integer(1);
}

py::Object* PythonModule::m_plugin_version(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:plugin_version", &name)) return nullptr;
    const PluginMeta* meta = PluginManager::find_plugin(name);
    if (!meta) return self->none();
    return self->api_.StringFromString(meta->version.c_str());
}

py::Object* PythonModule::target_result(py::Object* args, int kind, const char* format) {
    if (!api_.ArgParseTuple(args, format)) return nullptr;
    TargetInfo t;
    try { if (!player_target(static_cast<TargetKind>(kind), t)) return none(); } catch (...) { return fail(api_.ExcRuntimeError, "out of memory"); }
    return api_.BuildValue("(ssi)", t.classname.c_str(), t.name.c_str(), static_cast<int>(t.handle));
}
py::Object* PythonModule::m_look_target(py::Object*, py::Object* args) { auto* self = enter(); return self ? self->target_result(args, 0, ":look_target") : nullptr; }
py::Object* PythonModule::m_using_object(py::Object*, py::Object* args) { auto* self = enter(); return self ? self->target_result(args, 1, ":using_object") : nullptr; }
py::Object* PythonModule::m_discipline_target(py::Object*, py::Object* args) { auto* self = enter(); return self ? self->target_result(args, 2, ":discipline_target") : nullptr; }
py::Object* PythonModule::m_picker_target(py::Object*, py::Object* args) { auto* self = enter(); return self ? self->target_result(args, 3, ":picker_target") : nullptr; }

namespace {
const char* no_input_reason() {
    return input_pending() ? "input is not ready while the game starts: call this from an event, such as blse.level_init"
                           : "input is not available for this game build";
}
}

py::Object* PythonModule::m_is_control_down(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* command = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:is_control_down", &command)) return nullptr;
    if (split_role() != split_world && !input_available()) return self->fail(self->api_.ExcRuntimeError, no_input_reason());
    return self->integer(control_active(command) ? 1 : 0);
}

py::Object* PythonModule::m_plugins(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":plugins")) return nullptr;
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    struct Ctx { PythonModule* self; py::Object* list; bool ok; } c = {self, list, true};
    PluginManager::for_each_meta([](const PluginMeta& m, bool crashed, void* context) {
        auto* x = static_cast<Ctx*>(context);
        if (crashed || !x->ok) return;
        py::Object* item = x->self->api_.BuildValue("(ss)", m.name.c_str(), m.version.c_str());
        x->ok = item && x->self->api_.ListAppend(x->list, item) == 0;
        py::decref(item);
    }, &c);
    if (!c.ok) { py::decref(list); return nullptr; }
    return list;
}

py::Object* PythonModule::m_hud_input(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    const char* text = nullptr;
    float x = 0, y = 0, w = 0, h = 0;
    int size = 20, max_chars = 64;
    if (!self || !self->api_.ArgParseTuple(args, "sffff|zii:hud_input", &id, &x, &y, &w, &h, &text, &size, &max_chars)) return nullptr;
    if (!self->hud_) return self->fail(self->api_.ExcRuntimeError, "the HUD overlay is not available");
    HudSet r;
    try { r = self->hud_->set_input(python_owner, id, x, y, w, h, text, size, max_chars, 0x000000B0u, 0xA0A0A0FFu, 0xFFFFFFFFu); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (r == HudSet::invalid) return self->fail(self->api_.ExcValueError, "invalid input (id 1-63 characters, x, y, w, h 0..1, size 8..96, max 1..1023)");
    if (r == HudSet::ok) hud_bridge_sync_element(*self->hud_, python_owner, id, text != nullptr);
    return self->hud_result(r);
}

py::Object* PythonModule::m_hud_focus(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "|z:hud_focus", &id)) return nullptr;
    if (!self->hud_) return self->integer(0);
    if (!id || !*id) {
        const HudElement* f = self->hud_->focused();
        if (f && f->owner == python_owner) self->hud_->clear_focus(); // only its own
        hud_bridge_focus(python_owner, nullptr);
        return self->integer(1);
    }
    const bool ok = self->hud_->focus(python_owner, id);
    if (ok) hud_bridge_focus(python_owner, id);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_input_text(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:hud_input_text", &id)) return nullptr;
    const HudElement* e = self->hud_ ? self->hud_->find(python_owner, id) : nullptr;
    if (!e || e->kind != HudKind::input) return self->fail(self->api_.ExcValueError, "no input with that id");
    std::string text;
    try { text = narrow(e->text); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.StringFromString(text.c_str());
}

py::Object* PythonModule::m_hud_align(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    const char* align_text = nullptr;
    const char* valign_text = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss|s:hud_align", &id, &align_text, &valign_text)) return nullptr;
    HudAlign align = HudAlign::left;
    if (align_text && !parse_align(align_text, align)) return self->fail(self->api_.ExcValueError, "align must be 'left', 'center' or 'right'");
    HudVAlign valign = HudVAlign::top;
    if (valign_text && !parse_valign(valign_text, valign)) return self->fail(self->api_.ExcValueError, "valign must be 'top', 'middle' or 'bottom'");
    if (!self->hud_ || !self->hud_->set_align(python_owner, id, align)) return self->integer(0);
    if (valign_text) self->hud_->set_valign(python_owner, id, valign);
    hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(1);
}

py::Object* PythonModule::m_hud_size(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:hud_size", &id)) return nullptr;
    float w = 0, h = 0;
    if (!self->hud_ || !self->hud_->size_of(python_owner, id, w, h)) return self->none();
    return self->api_.BuildValue("(dd)", static_cast<double>(w), static_cast<double>(h));
}

py::Object* PythonModule::m_set_chargen_clan_rule(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* clan = nullptr;
    const char* replacement = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sz:set_chargen_clan_rule", &clan, &replacement)) return nullptr;
    return self->integer(set_chargen_clan_rule(python_owner, clan, replacement) ? 1 : 0);
}

// menu sounds.
py::Object* PythonModule::m_set_button_sound(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* screen = nullptr;
    const char* button = nullptr;
    const char* kind = nullptr;
    const char* file = nullptr;
    float volume = 1.0f;
    int pitch = 100;
    if (!self || !self->api_.ArgParseTuple(args, "sssz|fi:set_button_sound", &screen, &button, &kind, &file, &volume, &pitch)) return nullptr;
    return self->integer(set_button_sound(python_owner, screen, button, kind, file ? file : "", volume, pitch) ? 1 : 0);
}

py::Object* PythonModule::m_button_sounds(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* screen = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "|z:button_sounds", &screen)) return nullptr;
    std::vector<ButtonSoundRule> rules;
    try { rules = button_sounds(screen); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& r : rules) {
        py::Object* item = self->api_.BuildValue("(ssssdii)", r.screen.c_str(), r.button.c_str(), button_event_name(r.kind), r.file.c_str(),
                                                 static_cast<double>(r.volume), r.pitch, r.owner == python_owner ? 1 : 0);
        const bool ok = item && self->api_.ListAppend(list, item) == 0;
        py::decref(item);
        if (!ok) { py::decref(list); return nullptr; }
    }
    return list;
}

py::Object* PythonModule::m_play_ui_sound(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* file = nullptr;
    float volume = 1.0f;
    int pitch = 100;
    if (!self || !self->api_.ArgParseTuple(args, "s|fi:play_ui_sound", &file, &volume, &pitch)) return nullptr;
    return self->integer(play_ui_sound(file, volume, pitch, python_owner) ? 1 : 0);
}

py::Object* PythonModule::m_screen_size(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":screen_size")) return nullptr;
    int w = 0, h = 0;
    if (!self->hud_ || !self->hud_->screen_size(w, h)) return self->none();
    return self->api_.BuildValue("(ii)", w, h);
}

py::Object* PythonModule::m_hud_remove(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:hud_remove", &id)) return nullptr;
    const bool ok = self->hud_ && self->hud_->remove(python_owner, id);
    if (ok) {
        hud_bridge_remove(python_owner, id);
        if (scene_store().remove(python_owner, id)) scene_bridge_remove(python_owner, id, nullptr);
    }
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_clear(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":hud_clear")) return nullptr;
    if (self->hud_) {
        self->hud_->remove_owner(python_owner);
        hud_bridge_clear(python_owner);
        scene_store().remove_owner(python_owner);
        scene_bridge_clear(python_owner);
    }
    return self->none();
}

py::Object* PythonModule::hud_result(HudSet r) {
    if (r == HudSet::invalid) return fail(api_.ExcValueError, describe(r));
    if (r != HudSet::ok) return fail(api_.ExcRuntimeError, describe(r));
    return integer(1);
}

py::Object* PythonModule::m_hud_box(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    float x = 0, y = 0, w = 0, h = 0;
    const char* color_text = "#00000080";
    const char* border_text = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sffff|sz:hud_box", &id, &x, &y, &w, &h, &color_text, &border_text)) return nullptr;
    if (!self->hud_) return self->fail(self->api_.ExcRuntimeError, "the HUD overlay is not available");
    std::uint32_t color = 0, border = 0;
    if (!parse_color(color_text, color) || (border_text && *border_text && !parse_color(border_text, border)))
        return self->fail(self->api_.ExcValueError, "colors must be '#RRGGBB' or '#RRGGBBAA'");
    HudSet r;
    try { r = self->hud_->set_box(python_owner, id, x, y, w, h, color, border); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (r == HudSet::ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->hud_result(r);
}

py::Object* PythonModule::m_hud_image(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    const char* material = nullptr;
    float x = 0, y = 0, w = 0, h = 0;
    const char* color_text = "#FFFFFF";
    if (!self || !self->api_.ArgParseTuple(args, "ssffff|s:hud_image", &id, &material, &x, &y, &w, &h, &color_text)) return nullptr;
    if (!self->hud_) return self->fail(self->api_.ExcRuntimeError, "the HUD overlay is not available");
    std::uint32_t color = 0;
    if (!parse_color(color_text, color)) return self->fail(self->api_.ExcValueError, "color must be '#RRGGBB' or '#RRGGBBAA'");
    HudSet r;
    try { r = self->hud_->set_image(python_owner, id, material, x, y, w, h, color); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (r == HudSet::ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->hud_result(r);
}

py::Object* PythonModule::m_hud_clickable(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    int on = 1;
    if (!self || !self->api_.ArgParseTuple(args, "s|i:hud_clickable", &id, &on)) return nullptr;
    const bool ok = self->hud_ && self->hud_->set_clickable(python_owner, id, on != 0);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_cursor(py::Object*, py::Object* args) {
    auto* self = enter();
    int on = 1, pointer = 1;
    if (!self || !self->api_.ArgParseTuple(args, "|ii:hud_cursor", &on, &pointer)) return nullptr;
    if (split_role() == split_world) {
        if (!split_linked()) return self->integer(0);
        if (!set_cursor_mode(python_owner, on != 0)) return self->fail(self->api_.ExcRuntimeError, "no level is running");
        set_cursor_pointer(python_owner, on == 0 || pointer != 0);
        return self->integer(1);
    }
    if (!cursor_available()) return self->fail(self->api_.ExcRuntimeError, "cursor mode is not available (while the game starts, or on this game build)");
    if (!set_cursor_mode(python_owner, on != 0)) return self->fail(self->api_.ExcRuntimeError, "no level is running");
    set_cursor_pointer(python_owner, on == 0 || pointer != 0); // 0.7: pointer 0 hides BLSE's pointer
    return self->integer(1);
}

// The key number for a Python key name, or -1 with ValueError / RuntimeError set.
int PythonModule::key_argument(const char* name, bool while_starting) {
    if (split_role() != split_world && !input_available() && !(while_starting && input_pending())) { fail(api_.ExcRuntimeError, no_input_reason()); return -1; }
    const int key = key_from_name(name);
    if (key < 0) fail(api_.ExcValueError, "unknown key name (use the names of the bind command: 'a', '5', 'F5', 'SPACE', 'MOUSE1', ...)");
    return key;
}

py::Object* PythonModule::m_is_key_down(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:is_key_down", &name)) return nullptr;
    const int key = self->key_argument(name, true);
    if (key < 0) return nullptr;
    return self->integer(key_state(key) == 1 ? 1 : 0);
}

py::Object* PythonModule::m_key_binding(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:key_binding", &name)) return nullptr;
    const int key = self->key_argument(name);
    if (key < 0) return nullptr;
    std::string binding;
    try { key_binding(key, binding); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.StringFromString(binding.c_str());
}

py::Object* PythonModule::m_keys_for(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* command = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:keys_for", &command)) return nullptr;
    if (split_role() != split_world && !input_available()) return self->fail(self->api_.ExcRuntimeError, no_input_reason());
    std::vector<int> keys;
    try { keys = keys_bound_to(command); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const int k : keys) {
        const char* name = key_name(k);
        if (!name) continue;
        py::Object* s = self->api_.StringFromString(name);
        const bool ok = s && self->api_.ListAppend(list, s) == 0;
        py::decref(s);
        if (!ok) { py::decref(list); return nullptr; }
    }
    return list;
}

py::Object* PythonModule::m_block_key(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    int blocked = 1;
    if (!self || !self->api_.ArgParseTuple(args, "s|i:block_key", &name, &blocked)) return nullptr;
    const int key = self->key_argument(name, true);
    if (key < 0) return nullptr;
    try { key_blocks().set(python_owner, key, blocked != 0); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    input_bridge_block_key(0, key, blocked != 0);
    return self->integer(1);
}

py::Object* PythonModule::m_clear_blocked_keys(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":clear_blocked_keys")) return nullptr;
    key_blocks().remove_owner(python_owner);
    terminal_key_blocks().remove_owner(python_owner);
    input_bridge_clear_blocks(0);
    return self->none();
}

py::Object* PythonModule::m_press_key(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    const char* mode_name = "tap";
    if (!self || !self->api_.ArgParseTuple(args, "s|s:press_key", &name, &mode_name)) return nullptr;
    const int mode = std::strcmp(mode_name, "up") == 0 ? 0 : std::strcmp(mode_name, "down") == 0 ? 1 : std::strcmp(mode_name, "tap") == 0 ? 2 : -1;
    if (mode < 0) return self->fail(self->api_.ExcValueError, "mode must be 'tap', 'down' or 'up'");
    const int key = self->key_argument(name);
    if (key < 0) return nullptr;
    if (split_role() == split_world && !split_linked()) return self->integer(0);
    if (!press_key(key, mode, python_owner)) return self->fail(self->api_.ExcRuntimeError, "the key could not be pressed");
    return self->integer(1);
}

py::Object* PythonModule::m_set_discipline_rule(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* discipline = nullptr;
    const char* who = "*";
    int allow = 1;
    float cost = 1.0f;
    if (!self || !self->api_.ArgParseTuple(args, "s|sif:set_discipline_rule", &discipline, &who, &allow, &cost)) return nullptr;
    if (!self->disciplines_) return self->fail(self->api_.ExcRuntimeError, "Discipline control is not available for this game build");
    try {
        if (!self->disciplines_->set(python_owner, discipline, who, allow != 0, cost))
            return self->fail(self->api_.ExcValueError, "names must be 1-63 characters and the cost 0 or more");
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(1);
}

py::Object* PythonModule::m_clear_discipline_rules(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":clear_discipline_rules")) return nullptr;
    if (self->disciplines_) self->disciplines_->clear(python_owner);
    return self->none();
}

py::Object* PythonModule::m_hide_dialog_reply(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* file = nullptr;
    int line = 0, hidden = 1;
    if (!self || !self->api_.ArgParseTuple(args, "si|i:hide_dialog_reply", &file, &line, &hidden)) return nullptr;
    if (!self->dialogs_) return self->fail(self->api_.ExcRuntimeError, "dialogue control is not available for this game build");
    try {
        if (!self->dialogs_->hide(python_owner, file, line, hidden != 0))
            return self->fail(self->api_.ExcValueError, "file must be 1-259 characters and line 1 or more");
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(1);
}

py::Object* PythonModule::m_set_dialog_text(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* file = nullptr;
    const char* text = nullptr;
    int line = 0;
    if (!self || !self->api_.ArgParseTuple(args, "siz:set_dialog_text", &file, &line, &text)) return nullptr;
    if (!self->dialogs_) return self->fail(self->api_.ExcRuntimeError, "dialogue control is not available for this game build");
    try {
        if (!self->dialogs_->set_text(python_owner, file, line, text))
            return self->fail(self->api_.ExcValueError, "file must be 1-259 characters, line 1 or more and text up to 1000 bytes");
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(1);
}

py::Object* PythonModule::m_clear_dialog_rules(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":clear_dialog_rules")) return nullptr;
    if (self->dialogs_) self->dialogs_->clear(python_owner);
    return self->none();
}

py::Object* PythonModule::m_show_text(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* text = nullptr;
    const char* kind_name = "center";
    if (!self || !self->api_.ArgParseTuple(args, "s|s:show_text", &text, &kind_name)) return nullptr;
    TextKind kind;
    if (!text_kind_from_name(kind_name, kind)) return self->fail(self->api_.ExcValueError, "kind must be 'center', 'top' or 'console'");
    if (!self->text_) return self->fail(self->api_.ExcRuntimeError, "on-screen text is not available (while the game starts, or on this game build): call it from an event, such as blse.level_init");
    if (split_role() == split_screen && split_linked()) { self->text_(kind, text); return self->integer(0); } // 0.7.2: refused (logged once), not raised: the world copy shows it
    if (!self->text_(kind, text)) return self->fail(self->api_.ExcRuntimeError, "no level is running");
    return self->integer(1);
}

void PythonModule::run_command(void* user, const CommandArgs& a) {
    auto* c = static_cast<Command*>(user);
    PythonModule* self = c->owner;
    const py::Api& api = self->api_;
    if (api.ErrOccurred()) { self->log_("Python: pending error; console command not run"); return; }
    py::Object* callable = c->callable;
    py::incref(callable);
    const std::size_t n = std::strlen(a.args);
    py::Object* call_args = api.BuildValue("(ss#)", a.argv[0], a.args, static_cast<int>(n > INT_MAX ? INT_MAX : n));
    py::Object* result = call_args ? api.CallObjectWithKeywords(callable, call_args, nullptr) : nullptr;
    py::decref(call_args);
    if (result) {
        py::decref(result);
    } else {
        char line[200];
        sprintf_s(line, "Python: console command '%.63s' raised an exception (traceback printed to the game console)", a.argv[0]);
        self->log_(line);
        if (api.ErrExceptionMatches(*api.ExcSystemExit)) self->log_("Python: SystemExit from a console command was ignored");
        else api.ErrPrint();
        api.ErrClear();
    }
    py::decref(callable);
}

bool deferred_for_python(const char* topic) { return topic && !std::strcmp(topic, BLSE_MSG_ENTITY_OUTPUT); }

void PythonModule::deliver(const char* topic, const void* payload, std::size_t size, void* user) {
    auto* sub = static_cast<Sub*>(user);
    PythonModule* self = sub->owner;
    if (size > static_cast<std::size_t>(INT_MAX)) { self->log_("Python: message too large for Python subscriber; skipped"); return; }
    if (deferred_for_python(topic) || in_game_internals()) {
        // Fired from deep inside game code (AI, scripted sequences, the game's own Python): running
        // Python there broke a tutorial cutscene. Queue it for the next safe point instead.
        if (self->deferred_.size() >= max_deferred) { ++self->dropped_; return; }
        try {
            std::string data;
            if (payload && size) data.assign(static_cast<const char*>(payload), size);
            self->deferred_.push_back(Deferred{sub->id, sub->callable, topic, std::move(data), split_mirrored()});
            py::incref(sub->callable);
        } catch (...) { ++self->dropped_; }
        return;
    }
    self->call(sub->callable, topic, payload ? static_cast<const char*>(payload) : "", size);
}

void PythonModule::flush_deferred() {
    ensure_main_reference();
    if (deferred_.empty() && !dropped_ && exec_queue_.empty()) return;
    if (GetCurrentThreadId() != thread_) return;
    if (api_.ErrOccurred()) {
        // Never clobber someone else's exception; keep the queue for the next safe point.
        if (!error_reported_) log_("Python: an exception is pending at a safe point; queued messages wait");
        error_reported_ = true;
        return;
    }
    error_reported_ = false;
    // Native python_exec calls made inside game internals run first, in order.
    std::vector<std::string> code;
    code.swap(exec_queue_);
    for (const auto& c : code) run_exec(c);
    // Messages published while delivering wait for the next safe point (no unbounded loops).
    std::vector<Deferred> batch;
    batch.swap(deferred_);
    for (auto& d : batch) {
        bool subscribed = false;
        for (auto& s : subs_) if (s->id == d.id) { subscribed = true; break; }
        if (subscribed) {
            if (d.mirrored) { MirroredScope ms; call(d.callable, d.topic.c_str(), d.data.data(), d.data.size()); }
            else call(d.callable, d.topic.c_str(), d.data.data(), d.data.size());
        }
        py::decref(d.callable);
    }
    if (dropped_) {
        char line[160];
        sprintf_s(line, "Python: %u queued message(s) dropped (more than %u between two server frames)", dropped_, static_cast<unsigned>(max_deferred));
        log_(line);
        dropped_ = 0;
    }
}

constexpr std::size_t max_exec_queue = 256;
constexpr int py_file_input = 257, py_eval_input = 258;

void PythonModule::report(const char* what) {
    char line[200];
    sprintf_s(line, "Python: %s raised an exception (traceback printed to the game console)", what);
    log_(line);
    if (api_.ErrExceptionMatches(*api_.ExcSystemExit)) log_("Python: SystemExit was ignored");
    else api_.ErrPrint();
    api_.ErrClear();
}

void PythonModule::flush_output() {
    static bool busy = false; // what it prints can reach a mod's console handler, which may print too
    if (busy || !api_.FlushConsoleOutput || GetCurrentThreadId() != thread_ || !api_.IsInitialized()) return;
    struct Busy { Busy() { busy = true; } ~Busy() { busy = false; } } guard;
    api_.FlushConsoleOutput();
}

py::Object* PythonModule::m_flush_output(py::Object*, py::Object*) {
    PythonModule* self = active_;
    if (!self) return nullptr;
    self->flush_output();
    return self->none();
}

void PythonModule::capture_error_output() {
    // Text goes to the pipe in pieces and the pipe is emptied before it can fill up. Never more than
    // 900 characters at once: the game's own code prints garbage after a full kilobyte.
    static const char code[] =
        "import sys\n"
        "class _BlseOutput:\n"
        "    waiting = [0]\n"
        "    def __init__(self, old, log):\n"
        "        self.old = old\n"
        "        self.log = log\n"
        "        self.line = ''\n"
        "        self._blse_wrapped = 1\n"
        "    def __getattr__(self, name):\n"
        "        if name == 'old': raise AttributeError, name\n"
        "        return getattr(self.old, name)\n"
        "    def writelines(self, lines):\n"
        "        for text in lines: self.write(text)\n"
        "    def write(self, text):\n"
        "        text = str(text)\n"
        "        try:\n"
        "            import blse\n"
        "            at = 0\n"
        "            while at < len(text):\n"
        "                part = text[at:at + 400]\n"
        "                at = at + 400\n"
        "                if self.waiting[0] + len(part) > 900:\n"
        "                    self.waiting[0] = 0\n"
        "                    blse._flush_output()\n"
        "                self.old.write(part)\n"
        "                self.waiting[0] = self.waiting[0] + len(part)\n"
        "        except:\n"
        "            pass\n"
        "        if not self.log: return\n"
        "        self.line = self.line + text\n"
        "        while '\\n' in self.line:\n"
        "            i = self.line.index('\\n')\n"
        "            first = self.line[:i]\n"
        "            self.line = self.line[i + 1:]\n"
        "            if first.strip():\n"
        "                try:\n"
        "                    import blse\n"
        "                    blse.log('python error output: ' + first)\n"
        "                except:\n"
        "                    pass\n"
        "if not hasattr(sys.stderr, '_blse_wrapped'):\n"
        "    sys.stderr = _BlseOutput(sys.stderr, 1)\n"
        "if not hasattr(sys.stdout, '_blse_wrapped'):\n"
        "    sys.stdout = _BlseOutput(sys.stdout, 0)\n";
    if (!run_exec(code)) log_("Python: error output is not copied to blse.log");
}

bool PythonModule::run_exec(const std::string& source) {
    if (!api_.IsInitialized() || api_.ErrOccurred()) return false;
    py::Object* main = api_.ImportAddModule("__main__"); // borrowed
    py::Object* globals = main ? api_.ModuleGetDict(main) : nullptr;
    if (!globals) { api_.ErrClear(); return false; }
    py::Object* result = api_.RunString(source.c_str(), py_file_input, globals, globals);
    if (!result) { report("python_exec code"); return false; }
    py::decref(result);
    return true;
}

ExecResult PythonModule::exec(const char* code) {
    if (!code || GetCurrentThreadId() != thread_) return ExecResult::failed;
    std::string source = code;
    if (!normalize_source(source)) return ExecResult::failed;
    if (in_game_internals()) {
        if (exec_queue_.size() >= max_exec_queue) { log_("Python: python_exec queue full; code dropped"); return ExecResult::failed; }
        exec_queue_.push_back(std::move(source));
        return ExecResult::queued;
    }
    return run_exec(source) ? ExecResult::ran : ExecResult::failed;
}

bool PythonModule::eval(const char* expression, std::string& out) {
    if (!expression || GetCurrentThreadId() != thread_ || in_game_internals()) return false;
    if (!api_.IsInitialized() || api_.ErrOccurred()) return false;
    std::string source = expression;
    if (!normalize_source(source)) return false;
    while (!source.empty() && (source.back() == '\n' || source.back() == ' ')) source.pop_back(); // eval input: no trailing newline
    py::Object* main = api_.ImportAddModule("__main__");
    py::Object* globals = main ? api_.ModuleGetDict(main) : nullptr;
    if (!globals) { api_.ErrClear(); return false; }
    py::Object* value = api_.RunString(source.c_str(), py_eval_input, globals, globals);
    if (!value) { report("python_eval expression"); return false; }
    py::Object* text = api_.ObjectStr(value);
    py::decref(value);
    char* bytes = nullptr;
    int length = 0;
    const bool ok = text && api_.StringAsStringAndSize(text, &bytes, &length) == 0 && length >= 0;
    if (ok) out.assign(bytes, static_cast<std::size_t>(length));
    else api_.ErrClear();
    py::decref(text);
    return ok;
}

void PythonModule::call(py::Object* callable, const char* topic, const char* payload, std::size_t size) {
    const py::Api& api = api_;
    PythonModule* self = this;
    if (api.ErrOccurred()) { self->log_("Python: pending error; message not delivered to Python subscriber"); return; }
    py::incref(callable); // a subscriber may unsubscribe itself during the call
    py::Object* call_args = api.BuildValue("(ss#)", topic, payload, static_cast<int>(size));
    py::Object* result = nullptr;
    if (call_args) {
        if (split_mirrored_topic(topic)) { MirroredScope ms; result = api.CallObjectWithKeywords(callable, call_args, nullptr); }
        else result = api.CallObjectWithKeywords(callable, call_args, nullptr);
    }
    py::decref(call_args);
    if (result) {
        py::decref(result);
    } else {
        char line[200];
        sprintf_s(line, "Python: subscriber for '%.128s' raised an exception (traceback printed to the game console)", topic);
        self->log_(line);
        // PyErr_Print would call Py_Exit for SystemExit and quit the game; never allow that here.
        if (api.ErrExceptionMatches(*api.ExcSystemExit)) self->log_("Python: SystemExit from a subscriber was ignored");
        else api.ErrPrint(); // prints the traceback to sys.stderr and clears the error
        api.ErrClear();
    }
    py::decref(callable);
}

// ------------------------------------------------------------------ blse_native
const char* describe(AddFunction result) {
    switch (result) {
    case AddFunction::ok: return "ok";
    case AddFunction::invalid_name: return "invalid name (1-63 characters, a Python identifier not starting with __)";
    case AddFunction::owned_by_other: return "the name is taken by another mod";
    case AddFunction::unavailable: return "Python is not available";
    }
    return "unknown result";
}

bool valid_function_name(const char* name) {
    if (!name || !*name || (name[0] == '_' && name[1] == '_') || (name[0] >= '0' && name[0] <= '9')) return false;
    std::size_t n = 0;
    for (; name[n]; ++n) {
        const char c = name[n];
        if (n >= 63 || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}

py::MethodDef* PythonModule::definition(const std::string& name, const char* help) {
    for (auto& d : defs_) {
        if (d->name != name) continue;
        d->doc = help ? help : "";
        d->def.doc = d->doc.c_str(); // existing function objects read the definition, not a copy
        return &d->def;
    }
    defs_.reserve(defs_.size() + 1);
    auto d = std::make_unique<Def>();
    d->name = name;
    d->doc = help ? help : "";
    d->def = {d->name.c_str(), m_native, py::meth_varargs, d->doc.c_str()};
    defs_.push_back(std::move(d));
    return &defs_.back()->def;
}

AddFunction PythonModule::add_function(Owner owner, const char* name, const char* help, NativeFunction fn, void* user) {
    if (!valid_function_name(name) || !fn) return AddFunction::invalid_name;
    if (GetCurrentThreadId() != thread_) return AddFunction::unavailable;
    try {
        for (auto& f : functions_) {
            if (f->name != name) continue;
            if (f->owner != owner) return AddFunction::owned_by_other;
            f->fn = fn;
            f->user = user;
            definition(f->name, help);
            return AddFunction::ok;
        }
        definition(name, help);
        functions_.reserve(functions_.size() + 1);
        functions_.push_back(std::make_unique<Function>(Function{owner, name, fn, user}));
    } catch (...) {
        return AddFunction::unavailable;
    }
    if (native_ && !publish_function(*functions_.back())) {
        char line[160];
        sprintf_s(line, "Python: blse_native.%.63s could not be added to the module", name);
        log_(line);
    }
    return AddFunction::ok;
}

void PythonModule::remove_functions(Owner owner) {
    py::Object* dict = native_ ? api_.ModuleGetDict(native_) : nullptr;
    for (auto it = functions_.begin(); it != functions_.end();) {
        if ((*it)->owner != owner) { ++it; continue; }
        if (dict && !api_.ErrOccurred() && api_.DictDelItemString(dict, (*it)->name.c_str()) != 0) api_.ErrClear();
        it = functions_.erase(it);
    }
}

bool PythonModule::publish_function(const Function& f) {
    if (!native_ || api_.ErrOccurred()) return false;
    py::Object* dict = api_.ModuleGetDict(native_);
    py::MethodDef* def = nullptr;
    for (auto& d : defs_) if (d->name == f.name) def = &d->def;
    if (!dict || !def) return false;
    py::Object* name = api_.StringFromString(f.name.c_str());
    py::Object* function = name ? api_.CFunctionNew(def, name) : nullptr; // holds its own reference to `name`
    py::decref(name);
    const bool ok = function && api_.DictSetItemString(dict, f.name.c_str(), function) == 0;
    py::decref(function);
    if (!ok) api_.ErrClear();
    return ok;
}

void PythonModule::publish_native_module() {
    native_ = api_.ImportAddModule("blse_native"); // borrowed; registers it in sys.modules
    if (!native_) { api_.ErrClear(); log_("Python: blse_native module could not be created"); return; }
    if (api_.DictGetItem) {
        if (!key_main_) key_main_ = api_.StringFromString("__main__");
        if (!key_blse_native_) key_blse_native_ = api_.StringFromString("blse_native");
        if (api_.ErrOccurred()) api_.ErrClear();
    }
    for (auto& f : functions_) publish_function(*f);
    ensure_main_reference();
}

// Dialogue conditions and the game's own scripts run in __main__; give them `blse_native` without
// an import. Checked at every safe point in case the game rebuilt __main__.
void PythonModule::ensure_main_reference() {
    if (!native_ || GetCurrentThreadId() != thread_ || api_.ErrOccurred()) return;
    py::Object* main = nullptr;
    if (api_.DictGetItem && key_main_) {
        if (py::Object* modules = api_.ImportGetModuleDict())
            main = api_.DictGetItem(modules, key_main_);
    }
    if (!main) main = api_.ImportAddModule("__main__");
    py::Object* globals = main ? api_.ModuleGetDict(main) : nullptr;
    if (!globals) { api_.ErrClear(); return; }
    py::Object* cur = (api_.DictGetItem && key_blse_native_)
        ? api_.DictGetItem(globals, key_blse_native_)
        : api_.DictGetItemString(globals, "blse_native");
    if (cur == native_) return;
    if (api_.DictSetItemString(globals, "blse_native", native_) != 0) api_.ErrClear();
}

bool PythonModule::from_python(py::Object* o, ScriptValue& v) {
    if (!o) return false;
    if (o == api_.None) { v.type = ScriptValue::none; return true; }
    if (o->type == api_.IntType) { v.type = ScriptValue::integer; v.i = api_.IntAsLong(o); return true; }
    if (o->type == api_.LongType) {
        v.type = ScriptValue::integer;
        v.i = api_.LongAsLong(o);
        return !api_.ErrOccurred(); // OverflowError stays set
    }
    if (o->type == api_.FloatType) { v.type = ScriptValue::real; v.f = api_.FloatAsDouble(o); return true; }
    if (o->type == api_.StringType) {
        char* bytes = nullptr;
        int size = 0;
        if (api_.StringAsStringAndSize(o, &bytes, &size) != 0 || size < 0) return false;
        v.type = ScriptValue::string;
        v.s.assign(bytes, static_cast<std::size_t>(size));
        return true;
    }
    return false;
}

py::Object* PythonModule::to_python(const ScriptValue& v) {
    switch (v.type) {
    case ScriptValue::none: return none();
    case ScriptValue::integer: return api_.IntFromLong(v.i);
    case ScriptValue::real: return api_.FloatFromDouble(v.f);
    case ScriptValue::string:
        if (v.s.size() > static_cast<std::size_t>(INT_MAX)) return fail(api_.ExcRuntimeError, "result string too large");
        return api_.StringFromStringAndSize(v.s.data(), static_cast<int>(v.s.size()));
    }
    return none();
}

py::Object* PythonModule::m_native(py::Object* self_name, py::Object* args) {
    auto* self = enter();
    if (!self) return nullptr;
    const py::Api& api = self->api_;
    char* bytes = nullptr;
    int length = 0;
    if (!self_name || self_name->type != api.StringType || api.StringAsStringAndSize(self_name, &bytes, &length) != 0 || length < 0)
        return self->fail(api.ExcRuntimeError, "invalid blse_native function");
    const std::string name(bytes, static_cast<std::size_t>(length));
    NativeFunction fn = nullptr;
    void* user = nullptr;
    for (auto& f : self->functions_) if (f->name == name) { fn = f->fn; user = f->user; }
    char message[200];
    if (!fn) {
        sprintf_s(message, "blse_native.%.63s is not available (its plugin was disabled or did not add it)", name.c_str());
        return self->fail(api.ExcRuntimeError, message);
    }
    const int count = api.TupleSize(args);
    if (count < 0) return nullptr;
    if (count > 32) return self->fail(api.ExcTypeError, "too many arguments (at most 32)");
    std::vector<ScriptValue> values;
    ScriptValue result;
    std::string error;
    bool ok = false;
    try {
        values.resize(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            if (self->from_python(api.TupleGetItem(args, i), values[static_cast<std::size_t>(i)])) continue;
            if (api.ErrOccurred()) return nullptr;
            sprintf_s(message, "%.63s: argument %d must be None, an int, a float or a str", name.c_str(), i + 1);
            return self->fail(api.ExcTypeError, message);
        }
        ok = fn(user, values, result, error); // `self->functions_` may change during the call
    } catch (...) {
        sprintf_s(message, "%.63s failed with a C++ exception", name.c_str());
        return self->fail(api.ExcRuntimeError, message);
    }
    if (api.ErrOccurred()) return nullptr;
    if (!ok) {
        if (error.empty()) sprintf_s(message, "%.63s failed", name.c_str());
        else sprintf_s(message, "%.63s: %.120s", name.c_str(), error.c_str());
        return self->fail(api.ExcRuntimeError, message);
    }
    return self->to_python(result);
}

// ---------------------------------------------------------------- b0.5.29
py::Object* PythonModule::m_get_cvar(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:get_cvar", &name)) return nullptr;
    CvarInfo info;
    try { if (!cvar_get(name, info)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.StringFromString(info.value.c_str());
}

py::Object* PythonModule::m_set_cvar(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    const char* value = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss:set_cvar", &name, &value)) return nullptr;
    return self->integer(cvar_set(name, value) ? 1 : 0);
}

py::Object* PythonModule::m_item_info(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* classname = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:item_info", &classname)) return nullptr;
    ItemInfo i;
    try { if (!blse::item_info(classname, i) && !item_file_info(classname, i)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.BuildValue("(sssiiiis)", i.name.c_str(), i.description.c_str(), i.type.c_str(), i.price, i.sell_price, i.weight,
                                 i.flags, i.model.c_str());
}

py::Object* PythonModule::m_item_classes(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":item_classes")) return nullptr;
    std::vector<std::string> classes;
    try { classes = item_classes(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& c : classes) {
        py::Object* s = self->api_.StringFromString(c.c_str());
        const bool ok = s && self->api_.ListAppend(list, s) == 0;
        py::decref(s);
        if (!ok) { py::decref(list); return nullptr; }
    }
    return list;
}

py::Object* PythonModule::m_block_input(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* input = nullptr;
    const char* target = nullptr;
    int blocked = 1;
    if (!self || !self->api_.ArgParseTuple(args, "s|zi:block_input", &input, &target, &blocked)) return nullptr;
    bool ok = false;
    try { ok = input_control().block(python_owner, input, target ? target : "", blocked != 0); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (!ok) return self->fail(self->api_.ExcValueError, "input must be a non-empty input name");
    return self->integer(1);
}

py::Object* PythonModule::m_clear_input_blocks(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":clear_input_blocks")) return nullptr;
    input_control().clear_rules(python_owner);
    return self->none();
}

py::Object* PythonModule::m_combat_state(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":combat_state")) return nullptr;
    return self->api_.StringFromString(blse::combat_state());
}

py::Object* PythonModule::m_stealth_state(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":stealth_state")) return nullptr;
    const int v = player_stealth();
    if (v < 0) return self->none();
    return self->api_.BuildValue("(ii)", v >> 8, v & 0xFF);
}

py::Object* PythonModule::m_player_crouched(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":player_crouched")) return nullptr;
    const int c = player_crouched();
    if (c < 0) return self->none();
    return self->api_.IntFromLong(c);
}
// ---------------------------------------------------------------- b0.5.30: menus' contents, camera, sounds
py::Object* PythonModule::m_open_menus(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":open_menus")) return nullptr;
    std::vector<std::string> names;
    try { names = open_screen_names(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& n : names) {
        py::Object* s = self->api_.StringFromString(n.c_str());
        const bool ok = s && self->api_.ListAppend(list, s) == 0;
        py::decref(s);
        if (!ok) { py::decref(list); return nullptr; }
    }
    return list;
}

py::Object* PythonModule::m_menu_panels(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* screen = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:menu_panels", &screen)) return nullptr;
    std::vector<MenuPanel> panels;
    try { if (!blse::menu_panels(screen, panels)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& p : panels) {
        py::Object* t = self->api_.BuildValue("(ssiiiiizszz)", p.path.c_str(), p.cls.c_str(), p.visible ? 1 : 0, p.x, p.y, p.w, p.h,
                                              p.label ? p.text.c_str() : nullptr, p.kind.c_str(), p.kind == "image" ? p.image.c_str() : nullptr,
                                              p.kind == "button" ? p.command.c_str() : nullptr);
        const bool ok = t && self->api_.ListAppend(list, t) == 0;
        py::decref(t);
        if (!ok) { py::decref(list); return nullptr; }
    }
    return list;
}

py::Object* PythonModule::m_menu_set_text(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* screen = nullptr;
    const char* path = nullptr;
    const char* text = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sss:menu_set_text", &screen, &path, &text)) return nullptr;
    PythonMenuBridgeScope scope;
    return self->integer(blse::menu_set_text(screen, path, text) == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_menu_set_visible(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* screen = nullptr;
    const char* path = nullptr;
    int visible = 1;
    if (!self || !self->api_.ArgParseTuple(args, "ssi:menu_set_visible", &screen, &path, &visible)) return nullptr;
    PythonMenuBridgeScope scope;
    return self->integer(blse::menu_set_visible(screen, path, visible != 0) == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_menu_move(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* screen = nullptr;
    const char* path = nullptr;
    int x = 0, y = 0, w = -1, h = -1;
    if (!self || !self->api_.ArgParseTuple(args, "ssii|ii:menu_move", &screen, &path, &x, &y, &w, &h)) return nullptr;
    PythonMenuBridgeScope scope;
    return self->integer(blse::menu_move(screen, path, x, y, w, h) == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_camera_mode(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":camera_mode")) return nullptr;
    const int third = camera_third_person();
    if (third < 0) return self->none();
    return self->api_.StringFromString(third ? "third" : "first");
}

py::Object* PythonModule::m_set_camera_mode(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* mode = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:set_camera_mode", &mode)) return nullptr;
    const bool third = !_stricmp(mode, "third");
    if (!third && _stricmp(mode, "first")) return self->fail(self->api_.ExcValueError, "mode must be 'first' or 'third'");
    return self->integer(set_camera_third_person(third) ? 1 : 0);
}

py::Object* PythonModule::m_get_fov(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":get_fov")) return nullptr;
    const int fov = player_fov();
    if (fov < 0) return self->none();
    return self->integer(fov);
}

py::Object* PythonModule::m_set_fov(py::Object*, py::Object* args) {
    auto* self = enter();
    int degrees = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:set_fov", &degrees)) return nullptr;
    return self->integer(set_player_fov(degrees) ? 1 : 0);
}

py::Object* PythonModule::m_play_sound(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* file = nullptr;
    float volume = 1.0f;
    int pitch = 100;
    if (!self || !self->api_.ArgParseTuple(args, "s|fi:play_sound", &file, &volume, &pitch)) return nullptr;
    return self->integer(play_sound(file, volume, pitch, python_owner) ? 1 : 0);
}

py::Object* PythonModule::m_stop_sound(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* file = nullptr;
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "s|i:stop_sound", &file, &entity)) return nullptr;
    if (entity != 0 && !(split_role() == split_screen && split_linked()) && !entity_from_ref(static_cast<std::uint32_t>(entity)))
        return self->integer(0); // a handle of a removed entity
    return self->integer(stop_sound(file, entity & 0x1fff, python_owner) ? 1 : 0);
}

// ---------------------------------------------------------------- b0.5.31: more menus, camera view, positional sounds
namespace {
int menu_result(MenuResult r) { return r == MenuResult::ok ? 1 : 0; }
}

py::Object* PythonModule::m_menu_set_image(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr, *image = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sss:menu_set_image", &screen, &path, &image)) return nullptr;
    PythonMenuBridgeScope scope;
    return self->integer(menu_result(blse::menu_set_image(screen, path, image)));
}

py::Object* PythonModule::m_menu_press(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss:menu_press", &screen, &path)) return nullptr;
    PythonMenuBridgeScope scope;
    return self->integer(menu_result(blse::menu_press(screen, path)));
}

py::Object* PythonModule::m_menu_command(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr, *command = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sss:menu_command", &screen, &path, &command)) return nullptr;
    PythonMenuBridgeScope scope;
    return self->integer(menu_result(blse::menu_command(screen, path, command)));
}

py::Object* PythonModule::m_menu_hover(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr;
    int entered = 1;
    if (!self || !self->api_.ArgParseTuple(args, "ss|i:menu_hover", &screen, &path, &entered)) return nullptr;
    PythonMenuBridgeScope scope;
    return self->integer(menu_result(blse::menu_hover(screen, path, entered != 0)));
}

py::Object* PythonModule::m_menu_add_label(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *parent = nullptr, *name = nullptr, *text = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
    if (!self || !self->api_.ArgParseTuple(args, "ssssiiii:menu_add_label", &screen, &parent, &name, &text, &x, &y, &w, &h)) return nullptr;
    MenuResult r = MenuResult::failed;
    try { r = blse::menu_add_label(python_owner, screen, parent, name, text, x, y, w, h); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(menu_result(r));
}

py::Object* PythonModule::m_menu_remove(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss:menu_remove", &screen, &path)) return nullptr;
    return self->integer(menu_result(blse::menu_remove(python_owner, screen, path)));
}

py::Object* PythonModule::m_camera_view(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":camera_view")) return nullptr;
    float origin[3], angles[3];
    if (!blse::camera_view(origin, angles)) return self->none();
    return self->api_.BuildValue("(dddddd)", static_cast<double>(origin[0]), static_cast<double>(origin[1]), static_cast<double>(origin[2]),
                                 static_cast<double>(angles[0]), static_cast<double>(angles[1]), static_cast<double>(angles[2]));
}

py::Object* PythonModule::m_play_sound_at(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* file = nullptr;
    float origin[3] = {0, 0, 0};
    float volume = 1.0f, attenuation = 0.8f;
    int pitch = 100;
    if (!self || !self->api_.ArgParseTuple(args, "sfff|fif:play_sound_at", &file, &origin[0], &origin[1], &origin[2], &volume, &pitch, &attenuation))
        return nullptr;
    return self->integer(play_sound_at(file, origin, volume, pitch, attenuation, python_owner) ? 1 : 0);
}

py::Object* PythonModule::m_play_sound_on(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* file = nullptr;
    int entity = 0, pitch = 100;
    float volume = 1.0f, attenuation = 0.8f;
    if (!self || !self->api_.ArgParseTuple(args, "si|fif:play_sound_on", &file, &entity, &volume, &pitch, &attenuation)) return nullptr;
    if (!(split_role() == split_screen && split_linked()) && !entity_from_ref(static_cast<std::uint32_t>(entity)))
        return self->integer(0); // a handle of a removed entity
    return self->integer(play_sound_on(file, entity & 0x1fff, volume, pitch, attenuation, python_owner) ? 1 : 0); // a handle or an index
}

py::Object* PythonModule::m_sound_length(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* file = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:sound_length", &file)) return nullptr;
    const double seconds = blse::sound_length(file);
    if (seconds < 0) return self->none();
    return self->api_.FloatFromDouble(seconds);
}

// ---------------------------------------------------------------- b0.5.32: added buttons and images, camera override
py::Object* PythonModule::m_menu_add_button(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *parent = nullptr, *name = nullptr, *text = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
    if (!self || !self->api_.ArgParseTuple(args, "ssssiiii:menu_add_button", &screen, &parent, &name, &text, &x, &y, &w, &h)) return nullptr;
    MenuResult r = MenuResult::failed;
    try { r = blse::menu_add_button(python_owner, screen, parent, name, text, x, y, w, h); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(menu_result(r));
}

py::Object* PythonModule::m_menu_add_image(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *parent = nullptr, *name = nullptr, *image = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
    if (!self || !self->api_.ArgParseTuple(args, "ssssiiii:menu_add_image", &screen, &parent, &name, &image, &x, &y, &w, &h)) return nullptr;
    MenuResult r = MenuResult::failed;
    try { r = blse::menu_add_image(python_owner, screen, parent, name, image, x, y, w, h); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(menu_result(r));
}

py::Object* PythonModule::m_set_camera_view(py::Object*, py::Object* args) {
    auto* self = enter();
    float origin[3] = {0, 0, 0};
    float angles[3] = {1e30f, 1e30f, 1e30f}; // left out: the player's own
    int keep_mode = 0; // 0.7: 1 = no switch to third person
    if (!self || !self->api_.ArgParseTuple(args, "fff|fffi:set_camera_view", &origin[0], &origin[1], &origin[2], &angles[0], &angles[1], &angles[2], &keep_mode))
        return nullptr;
    const int given = (angles[0] < 1e29f) + (angles[1] < 1e29f) + (angles[2] < 1e29f);
    if (given != 0 && given != 3) return self->fail(self->api_.ExcValueError, "give all three angles (pitch, yaw, roll) or none");
    return self->integer(set_camera_view(python_owner, origin, given ? angles : nullptr, keep_mode != 0) ? 1 : 0);
}

py::Object* PythonModule::m_set_camera_angles(py::Object*, py::Object* args) {
    auto* self = enter();
    float angles[3] = {0, 0, 0};
    if (!self || !self->api_.ArgParseTuple(args, "fff:set_camera_angles", &angles[0], &angles[1], &angles[2])) return nullptr;
    return self->integer(set_camera_view(python_owner, nullptr, angles) ? 1 : 0);
}

py::Object* PythonModule::m_clear_camera_view(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":clear_camera_view")) return nullptr;
    clear_camera_view_of(python_owner); // a plugin's camera stays
    return self->none();
}

// ---------------------------------------------------------------- b0.5.33: input changes, NPC fights, item changes
py::Object* PythonModule::m_change_input(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *input = nullptr, *target = nullptr, *value = nullptr, *when = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "szz|z:change_input", &input, &target, &value, &when)) return nullptr;
    bool ok = false;
    try { ok = input_control().change(python_owner, input, target ? target : "", value, when ? when : ""); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (!ok) return self->fail(self->api_.ExcValueError, "input and value must not be empty, value up to 255 characters");
    return self->integer(1);
}

py::Object* PythonModule::m_combat_npcs(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":combat_npcs")) return nullptr;
    std::vector<NpcCombat> fights;
    try { fights = blse::combat_npcs(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& f : fights) {
        py::Object* t = self->api_.BuildValue("(ississ)", static_cast<int>(f.npc), f.npc_class.c_str(), f.npc_name.c_str(),
                                              static_cast<int>(f.target), f.target_class.c_str(), f.target_name.c_str());
        const bool ok = t && self->api_.ListAppend(list, t) == 0;
        py::decref(t);
        if (!ok) { py::decref(list); return nullptr; }
    }
    return list;
}

py::Object* PythonModule::m_set_item(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *classname = nullptr, *field = nullptr;
    py::Object* value = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ssO:set_item", &classname, &field, &value)) return nullptr;
    std::string text;
    if (value->type == self->api_.StringType) {
        char* bytes = nullptr;
        int length = 0;
        if (self->api_.StringAsStringAndSize(value, &bytes, &length) != 0) return nullptr;
        text.assign(bytes, bytes + (length > 0 ? length : 0));
    } else if (value->type == self->api_.IntType) {
        text = std::to_string(self->api_.IntAsLong(value));
    } else {
        return self->fail(self->api_.ExcValueError, "value must be a string or a whole number");
    }
    int r = -1;
    try { r = blse::set_item(python_owner, classname, field, text.c_str()); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (r < 0)
        return self->fail(self->api_.ExcValueError,
                          "unknown field or value (names up to 127 characters, descriptions 8191, numbers 0..1000000000), or items unavailable");
    return self->integer(r);
}

py::Object* PythonModule::m_reset_item(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* classname = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:reset_item", &classname)) return nullptr;
    bool ok = false;
    try { ok = blse::reset_item(python_owner, classname); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(ok ? 1 : 0);
}

// ---------------------------------------------------------------- b0.5.35: settings, files, items not loaded yet
py::Object* PythonModule::string_list(const std::vector<std::string>& items) {
    py::Object* list = api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& n : items) {
        py::Object* s = api_.StringFromString(n.c_str());
        const bool ok = s && api_.ListAppend(list, s) == 0;
        py::decref(s);
        if (!ok) { py::decref(list); return nullptr; }
    }
    return list;
}

py::Object* PythonModule::m_cvars(py::Object*, py::Object* args) {
    auto* self = enter();
    int commands = 0;
    if (!self || !self->api_.ArgParseTuple(args, "|i:cvars", &commands)) return nullptr;
    if (!cvar_list_available()) return self->fail(self->api_.ExcRuntimeError, "the console variables cannot be listed in this game build");
    std::vector<std::string> names;
    try { names = cvar_names(commands != 0); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}

py::Object* PythonModule::m_read_file(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* path = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:read_file", &path)) return nullptr;
    std::string text;
    try { if (!read_game_file(path, text, 4u << 20)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.StringFromStringAndSize(text.data(), static_cast<int>(text.size()));
}

py::Object* PythonModule::m_find_files(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* wildcard = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:find_files", &wildcard)) return nullptr;
    std::vector<std::string> names;
    try { if (!find_game_files(wildcard, names)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}

py::Object* PythonModule::m_item_files(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":item_files")) return nullptr;
    std::vector<std::string> names;
    try { names = item_files(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}

// ---------------------------------------------------------------- b0.5.36: windows and text fields
py::Object* PythonModule::m_window_create(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *name = nullptr, *title = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
    if (!self || !self->api_.ArgParseTuple(args, "ssiiii:window_create", &name, &title, &x, &y, &w, &h)) return nullptr;
    MenuResult r = MenuResult::failed;
    try { r = blse::window_create(python_owner, name, title, x, y, w, h); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(r == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_window_show(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    int visible = 1;
    if (!self || !self->api_.ArgParseTuple(args, "s|i:window_show", &name, &visible)) return nullptr;
    return self->integer(blse::window_show(python_owner, name, visible != 0) == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_window_remove(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* name = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:window_remove", &name)) return nullptr;
    MenuResult r = MenuResult::failed;
    try { r = blse::window_remove(python_owner, name); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(r == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_windows(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":windows")) return nullptr;
    std::vector<std::string> names;
    try { names = window_names(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}

py::Object* PythonModule::m_menu_add_text_entry(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *parent = nullptr, *name = nullptr, *text = nullptr;
    int x = 0, y = 0, w = 0, h = 0, multiline = 0;
    if (!self || !self->api_.ArgParseTuple(args, "ssssiiii|i:menu_add_text_entry", &screen, &parent, &name, &text, &x, &y, &w, &h, &multiline))
        return nullptr;
    MenuResult r = MenuResult::failed;
    try { r = blse::menu_add_text_entry(python_owner, screen, parent, name, text, x, y, w, h, multiline != 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(r == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_hint(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *id = nullptr, *hint = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sz:hud_hint", &id, &hint)) return nullptr;
    bool ok = false;
    try { ok = self->hud_ && self->hud_->set_hint(python_owner, id, hint); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_multiline(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    int on = 1;
    if (!self || !self->api_.ArgParseTuple(args, "s|i:hud_multiline", &id, &on)) return nullptr;
    const bool ok = self->hud_ && self->hud_->set_multiline(python_owner, id, on != 0);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

// ---------------------------------------------------------------- b0.5.37: restyling, settings files
py::Object* PythonModule::m_menu_set_colors(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr, *fg_text = nullptr, *bg_text = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ssz|z:menu_set_colors", &screen, &path, &fg_text, &bg_text)) return nullptr;
    std::uint32_t fg = 0, bg = 0;
    if ((fg_text && !parse_color(fg_text, fg)) || (bg_text && !parse_color(bg_text, bg)))
        return self->fail(self->api_.ExcValueError, "colors must be '#RRGGBB' or '#RRGGBBAA' (or None)");
    if (!fg_text && !bg_text) return self->fail(self->api_.ExcValueError, "give a text color, a background or both");
    MenuResult r = MenuResult::failed;
    try { r = blse::menu_set_colors(python_owner, screen, path, fg_text ? &fg : nullptr, bg_text ? &bg : nullptr); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(r == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_menu_set_font(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr, *face = nullptr;
    int size = 0, weight = 400;
    if (!self || !self->api_.ArgParseTuple(args, "sssi|i:menu_set_font", &screen, &path, &face, &size, &weight)) return nullptr;
    if (!valid_font_face(face) || size < 6 || size > 128 || weight < 100 || weight > 900)
        return self->fail(self->api_.ExcValueError, "face 1-63 characters, size 6-128, weight 100-900");
    MenuResult r = MenuResult::failed;
    try { r = blse::menu_set_font(python_owner, screen, path, face, size, weight); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(r == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_menu_set_border(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr;
    int visible = 1;
    if (!self || !self->api_.ArgParseTuple(args, "ssi:menu_set_border", &screen, &path, &visible)) return nullptr;
    MenuResult r = MenuResult::failed;
    try { r = blse::menu_set_border(python_owner, screen, path, visible != 0); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(r == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_menu_reset_style(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss:menu_reset_style", &screen, &path)) return nullptr;
    MenuResult r = MenuResult::failed;
    try { r = blse::menu_reset_style(python_owner, screen, path); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(r == MenuResult::ok ? 1 : 0);
}

py::Object* PythonModule::m_menu_set_hint(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr, *hint = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ssz:menu_set_hint", &screen, &path, &hint)) return nullptr;
    MenuResult r = MenuResult::failed;
    try { r = blse::menu_set_hint(python_owner, screen, path, hint ? hint : ""); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(r == MenuResult::ok ? 1 : 0);
}

namespace {
const char* const ini_rules = "mod 1-63 of A-Z a-z 0-9 _ - . ; section up to 127 characters without ']'; key 1-127 characters without '=' or '['";
}

py::Object* PythonModule::m_ini_get(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *mod = nullptr, *section = nullptr, *key = nullptr;
    py::Object* fallback = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sss|O:ini_get", &mod, &section, &key, &fallback)) return nullptr;
    if (!valid_ini_name(mod) || !valid_ini_section(section) || !valid_ini_key(key)) return self->fail(self->api_.ExcValueError, ini_rules);
    std::string value;
    bool found = false;
    try { found = ini_get(mod, section, key, value); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    auto give_default = [&]() -> py::Object* {
        if (!fallback) return self->none();
        py::incref(fallback);
        return fallback;
    };
    if (!found) return give_default();
    // A number as the default: the value as that type.
    if (fallback && fallback->type == self->api_.IntType) {
        char* end = nullptr;
        errno = 0;
        const long v = std::strtol(value.c_str(), &end, 10); // "010" is ten
        if (value.empty() || errno || *end) return give_default();
        return self->api_.IntFromLong(v);
    }
    if (fallback && fallback->type == self->api_.FloatType) {
        char* end = nullptr;
        const double v = std::strtod(value.c_str(), &end);
        if (value.empty() || *end || !std::isfinite(v)) return give_default();
        return self->api_.FloatFromDouble(v);
    }
    return self->api_.StringFromStringAndSize(value.data(), static_cast<int>(value.size()));
}

py::Object* PythonModule::m_ini_set(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *mod = nullptr, *section = nullptr, *key = nullptr;
    py::Object* value = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sssO:ini_set", &mod, &section, &key, &value)) return nullptr;
    if (!valid_ini_name(mod) || !valid_ini_section(section) || !valid_ini_key(key)) return self->fail(self->api_.ExcValueError, ini_rules);
    std::string text;
    bool remove = value == self->api_.None;
    if (!remove) {
        if (value->type == self->api_.StringType) {
            char* bytes = nullptr;
            int length = 0;
            if (self->api_.StringAsStringAndSize(value, &bytes, &length) != 0) return nullptr;
            text.assign(bytes, bytes + (length > 0 ? length : 0));
        } else if (value->type == self->api_.IntType) {
            text = std::to_string(self->api_.IntAsLong(value));
        } else if (value->type == self->api_.FloatType) {
            const double d = self->api_.FloatAsDouble(value);
            if (!std::isfinite(d)) return self->fail(self->api_.ExcValueError, "numbers must be finite");
            char number[64];
            sprintf_s(number, "%.15g", d); // 0.1 stays 0.1; "%g" kept 6 digits
            text = number;
        } else {
            return self->fail(self->api_.ExcValueError, "value must be a string, a number or None");
        }
        if (!valid_ini_value(text.c_str()) || text.size() != std::strlen(text.c_str()))
            return self->fail(self->api_.ExcValueError, "value up to 4095 characters, one line");
    }
    bool ok = false;
    try { ok = ini_set(mod, section, key, remove ? nullptr : text.c_str()); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_ini_sections(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* mod = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:ini_sections", &mod)) return nullptr;
    if (!valid_ini_name(mod)) return self->fail(self->api_.ExcValueError, ini_rules);
    std::vector<std::string> names;
    try { if (!ini_sections(mod, names)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}

py::Object* PythonModule::m_ini_keys(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *mod = nullptr, *section = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss:ini_keys", &mod, &section)) return nullptr;
    if (!valid_ini_name(mod) || !valid_ini_section(section)) return self->fail(self->api_.ExcValueError, ini_rules);
    std::vector<std::string> names;
    try { if (!ini_keys(mod, section, names)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}

// Models, translations, frame rate (b0.5.38).
py::Object* PythonModule::m_bones(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:bones", &entity)) return nullptr;
    std::vector<std::string> names;
    try { if (!bone_names(static_cast<std::uint32_t>(entity), names)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}

py::Object* PythonModule::m_bone_position(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char* bone = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is:bone_position", &entity, &bone)) return nullptr;
    float o[3], a[3];
    if (!blse::bone_position(static_cast<std::uint32_t>(entity), bone, o, a)) return self->none();
    return self->api_.BuildValue("(dddddd)", static_cast<double>(o[0]), static_cast<double>(o[1]), static_cast<double>(o[2]),
                                 static_cast<double>(a[0]), static_cast<double>(a[1]), static_cast<double>(a[2]));
}

py::Object* PythonModule::m_model_scale(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:model_scale", &entity)) return nullptr;
    float scale = 0;
    if (!blse::model_scale(static_cast<std::uint32_t>(entity), scale)) return self->none();
    return self->api_.FloatFromDouble(scale);
}

py::Object* PythonModule::m_set_model_scale(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    float scale = 1.0f;
    const char* parts_text = "";
    if (!self || !self->api_.ArgParseTuple(args, "if|s:set_model_scale", &entity, &scale, &parts_text)) return nullptr;
    if (!(scale >= min_model_scale && scale <= max_model_scale)) return self->fail(self->api_.ExcValueError, "scale must be 0.05 to 8");
    bool ok = true;
    const unsigned parts = parse_scale_parts(parts_text, ok);
    if (!ok) return self->fail(self->api_.ExcValueError, "parts: words from 'view', 'hitboxes', 'collision', 'all', 'keep'");
    return self->integer(blse::set_model_scale(static_cast<std::uint32_t>(entity), scale, parts) ? 1 : 0);
}

py::Object* PythonModule::m_model_scale_parts(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:model_scale_parts", &entity)) return nullptr;
    float scale = 0;
    unsigned parts = 0;
    if (!blse::model_scale(static_cast<std::uint32_t>(entity), scale, &parts)) return self->none();
    return self->api_.StringFromString(scale_parts_text(parts).c_str());
}

py::Object* PythonModule::m_translate(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *mod = nullptr, *key = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss:translate", &mod, &key)) return nullptr;
    std::string text;
    try {
        if (!blse::translate(mod, key, text))
            return self->fail(self->api_.ExcValueError, "mod: 1-63 of A-Z a-z 0-9 _ - .; key: 1-255 characters without spaces or '='");
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.StringFromStringAndSize(text.data(), static_cast<int>(text.size()));
}

py::Object* PythonModule::m_translation_keys(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* mod = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:translation_keys", &mod)) return nullptr;
    std::vector<std::string> keys;
    try { if (!blse::translation_keys(mod, keys)) return self->fail(self->api_.ExcValueError, ini_rules); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(keys);
}

py::Object* PythonModule::m_language(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":language")) return nullptr;
    const std::string lang = translation_language();
    return self->api_.StringFromString(lang.c_str());
}

py::Object* PythonModule::m_frame_stats(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":frame_stats")) return nullptr;
    FrameStats f;
    if (!blse::frame_stats(f)) return self->none();
    return self->api_.BuildValue("(ddddi)", f.fps, f.last_ms, f.average_ms, f.worst_ms, f.frames);
}

// ---------------------------------------------------------------- b0.5.40: values on entities, JSON files, finding entities
namespace {
bool json_from_python(const py::Api& api, py::Object* v, Json& out, int depth, long* nodes = nullptr);
py::Object* json_to_python(const py::Api& api, const Json& v);
// A Python value as an entity value ("s:", "i:", "f:", or "j:" JSON for lists, tuples and dicts,
// b0.5.42); false (with a Python error) for other types.
bool typed_from_python(const py::Api& api, py::Object* v, std::string& typed) {
    if (v->type == api.ListType || v->type == api.TupleType || v->type == api.DictType) {
        Json j;
        if (!json_from_python(api, v, j, 0)) return false;
        typed = "j:" + json_dump(j, false);
        return true;
    }
    if (v->type == api.StringType) {
        char* bytes = nullptr;
        int n = 0;
        if (api.StringAsStringAndSize(v, &bytes, &n) != 0) return false;
        typed = "s:" + std::string(bytes, static_cast<std::size_t>(n > 0 ? n : 0));
        if (typed.find('\0') != std::string::npos) { api.ErrSetString(*api.ExcValueError, "values cannot hold NUL characters"); return false; }
        return true;
    }
    if (v->type == api.IntType) { typed = "i:" + std::to_string(api.IntAsLong(v)); return true; }
    if (v->type == api.LongType) {
        const long n = api.LongAsLong(v);
        if (api.ErrOccurred()) return false;
        typed = "i:" + std::to_string(n);
        return true;
    }
    if (v->type == api.FloatType) {
        const double d = api.FloatAsDouble(v);
        if (!std::isfinite(d)) { api.ErrSetString(*api.ExcValueError, "numbers must be finite"); return false; }
        char text[40];
        sprintf_s(text, "%.17g", d);
        typed = std::string("f:") + text;
        return true;
    }
    api.ErrSetString(*api.ExcTypeError, "values must be strings, numbers, lists or dicts (None removes)");
    return false;
}
py::Object* typed_to_python(const py::Api& api, const std::string& typed) {
    const std::string body = typed.size() >= 2 ? typed.substr(2) : std::string();
    if (typed[0] == 'i') {
        const long long n = std::strtoll(body.c_str(), nullptr, 10);
        if (n >= LONG_MIN && n <= LONG_MAX) return api.IntFromLong(static_cast<long>(n));
        return api.FloatFromDouble(static_cast<double>(n));
    }
    if (typed[0] == 'f') return api.FloatFromDouble(std::strtod(body.c_str(), nullptr));
    if (typed[0] == 'j') {
        Json j;
        std::string error;
        if (json_parse(body, j, error)) return json_to_python(api, j);
    }
    return api.StringFromStringAndSize(body.data(), static_cast<int>(body.size()));
}

// Python values and JSON. Python 2.1 has no booleans: true and false become 1 and 0; whole numbers
// beyond a Python int become floats. Dict keys must be strings.
bool json_from_python(const py::Api& api, py::Object* v, Json& out, int depth, long* nodes) {
    long count = 0;
    if (!nodes) nodes = &count;
    // A value that holds itself more than once (l = [l, l]) would take 2^64 steps to reach the depth
    // limit: the number of values is limited too.
    if (++*nodes > 200000) { api.ErrSetString(*api.ExcValueError, "more than 200000 values (or a value contains itself)"); return false; }
    if (depth > 64) { api.ErrSetString(*api.ExcValueError, "nested more than 64 deep (or a value contains itself)"); return false; }
    if (v == api.None) { out = Json(); return true; }
    if (v->type == api.StringType) {
        char* bytes = nullptr;
        int n = 0;
        if (api.StringAsStringAndSize(v, &bytes, &n) != 0) return false;
        out = Json::make(Json::string);
        out.s.assign(bytes, static_cast<std::size_t>(n > 0 ? n : 0));
        return true;
    }
    if (v->type == api.IntType) { out = Json::make(Json::integer); out.i = api.IntAsLong(v); return true; }
    if (v->type == api.LongType) {
        const long n = api.LongAsLong(v);
        if (api.ErrOccurred()) return false;
        out = Json::make(Json::integer);
        out.i = n;
        return true;
    }
    if (v->type == api.FloatType) {
        out = Json::make(Json::number);
        out.d = api.FloatAsDouble(v);
        if (!std::isfinite(out.d)) { api.ErrSetString(*api.ExcValueError, "JSON numbers must be finite"); return false; }
        return true;
    }
    if (v->type == api.ListType || v->type == api.TupleType) {
        const bool list = v->type == api.ListType;
        const int n = list ? api.ListSize(v) : api.TupleSize(v);
        out = Json::make(Json::array);
        for (int k = 0; k < n; ++k) {
            Json item;
            if (!json_from_python(api, list ? api.ListGetItem(v, k) : api.TupleGetItem(v, k), item, depth + 1, nodes)) return false;
            out.items.push_back(std::move(item));
        }
        return true;
    }
    if (v->type == api.DictType) {
        out = Json::make(Json::object);
        int pos = 0;
        py::Object *key = nullptr, *value = nullptr;
        while (api.DictNext(v, &pos, &key, &value)) {
            if (key->type != api.StringType) { api.ErrSetString(*api.ExcTypeError, "JSON object keys must be strings"); return false; }
            char* bytes = nullptr;
            int n = 0;
            if (api.StringAsStringAndSize(key, &bytes, &n) != 0) return false;
            Json item;
            if (!json_from_python(api, value, item, depth + 1, nodes)) return false;
            out.members.emplace_back(std::string(bytes, static_cast<std::size_t>(n > 0 ? n : 0)), std::move(item));
        }
        return true;
    }
    api.ErrSetString(*api.ExcTypeError, "JSON values are dicts, lists, tuples, strings, numbers and None");
    return false;
}
py::Object* json_to_python(const py::Api& api, const Json& v) {
    switch (v.type) {
    case Json::null: py::incref(api.None); return api.None;
    case Json::boolean: return api.IntFromLong(v.b ? 1 : 0);
    case Json::integer:
        if (v.i >= LONG_MIN && v.i <= LONG_MAX) return api.IntFromLong(static_cast<long>(v.i));
        return api.FloatFromDouble(static_cast<double>(v.i));
    case Json::number: return api.FloatFromDouble(v.d);
    case Json::string: return api.StringFromStringAndSize(v.s.data(), static_cast<int>(v.s.size()));
    case Json::array: {
        py::Object* list = api.ListNew(0);
        if (!list) return nullptr;
        for (const auto& item : v.items) {
            py::Object* o = json_to_python(api, item);
            if (!o || api.ListAppend(list, o) != 0) { py::decref(o); py::decref(list); return nullptr; }
            py::decref(o);
        }
        return list;
    }
    case Json::object: {
        py::Object* dict = api.DictNew();
        if (!dict) return nullptr;
        for (const auto& m : v.members) {
            py::Object* o = json_to_python(api, m.second);
            if (!o || api.DictSetItemString(dict, m.first.c_str(), o) != 0) { py::decref(o); py::decref(dict); return nullptr; }
            py::decref(o);
        }
        return dict;
    }
    }
    py::incref(api.None);
    return api.None;
}
const char* const entity_key_rules = "keys: 1-63 of A-Z a-z 0-9 _ - .";
const char* const json_name_rules = "file: 1-200 characters, folders separated by '/', each of A-Z a-z 0-9 _ - . and not starting with '.'";
}

py::Object* PythonModule::m_entity_set(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char* key = nullptr;
    py::Object* value = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "isO:entity_set", &entity, &key, &value)) return nullptr;
    if (!valid_entity_data_key(key)) return self->fail(self->api_.ExcValueError, entity_key_rules);
    std::string typed;
    if (value != self->api_.None && !typed_from_python(self->api_, value, typed)) return nullptr;
    if (typed.size() > 4098) return self->fail(self->api_.ExcValueError, "values up to 4096 characters");
    bool ok = false;
    try { ok = entity_data_set(static_cast<std::uint32_t>(entity), key, value == self->api_.None ? nullptr : &typed); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_entity_get(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char* key = nullptr;
    py::Object* fallback = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is|O:entity_get", &entity, &key, &fallback)) return nullptr;
    if (!valid_entity_data_key(key)) return self->fail(self->api_.ExcValueError, entity_key_rules);
    std::string typed;
    bool found = false;
    try { found = entity_data_get(static_cast<std::uint32_t>(entity), key, typed); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (!found) {
        if (!fallback) return self->none();
        py::incref(fallback);
        return fallback;
    }
    return typed_to_python(self->api_, typed);
}

py::Object* PythonModule::m_entity_keys(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:entity_keys", &entity)) return nullptr;
    std::vector<std::string> keys;
    try { if (!entity_data_keys(static_cast<std::uint32_t>(entity), keys)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(keys);
}

py::Object* PythonModule::m_entity_clear(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char* prefix = "";
    if (!self || !self->api_.ArgParseTuple(args, "i|s:entity_clear", &entity, &prefix)) return nullptr;
    int removed = -1;
    try { removed = entity_data_clear(static_cast<std::uint32_t>(entity), prefix); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->integer(removed < 0 ? 0 : removed);
}

py::Object* PythonModule::m_entity_find(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* key = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:entity_find", &key)) return nullptr;
    if (!valid_entity_data_key(key)) return self->fail(self->api_.ExcValueError, entity_key_rules);
    std::vector<std::uint32_t> handles;
    try { entity_data_find(key, handles); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (std::uint32_t h : handles) {
        py::Object* o = self->api_.IntFromLong(static_cast<long>(h));
        if (!o || self->api_.ListAppend(list, o) != 0) { py::decref(o); py::decref(list); return nullptr; }
        py::decref(o);
    }
    return list;
}

py::Object* PythonModule::m_entity_position(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:entity_position", &entity)) return nullptr;
    float o[3];
    if (!blse::entity_position(static_cast<std::uint32_t>(entity), o)) return self->none();
    return self->api_.BuildValue("(ddd)", static_cast<double>(o[0]), static_cast<double>(o[1]), static_cast<double>(o[2]));
}

py::Object* PythonModule::m_find_entities(py::Object*, py::Object* args) {
    auto* self = enter();
    float center[3] = {0, 0, 0}, radius = 0;
    const char *classname = "", *flags_text = "";
    int limit = 64;
    if (!self || !self->api_.ArgParseTuple(args, "ffff|ssi:find_entities", &center[0], &center[1], &center[2], &radius, &classname, &flags_text, &limit))
        return nullptr;
    bool ok = true;
    const unsigned flags = parse_find_flags(flags_text, ok);
    if (!ok) return self->fail(self->api_.ExcValueError, "flags: words from 'characters', 'alive', 'noplayer'");
    if (!(radius >= 0) || limit < 1 || limit > 512) return self->fail(self->api_.ExcValueError, "radius 0 or more, limit 1-512");
    std::vector<FoundEntity> found;
    try { if (!blse::find_entities(center, radius, classname, flags, limit, found)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& f : found) {
        py::Object* t = self->api_.BuildValue("(issd)", static_cast<int>(f.handle), f.classname.c_str(), f.name.c_str(), static_cast<double>(f.distance));
        if (!t || self->api_.ListAppend(list, t) != 0) { py::decref(t); py::decref(list); return nullptr; }
        py::decref(t);
    }
    return list;
}

py::Object* PythonModule::m_json_read(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *file = nullptr, *path = "";
    if (!self || !self->api_.ArgParseTuple(args, "s|s:json_read", &file, &path)) return nullptr;
    if (!valid_json_name(file)) return self->fail(self->api_.ExcValueError, json_name_rules);
    if (!json_path_valid(path)) return self->fail(self->api_.ExcValueError, "path: keys separated by '.', indexes in [ ] ('a.b', 'list[2].name')");
    Json doc;
    std::string error;
    JsonRead r = JsonRead::missing;
    try { r = json_read_file(file, doc, error); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (r == JsonRead::missing) return self->none();
    if (r != JsonRead::ok) return self->fail(self->api_.ExcValueError, (std::string(file) + ".json: " + error).c_str());
    const Json* at = json_path_get(doc, path);
    if (!at) return self->none();
    return json_to_python(self->api_, *at);
}

py::Object* PythonModule::m_json_write(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* file = nullptr;
    py::Object* value = nullptr;
    int pretty = 1;
    if (!self || !self->api_.ArgParseTuple(args, "sO|i:json_write", &file, &value, &pretty)) return nullptr;
    if (!valid_json_name(file)) return self->fail(self->api_.ExcValueError, json_name_rules);
    Json doc;
    try {
        if (!json_from_python(self->api_, value, doc, 0)) return nullptr;
        return self->integer(json_write_file(file, doc, pretty != 0) ? 1 : 0);
    } catch (...) {
        return self->fail(self->api_.ExcRuntimeError, "out of memory");
    }
}

py::Object* PythonModule::m_json_set(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *file = nullptr, *path = nullptr;
    py::Object* value = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ssO:json_set", &file, &path, &value)) return nullptr;
    if (!valid_json_name(file)) return self->fail(self->api_.ExcValueError, json_name_rules);
    if (!json_path_valid(path)) return self->fail(self->api_.ExcValueError, "path: keys separated by '.', indexes in [ ] ('a.b', 'list[2].name')");
    try {
        Json doc;
        std::string error;
        const JsonRead r = json_read_file(file, doc, error);
        if (r == JsonRead::invalid) return self->fail(self->api_.ExcValueError, (std::string(file) + ".json: " + error).c_str());
        if (value == self->api_.None) {
            if (!json_path_remove(doc, path)) return self->integer(1); // nothing there: done
        } else {
            Json v;
            if (!json_from_python(self->api_, value, v, 0)) return nullptr;
            if (!json_path_set(doc, path, v)) return self->integer(0); // the path crosses a value that is not an object or list
        }
        return self->integer(json_write_file(file, doc, true) ? 1 : 0);
    } catch (...) {
        return self->fail(self->api_.ExcRuntimeError, "out of memory");
    }
}

py::Object* PythonModule::m_json_files(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* folder = "";
    if (!self || !self->api_.ArgParseTuple(args, "|s:json_files", &folder)) return nullptr;
    std::vector<std::string> names;
    try { if (!json_list_files(folder, names)) return self->fail(self->api_.ExcValueError, json_name_rules); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}

py::Object* PythonModule::m_entity_box(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:entity_box", &entity)) return nullptr;
    float mins[3], maxs[3];
    if (!blse::entity_box(static_cast<std::uint32_t>(entity), mins, maxs)) return self->none();
    return self->api_.BuildValue("(dddddd)", static_cast<double>(mins[0]), static_cast<double>(mins[1]), static_cast<double>(mins[2]),
                                 static_cast<double>(maxs[0]), static_cast<double>(maxs[1]), static_cast<double>(maxs[2]));
}

// b0.5.41: damage, velocity
py::Object* PythonModule::m_damage_entity(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0, attacker = -1, type = 0;
    float amount = 0;
    if (!self || !self->api_.ArgParseTuple(args, "if|ii:damage_entity", &entity, &amount, &attacker, &type)) return nullptr;
    if (!(amount >= 0) || amount > 1000000.0f) return self->fail(self->api_.ExcValueError, "amount 0 to 1000000");
    void* victim = const_cast<void*>(entity_from_ref(static_cast<std::uint32_t>(entity)));
    void* from = attacker == -1 ? nullptr : const_cast<void*>(entity_from_ref(static_cast<std::uint32_t>(attacker)));
    if (!victim || (attacker != -1 && !from)) return self->integer(0);
    return self->integer(deal_damage(victim, from, amount, type) ? 1 : 0);
}

py::Object* PythonModule::m_entity_velocity(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:entity_velocity", &entity)) return nullptr;
    float v[3];
    if (!blse::entity_velocity(static_cast<std::uint32_t>(entity), v)) return self->none();
    return self->api_.BuildValue("(ddd)", static_cast<double>(v[0]), static_cast<double>(v[1]), static_cast<double>(v[2]));
}

py::Object* PythonModule::m_push_entity(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0, add = 1;
    float v[3] = {0, 0, 0};
    if (!self || !self->api_.ArgParseTuple(args, "ifff|i:push_entity", &entity, &v[0], &v[1], &v[2], &add)) return nullptr;
    for (float f : v)
        if (!(f >= -10000.0f && f <= 10000.0f)) return self->fail(self->api_.ExcValueError, "velocities from -10000 to 10000 units a second");
    return self->integer(blse::push_entity(static_cast<std::uint32_t>(entity), v, add != 0) ? 1 : 0);
}

py::Object* PythonModule::m_console_command(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* line = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:console_command", &line)) return nullptr;
    const std::size_t n = std::strlen(line);
    if (n == 0 || n > 1023 || std::strpbrk(line, "\r\n")) return self->fail(self->api_.ExcValueError, "a command line: 1-1023 characters, no line breaks");
    return self->integer(self->console_ && self->console_->execute(line) ? 1 : 0);
}

// b0.5.42: the shared database, the version check
namespace {
const char* const db_path_rules = "path: keys separated by '.', indexes in [ ] ('mymod.settings', 'mymod.list[2]')";
}

py::Object* PythonModule::m_db_get(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* path = nullptr;
    py::Object* fallback = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s|O:db_get", &path, &fallback)) return nullptr;
    if (!json_path_valid(path)) return self->fail(self->api_.ExcValueError, db_path_rules);
    Json v;
    bool found = false;
    try { found = db_get(path, v); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (!found) {
        if (!fallback) return self->none();
        py::incref(fallback);
        return fallback;
    }
    return json_to_python(self->api_, v);
}

py::Object* PythonModule::m_db_set(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* path = nullptr;
    py::Object* value = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sO:db_set", &path, &value)) return nullptr;
    if (!*path || !json_path_valid(path)) return self->fail(self->api_.ExcValueError, db_path_rules);
    try {
        if (value == self->api_.None) return self->integer(db_set(path, nullptr) ? 1 : 0);
        Json v;
        if (!json_from_python(self->api_, value, v, 0)) return nullptr;
        return self->integer(db_set(path, &v) ? 1 : 0);
    } catch (...) {
        return self->fail(self->api_.ExcRuntimeError, "out of memory");
    }
}

py::Object* PythonModule::m_db_keys(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* path = "";
    if (!self || !self->api_.ArgParseTuple(args, "|s:db_keys", &path)) return nullptr;
    if (!json_path_valid(path)) return self->fail(self->api_.ExcValueError, db_path_rules);
    std::vector<std::string> keys;
    try { if (!db_keys(path, keys)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(keys);
}

py::Object* PythonModule::m_version_at_least(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* wanted = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:version_at_least", &wanted)) return nullptr;
    if (!valid_version(wanted)) return self->fail(self->api_.ExcValueError, "a version like 'b0.5.42'");
    return self->integer(compare_versions(runtime_version, wanted) >= 0 ? 1 : 0);
}

// NPC AI (b0.5.45). Entities: an index or a handle; -1 for none.
namespace {
std::uint32_t entity_arg(int value) { return value == -1 ? no_entity : static_cast<std::uint32_t>(value); }
}

py::Object* PythonModule::m_fire_input(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0, activator = -1;
    const char *input = nullptr, *value = "";
    if (!self || !self->api_.ArgParseTuple(args, "is|si:fire_input", &entity, &input, &value, &activator)) return nullptr;
    if (!*input || std::strlen(input) > 127 || std::strlen(value) > 1023) return self->fail(self->api_.ExcValueError, "input: 1-127 characters, value: up to 1023");
    return self->integer(blse::fire_input(static_cast<std::uint32_t>(entity), input, value, entity_arg(activator)) ? 1 : 0);
}

py::Object* PythonModule::m_set_relationship(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0, target = 0, priority = 0;
    const char* disposition = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "iis|i:set_relationship", &npc, &target, &disposition, &priority)) return nullptr;
    const int d = parse_disposition(disposition);
    if (!d) return self->fail(self->api_.ExcValueError, "disposition: 'hate', 'fear', 'like' or 'neutral'");
    if (priority < -1000 || priority > 1000) return self->fail(self->api_.ExcValueError, "priority: -1000 to 1000");
    return self->integer(blse::set_relationship(static_cast<std::uint32_t>(npc), static_cast<std::uint32_t>(target), d, priority) ? 1 : 0);
}

py::Object* PythonModule::m_relationship(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0, target = 0;
    if (!self || !self->api_.ArgParseTuple(args, "ii:relationship", &npc, &target)) return nullptr;
    int d = 0, priority = 0;
    if (!blse::relationship(static_cast<std::uint32_t>(npc), static_cast<std::uint32_t>(target), d, priority)) return self->none();
    return self->api_.BuildValue("(si)", disposition_name(d), priority);
}

py::Object* PythonModule::m_set_enemy(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0, target = -1;
    if (!self || !self->api_.ArgParseTuple(args, "ii:set_enemy", &npc, &target)) return nullptr;
    return self->integer(blse::set_enemy(static_cast<std::uint32_t>(npc), entity_arg(target)) ? 1 : 0);
}

py::Object* PythonModule::m_npc_enemy(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:npc_enemy", &npc)) return nullptr;
    const std::uint32_t h = blse::npc_enemy(static_cast<std::uint32_t>(npc));
    return h == no_entity ? self->none() : self->integer(static_cast<long>(h));
}

py::Object* PythonModule::m_start_schedule(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0;
    const char* name = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is:start_schedule", &npc, &name)) return nullptr;
    if (!*name || std::strlen(name) > 120) return self->fail(self->api_.ExcValueError, "schedule: a name like 'SCHED_TROIKA_FLEE' (1-120 characters)");
    return self->integer(blse::start_schedule(static_cast<std::uint32_t>(npc), name) ? 1 : 0);
}

py::Object* PythonModule::m_npc_schedule(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:npc_schedule", &npc)) return nullptr;
    std::string name;
    try { if (!blse::npc_schedule(static_cast<std::uint32_t>(npc), name)) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.StringFromString(name.c_str());
}

py::Object* PythonModule::m_npc_state(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:npc_state", &npc)) return nullptr;
    const int s = blse::npc_state(static_cast<std::uint32_t>(npc));
    return s < 0 ? self->none() : self->api_.StringFromString(npc_state_name(s));
}

py::Object* PythonModule::m_move_npc(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0, goal = 0, run = 0;
    if (!self || !self->api_.ArgParseTuple(args, "ii|i:move_npc", &npc, &goal, &run)) return nullptr;
    return self->integer(blse::move_npc(static_cast<std::uint32_t>(npc), static_cast<std::uint32_t>(goal), run != 0) ? 1 : 0);
}

py::Object* PythonModule::m_move_npc_to(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0, run = 0;
    float p[3] = {0, 0, 0};
    if (!self || !self->api_.ArgParseTuple(args, "ifff|i:move_npc_to", &npc, &p[0], &p[1], &p[2], &run)) return nullptr;
    return self->integer(blse::move_npc_to(static_cast<std::uint32_t>(npc), p, run != 0) ? 1 : 0);
}

py::Object* PythonModule::m_follow_npc(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0, leader = -1;
    if (!self || !self->api_.ArgParseTuple(args, "ii:follow_npc", &npc, &leader)) return nullptr;
    return self->integer(blse::follow_npc(static_cast<std::uint32_t>(npc), entity_arg(leader)) ? 1 : 0);
}

py::Object* PythonModule::m_npc_conditions(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:npc_conditions", &npc)) return nullptr;
    std::vector<int> ids;
    try { if (!blse::npc_conditions(static_cast<std::uint32_t>(npc), ids)) return self->none(); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (int id : ids) {
        py::Object* item = self->api_.IntFromLong(id);
        if (!item || self->api_.ListAppend(list, item) != 0) { py::decref(item); py::decref(list); return nullptr; }
        py::decref(item);
    }
    return list;
}

py::Object* PythonModule::m_npc_weapon(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:npc_weapon", &npc)) return nullptr;
    std::string cls;
    int clip = 0;
    try { if (!blse::npc_weapon(static_cast<std::uint32_t>(npc), cls, clip)) return self->none(); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.BuildValue("(si)", cls.c_str(), clip);
}

py::Object* PythonModule::m_npc_leader(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:npc_leader", &npc)) return nullptr;
    const std::uint32_t h = blse::npc_leader(static_cast<std::uint32_t>(npc));
    return h == no_entity ? self->none() : self->integer(static_cast<long>(h));
}

// b0.5.46: spawning, teleporting, inventories, controls, blocking screens.
namespace {
// A list or tuple of strings; false (TypeError set) otherwise.
bool strings_from(const py::Api& api, py::Object* o, std::vector<std::string>& out) {
    const bool list = o && o->type == api.ListType, tuple = o && o->type == api.TupleType;
    if (!list && !tuple) { api.ErrSetString(*api.ExcTypeError, "a list of strings"); return false; }
    const int n = list ? api.ListSize(o) : api.TupleSize(o);
    for (int i = 0; i < n; ++i) {
        py::Object* item = list ? api.ListGetItem(o, i) : api.TupleGetItem(o, i);
        char* s = nullptr;
        int len = 0;
        if (!item || item->type != api.StringType || api.StringAsStringAndSize(item, &s, &len) != 0) {
            api.ErrClear();
            api.ErrSetString(*api.ExcTypeError, "a list of strings");
            return false;
        }
        out.push_back(std::string(s, static_cast<std::size_t>(len)));
    }
    return true;
}
// Text of a string or a number (str()).
bool text_of(const py::Api& api, py::Object* o, std::string& out) {
    py::Object* s = o && o->type == api.StringType ? o : api.ObjectStr(o);
    if (!s) return false;
    char* p = nullptr;
    int len = 0;
    const bool ok = api.StringAsStringAndSize(s, &p, &len) == 0;
    if (ok) out.assign(p, static_cast<std::size_t>(len));
    if (s != o) py::decref(s);
    return ok;
}
}

py::Object* PythonModule::m_spawn_entity(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* cls = nullptr;
    float p[3] = {0, 0, 0}, yaw = 0;
    py::Object* kv = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sfff|fO:spawn_entity", &cls, &p[0], &p[1], &p[2], &yaw, &kv)) return nullptr;
    KeyValuePairs pairs;
    try {
        if (kv && kv != self->api_.None) {
            if (kv->type != self->api_.DictType) return self->fail(self->api_.ExcTypeError, "keyvalues: a dict of strings or numbers");
            int pos = 0;
            py::Object *key = nullptr, *value = nullptr;
            while (self->api_.DictNext(kv, &pos, &key, &value)) {
                std::string k, v;
                if (!text_of(self->api_, key, k) || !text_of(self->api_, value, v)) return self->fail(self->api_.ExcTypeError, "keyvalues: a dict of strings or numbers");
                pairs.push_back({k, v});
            }
        }
        std::string error;
        const std::uint32_t h = blse::spawn_entity(cls, p, yaw, pairs, error);
        if (h == no_entity) {
            if (!error.empty()) self->log_(("spawn_entity(" + std::string(cls) + "): " + error).c_str());
            return self->none();
        }
        return self->integer(static_cast<long>(h));
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_teleport_entity(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    float p[3] = {0, 0, 0};
    py::Object* yaw = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ifff|O:teleport_entity", &entity, &p[0], &p[1], &p[2], &yaw)) return nullptr;
    if (yaw && yaw != self->api_.None) {
        const float angles[3] = {0, static_cast<float>(self->api_.FloatAsDouble(yaw)), 0};
        if (self->api_.ErrOccurred()) return nullptr;
        return self->integer(blse::teleport_entity(static_cast<std::uint32_t>(entity), p, angles) ? 1 : 0);
    }
    return self->integer(blse::teleport_entity(static_cast<std::uint32_t>(entity), p, nullptr) ? 1 : 0);
}

py::Object* PythonModule::m_set_keyvalue(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char *key = nullptr, *value = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "iss:set_keyvalue", &entity, &key, &value)) return nullptr;
    return self->integer(blse::set_keyvalue(static_cast<std::uint32_t>(entity), key, value) ? 1 : 0);
}

py::Object* PythonModule::m_give_item(py::Object*, py::Object* args) {
    auto* self = enter();
    int owner = 0;
    const char* cls = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is:give_item", &owner, &cls)) return nullptr;
    return self->integer(blse::give_item(static_cast<std::uint32_t>(owner), cls) ? 1 : 0);
}

py::Object* PythonModule::m_remove_item(py::Object*, py::Object* args) {
    auto* self = enter();
    int owner = 0, count = 1;
    const char* cls = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is|i:remove_item", &owner, &cls, &count)) return nullptr;
    if (count < 1 || count > 100000) return self->fail(self->api_.ExcValueError, "count: 1 to 100000");
    return self->integer(blse::remove_item(static_cast<std::uint32_t>(owner), cls, count));
}

py::Object* PythonModule::m_item_count(py::Object*, py::Object* args) {
    auto* self = enter();
    int owner = 0;
    const char* cls = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is:item_count", &owner, &cls)) return nullptr;
    int n = -1;
    try { n = blse::item_count(static_cast<std::uint32_t>(owner), cls); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return n < 0 ? self->none() : self->integer(n);
}

py::Object* PythonModule::m_equip_item(py::Object*, py::Object* args) {
    auto* self = enter();
    int owner = 0;
    const char* cls = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is:equip_item", &owner, &cls)) return nullptr;
    return self->integer(blse::equip_item(static_cast<std::uint32_t>(owner), cls) ? 1 : 0);
}

py::Object* PythonModule::m_drop_item(py::Object*, py::Object* args) {
    auto* self = enter();
    int owner = 0;
    const char* cls = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is:drop_item", &owner, &cls)) return nullptr;
    try { return self->integer(blse::drop_item(static_cast<std::uint32_t>(owner), cls) ? 1 : 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_move_item(py::Object*, py::Object* args) {
    auto* self = enter();
    int from = 0, to = 0;
    const char* cls = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "iis:move_item", &from, &to, &cls)) return nullptr;
    return self->integer(blse::move_item(static_cast<std::uint32_t>(from), static_cast<std::uint32_t>(to), cls) ? 1 : 0);
}

py::Object* PythonModule::m_menu_add_checkbox(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *parent = nullptr, *name = nullptr, *text = nullptr;
    int checked = 0, x = 0, y = 0, w = 0, h = 0;
    if (!self || !self->api_.ArgParseTuple(args, "ssssiiiii:menu_add_checkbox", &screen, &parent, &name, &text, &checked, &x, &y, &w, &h)) return nullptr;
    try { return self->integer(menu_result(blse::menu_add_checkbox(python_owner, screen, parent, name, text, checked != 0, x, y, w, h))); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_menu_add_slider(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *parent = nullptr, *name = nullptr;
    int minimum = 0, maximum = 0, value = 0, x = 0, y = 0, w = 0, h = 0;
    if (!self || !self->api_.ArgParseTuple(args, "sssiiiiiii:menu_add_slider", &screen, &parent, &name, &minimum, &maximum, &value, &x, &y, &w, &h)) return nullptr;
    if (maximum <= minimum) return self->fail(self->api_.ExcValueError, "maximum must be above minimum");
    try { return self->integer(menu_result(blse::menu_add_slider(python_owner, screen, parent, name, minimum, maximum, value, x, y, w, h))); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_menu_add_dropdown(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *parent = nullptr, *name = nullptr, *selected = nullptr;
    py::Object* items = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
    if (!self || !self->api_.ArgParseTuple(args, "sssOsiiii:menu_add_dropdown", &screen, &parent, &name, &items, &selected, &x, &y, &w, &h)) return nullptr;
    try {
        std::vector<std::string> list;
        if (!strings_from(self->api_, items, list)) return nullptr;
        if (list.empty() || list.size() > 256) return self->fail(self->api_.ExcValueError, "items: 1 to 256 strings");
        return self->integer(menu_result(blse::menu_add_dropdown(python_owner, screen, parent, name, list, selected, x, y, w, h)));
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_menu_add_progress(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *parent = nullptr, *name = nullptr;
    float value = 0;
    int x = 0, y = 0, w = 0, h = 0;
    if (!self || !self->api_.ArgParseTuple(args, "sssfiiii:menu_add_progress", &screen, &parent, &name, &value, &x, &y, &w, &h)) return nullptr;
    try { return self->integer(menu_result(blse::menu_add_progress(python_owner, screen, parent, name, value, x, y, w, h))); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_menu_add_list(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *parent = nullptr, *name = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
    if (!self || !self->api_.ArgParseTuple(args, "sssiiii:menu_add_list", &screen, &parent, &name, &x, &y, &w, &h)) return nullptr;
    try { return self->integer(menu_result(blse::menu_add_list(python_owner, screen, parent, name, x, y, w, h))); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_menu_list_add(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *list = nullptr, *row = nullptr, *text = nullptr;
    int height = 24;
    if (!self || !self->api_.ArgParseTuple(args, "ssss|i:menu_list_add", &screen, &list, &row, &text, &height)) return nullptr;
    if (height < 8 || height > 512) return self->fail(self->api_.ExcValueError, "height: 8 to 512 pixels");
    try { return self->integer(menu_result(blse::menu_list_add(python_owner, screen, list, row, text, height))); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_menu_list_clear(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *list = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss:menu_list_clear", &screen, &list)) return nullptr;
    try { return self->integer(menu_result(blse::menu_list_clear(python_owner, screen, list))); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_menu_value(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ss:menu_value", &screen, &path)) return nullptr;
    std::string v;
    try { if (blse::menu_value(screen, path, v) != MenuResult::ok) return self->none(); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.StringFromStringAndSize(v.data(), static_cast<int>(v.size()));
}

py::Object* PythonModule::m_menu_set_value(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr;
    py::Object* value = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ssO:menu_set_value", &screen, &path, &value)) return nullptr;
    try {
        std::string v;
        if (!text_of(self->api_, value, v)) return nullptr;
        PythonMenuBridgeScope scope;
        return self->integer(menu_result(blse::menu_set_value(screen, path, v.c_str())));
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_menu_set_items(py::Object*, py::Object* args) {
    auto* self = enter();
    const char *screen = nullptr, *path = nullptr;
    py::Object* items = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ssO:menu_set_items", &screen, &path, &items)) return nullptr;
    try {
        std::vector<std::string> list;
        if (!strings_from(self->api_, items, list)) return nullptr;
        if (list.size() > 256) return self->fail(self->api_.ExcValueError, "items: up to 256 strings");
        return self->integer(menu_result(blse::menu_set_items(python_owner, screen, path, list)));
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_menu_block(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* screen = nullptr;
    int on = 1;
    if (!self || !self->api_.ArgParseTuple(args, "s|i:menu_block", &screen, &on)) return nullptr;
    if (!blockable_screen(screen)) return self->fail(self->api_.ExcValueError, "screen: a game screen's name ('inventory', 'character', 'map', 'game_menu', ...; not 'loading' or 'console')");
    return self->integer(menu_block(python_owner, screen, on != 0) ? 1 : 0);
}

py::Object* PythonModule::m_hud_in_menus(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    int on = 1;
    if (!self || !self->api_.ArgParseTuple(args, "s|i:hud_in_menus", &id, &on)) return nullptr;
    const bool ok = self->hud_ && self->hud_->set_in_menus(python_owner, id, on != 0);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_npc_senses(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:npc_senses", &npc)) return nullptr;
    NpcSenses s;
    if (!blse::npc_senses(static_cast<std::uint32_t>(npc), s)) return self->none();
    return self->api_.BuildValue("{s:d,s:d,s:d,s:d,s:i,s:i,s:i}", "sight", static_cast<double>(s.sight), "fov", static_cast<double>(s.fov),
                                 "vision", static_cast<double>(s.vision), "hearing", static_cast<double>(s.hearing),
                                 "vision_set", s.vision_set ? 1 : 0, "hearing_set", s.hearing_set ? 1 : 0, "inspection", s.inspection);
}

py::Object* PythonModule::m_set_npc_sense(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0;
    const char* what = nullptr;
    float value = 0;
    if (!self || !self->api_.ArgParseTuple(args, "isf:set_npc_sense", &npc, &what, &value)) return nullptr;
    if (_stricmp(what, "sight") && _stricmp(what, "fov") && _stricmp(what, "vision") && _stricmp(what, "hearing"))
        return self->fail(self->api_.ExcValueError, "sense: 'sight', 'fov', 'vision' or 'hearing'");
    return self->integer(blse::set_npc_sense(static_cast<std::uint32_t>(npc), what, value) ? 1 : 0);
}

py::Object* PythonModule::m_translate_text(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* text = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:translate_text", &text)) return nullptr;
    std::string out;
    try { out = ui_text(text); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.StringFromStringAndSize(out.data(), static_cast<int>(out.size()));
}
// ---------------------------------------------------------------- appearance (b0.5.47)
namespace {
bool bone_options_from(const char* text, unsigned& options) {
    if (!text) return true; // None: keep
    bool ok = true;
    options = parse_bone_options(text, ok);
    return ok;
}
const char bone_options_error[] = "options: words from 'hitboxes', 'alone', 'keep'";
const char look_options_error[] = "options: words from 'keep', 'fade'";
}

py::Object* PythonModule::m_bone_transform(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char* bone = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is:bone_transform", &entity, &bone)) return nullptr;
    BoneMod m;
    std::string options;
    try {
        if (!blse::bone_transform(static_cast<std::uint32_t>(entity), bone, m)) return self->none();
        options = bone_options_text(m.options);
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.BuildValue("(ddddddddds)", static_cast<double>(m.scale[0]), static_cast<double>(m.scale[1]), static_cast<double>(m.scale[2]),
                                 static_cast<double>(m.offset[0]), static_cast<double>(m.offset[1]), static_cast<double>(m.offset[2]),
                                 static_cast<double>(m.angles[0]), static_cast<double>(m.angles[1]), static_cast<double>(m.angles[2]), options.c_str());
}

// Sets part of a bone's modifier: what = 0 the whole (values: 9), 1 scale (1, uniform), 2 offset (3), 3 angles (3).
py::Object* PythonModule::set_bone_part(int entity, const char* bone, int what, const float* values, const char* options_text) {
    const auto put = [&](BoneMod& m) {
        if (what == 0) for (int k = 0; k < 3; ++k) { m.scale[k] = values[k]; m.offset[k] = values[3 + k]; m.angles[k] = values[6 + k]; }
        if (what == 1) for (int k = 0; k < 3; ++k) m.scale[k] = values[0];
        if (what == 2) for (int k = 0; k < 3; ++k) m.offset[k] = values[k];
        if (what == 3) for (int k = 0; k < 3; ++k) m.angles[k] = values[k];
    };
    unsigned options = 0;
    const bool new_options = options_text != nullptr;
    if (!bone_options_from(options_text, options)) return fail(api_.ExcValueError, bone_options_error);
    BoneMod check; // the given values alone, checked before the entity is looked up
    put(check);
    if (!check.valid()) return fail(api_.ExcValueError, "scale 0.05 to 8, offset -256 to 256, angles -360 to 360");
    BoneMod m;
    try {
        if (!blse::bone_transform(static_cast<std::uint32_t>(entity), bone, m)) return integer(0);
    } catch (...) { return fail(api_.ExcRuntimeError, "out of memory"); }
    put(m);
    if (new_options) m.options = options;
    try { return integer(blse::set_bone_transform(static_cast<std::uint32_t>(entity), bone, m) ? 1 : 0); }
    catch (...) { return fail(api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_set_bone_transform(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char *bone = nullptr, *options = nullptr;
    float v[9] = {};
    if (!self || !self->api_.ArgParseTuple(args, "isfffffffff|z:set_bone_transform", &entity, &bone, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
                                           &v[6], &v[7], &v[8], &options))
        return nullptr;
    return self->set_bone_part(entity, bone, 0, v, options);
}
py::Object* PythonModule::m_set_bone_scale(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char *bone = nullptr, *options = nullptr;
    float v = 1;
    if (!self || !self->api_.ArgParseTuple(args, "isf|z:set_bone_scale", &entity, &bone, &v, &options)) return nullptr;
    return self->set_bone_part(entity, bone, 1, &v, options);
}
py::Object* PythonModule::m_set_bone_offset(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char *bone = nullptr, *options = nullptr;
    float v[3] = {};
    if (!self || !self->api_.ArgParseTuple(args, "isfff|z:set_bone_offset", &entity, &bone, &v[0], &v[1], &v[2], &options)) return nullptr;
    return self->set_bone_part(entity, bone, 2, v, options);
}
py::Object* PythonModule::m_set_bone_angles(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char *bone = nullptr, *options = nullptr;
    float v[3] = {};
    if (!self || !self->api_.ArgParseTuple(args, "isfff|z:set_bone_angles", &entity, &bone, &v[0], &v[1], &v[2], &options)) return nullptr;
    return self->set_bone_part(entity, bone, 3, v, options);
}
py::Object* PythonModule::m_reset_bones(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char* bone = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "i|z:reset_bones", &entity, &bone)) return nullptr;
    try { return self->integer(blse::reset_bones(static_cast<std::uint32_t>(entity), bone) ? 1 : 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}
py::Object* PythonModule::m_modified_bones(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:modified_bones", &entity)) return nullptr;
    std::vector<std::string> names;
    try { if (!blse::modified_bones(static_cast<std::uint32_t>(entity), names)) return self->none(); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}
py::Object* PythonModule::m_flex_names(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:flex_names", &entity)) return nullptr;
    std::vector<std::string> names;
    try { if (!blse::flex_names(static_cast<std::uint32_t>(entity), names)) return self->none(); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}
py::Object* PythonModule::m_flex(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char* name = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is:flex", &entity, &name)) return nullptr;
    float v = 0;
    bool held = false;
    try { if (!blse::flex_value(static_cast<std::uint32_t>(entity), name, v, nullptr, nullptr, &held)) return self->none(); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.FloatFromDouble(v);
}
py::Object* PythonModule::m_flex_range(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char* name = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "is:flex_range", &entity, &name)) return nullptr;
    float v = 0, lo = 0, hi = 0;
    if (!blse::flex_value(static_cast<std::uint32_t>(entity), name, v, &lo, &hi)) return self->none();
    return self->api_.BuildValue("(dd)", static_cast<double>(lo), static_cast<double>(hi));
}
py::Object* PythonModule::m_set_flex(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char *name = nullptr, *options_text = "";
    float value = 0;
    if (!self || !self->api_.ArgParseTuple(args, "isf|s:set_flex", &entity, &name, &value, &options_text)) return nullptr;
    bool ok = true;
    const unsigned options = parse_flex_options(options_text, ok);
    if (!ok) return self->fail(self->api_.ExcValueError, "options: 'keep'");
    if (!std::isfinite(value)) return self->fail(self->api_.ExcValueError, "value must be a number");
    try { return self->integer(blse::set_flex(static_cast<std::uint32_t>(entity), name, value, options) ? 1 : 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}
py::Object* PythonModule::m_release_flex(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char* name = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "i|z:release_flex", &entity, &name)) return nullptr;
    try { return self->integer(blse::release_flex(static_cast<std::uint32_t>(entity), name) ? 1 : 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}
py::Object* PythonModule::m_entity_skin(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:entity_skin", &entity)) return nullptr;
    int skin = 0;
    if (!blse::entity_skin(static_cast<std::uint32_t>(entity), skin)) return self->none();
    return self->integer(skin);
}
py::Object* PythonModule::m_skin_count(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:skin_count", &entity)) return nullptr;
    int skin = 0, count = 0;
    if (!blse::entity_skin(static_cast<std::uint32_t>(entity), skin, &count)) return self->none();
    return self->integer(count);
}
py::Object* PythonModule::m_set_entity_skin(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0, skin = 0;
    const char* options_text = "";
    if (!self || !self->api_.ArgParseTuple(args, "ii|s:set_entity_skin", &entity, &skin, &options_text)) return nullptr;
    bool ok = true;
    const unsigned options = parse_look_options(options_text, ok);
    if (!ok) return self->fail(self->api_.ExcValueError, look_options_error);
    if (skin < 0 || skin > 1023) return self->fail(self->api_.ExcValueError, "skin must be 0 to 1023");
    try { return self->integer(blse::set_entity_skin(static_cast<std::uint32_t>(entity), skin, options) ? 1 : 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}
py::Object* PythonModule::m_body_groups(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:body_groups", &entity)) return nullptr;
    std::vector<BodyGroup> groups;
    try { if (!blse::body_groups(static_cast<std::uint32_t>(entity), groups)) return self->none(); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& g : groups) {
        py::Object* item = self->api_.BuildValue("(sii)", g.name.c_str(), g.count, g.value);
        if (!item || self->api_.ListAppend(list, item) != 0) { py::decref(item); py::decref(list); return nullptr; }
        py::decref(item);
    }
    return list;
}
py::Object* PythonModule::m_set_body_group(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0, value = 0;
    const char *group = nullptr, *options_text = "";
    if (!self || !self->api_.ArgParseTuple(args, "isi|s:set_body_group", &entity, &group, &value, &options_text)) return nullptr;
    bool ok = true;
    const unsigned options = parse_look_options(options_text, ok);
    if (!ok || (options & look_fade)) return self->fail(self->api_.ExcValueError, "options: 'keep'");
    try { return self->integer(blse::set_body_group(static_cast<std::uint32_t>(entity), group, value, options) ? 1 : 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}
py::Object* PythonModule::m_render_color(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:render_color", &entity)) return nullptr;
    int c[4];
    if (!blse::render_color(static_cast<std::uint32_t>(entity), c)) return self->none();
    return self->api_.BuildValue("(iiii)", c[0], c[1], c[2], c[3]);
}
py::Object* PythonModule::m_set_render_color(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0, r = 0, g = 0, b = 0, a = -1;
    const char* options_text = "";
    if (!self || !self->api_.ArgParseTuple(args, "iiii|is:set_render_color", &entity, &r, &g, &b, &a, &options_text)) return nullptr;
    bool ok = true;
    const unsigned options = parse_look_options(options_text, ok);
    if (!ok || (options & look_fade)) return self->fail(self->api_.ExcValueError, "options: 'keep'");
    for (int v : {r, g, b, a})
        if (v < -1 || v > 255) return self->fail(self->api_.ExcValueError, "colour values must be 0 to 255 (-1 keeps)");
    try { return self->integer(blse::set_render_color(static_cast<std::uint32_t>(entity), r, g, b, a, options) ? 1 : 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}
py::Object* PythonModule::m_render_mode(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:render_mode", &entity)) return nullptr;
    int c[4], mode = 0, fx = 0;
    if (!blse::render_color(static_cast<std::uint32_t>(entity), c, &mode, &fx)) return self->none();
    return self->api_.BuildValue("(ii)", mode, fx);
}
py::Object* PythonModule::m_set_render_mode(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0, mode = -1, fx = -1;
    const char* options_text = "";
    if (!self || !self->api_.ArgParseTuple(args, "ii|is:set_render_mode", &entity, &mode, &fx, &options_text)) return nullptr;
    bool ok = true;
    const unsigned options = parse_look_options(options_text, ok);
    if (!ok || (options & look_fade)) return self->fail(self->api_.ExcValueError, "options: 'keep'");
    if (mode < -1 || mode > 255 || fx < -1 || fx > 255) return self->fail(self->api_.ExcValueError, "mode and fx must be 0 to 255 (-1 keeps)");
    try { return self->integer(blse::set_render_mode(static_cast<std::uint32_t>(entity), mode, fx, options) ? 1 : 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}

py::Object* PythonModule::m_set_entity_material(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    const char *original = nullptr, *replacement = nullptr, *options_text = "";
    if (!self || !self->api_.ArgParseTuple(args, "isz|s:set_entity_material", &entity, &original, &replacement, &options_text)) return nullptr;
    bool ok = true;
    const unsigned options = parse_look_options(options_text, ok);
    if (!ok || (options & look_fade)) return self->fail(self->api_.ExcValueError, "options: 'keep'");
    try {
        if (!replacement) return self->integer(blse::remove_entity_material(static_cast<std::uint32_t>(entity), original) ? 1 : 0);
        return self->integer(blse::set_entity_material(static_cast<std::uint32_t>(entity), original, replacement, options) ? 1 : 0);
    } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}
py::Object* PythonModule::m_clear_entity_materials(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:clear_entity_materials", &entity)) return nullptr;
    try { return self->integer(blse::remove_entity_material(static_cast<std::uint32_t>(entity), nullptr) ? 1 : 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}
py::Object* PythonModule::m_model_materials(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:model_materials", &entity)) return nullptr;
    std::vector<std::string> names;
    try { if (!blse::model_materials(static_cast<std::uint32_t>(entity), names)) return self->none(); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->string_list(names);
}
py::Object* PythonModule::m_entity_materials(py::Object*, py::Object* args) {
    auto* self = enter();
    int entity = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:entity_materials", &entity)) return nullptr;
    std::vector<std::pair<std::string, std::string>> swaps;
    try { if (!blse::entity_materials(static_cast<std::uint32_t>(entity), swaps)) return self->none(); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& s : swaps) {
        py::Object* item = self->api_.BuildValue("(ss)", s.first.c_str(), s.second.c_str());
        if (!item || self->api_.ListAppend(list, item) != 0) { py::decref(item); py::decref(list); return nullptr; }
        py::decref(item);
    }
    return list;
}

// Companions.
py::Object* PythonModule::m_set_companion(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0, on = 1;
    const char* options = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "ii|z:set_companion", &npc, &on, &options)) return nullptr;
    std::string normalized;
    bool follow = false, stay = false;
    float range = 0;
    if (on && !parse_companion_options(options, normalized, follow, stay, range))
        return self->fail(self->api_.ExcValueError, "options: 'follow', 'stay', 'range=<units>'");
    try { return self->integer(blse::set_companion(static_cast<std::uint32_t>(npc), on != 0, options) ? 1 : 0); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
}
py::Object* PythonModule::m_companions(py::Object*, py::Object* args) {
    auto* self = enter();
    int all = 0;
    if (!self || !self->api_.ArgParseTuple(args, "|i:companions", &all)) return nullptr;
    std::vector<CompanionInfo> found;
    try { if (!blse::list_companions(all != 0, found)) return self->none(); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    py::Object* list = self->api_.ListNew(0);
    if (!list) return nullptr;
    for (const auto& c : found) {
        py::Object* handle = c.handle == no_entity ? self->none() : self->integer(static_cast<long>(c.handle));
        py::Object* item = handle ? self->api_.BuildValue("(Ossss)", handle, c.map.c_str(), c.classname.c_str(), c.name.c_str(), c.options.c_str()) : nullptr;
        py::decref(handle);
        if (!item || self->api_.ListAppend(list, item) != 0) { py::decref(item); py::decref(list); return nullptr; }
        py::decref(item);
    }
    return list;
}
py::Object* PythonModule::m_companion_options(py::Object*, py::Object* args) {
    auto* self = enter();
    int npc = 0;
    if (!self || !self->api_.ArgParseTuple(args, "i:companion_options", &npc)) return nullptr;
    std::string options;
    try { if (!blse::companion_options(static_cast<std::uint32_t>(npc), options)) return self->none(); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    return self->api_.StringFromString(options.c_str());
}
py::Object* PythonModule::m_block_companion_map(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* map = nullptr;
    int block = 1;
    if (!self || !self->api_.ArgParseTuple(args, "s|i:block_companion_map", &map, &block)) return nullptr;
    return self->integer(blse::block_companion_map(map, block != 0) ? 1 : 0);
}

// ---------------------------------------------------------------- HUD shapes, rotation, fonts (b0.5.49)
namespace {
// A number (int or float) as a float; false otherwise.
bool number_of(const py::Api& api, py::Object* o, float& out) {
    if (o && o->type == api.FloatType) { out = static_cast<float>(api.FloatAsDouble(o)); return true; }
    if (o && o->type == api.IntType) { out = static_cast<float>(api.IntAsLong(o)); return true; }
    return false;
}
// A list or tuple of (x, y) pairs as x, y floats; false (TypeError set) otherwise.
bool points_from(const py::Api& api, py::Object* o, std::vector<float>& out) {
    const bool list = o && o->type == api.ListType, tuple = o && o->type == api.TupleType;
    const char* error = "points must be a list of (x, y) pairs";
    if (!list && !tuple) { api.ErrSetString(*api.ExcTypeError, error); return false; }
    const int n = list ? api.ListSize(o) : api.TupleSize(o);
    if (n > max_shape_points) { api.ErrSetString(*api.ExcValueError, "too many points (128 at most)"); return false; }
    for (int i = 0; i < n; ++i) {
        py::Object* item = list ? api.ListGetItem(o, i) : api.TupleGetItem(o, i);
        const bool il = item && item->type == api.ListType, it = item && item->type == api.TupleType;
        float x = 0, y = 0;
        if ((!il && !it) || (il ? api.ListSize(item) : api.TupleSize(item)) != 2 ||
            !number_of(api, il ? api.ListGetItem(item, 0) : api.TupleGetItem(item, 0), x) ||
            !number_of(api, il ? api.ListGetItem(item, 1) : api.TupleGetItem(item, 1), y)) {
            api.ErrSetString(*api.ExcTypeError, error);
            return false;
        }
        out.push_back(x);
        out.push_back(y);
    }
    return true;
}
}

py::Object* PythonModule::m_hud_line(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    const char* color_text = "#FFFFFF";
    int width = 1;
    if (!self || !self->api_.ArgParseTuple(args, "sffff|si:hud_line", &id, &x0, &y0, &x1, &y1, &color_text, &width)) return nullptr;
    if (!self->hud_) return self->fail(self->api_.ExcRuntimeError, "the HUD overlay is not available");
    std::uint32_t color = 0;
    if (!parse_color(color_text, color)) return self->fail(self->api_.ExcValueError, "color must be '#RRGGBB' or '#RRGGBBAA'");
    HudSet r;
    try { r = self->hud_->set_line(python_owner, id, x0, y0, x1, y1, color, width); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (r == HudSet::invalid) return self->fail(self->api_.ExcValueError, "invalid line (id 1-63 characters, points -1..2, width 1..32)");
    if (r == HudSet::ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->hud_result(r);
}

py::Object* PythonModule::hud_shape(py::Object* args, bool strip) {
    const char* id = nullptr;
    py::Object* points = nullptr;
    const char* color_text = "#FFFFFF";
    const char* border_text = nullptr;
    if (!api_.ArgParseTuple(args, strip ? "sO|sz:hud_strip" : "sO|sz:hud_polygon", &id, &points, &color_text, &border_text)) return nullptr;
    if (!hud_) return fail(api_.ExcRuntimeError, "the HUD overlay is not available");
    std::uint32_t color = 0, border = 0;
    if (!parse_color(color_text, color) || (border_text && *border_text && !parse_color(border_text, border)))
        return fail(api_.ExcValueError, "colors must be '#RRGGBB' or '#RRGGBBAA'");
    HudSet r;
    try {
        std::vector<float> xy;
        if (!points_from(api_, points, xy)) return nullptr;
        r = hud_->set_polygon(python_owner, id, xy.data(), static_cast<int>(xy.size() / 2), color, border, strip);
    } catch (...) { return fail(api_.ExcRuntimeError, "out of memory"); }
    if (r == HudSet::invalid)
        return fail(api_.ExcValueError, strip ? "invalid strip (id 1-63 characters, an even number of points 4..128, each -1..2)"
                                              : "invalid polygon (id 1-63 characters, 3..128 points, each -1..2)");
    if (r == HudSet::ok) hud_bridge_sync_element(*hud_, python_owner, id, false);
    return hud_result(r);
}

py::Object* PythonModule::m_hud_polygon(py::Object*, py::Object* args) {
    auto* self = enter();
    return self ? self->hud_shape(args, false) : nullptr;
}

py::Object* PythonModule::m_hud_strip(py::Object*, py::Object* args) {
    auto* self = enter();
    return self ? self->hud_shape(args, true) : nullptr;
}

py::Object* PythonModule::m_hud_rotate(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    float degrees = 0;
    if (!self || !self->api_.ArgParseTuple(args, "sf:hud_rotate", &id, &degrees)) return nullptr;
    const bool ok = self->hud_ && self->hud_->set_rotation(python_owner, id, degrees);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_font(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    const char* face = nullptr;
    int weight = 400;
    const char* options = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sz|iz:hud_font", &id, &face, &weight, &options)) return nullptr;
    int flags = 0;
    if (!parse_font_options(options, flags)) return self->fail(self->api_.ExcValueError, "options: 'italic', 'underline', 'strikeout'");
    if ((face && *face && !valid_font_face(face)) || weight < 100 || weight > 900)
        return self->fail(self->api_.ExcValueError, "face up to 63 characters (no quotes or slashes), weight 100..900");
    bool ok = false;
    try { ok = self->hud_ && self->hud_->set_font(python_owner, id, face, weight, flags); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_circle(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    float cx = 0, cy = 0, radius = 0;
    const char* color_text = "#FFFFFF";
    const char* border_text = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "sfff|sz:hud_circle", &id, &cx, &cy, &radius, &color_text, &border_text)) return nullptr;
    if (!self->hud_) return self->fail(self->api_.ExcRuntimeError, "the HUD overlay is not available");
    std::uint32_t color = 0, border = 0;
    if (!parse_color(color_text, color) || (border_text && *border_text && !parse_color(border_text, border)))
        return self->fail(self->api_.ExcValueError, "colors must be '#RRGGBB' or '#RRGGBBAA'");
    HudSet r;
    try { r = self->hud_->set_circle(python_owner, id, cx, cy, radius, color, border); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (r == HudSet::invalid) return self->fail(self->api_.ExcValueError, "invalid circle (id 1-63 characters, cx/cy -1..2, radius 0..2)");
    if (r == HudSet::ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->hud_result(r);
}

py::Object* PythonModule::m_hud_ring(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    float cx = 0, cy = 0, radius = 0, inner_radius = 0;
    const char* color_text = "#FFFFFF";
    const char* border_text = nullptr;
    float start_angle = 0.0f, end_angle = 360.0f;
    if (!self || !self->api_.ArgParseTuple(args, "sffff|szff:hud_ring", &id, &cx, &cy, &radius, &inner_radius, &color_text, &border_text,
                                           &start_angle, &end_angle))
        return nullptr;
    if (!self->hud_) return self->fail(self->api_.ExcRuntimeError, "the HUD overlay is not available");
    std::uint32_t color = 0, border = 0;
    if (!parse_color(color_text, color) || (border_text && *border_text && !parse_color(border_text, border)))
        return self->fail(self->api_.ExcValueError, "colors must be '#RRGGBB' or '#RRGGBBAA'");
    HudSet r;
    try { r = self->hud_->set_ring(python_owner, id, cx, cy, radius, inner_radius, color, border, start_angle, end_angle); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (r == HudSet::invalid)
        return self->fail(self->api_.ExcValueError, "invalid ring (id 1-63 characters, cx/cy -1..2, 0 < inner_radius < radius <= 2, finite angles)");
    if (r == HudSet::ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->hud_result(r);
}
// ---------------------------------------------------------------- interface building blocks (0.8)
py::Object* PythonModule::m_hud_z(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    int z = 0;
    if (!self || !self->api_.ArgParseTuple(args, "si:hud_z", &id, &z)) return nullptr;
    if (z < min_hud_z || z > max_hud_z) return self->fail(self->api_.ExcValueError, "z must be -10000..10000");
    const bool ok = self->hud_ && self->hud_->set_z(python_owner, id, z);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_clip(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    const float missing = NAN;
    float x = missing, y = missing, w = missing, h = missing;
    if (!self || !self->api_.ArgParseTuple(args, "s|ffff:hud_clip", &id, &x, &y, &w, &h)) return nullptr;
    if (!self->hud_) return self->integer(0);
    if (std::isnan(x) && std::isnan(y) && std::isnan(w) && std::isnan(h)) {
        const bool ok = self->hud_->clear_clip(python_owner, id);
        if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
        return self->integer(ok ? 1 : 0);
    }
    if (!(x >= -1.0f && x <= 2.0f) || !(y >= -1.0f && y <= 2.0f) || !(w > 0.0f && w <= 3.0f) || !(h > 0.0f && h <= 3.0f))
        return self->fail(self->api_.ExcValueError, "clip rectangle: x, y -1..2, w, h more than 0 and at most 3");
    const bool ok = self->hud_->set_clip(python_owner, id, x, y, w, h);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_text_arc(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    float radius = 0, angle = 0, spacing = 0;
    int inside = 0;
    if (!self || !self->api_.ArgParseTuple(args, "sf|ffi:hud_text_arc", &id, &radius, &angle, &spacing, &inside)) return nullptr;
    if (!(radius >= 0.0f && radius <= 2.0f)) return self->fail(self->api_.ExcValueError, "radius must be 0..2 (a fraction of screen height)");
    if (!(spacing >= -0.5f && spacing <= 4.0f)) return self->fail(self->api_.ExcValueError, "spacing must be -0.5..4 (a part of the letter size)");
    if (!(angle > -1e6f && angle < 1e6f)) return self->fail(self->api_.ExcValueError, "angle must be a number of degrees");
    const bool ok = self->hud_ && self->hud_->set_text_arc(python_owner, id, radius, angle, spacing, inside != 0);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_corner_radius(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    float radius = 0;
    if (!self || !self->api_.ArgParseTuple(args, "sf:hud_corner_radius", &id, &radius)) return nullptr;
    if (!(radius >= 0.0f && radius <= 0.5f)) return self->fail(self->api_.ExcValueError, "radius must be 0..0.5 (a fraction of screen height)");
    const bool ok = self->hud_ && self->hud_->set_corner_radius(python_owner, id, radius);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_gradient(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    const char* color_text = nullptr;
    const char* direction = "vertical";
    if (!self || !self->api_.ArgParseTuple(args, "sz|s:hud_gradient", &id, &color_text, &direction)) return nullptr;
    HudGradient g = HudGradient::none;
    std::uint32_t color2 = 0;
    if (color_text && *color_text) {
        if (!parse_color(color_text, color2)) return self->fail(self->api_.ExcValueError, "color2 must be '#RRGGBB' or '#RRGGBBAA'");
        if (!parse_gradient(direction, g) || g == HudGradient::none) return self->fail(self->api_.ExcValueError, "direction must be 'vertical' or 'horizontal'");
    }
    const bool ok = self->hud_ && self->hud_->set_gradient(python_owner, id, g, color2);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_wrap(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    float max_width = 0, line_spacing = 1.0f;
    if (!self || !self->api_.ArgParseTuple(args, "sf|f:hud_wrap", &id, &max_width, &line_spacing)) return nullptr;
    if (!(max_width >= 0.0f && max_width <= 1.0f) || !(line_spacing >= 0.5f && line_spacing <= 4.0f))
        return self->fail(self->api_.ExcValueError, "max_width must be 0..1 and line_spacing 0.5..4");
    const bool ok = self->hud_ && self->hud_->set_wrap(python_owner, id, max_width, line_spacing);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_measure_text(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* text = nullptr;
    int size = 24, weight = 0;
    const char* face = nullptr;
    const char* options = nullptr;
    float max_width = 0, line_spacing = 1.0f;
    if (!self || !self->api_.ArgParseTuple(args, "s|izizff:hud_measure_text", &text, &size, &face, &weight, &options, &max_width, &line_spacing))
        return nullptr;
    int flags = 0;
    if (!parse_font_options(options, flags)) return self->fail(self->api_.ExcValueError, "options: 'italic', 'underline', 'strikeout'");
    if (size < 8 || size > 96 || (face && *face && !valid_font_face(face)) || weight < 0 || weight > 900 || (weight > 0 && weight < 100) ||
        !(max_width >= 0.0f && max_width <= 1.0f) || !(line_spacing >= 0.5f && line_spacing <= 4.0f))
        return self->fail(self->api_.ExcValueError, "size 8..96, face up to 63 characters, weight 0 or 100..900, max_width 0..1, line_spacing 0.5..4");
    int sw = 0, sh = 0;
    if (!self->hud_ || !self->hud_->screen_size(sw, sh)) return self->none();
    int w = 0, h = 0;
    bool ok = false;
    try { ok = hud_measure_text(text, size, face, weight, flags, static_cast<int>(max_width * sw), line_spacing, w, h); }
    catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (!ok) return self->fail(self->api_.ExcValueError, "the text could not be measured (text up to 4095 bytes)");
    return self->api_.BuildValue("(dd)", static_cast<double>(w) / sw, static_cast<double>(h) / sh);
}

py::Object* PythonModule::m_hud_sprite(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    const char* path = nullptr;
    float x = 0, y = 0, w = 0, h = 0;
    const char* color_text = "#FFFFFF";
    if (!self || !self->api_.ArgParseTuple(args, "ssffff|s:hud_sprite", &id, &path, &x, &y, &w, &h, &color_text)) return nullptr;
    if (!self->hud_) return self->fail(self->api_.ExcRuntimeError, "the HUD overlay is not available");
    std::uint32_t color = 0;
    if (!parse_color(color_text, color)) return self->fail(self->api_.ExcValueError, "color must be '#RRGGBB' or '#RRGGBBAA'");
    HudSet r;
    try { r = self->hud_->set_sprite(python_owner, id, path, x, y, w, h, color); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (r == HudSet::invalid)
        return self->fail(self->api_.ExcValueError, "invalid sprite (id 1-63 characters; path relative, up to 259 characters, .png .bmp .jpg .jpeg .gif .tif .tiff or .tga; x, y, w, h 0..1)");
    if (r == HudSet::ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->hud_result(r);
}

py::Object* PythonModule::m_hud_sprite_uv(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* id = nullptr;
    float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
    if (!self || !self->api_.ArgParseTuple(args, "sffff:hud_sprite_uv", &id, &u0, &v0, &u1, &v1)) return nullptr;
    for (const float v : {u0, v0, u1, v1})
        if (!(v >= -4.0f && v <= 4.0f)) return self->fail(self->api_.ExcValueError, "u and v must be -4..4");
    const bool ok = self->hud_ && self->hud_->set_sprite_uv(python_owner, id, u0, v0, u1, v1);
    if (ok) hud_bridge_sync_element(*self->hud_, python_owner, id, false);
    return self->integer(ok ? 1 : 0);
}

py::Object* PythonModule::m_hud_image_size(py::Object*, py::Object* args) {
    auto* self = enter();
    const char* path = nullptr;
    if (!self || !self->api_.ArgParseTuple(args, "s:hud_image_size", &path)) return nullptr;
    int w = 0, h = 0;
    bool ok = false;
    try { ok = hud_image_file_size(path, w, h); } catch (...) { return self->fail(self->api_.ExcRuntimeError, "out of memory"); }
    if (!ok) return self->none();
    return self->api_.BuildValue("(ii)", w, h);
}

py::Object* PythonModule::m_hud_cursor_pos(py::Object*, py::Object* args) {
    auto* self = enter();
    if (!self || !self->api_.ArgParseTuple(args, ":hud_cursor_pos")) return nullptr;
    float x = 0, y = 0;
    if (!cursor_position(x, y)) return self->none();
    return self->api_.BuildValue("(dd)", static_cast<double>(x), static_cast<double>(y));
}
}
