# Events

## Events

| Topic | `data` |
|---|---|
| `blse.post_load` | `''`. Sent once at startup after all plugins have loaded; in practice before most scripts can subscribe |
| `blse.level_init` | `map + '\0' + old_map + '\0' + landmark + '\0' + loaded`; `loaded` is `'1'` when the level was restored from a save. A level transition (door, area exit) has `old_map` and `landmark` set and `loaded = '0'` |
| `blse.level_shutdown` | `''`. Sent once per `level_init`, before the level's entities are destroyed |
| `blse.level_change` | (b0.5.48) `map, landmark = data.split('\0')`: a level change was asked for (a door or exit, a taxi, a script; `landmark` may be `''`). It happens on a later frame, so this arrives before `level_shutdown`: a companion mod can decide who goes along (`block_companion_map`) |
| `blse.game_frame` | `'1'` if the game simulated this frame, `'0'` if paused. Sent every server frame: keep the handler cheap |
| `blse.game_loaded` | The map name. Sent once on the first server frame after a save game was loaded and restored |
| `blse.before_save` | The map name. Sent right before the game writes a save: a save game, an autosave, or the current level's state at a level transition. Messages still queued for Python (entity outputs, damage, ...) are delivered first, then this one, immediately, so attributes set on `G` in any of them are in the save (b0.5.9) |
| `blse.game_saved` | `name + '\0' + ok`: a save was written (`ok` `'1'`) or failed (`'0'`). `name` is the save's name as the game passed it: `'autosave'`, `'quick'`, `'Vampire-011.sav'` (b0.5.27) |
| `blse.before_load` | The save's name (`'quick'`, `'Vampire-010.sav'`): a load was asked for, from the menu, F12 or the `load` command. Sent before anything is loaded (b0.5.27) |
| `blse.load_failed` | `name + '\0' + reason`: the load asked for did not happen (`'the save does not exist'`, `'the save could not be restored'`). No `after_load` follows (b0.5.27) |
| `blse.after_load` | `name + '\0' + map`: the save is loaded and restored; sent right after `blse.game_loaded` (b0.5.27) |
| `blse.save_deleted` | The save's name without `.sav`: a save file was deleted (load menu) (b0.5.27) |
| `blse.look_target_changed` | `classname + '\0' + name + '\0' + handle`: the crosshair moved to another entity (the one the game names on the HUD); all three empty when it moved off. Checked every game frame (b0.5.27) |
| `blse.engine_restart` | A 4-byte little-endian restart number |
| `blse.entity_output` | `output + '\0' + classname + '\0' + name + '\0' + activator_classname + '\0' + activator_name`. Sent when a game entity fires an output (see below). Only on recognized game builds |

### Entity outputs

`blse.entity_output` reports the game's entity outputs: the same events map makers connect in Hammer, about 250 kinds. Examples: `OnDeath` from `npc_VVampire guard_1` (activator `player`), `OnOpen`/`OnFullyOpen` from doors, `OnTrigger` from triggers and `logic_relay`, `OnDialogBegin`/`OnDialogEnd` from NPCs, `OnBeginSequence`/`OnEndSequence` from scripted sequences, `OnGrappleBegin` (feeding grapple). Others in the game include `OnFedUponBegin`, `OnSkillFail`, `OnMasqueradeLevelChanged`, `OnPlayerTookDamage` and the `OnActivate<Discipline>` outputs of the player events entity.

```python
import blse

def on_output(topic, data):
    output, cls, name, act_cls, act_name = data.split('\0')
    if output == 'OnDeath' and act_cls == 'player':
        blse.log('player killed %s (%s)' % (name or '?', cls))

blse.subscribe('blse.entity_output', on_output)
```

Python subscribers receive these **at the next safe point**: at the end of the current server frame (or just before `blse.level_init`/`blse.level_shutdown`), in the order they were fired. Outputs fire from deep inside the game's code, sometimes while the game's own Python is running, and calling Python right there can stall scripted scenes; delivering slightly later avoids that. The entities may be gone by the time the message arrives, so the payload carries their names. At most 4096 messages are queued per frame; extra ones are dropped and logged. Native plugins receive outputs immediately. The output name is empty if BLSE could not determine it (the entity that fired is not the output's owner).

Example:

```python
import blse

def on_level(topic, data):
    map, old, landmark, loaded = data.split('\0')
    blse.log('entered %s from %s (from save: %s)' % (map, old or '-', loaded))

blse.subscribe('blse.level_init', on_level)
```

The main-menu background level reports as `sp_genesisdevice_1`. Loading a save first shuts down the menu level, then reports the saved map with `loaded = '1'`. Going through a door from `sm_hub_1` into the pawnshop reports `map=sm_pawnshop_1 old=sm_hub_1 landmark=haven1`. Save data set before a transition is still there after it.

## Entities appearing and disappearing

On recognized game builds (b0.5.13):

| Topic | `data` |
|---|---|
| `blse.entity_spawned` | `classname, name, handle = data.split('\0')`: an entity was created while the level runs (an NPC arriving, an item given or dropped, a projectile, ...). Sent at the end of the frame it was created in, when its name and keyvalues are set |
| `blse.entity_removed` | Same fields: an entity is being removed (picked up, killed and cleaned up, a finished scripted sequence, a used trigger). The entity still exists while this is delivered to native subscribers |

`handle` identifies one entity (the same number in both events). An entity removed in the frame it was created in is reported neither spawned nor removed. Entities created while a level loads or removed while it shuts down are not reported; use `blse.level_init` and the game's `FindEntitiesByClass` to look at a level's entities.

```python
import blse
def on_spawn(topic, data):
    cls, name, handle = data.split('\0')
    if cls == 'npc_VCop':
        blse.log('a cop arrived: %s' % handle)
blse.subscribe('blse.entity_spawned', on_spawn)
```

## What the player is looking at

Each returns `(classname, name, handle)` (the handle as in the entity events) or `None`; all are `None` outside a level and on unknown builds.

| Function | The entity |
|---|---|
| `blse.look_target()` | Under the crosshair: the one the game names on the HUD (an NPC, an item, a door or door knob, a computer). `blse.look_target_changed` reports changes |
| `blse.using_object()` | What the player is in the middle of using: a door knob being tried, a sign or report being read, a carried prop. `None` again when the interaction ends |
| `blse.discipline_target()` | The creature a targeted Discipline would hit right now, the game's own pick. It is recalculated every frame and can flicker at the edge of range |
| `blse.picker_target()` | (b0.5.34) The console's `!picker` (what `ent_*` commands act on): the entity straight ahead, else the one nearest the crosshair; any entity, also ones the game does not name on the HUD. `None` for walls and the level's fixed decorations (they are part of the world, b0.5.35) |

`blse.using_changed` and `blse.discipline_target_changed` (b0.5.34) report changes of `using_object()` and `discipline_target()` like `blse.look_target_changed` (`cls, name, handle = data.split('\0')`, all empty for nothing). The Discipline target is recalculated every frame: walking past NPCs gives a target, then nothing, within a fraction of a second.

## Gameplay events

On recognized game builds:

| Topic | `data` |
|---|---|
| `blse.attack` | `kind, cls, name, handle, weapon, shots = data.split('\0')`: a character attacked. `kind` is `'melee'` (every character's swings and punches, once per swing) or `'ranged'` (every gun, the player's and NPCs' since b0.5.29; `weapon` is its classname, `shots` the bullets fired, usually `'1'`) |
| `blse.quest_changed` | `quest, state = data.split('\0')`: the player's quest was set (`'Tutorial'`, `'2'`), from dialogue or a script. Sent every time it is set, also to the state it already had |
| `blse.entity_input` | `input, cls, name, value, act_cls, act_name, caller_cls, caller_name, blocked = data.split('\0')` (`blocked` since b0.5.29: `'1'` if a rule or filter stopped it): an entity received an input: from the map (a door's `Use`, a relay's `Trigger`, `OpenWindow` on a sign) or from a game script (`pc.AwardExperience("Tutor01")` is the input `AwardExperience` sent to the player with the value `'Tutor01'`; activator and caller are then empty). Many per second in busy places: filter by input name early |

Delivered at the end of the frame. Experience, Masquerade and Humanity changes are stat changes: `blse.stat_change` with the names `experience`, `masquerade` (it counts violations: it rises with each one) and `humanity`.

```python
import blse
def on_attack(topic, data):
    kind, cls, name, handle, weapon, shots = data.split('\0')
    if cls == 'player' and kind == 'ranged':
        blse.log('the player fired %s' % weapon)
blse.subscribe('blse.attack', on_attack)
```

### Combat, stealth and blocking inputs

| | |
|---|---|
| `blse.combat_state` (event), `blse.combat_state()` | `'combat'` while a living NPC has the player as its enemy and hates it (since b0.5.30: bystanders fleeing from the player also target it, but fear it, and do not count), `'alert'` while nobody fights but the stealth meter shows the player noticed or detected, `'normal'` otherwise. Checked ten times a second; calming down waits 2 seconds. `combat_state()` is `''` until the first check in a level. When a level ends (quit, load, level change) during a fight or alert, the event says `'normal'` |
| `blse.stealth_changed` (event) | `old, new, meter = data.split('\0')`: the stealth level changed: 0 unseen (green), 1 noticed (yellow), 2 detected (red, "!"); `meter` is the percentage the HUD shows at that moment |
| `blse.stealth_state()` | `(level, meter)` now (the meter changes constantly: read it when needed), or `None` outside a level |
| `blse.block_input(input[, target[, blocked]])` | While blocked, entities ignore the input: any entity, or `target` by classname or name. `blse.block_input('Use', 'func_door_rotating')` locks hinged doors; doors opened through their knob need `blse.block_input('Use', 'prop_doorknob')` too. `blocked=0` unblocks; `blse.clear_input_blocks()` removes all of them |
| `blse.change_input(input, target, value[, when])` | (b0.5.33) Entities (any if `target` is `''`, else by classname or name) get the input with `value` instead of its own; with `when`, only when its own value is `when`. `value=None` removes the change; `blse.clear_input_blocks()` removes changes too, and so does a Python restart. Blocks win over changes. Only inputs that carry a value can be changed (`pc.MoneyAdd(5)`, `pc.AwardExperience('Tutor01')`); `value` is converted to the input's type |

Native plugins can also change an input's value with code (`add_input_filter`, see [plugins](../plugins/events-and-filters.md)).

### Each NPC's fight

| | |
|---|---|
| `blse.npc_combat` (event) | `what, npc, cls, name, target, target_cls, target_name = data.split('\0')`: `what` is `'start'` (an NPC began to fight: alive, not idle, with an enemy it hates, the player or another character), `'target'` (it turned to another enemy) or `'stop'` (3 seconds after it stopped fighting; at once when it dies or is removed, and for every fight when the level ends). `npc` and `target` are entity handles (decimal) |
| `blse.hit` (event) | `victim, vcls, vname, attacker, acls, aname, damage, kind = data.split('\0')`: every hit, as `blse.damage`, with the victim's and attacker's handles (decimal; empty for none). Only built while anyone listens. See [Companions](companions.md) |
| `blse.companion` (event) | `what, npc, cls, name, map = data.split('\0')`: a companion `'arrived'` from `map`, `'stayed'` on `map`, or was `'lost'`. See [Companions](companions.md) |
| `blse.combat_npcs()` | `[(npc, cls, name, target, target_cls, target_name), ...]` for the NPCs fighting now (handles as numbers) |

### Animations

(b0.5.49) `blse.anim_started`, `blse.anim_ended` and `blse.anim_chosen`: an entity's sequence started or ended, an NPC's AI picked a sequence for an activity. Payloads and examples in [Animation](animation.md).

## Character creation

When the player makes a character for a new game (b0.5.47). All NUL-separated; delivered at the next safe point.

| Event | `data` |
|---|---|
| `blse.chargen_started` | `'1'`: the character sheet opened to make a character |
| `blse.chargen_step` | The questionnaire's screen being shown, by its name in `vdata/system/charcreatewizard.txt` in lower case: `'help_popup0'` (the first choice: questionnaire, the sheet, or the Unofficial Patch's hunter), `'trait_male_vs_female'`, the questions, `'clan_chooser'`, ... |
| `blse.chargen_answer` | `screen, button = data.split('\0')`: a button was clicked (1-4 as shown), before the next screen |
| `blse.chargen_gender` | `'male'` or `'female'` |
| `blse.chargen_clan` | `number, name = data.split('\0')`: the clan, set by the questionnaire or picked on the sheet (each step of the sheet's arrows), by the game's name for it: `'Player_Brujah'`, `'Player_Tremere'`, ... |
| `blse.chargen_history` | The history's number (`'-1'`: none; the sheet sets that whenever the gender changes) |
| `blse.chargen_points` | `how, stat, count = data.split('\0')`: `'buy'` or `'sell'`, a point spent or taken back on the sheet |
| `blse.chargen_autolevel` | The questionnaire spent the points by a template (its arguments) |
| `blse.chargen_finished` | `clan, clan_name, gender, name, history, path, mode = data.split('\0')`: Accept. `path`: `'questionnaire'`, `'manual'` or `'hunter'` (the Unofficial Patch's option) |
| `blse.chargen_cancelled` | `'cancel'` (back to the main menu) or `'level_shutdown'` |

Clan rules while a character is made (b0.5.49): `blse.set_chargen_clan_rule(clan, replacement)` -> 1 or 0. Picking `clan` (`'Brujah'` or the game's `'Player_Brujah'`, any case) gives `replacement` instead; `None` blocks it (the current clan stays, and the sheet's arrows skip it, as they skip a clan a rule turns into the current one); `''` removes the rule. Every way the clan is set goes through it: the questionnaire, the sheet's clan arrows, the console. The later rule for the same clan wins. Rules apply only while a character is made; set them any time (a script's first lines, or the main menu). `blse.chargen_clan` reports the clan applied after the rules. Native plugins also get filters that see every pick.

The game applies every choice to the player at once, so at `chargen_finished` the player already has the clan, stats and name. Change them there, give items or experience (the game sets experience to 0 just before), set `G` values: the level change to the game's start comes after it. The game is paused while the sheet is open, so these events reach Python at once rather than at the end of a frame.

```python
def on_finished(topic, data):
    clan, clan_name, gender, name, history, path, mode = data.split('\0')
    blse.give_item(1, 'item_g_bluebloodpack')
blse.subscribe('blse.chargen_finished', on_finished)
```

The questionnaire's screens, questions and answers come from `vdata/system/charcreatewizard.txt`: a mod that ships a changed copy changes them without code.

## Saving and loading

`blse.game_saved`, `before_load`, `load_failed`, `after_load` and `save_deleted` (see Events) give the save's name for every save, load and deletion, so a mod can keep its own files next to each save:

```python
import blse
def on_saved(topic, data):
    name, ok = data.split('\0')
    if ok == '1':
        blse.log('saved as ' + name)
blse.subscribe('blse.game_saved', on_saved)
```

## Engine restart

When the game restarts its engine in-process, it clears all non-built-in modules and the `__main__` namespace. BLSE then registers a fresh `blse` module, and all previous Python subscriptions are dropped. Scripts that run again after the restart simply subscribe again. Native plugins keep their subscriptions.
