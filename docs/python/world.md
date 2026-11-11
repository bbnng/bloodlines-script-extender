# The world: entities, console variables, camera and sound

NPCs' behaviour is on its own page, [NPC AI](npc-ai.md); how characters look, in [Models and appearance](appearance.md).

## Spawning, teleporting and inventories

| Function | |
|---|---|
| `blse.spawn_entity(classname, x, y, z[, yaw[, keyvalues]])` | Creates an entity as the map does: an NPC (`'npc_VPedestrian'`), an item lying in the world (`'item_g_bloodpack'`), a prop. `keyvalues`: the map's keys as a dict (`{'model': 'models/character/npc/common/citizen/male/male_citizen_1.mdl', 'targetname': 'guard_1'}`; unknown keys are ignored, as in maps). The new entity's handle, or `None` (the reason is logged) |
| `blse.teleport_entity(entity, x, y, z[, yaw])` | Puts an entity (an NPC, the player, a prop) somewhere at once, optionally turned |
| `blse.set_keyvalue(entity, key, value)` | (b0.5.48) Sets one of the entity's keyvalues as the map does: `'targetname'` renames it (scripts find it by its new name), `'dialogname'` gives an NPC another conversation (a .dlg file or a [mod's conversation](dialogue.md)). Keys an entity reads only when it spawns (its model, most settings) change nothing afterwards. 1 or 0 |
| `blse.give_item(owner, classname)` | Gives an item to the player, an NPC or a container (the player's goes through the game's `GiveItem`). One the owner has already: a stack (blood packs, ammunition) grows by one; a second unstackable one is refused (0), as the game allows one of each |
| `blse.remove_item(owner, classname[, count])` | Removes items (one of a stack at a time, as the game does); how many were removed |
| `blse.item_count(owner, classname)` | How many the owner has (stacks counted), `None` if it has no inventory |
| `blse.equip_item(owner, classname)` | The character takes the item in its hands |
| `blse.drop_item(owner, classname)` | Drops one into the world, as the inventory screen does; 0 for items that may not be dropped |
| `blse.move_item(from, to, classname)` | Moves the item (a whole stack) between inventories: the player, NPCs, containers. The same item goes, with its ammunition. Not the item in the character's hands (switch away first) |

`owner` and `entity` are indexes or handles (1 is the player). Spawned entities are saved with the game like the map's own. A shop of a mod's own: the price from `blse.item_info`, the player's money from the game's `pc.money` / `pc.MoneyAdd`, then `give_item` or `remove_item`. While a level runs.

## Console variables

| Function | |
|---|---|
| `blse.get_cvar(name)` | The value as text, or `None` if there is no such variable (`get_cvar('r_drawviewmodel')` -> `'1'`) |
| `blse.set_cvar(name, value)` | Sets it as the console would (`value` is text: `str(5)`); 1, or 0 if there is no such variable |

| `blse.cvars([commands])` | (b0.5.35) The names of all console variables (with `commands=1`, the commands' too), in the engine's order |
| `blse.cvar_changed` (event) | (b0.5.35) `name, old, new = data.split('\0')`: a variable changed, from the console, the options screen, a config file, the game itself or a mod. Values are compared twice a second while anyone listens. Loading a level changes many (`host_map`, `sv_skyname`, the `sk_*` ammunition values, `dsp_*` sound settings): filter by name |
| `blse.read_file(path)` | (b0.5.35) A file's contents as a string (at most 4 MB), or `None`; found the way the game finds its files: the mod's folder, the game's, then the `.vpk` packs. The game's settings are in `'cfg/config.cfg'` (key bindings and variables, as the game wrote them) |
| `blse.find_files(wildcard)` | (b0.5.35) The names (not paths) matching a wildcard, each once: `find_files('vdata/items/*.txt')`; `None` if unavailable |

## Finding entities

`blse.find_entities(x, y, z, radius[, classname[, flags[, limit]]])` -> a list of `(handle, classname, name, distance)`, nearest first (64 at most by default, `limit` up to 512). `classname`: `''` any, `'npc_*'` a prefix, or one class (case is ignored). `flags`: words from `'characters'` (the player and NPCs), `'alive'` (characters that are not dead) and `'noplayer'`. `blse.entity_position(entity)` -> `(x, y, z)`.

```python
x, y, z = blse.entity_position(1)
for handle, cls, name, distance in blse.find_entities(x, y, z, 400, 'npc_*', 'alive noplayer'):
    ...
```

`blse.entity_box(entity)` -> `(min_x, min_y, min_z, max_x, max_y, max_z)`: the entity's collision box around its origin.

## Frame rate

`blse.frame_stats()` -> `(fps, last_ms, average_ms, worst_ms, frames)` over the last second, or `None` before two frames were drawn. Measured at the end of every frame the game draws, so menus, the console and paused frames count too. The game's limit is the `fps_max` setting (`get_cvar('fps_max')`).

## Camera

| Function | |
|---|---|
| `blse.camera_mode()` | `'first'` or `'third'` (person), `None` if unknown |
| `blse.set_camera_mode(mode)` | Switches the view through the game's own camera toggle (what the `togglecamera` command does, with the game's rules for sniper rifles and holstering); 1, or 0 outside a level |
| `blse.get_fov()` | The player's field of view in degrees; `0` is the game's default (as it normally is); `None` outside a level |
| `blse.set_fov(degrees)` | Sets it (1..179; `0` restores the default); 1 or 0. The game sets it itself when zooming |
| `blse.camera_view()` | `(x, y, z, pitch, yaw, roll)`: where the last frame was rendered from, in first and third person (b0.5.31); `None` outside a level |
| `blse.set_camera_view(x, y, z[, pitch, yaw, roll])` | Renders the game from this point (and with these angles; left out: the player's own; all three or none, else `ValueError`) until `clear_camera_view()`, the level ends or Python restarts (b0.5.32). Only the picture moves: the player still walks and aims as before, so it suits cut scenes and fixed cameras, not playing. While the camera has its own position the game is in third person (switched with its own toggle, and back afterwards), so the player's character is seen |
| `blse.set_camera_angles(pitch, yaw, roll)` | Renders with these angles from the player's own view point (b0.5.32). Walking with the picture turned away from where the player faces feels wrong: for moments, not for play |
| `blse.clear_camera_view()` | The game's own view again (b0.5.32) |

## Sounds

| Function | |
|---|---|
| `blse.play_sound(file[, volume[, pitch]])` | Plays a sound file below `sound/` (`'interface/mm_click_on.wav'`), heard by the player without position, also while the console or a menu is open. `volume` 0..1 (default 1), `pitch` 100 is normal. 1, or 0 if sounds are unavailable |
| `blse.play_sound_at(file, x, y, z[, volume[, pitch[, attenuation]]])` | Plays a sound from a point in the world: it fades with distance and comes from that direction (b0.5.31). `attenuation` 0.8 is normal (default), larger fades faster, 0 is heard everywhere |
| `blse.play_sound_on(file, entity[, volume[, pitch[, attenuation]]])` | Plays a sound from an entity (its handle, e.g. from `look_target()`, or its index), following it as it moves (b0.5.31) |
| `blse.play_ui_sound(file[, volume[, pitch]])` | An interface sound, played the way the game's main menu plays its own (b0.5.49): also at the main menu with no level loaded. Buttons' sounds: see [Button sounds](screens.md#button-sounds) |
| `blse.stop_sound(file[, entity])` | Stops a sound started with `play_sound` or `play_sound_at`, or with `play_sound_on` on that entity (for loops) |
| `blse.sound_length(file)` | The file's length in seconds, read from its WAV or MP3 header through the game's file system (archives and loose files); `None` if not found (b0.5.31) |

A file that does not exist is silently skipped. (The Unofficial Patch silences `player/stealth_discovered.wav` with a 10 ms file: `sound_length` gives 0.00998.) Files are found the way the game finds its own (loose files below a `sound/` folder, like the game's music, or in the archives).
