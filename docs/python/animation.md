# Animation: sequences, playing, rules and events

(b0.5.49) Playing an animation on any NPC, reading what a character plays now, events when an animation starts and ends, rules that change which animation the game picks for an activity, and new animations added to models without editing them.

Bloodlines' animations are *sequences* in the models. A character model has almost none of its own: it includes the shared animation models (`models/character/shared/female/...`, `male/...`), so a pedestrian has several hundred, numbered across all of them. An *activity* (`ACT_IDLE`, `ACT_WALK`, `ACT_RUN`, VTMB's own such as `ACT_DISPOSITION` or `ACT_LAP_DANCE`) is what the AI asks for; the game then picks one of the sequences marked with it.

`entity` is an index or a handle (`look_target()[2]`); 1 is the player. While a level runs. Nothing is hooked until a mod first uses a function or listens to an event.

## Functions

| Function | |
|---|---|
| `blse.sequences(entity)` | `[(index, name, activity, seconds, loops), ...]` of its model, e.g. `(312, 'lap_dance_01', 'ACT_LAP_DANCE', 9.6, 1)`; `activity` is `''` if none, `seconds` the length at normal speed, `loops` 1 or 0. `None` without a model |
| `blse.lookup_sequence(entity, name)` | The sequence's number (case is ignored), or `None` |
| `blse.play_animation(entity, sequence[, options[, rate]])` | Plays a sequence (its name, or its number) from the start. `options`: words, `'loop'` (until `stop_animation`; otherwise once), `'still'` (an NPC first stops walking, see below). `rate` 0 to 16, 1 normal (default). 1 or 0 |
| `blse.stop_animation(entity)` | Ends a mod's animation; the NPC's own comes back at its next think. 1, or 0 if none plays |
| `blse.animation(entity)` | e.g. `{'sequence': 312, 'name': 'lap_dance_01', 'activity': 'ACT_LAP_DANCE', 'npc_activity': 'ACT_IDLE', 'ideal_activity': 'ACT_IDLE', 'cycle': 0.42, 'rate': 1.0, 'loops': 1, 'finished': 0, 'held': 1}`, or `None` |
| `blse.set_animation_rule(who, activity, sequences)` | When the game picks a sequence for `activity` on an NPC matching `who`, one of `sequences` is used instead. 1 or 0 |
| `blse.animation_rules()` | `[(who, activity, sequences), ...]` |
| `blse.activity_id(name)` / `blse.activity_name(number)` | Activity numbers and names (`'ACT_WALK'` <-> 9), or `None` |

`animation(entity)`: `sequence`, `name` and `activity` are what the model plays now; `npc_activity` and `ideal_activity` (characters only, else `None`) are the activity the AI plays and the one it wants; `cycle` runs from 0 to 1 through the sequence; `finished` is 1 once a sequence that does not loop reached its end; `held` is 1 while a mod's `play_animation` holds the NPC.

### Playing on an NPC

An NPC's AI puts its own animation back at every think. BLSE keeps a mod's animation against that until:

- it ends (played once), or `stop_animation`;
- the game changes the NPC's animation itself: it dies, flinches from a hit, is knocked back, starts a conversation or a scripted scene, or its schedule sets an activity;
- the level ends (loads and level changes included; animations are not saved).

Then the NPC's own animation comes back. Without `'still'` the NPC keeps doing what it did: one walking somewhere keeps walking while it plays (its feet slide). With `'still'` it stops at once and plays (the game's `SCHED_WAIT_FOR_SCRIPT`: it stands and waits; damage ends it); afterwards it goes back to its own schedules. A dead NPC, or one in a conversation or a scripted scene, refuses (0).

Other entities (props, items in the world) just get the sequence. The player does too, but the player's movement animation takes over at once (the console's `player_sequence` has the same limit).

```python
# A bystander dances on the spot until told to stop.
def dance(npc):
    return blse.play_animation(npc, 'pole_strole_01', 'loop still')

# Half-speed, once.
blse.play_animation(npc, 'Stance_Anger_Idle_1', '', 0.5)
```

### Rules: another animation for an activity

`who` is one of:

| `who` | Matches |
|---|---|
| an entity (number) | that NPC only, until the level ends |
| `'*'` | every NPC |
| `'model:<text>'` | NPCs whose model path contains the text (`'model:prostitute'`) |
| any other text | a classname (`'npc_VPedestrian'`) or a targetname, case ignored |

`activity` is a name (`'ACT_WALK'`) or a number. A rule matches the activity the AI asks for and the one the game turns it into (by the weapon held, e.g. a walk with a pistol). `sequences` is one name or several separated by commas or spaces (one is chosen at random each time); a model that has none of them keeps the game's choice. `None` or `''` removes the rule. A later rule for the same `who` and activity replaces it. The first matching rule in the order they were made applies. Rules last until removed (Python's until Python restarts with the engine; one entity's until the level ends).

```python
blse.set_animation_rule('model:prostitute', 'ACT_IDLE', 'Stance_Flirt_Idle_1, Stance_Flirt_Idle_2')
blse.set_animation_rule(npc, 'ACT_WALK', 'knife_aggressive_walk')  # this NPC stalks
blse.set_animation_rule(npc, 'ACT_WALK', None)             # and walks again
```

Not covered by rules: animations the game picks another way (gestures in conversations, melee attack lists, the knockback's flying, the player's animations). A rule replacing a movement activity (`ACT_WALK`, `ACT_RUN`) with a sequence that does not move makes the NPC slide.

## New animations for models

(b0.5.49) A mod ships an animation-only `.mdl` (the skeleton and its sequences, no meshes) and BLSE adds it to a model when the engine loads it, without editing the model's `.mdl`. Several mods can add to the same model side by side.

This is the game's own mechanism: character models already take their animations from included models (`models/character/shared/male/npc_allsequences.mdl` and the files it includes). BLSE appends the mod's file to the model's include list; the engine then loads it through the search paths (mod folders included), matches the bones by name (a different number of bones or other proportions are fine: the engine retargets) and numbers its sequences **after** all of the model's own, so the game's sequence numbers (and saves) do not change.

| Function | |
|---|---|
| `blse.add_model_animations(target, anim_mdl, replace=0)` | Adds `anim_mdl` to `target` at its next load. 1, or 0 if not available on this game build. `ValueError` for paths that are not `.mdl` files (or the same file twice) |
| `blse.model_animations([text])` | `[(target, file, 'add' or 'replace', who, [models it was added to]), ...]`, only those whose paths contain `text` |

```python
# Every male NPC that uses the game's shared NPC animations gets a mod's dances.
blse.add_model_animations('models/character/shared/male/npc_allsequences.mdl', 'models/mymod/male_dances.mdl')
# One character only.
blse.add_model_animations('models/character/npc/unique/Downtown/Lacroix/Lacroix.mdl', 'models/mymod/lacroix_extra.mdl')
```

- **Targets**: paths as the game names them (`models/...mdl`; case and `/` or `\` do not matter; a path without `models/` gets it). A model other models include (any file under `models/character/shared/`, or one BLSE has seen in another model's include list) means **every model that includes it directly**: 58 male and 35 female NPC models include their `npc_allsequences.mdl`. The shared file itself never gets the include (the numbers inside every tree using it would shift). Any other target gets it itself.
- **Adding**: the new sequences are found by name (`play_animation`, `lookup_sequence`, `set_animation_rule`, scripted sequences, choreography) and, if they carry an activity, join the game's choice for that activity. Two mods adding the same name to one model: the first in load order is found (logged).
- **Replacing** (`replace=1`): every sequence of the animation file replaces the original of the same name, which BLSE renames `<name>@orig` (still playable by that name) and takes out of the activity choice. For a shared target the originals are hidden in the whole tree it includes (e.g. a male replacement in the male files only), and every model whose tree uses a file with a hidden original gets the replacement too (the player's model, characters that include such a file directly; logged). For an exact model only its own sequences are replaced: to replace an animation that comes from a shared file, target the shared model. Two mods replacing the same name: the later registration wins (logged).
- **When**: register before the model loads: at the top of a script (scripts run at startup), from a plugin's load, or with a data file (below). A model already loaded gets it at its next load, which is usually the next game start (the engine keeps models across maps and saves; BLSE logs it). Python's registrations are made again by the scripts at each Python start.
- **The file** must be a version 2531 (VTMB) `.mdl` with the bone names of the skeleton it animates (`Bip01 ...`): bones the target lacks are ignored (the engine prints `chained model ... has a bone ... that isn't in chaining model ...`), target bones the file lacks are not animated by it. At most 24 pose parameters. A missing file is skipped by the engine ("Model ... not found!").
- **Saves**: sequence numbers are saved. A save made with an animation mod and loaded without it may hold numbers past a model's end: after every load from a save BLSE gives such characters sequence 0 (logged; their AI picks its own animation at once). The game alone does not do this: load a save made while a character played an added animation with BLSE installed.
- Console: `anim_models [text]` lists the registrations and every loaded model BLSE changed, with its added files and hidden sequences.

### Without code: blse/animations.txt

A mod folder may hold `blse/animations.txt`, read at startup in load order (before plugins and scripts): one registration per line, `<target> <animation file> [replace]`; `#` or `//` start a comment; paths with spaces in `"quotes"`.

```
# my_mod/blse/animations.txt
models/character/shared/male/npc_allsequences.mdl     models/my_mod/male_dances.mdl
models/character/shared/female/npc_allsequences.mdl   models/my_mod/female_idles.mdl   replace
```

Making the animation file needs the model tools modders already use for whole-model animation mods (decompile with Crowbar, compile back to version 2531): keep the skeleton and the new sequences, drop the meshes.

## Events

Listen only while needed: the hooks behind them are installed with the first listener, and some are frequent. Python gets them at the next safe point.

| Event | Payload |
|---|---|
| `blse.anim_started` | `handle, cls, name, seq, seqname, activity, previous = data.split('\0')`: an entity's sequence (re)started (also the game's own); `activity` and `previous` (the sequence before) may be `''` |
| `blse.anim_ended` | `handle, cls, name, seq, seqname, activity, how = data.split('\0')`: `how` is `'finished'` (it reached its end) or `'interrupted'` (another sequence replaced it first). A looping sequence (walk, idle) never finishes: it ends when another one replaces it |
| `blse.anim_chosen` | `handle, cls, name, activity, translated, seqname, changed = data.split('\0')`: an NPC's AI picked a sequence for an activity; `translated` is the activity after the game's weapon translation, `changed` `'1'` if a rule or filter changed the game's choice. Very frequent |

Every entity with a model sends `anim_started` and `anim_ended` (props too): compare the handle.

```python
def on_ended(topic, data):
    handle, cls, name, seq, seqname, activity, how = data.split('\0')
    if seqname == 'pole_strole_01' and how == 'finished':
        blse.log('%s finished dancing' % name)

blse.subscribe('blse.anim_ended', on_ended)
```

## Bones the game moves by itself

Hair, coat tails and breasts of many character models swing by themselves: the game's *physics chains*, a table in the model (not the `.phy`). Their console variables (`bc_override`, `bc_maxangle`, `bc_spring`, `bc_damp`, `bc_gravity`, `bc_ground`, `bc_fade`) can be set with `blse.set_cvar`; with `bc_override 1` the others replace every chain's own values.
