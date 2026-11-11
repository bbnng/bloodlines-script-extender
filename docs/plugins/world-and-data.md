# The world, saved data and settings

## Save-game data

`blse.before_save` (b0.5.9) is published right before the game writes a save (also autosaves and level transitions). Data written with `save_set` in its handler is in that save.

`save_set`/`save_get` keep small values (up to 1 MiB each) with the save game. BLSE stores them in the game's own script globals (`G.blse_data`), which the game writes into every save, replaces on load, keeps across level transitions and clears on a new game. So:

- Write a value whenever it changes, or in a `blse.before_save` handler.
- Read your values in `blse.game_loaded` (sent on the first frame after a save has been restored), not in `blse.level_init`.
- Keys follow the topic rules, up to 117 bytes (each key is one line in the save, and the game must still read it when BLSE is removed; quotes, backslashes and bytes outside printable ASCII count as 2 to 4); prefix them with your mod name. `blse.` keys are reserved.
- Both functions return 0 before the game's scripts exist (during plugin load, before the main menu).
- Since b0.5.25, `save_set_versioned(context, key, version, data, size)` and `save_get_versioned(context, key, buffer, capacity, size, &version)` store a format version with the record: write your current version, and on load convert older data. Values written with `save_set` read as version 0. Keys up to 108 bytes.
- `BLSE_MSG_NEW_GAME` (`blse.new_game`, b0.5.25) is published at the first level of a new game, before `blse.level_init` reaches you: clear your in-memory state. Payload: the map name.

```c
static void BLSE_CALL on_loaded(const char* topic, const void* map, size_t size, void* user) {
    int kills = 0; size_t n = 0;
    if (host_save_get(host_context, "mymod.kills", &kills, sizeof(kills), &n) && n == sizeof(kills)) { /* use kills */ }
}
/* whenever it changes: */ host_save_set(host_context, "mymod.kills", &kills, sizeof(kills));
```

## Settings files

`ini_get(context, mod, section, key, buffer, capacity, &size)` copies a value from `Bin\loader\blse\config\<mod>.ini` (like `key_binding`; 0 if the file or key is missing); `ini_set(context, mod, section, key, value)` writes it (NULL removes the key) and keeps the rest of the file. Format and rules as in [the Python reference](../python/data.md#settings-files). The example plugin `examples/sprint_plugin.cpp` reads its settings this way.

## World, inventories, controls and screens

`spawn_entity(context, classname, origin, yaw, pairs, pair_count)` (`pairs`: key, value, key, value, ...) returns the handle or `BLSE_NO_ENTITY`; `teleport_entity(context, entity, origin, angles)` (NULL keeps each); `give_item`, `remove_item(..., count)`, `item_count`, `equip_item`, `drop_item`, `move_item(context, from, to, classname)`. Controls: `menu_add_checkbox`, `menu_add_slider`, `menu_add_dropdown(..., items, item_count, selected, ...)`, `menu_add_progress`, `menu_add_list`, `menu_list_add`, `menu_list_clear`, `menu_value(context, screen, path, buffer, capacity, &size)`, `menu_set_value`, `menu_set_items`; `menu_block(context, screen, blocked)`; `hud_in_menus(context, id, on)`. Messages `BLSE_MSG_MENU_CHANGED` and `BLSE_MSG_MENU_BLOCKED`. Main thread. Behaviour as in [the Python reference](../python/world.md#spawning-teleporting-and-inventories) and [controls](../python/screens.md#controls-lists-and-blocked-screens).

## NPC AI

`fire_input(context, entity, input, value, activator)`; `set_relationship(context, npc, target, disposition, priority)` with `BLSE_DISPOSITION_HATE`/`FEAR`/`LIKE`/`NEUTRAL`, `relationship(context, npc, target, &disposition, &priority)`; `set_enemy(context, npc, target)` (`BLSE_NO_ENTITY` clears and calms), `npc_enemy(context, npc)`; `start_schedule(context, npc, name)`, `npc_schedule(context, npc, buffer, capacity, &size)`, `npc_state(context, npc)` (`BLSE_NPC_STATE_*`, -1 if not an NPC); `move_npc(context, npc, goal, position, run)` (`goal` `BLSE_NO_ENTITY`: to `position`); `follow_npc(context, npc, leader)`, `npc_leader(context, npc)`; `npc_senses(context, npc, values)` (sight, field of view in degrees, vision and hearing multipliers, stealth level), `set_npc_sense(context, npc, sense, value)`; (b0.5.48) why an NPC does not fire: `npc_conditions(context, npc, ids, capacity, &count)` (the AI condition ids set now: 64 no ammunition, 79 can fire its ranged weapon, 95/96 too close/too far, 97 not facing its enemy, 99 a character it does not hate is in the line of fire, 71 lost its enemy) and `npc_weapon(context, npc, classname, capacity, &size, &clip)` (the weapon in its hands and the rounds in its clip). Messages `BLSE_MSG_NPC_SCHEDULE` and `BLSE_MSG_NPC_STATE`. Main thread. Behaviour as in [the Python reference](../python/npc-ai.md).

## Animation

(b0.5.49; check `BLSE_HOST_HAS(host, activity_name)`.) `list_sequences(context, entity, buffer, capacity, &size)` copies `index	name	activity	loops	seconds
` per sequence; `lookup_sequence(context, entity, name)` returns the number or -1 (a decimal number names a sequence by its number); `play_animation(context, entity, sequence, rate, flags)` with `BLSE_ANIM_LOOP` and `BLSE_ANIM_STILL`; `stop_animation(context, entity)`; `animation_state(context, entity, &state)` fills a `BLSE_Animation` (set `struct_size` first); `set_animation_rule(context, who, activity, sequences)` (NULL sequences remove it; a plugin's rules end when it declines to load or is disabled after a crash); `activity_id(context, name)`, `activity_name(context, number, buffer, capacity, &size)`.

`add_animation_filter(context, filter, user)`: `int filter(void *user, uint32_t entity, int activity, int translated, int sequence)` is called on the main thread inside the NPC's think each time its AI picks a sequence for an activity (after the rules), with the activity asked for, the one after the game's weapon translation and the sequence chosen so far; it returns the sequence to use (an invalid number keeps the choice). Keep it fast and do not start animations, spawn or remove entities in it. A crash in it disables the plugin as usual (its DLL stays loaded).

Messages `BLSE_MSG_ANIM_STARTED`, `BLSE_MSG_ANIM_ENDED`, `BLSE_MSG_ANIM_CHOSEN` (delivered at once, inside the game's own code: the same restrictions). Behaviour as in [the Python reference](../python/animation.md).

New animations for models (b0.5.49; check `BLSE_HOST_HAS(host, model_animations)`): `add_model_animations(context, target_mdl, anim_mdl, flags)` adds an animation-only `.mdl` to a model (or, for a shared animation model such as `models/character/shared/male/npc_allsequences.mdl`, to every model including it directly) when the engine next loads it; `flags` `BLSE_ANIMS_REPLACE` also hides the originals with the same names (renamed `<name>@orig`). Returns 1, 0 for invalid paths, -1 if not available on this game build. Call it from `BLSE_PluginLoad` (before models load); a plugin's registrations end when it declines to load or is disabled after a crash (models already loaded keep them until their next load). `model_animations(context, filter, buffer, capacity, &size)` copies `registered<TAB>target<TAB>file<TAB>add|replace<TAB>who` lines, then `model<TAB>file` per file added to a loaded model and `model<TAB>-name` per hidden sequence. Behaviour, targets and the `blse/animations.txt` data file as in [the Python reference](../python/animation.md#new-animations-for-models).

New items and weapons (b0.5.49; check `BLSE_HOST_HAS(host, item_classes)`): `add_item_class(context, classname, template_class)` makes `classname` (`item_<name>`) an item class the game can create everywhere it creates items, as `template_class`'s C++ class (its behavior) with its own data from `vdata/items/<classname>.txt`, which the mod ships. Returns 1, 0 if refused (the reason goes to the plugin's log), -1 if not available on this game build. Register in `BLSE_PluginLoad`, before levels and saves load: a save holding the item needs the class. A plugin's classes end when it declines to load; they stay when it is disabled after a crash (they run no plugin code, and a save holding its items would crash the game on load without them). `item_classes(context, buffer, capacity, &size)` copies `classname<TAB>template<TAB>who<TAB>created` lines. Templates, files and limits as in [the Python reference](../python/items.md#new-items-and-weapons). New behavior for a mod's weapon (a new projectile, a fire mode) is the plugin's own hook on the template's functions (`hook_function`), checking the entity's classname; `blse.attack`, `damage` and `hit` events already name the new class.

## The shared database

`db_get(context, path, buffer, capacity, &size)` copies a value of the database shared with Python mods (`blse.db_get`) as JSON text; `db_set(context, path, json)` sets one from JSON text (NULL removes it). Main thread. Entity values set from Python as lists or dicts come to `entity_data_get` as JSON text.

## Values on entities, finding entities, JSON files

- `entity_data_set(context, entity, key, value)` (text; NULL removes), `entity_data_get(context, entity, key, buffer, capacity, &size)`, `entity_data_keys(...)` (each followed by `\n`) and `entity_data_find(context, key, handles, capacity, &count)`: the values Python mods see with `blse.entity_get` (numbers set from Python come as digits). Main thread.
- `entity_position(context, entity, origin)` and `find_entities(context, center, radius, classname, flags, handles, capacity, &count)`, nearest first; flags `BLSE_FIND_CHARACTERS | BLSE_FIND_ALIVE | BLSE_FIND_NO_PLAYER`. Main thread.
- `json_get(context, file, path, buffer, capacity, &size)` copies a value as JSON text; `json_set(context, file, path, json)` sets one from JSON text (NULL removes it). Any thread.

Behaviour as in [the Python reference](../python/data.md#values-on-entities).

## Models, translated strings, frame rate

- `bone_names(context, entity, buffer, capacity, &size)`: the bone names, each followed by `\n` (like `list_plugins`); `bone_position(context, entity, bone, origin, angles)`.
- `model_scale(context, entity, &scale, &parts)` and `set_model_scale(context, entity, scale, parts)`: the scale (0.05-8) and the parts scaled with it, `BLSE_SCALE_VIEW | BLSE_SCALE_HITBOXES | BLSE_SCALE_COLLISION` (0: the picture only), and how long (b0.5.39): `BLSE_SCALE_KEEP` (applied again after loads and level changes); without it: until the level ends.
- `translate(context, mod, key, buffer, capacity, &size)` and `translation_language(context, buffer, capacity, &size)`.
- `frame_stats(context, &stats)` with `stats.struct_size = sizeof(BLSE_FrameStats)`.

Entities are indexes (below 8192) or handles. Models: main thread while a level runs; translations and frame figures: any thread. Behaviour and limits as in [the Python reference](../python/appearance.md#models-bones-and-scale).

## Appearance

b0.5.47; behaviour and limits as in [the Python reference](../python/appearance.md#appearance-bones-faces-skins-colour-materials). Main thread while a level runs; each returns 1 or 0.

- Bones: `bone_transform(context, entity, bone, &t)` and `set_bone_transform(context, entity, bone, &t)` with a `BLSE_BoneTransform` (`scale[3]`, `offset[3]`, `angles[3]`, `flags`: `BLSE_BONE_HITBOXES | BLSE_BONE_ALONE | BLSE_BONE_KEEP`); an identity transform removes the modifier. `reset_bones(context, entity, bone)` (NULL: all); `modified_bones(context, entity, buffer, capacity, &size)`.
- Faces: `flex_names(...)` (`\n` after each), `flex_value(context, entity, name, &value, &minimum, &maximum, &held)`, `set_flex(context, entity, name, value, flags)` (`BLSE_FLEX_KEEP`), `release_flex(context, entity, name)` (NULL: all).
- Skins, body groups, colour: `entity_skin(context, entity, &skin, &count)`, `set_entity_skin(context, entity, skin, flags)` (`BLSE_LOOK_FADE | BLSE_LOOK_KEEP`), `body_groups(...)` (`"name\tcount\tvalue\n"` per group), `set_body_group(context, entity, group, value, flags)`, `render_color(context, entity, rgba, &mode, &fx)`, `set_render_color(context, entity, r, g, b, a, flags)` and `set_render_mode(context, entity, mode, fx, flags)` (-1 keeps a value).
- Materials: `set_entity_material(context, entity, original, replacement, flags)` (`""` hides, NULL removes; both NULL: all of the entity's), `model_materials(...)` and `entity_materials(...)` (`"original\treplacement\n"`).

## Camera and sounds

- `camera_get(context, &third_person, &fov)`: 1 or 0 (-1 if unknown) and the field of view in degrees (0 is the game's default, -1 outside a level).
- `camera_set(context, third_person, fov)`: switches first/third person through the game's toggle and sets the field of view (0 restores the default); -1 keeps either. 1 if everything asked was done.
- `play_sound(context, file, volume, pitch)` and `stop_sound(context, file)`: a sound below `sound/`, heard by the player without position.
- `play_ui_sound(context, file, volume, pitch)` (b0.5.49): an interface sound, played the way the game's main menu plays its own (also with no level loaded). Button sounds: see [Interface](interface.md#menus-and-screens).
- b0.5.31: `camera_view(context, origin, angles)` (float[3] each); b0.5.32: `camera_override(context, origin, angles)` (either may be NULL to keep the game's; both NULL: the game's view again; it also ends with the level and when the plugin is disabled or unloaded); `play_sound_at(context, file, origin, volume, pitch, attenuation)`, `play_sound_on(context, file, entity, volume, pitch, attenuation)` (an entity handle or index), `stop_sound_on(context, file, entity)`; `sound_length(context, file, &seconds)`.

See [the Python reference](../python/world.md#camera).

## Mod folders and file filters

(b0.5.48) Behaviour and limits as in [the Python reference](../python/mod-folders.md). Main thread; each returns 1 or 0.

- `provide_file(context, path, data, size)`: the game reads these bytes as the game file `path` (`"vdata/items/x.txt"`) from now on, over the game's and the mods' files (merge files still apply); `data` NULL removes it.
- `add_file_filter(context, path, filter, user)`: `filter(user, path, data, size, set, set_context)` is called when a game file matching `path` (`*` and `?` allowed) is built, on the main thread (a matching file the game first opens on another thread is built without filters; logged). Keep `path` narrow: each matching file is copied into `blse/cache/files`. To change the file it calls `set(set_context, new_data, new_size)` before returning; not calling it keeps the file as it is.
- `add_map_filter(context, filter, user)`: the same for a map's entity text, called with the map's name when the server parses it (a new game, the `map` command, a map's first visit; not a loaded save or a revisited map).
- `list_mods(context, buffer, capacity, &size)`: `"name\tfolder\n"` for each enabled mod folder, in load order (the last one wins).
- `mod_file_owner(context, path, buffer, capacity, &size)`: the mod providing a game file, `"(merged)"` or `"(provided)"`; 0 if none.
- (b0.5.48) `mod_info(ctx, folder, buffer, capacity, size)`: one mod folder, loaded or not, as `key\tvalue` lines: `folder`, `name`, `version`, `author`, `description`, `requires`, `requires_blse` (its `mod.ini`), `position` (0 if not loaded), `loaded`, `reason`. Conflicts follow one rule: the mod later in `loadorder.txt` wins ([the Python page](../python/mod-folders.md)).

Filters run inside BLSE's crash guard like dialogue filters: a filter that crashes disables its plugin. The game keeps many files after reading them once, so register filters in `BLSE_PluginLoad`.

```c
static void BLSE_CALL add_sound_entry(void *user, const char *path, const char *data, size_t size, BLSE_SetBytesFn set, void *set_context) {
    /* e.g. append a line to a sound script */
    static const char extra[] = "\r\n\"my.sound\" { \"wave\" \"my_mod/hit.wav\" }\r\n";
    char *out = (char *)malloc(size + sizeof(extra));
    if (!out) return;
    memcpy(out, data, size);
    memcpy(out + size, extra, sizeof(extra) - 1);
    set(set_context, out, size + sizeof(extra) - 1); /* BLSE copies the bytes */
    free(out);
}
/* in BLSE_PluginLoad: */
if (BLSE_HOST_HAS(host, add_file_filter)) host->add_file_filter(host->context, "scripts/game_sounds_*.txt", add_sound_entry, NULL);
```
## Companions

Behaviour as in [the Python reference](../python/companions.md). Main thread while a level runs; 1 or 0.

- `set_companion(context, npc, on, options)`: `on` 1 makes the NPC a companion (it goes with the player through level changes, with its whole state), 0 ends it. `options`: NULL or words: `"follow"`, `"stay"`, `"range=<units>"`. Kept in the save.
- `list_companions(context, all_maps, buffer, capacity, &size)`: `"handle\tmap\tclass\tname\toptions\n"` per companion of this level; `all_maps` 1 adds those left on other maps (empty handle).
- `block_companion_map(context, map, block)`: no companion goes to that map while blocked; not saved.
- Events: `BLSE_MSG_COMPANION` (`what, handle, class, name, map`; `what` is `arrived`, `stayed` or `lost`) and `BLSE_MSG_HIT` (every hit with the victim's and attacker's handles).
