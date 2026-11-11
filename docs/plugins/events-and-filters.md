# Events, filters and game rules

## Console variables, items, input filters

- `cvar_get(context, name, buffer, capacity, &size)` / `cvar_set(context, name, value)`: read and set console variables (1, or 0 if there is no such variable).
- `item_info(context, classname, &info)` fills a `BLSE_ItemInfo` (set `struct_size` first): name, type, model, price, sell price, weight, flags, description. `list_items` lists the loaded item classnames, separated by `'\n'`.
- b0.5.35: `cvar_list(context, commands, buffer, capacity, &size)` (names, `'\n'`-separated) and topic `BLSE_MSG_CVAR_CHANGED` (name, old, new); `read_file(context, path, buffer, capacity, &size)` (through the game's file system, packs included, at most 4 MB), `find_files(context, wildcard, buffer, capacity, &size)`, `item_files(context, buffer, capacity, &size)`; `item_info` also answers for items not loaded yet (from their file).
- `add_input_filter(context, filter, user)`: `filter(BLSE_Input*, user)` sees every input before the entity acts on it; set `block = 1` to drop it, or write `new_value` to replace its value (converted to the input's type). Runs under the crash guard; keep it fast.
- Topics `BLSE_MSG_COMBAT_STATE` and `BLSE_MSG_STEALTH_CHANGED`; see [the Python events](../python/events.md).
- b0.5.33: topic `BLSE_MSG_NPC_COMBAT` (each NPC's fight) and `combat_npcs(context, buffer, capacity, &size)` (records separated by `'\x1e'`, six fields by `'\x1f'`: NPC handle, classname, name, target handle, classname, name); `item_set(context, classname, field, value)` (fields and values as Python's `set_item`; 1 changed, 2 remembered for when the game loads the item (also while BLSE has not found the game's items yet, e.g. in `BLSE_PluginLoad`), 0 invalid) and `item_reset(context, classname)`. A plugin's item changes are undone when it is disabled or unloaded.

```c
static void BLSE_CALL no_xp(BLSE_Input *in, void *user) {
    if (!strcmp(in->input, "AwardExperience")) in->block = 1; /* scripts' pc.AwardExperience(...) */
}
host->add_input_filter(host->context, no_xp, NULL);
```

## Gameplay events

`BLSE_MSG_ATTACK`, `BLSE_MSG_QUEST_CHANGED` and `BLSE_MSG_ENTITY_INPUT`; payloads as in [the Python reference](../python/events.md#gameplay-events).

## Character creation

`BLSE_MSG_CHARGEN_STARTED`, `_STEP`, `_ANSWER`, `_GENDER`, `_CLAN`, `_HISTORY`, `_POINTS`, `_AUTOLEVEL`, `_FINISHED` and `_CANCELLED` (b0.5.47); payloads as in [the Python reference](../python/events.md#character-creation). Recognized builds only.

## Saving, loading and player targets

Topics `BLSE_MSG_GAME_SAVED`, `BLSE_MSG_BEFORE_LOAD`, `BLSE_MSG_LOAD_FAILED`, `BLSE_MSG_AFTER_LOAD`, `BLSE_MSG_SAVE_DELETED`, `BLSE_MSG_LOOK_TARGET_CHANGED`, and (b0.5.34) `BLSE_MSG_USING_CHANGED`, `BLSE_MSG_DISCIPLINE_TARGET_CHANGED`, `BLSE_MSG_ITEM_LOADED`; payloads as in [the Python reference](../python/events.md#events). `player_target(context, kind, buffer, capacity, &size)` copies `"classname\0targetname\0handle"` for kind 0 (under the crosshair), 1 (being used) or 2 (Discipline target); it returns 0 when there is none.

## Damage filters

`add_damage_filter(context, filter, user)` (b0.5.3, recognized builds only; returns 0 elsewhere) calls `filter(BLSE_Damage*, user)` for every hit before the game applies it:

```c
static void BLSE_CALL halve_player_damage(BLSE_Damage* d, void* user) {
    if (!strcmp(d->victim_class, "player")) d->damage *= 0.5f;
}
host->add_damage_filter(host->context, halve_player_damage, NULL);
```

- `damage` is writable (negative or invalid values become 0); everything else is information: original damage, damage-type bits, and classname/targetname of victim, attacker and inflictor (the weapon or projectile). The strings are valid during the call only.
- Python damage rules (`blse.set_damage_multiplier`) are applied first, then filters in the order they were added.
- Filters run inside the game's damage code: keep them short. `python_exec` is queued there, `python_eval` refuses.
- After the hit, `blse.damage` reports the result (see `include/blse_api.h`).

## Stat changes

`blse.stat_change` (b0.5.5, recognized builds only) is published after every change to a character stat's base value: eight NUL-separated fields, owner entity index (player = 1), stat index, old, new, method, cause, cause entity and stat name (for example `bloodpool`, `health`, `humanity`). See [the Python reference](../python/combat.md#stat-changes) for the meaning of each field. Native subscribers are called inside the game's stat code right after the change: read the payload and return; do not change stats from the handler.

## Inventory

`list_inventory(context, name, buffer, capacity, size)` (b0.5.12) writes the item classnames carried by the player (`name` NULL or "") or by the character with that targetname, each followed by a NUL. The topics `blse.item_added`, `blse.item_removed`, `blse.item_equipped` and `blse.item_unequipped` report changes; see [the Python reference](../python/items.md#inventory).

## Entities appearing and disappearing

`blse.entity_spawned` and `blse.entity_removed` (b0.5.13): classname, targetname and handle of entities created or removed while a level runs. Spawns are published at the end of the frame; removals inside the game's removal code, before the entity is destroyed. See [the Python reference](../python/events.md#entities-appearing-and-disappearing).

## Disciplines

`blse.discipline_activated` and `blse.discipline_ended` (b0.5.14): owner, owner entity index, Discipline name and level, whenever a character's Discipline starts or ends. See [the Python reference](../python/combat.md#disciplines).

## Kills, damage, pushes, console commands

`BLSE_MSG_ENTITY_KILLED` (payload as in Python); `damage_entity(context, entity, amount, attacker, type_bits)` (`attacker` `BLSE_NO_ENTITY` for none); `entity_velocity(context, entity, velocity)`; `push_entity(context, entity, velocity, add)` (NPCs and physics props too since b0.5.44); `console_command(context, line)`; `fix_state` always returns -1 since b0.5.49 (BLSE applies no game fixes; the slot stays for the API layout). Main thread. Behaviour as in [the Python reference](../python/combat.md#kills-damage-pushes-and-console-commands).

## Keys and mouse buttons

Controls (b0.5.26): `BLSE_MSG_CONTROL_DOWN` / `BLSE_MSG_CONTROL_UP` (`blse.control_down` / `blse.control_up`) report the command a key press in play ran (`+jump`, `+attack`, `slot1`, ...), whichever key it is bound to; payload: command and key name. `control_state(context, command)` is 1 while it is held. Text elements also have `hud_valign(context, id, 0 top / 1 middle / 2 bottom)`.

Since b0.5.25: `hud_input`, `hud_focus`, `hud_input_text`, `hud_align` and `hud_size`, and `BLSE_MSG_HUD_HOVER`, `BLSE_MSG_HUD_TEXT_CHANGED`, `BLSE_MSG_HUD_TEXT_SUBMIT`, `BLSE_MSG_HUD_TEXT_CANCEL`; see blse_api.h and [the Python reference](../python/interface.md#text-entry-fields).

`BLSE_MSG_KEY_DOWN` / `BLSE_MSG_KEY_UP` (b0.5.24): key name and context, NUL-separated; delivered from the engine's input handling between frames. `key_state(context, key)` (1, 0, or -1), `key_binding(context, key, buffer, capacity, size)`, `block_key(context, key, blocked)` (removed if the plugin is disabled) and `press_key(context, key, BLSE_KEY_UP / BLSE_KEY_DOWN / BLSE_KEY_TAP)`. Key names as in the `bind` command. b0.5.34: `BLSE_MSG_KEY_SIMULATED` (a mod's `press_key`: key, `down`/`up`, the mod) and `BLSE_MSG_MOUSE_MOVE` (dx, dy, x, y, context). See [the Python reference](../python/input.md#keys-and-mouse-buttons).

## Discipline filters

`add_discipline_filter(context, filter, user)` (b0.5.20) calls `filter(BLSE_Discipline*, user)` before a character activates a Discipline: owner class, name and entity index, Discipline name and level are information; set `allow = 0` to block the activation (no effect, no blood cost) or change `cost_factor` to scale its blood cost. Python rules are applied first. Filters run inside game code, under the crash guard; a plugin that crashes in one is disabled.

## Dialogue

`blse.dialog_line` and `blse.dialog_choice` (b0.5.10) report what the NPC says and which reply the player picks, with the dialogue file, the NPC, the line numbers of the .dlg file and the texts. See [the Python reference](../python/dialogue.md#dialogue) for the fields. Native subscribers are called inside the game's dialogue code.

`add_dialog_filter(context, filter, user)` (b0.5.22) calls `filter(BLSE_DialogLine*, user)` for each line the player is about to see: the NPC's line (`is_reply = 0`) and each reply whose .dlg condition passed (`is_reply = 1`), with the file, NPC, line number and .dlg texts. Set `visible = 0` to hide a reply, or `replace_text` to show other text (copied when the filter returns, up to 1000 bytes; only the text on screen changes). Python rules (`blse.hide_dialog_reply`, `blse.set_dialog_text`) are applied first, and the filter sees their result. The last visible reply is never hidden. Filters run inside game code, under the crash guard.
