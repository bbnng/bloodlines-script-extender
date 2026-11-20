# Animation: sequences, playing, rules and events

(b0.5.49) Playing an animation on any NPC, reading what a character plays now, events when an animation starts and ends, rules that change which animation the game picks for an activity, and new animations added to models without editing them. Since 0.7: rules also for gestures, melee attacks, knockback flights and the player ([Where rules apply](#where-rules-apply)), the weapon and hands in first person ([First person](#first-person-the-weapon-and-the-hands)), and the events a model's animations fire, such as footsteps ([Model animation events](#model-animation-events)).

Come here when your mod makes characters move in a new way: a dancer who dances on the spot, a guard who stands with crossed arms, every prostitute flirting instead of standing idle, a scene that waits until an NPC finished a gesture, or a pack of new dance animations added to every male NPC model.

A first example: look at an NPC, type `dance` in the console, and the NPC stops walking and dances until you type `dance` again.

```python
import blse

def dance(name, args):
    target = blse.look_target()                 # (classname, name, handle) or None
    if not target:
        return
    npc = target[2]
    if blse.animation(npc) and blse.animation(npc)['held']:
        blse.stop_animation(npc)                # stop: the NPC's own animation comes back
    elif blse.play_animation(npc, 'pole_strole_01', 'loop still'):
        blse.console_print('Dancing.\n')

blse.add_command('dance', dance, 'dance: the NPC you look at dances (again: stops)')
```

**Read this first**

- **Only while a level runs** (after `blse.level_init`, before `blse.level_shutdown`), and only from Python's normal code (the main thread, see [Words used on this page](#words-used-on-this-page)). At the main menu and while loading, the functions return `0` or `None`. Rules (`set_animation_rule`) and the activity functions also work outside a level, once the first level has started (the game registers its activity names then; a rule made earlier waits, see below).
- **Animations are not saved.** A mod's `play_animation` ends with the level, also when a save is loaded or the player changes level. Play it again from a `blse.level_init` handler if it should continue.
- **Sequence names depend on the model.** A sequence that one model has may be missing on another; then `play_animation` returns `0`. Look with `blse.sequences(entity)` first.
- **A dead NPC, or one in a conversation or a scripted scene, refuses** (`play_animation` returns `0`): the game's own scene goes first.
- **Nothing is hooked until a mod first uses a function or listens to an event.** Some events are very frequent: listen only while you need them.
- On a game version BLSE does not recognize, these functions are unavailable and return `0` / `None`.

## Words used on this page

- **Entity, index, handle**: see [the world page](world.md#words-used-on-this-page). `entity` is a server entity's index (1 = the player) or its handle (`look_target()[2]`, or from [`find_entities`](world.md#blsefind_entities)).
- **Model**: the 3D object the game draws for an entity, a `.mdl` file. A model holds the skeleton, the surfaces and the animations.
- **Sequence**: one animation stored in a model (`'lap_dance_01'`, `'Stance_Anger_Idle_1'`), with a name and a number. Numbers are counted per entity across the model and the models it includes, starting at 0.
- **Activity**: what the AI asks for (`ACT_IDLE`, `ACT_WALK`, `ACT_RUN`, VTMB's own such as `ACT_DISPOSITION` or `ACT_LAP_DANCE`), not a particular animation. Each activity has a name and a number (`'ACT_WALK'` is 9). Sequences in the model are marked with an activity; when the AI asks for one, the game picks one of the sequences marked with it.
- **Cycle**: how far a sequence has played, from `0.0` (start) to `1.0` (end).
- **Rate**: playback speed. `1.0` is normal, `0.5` half speed, `2.0` double, `0` frozen.
- **Loop**: a looping sequence (walk, idle) starts again at the end by itself; one that does not loop stops at its end ("finished").
- **Think**: the moment, many times a second, when the game updates an NPC's AI. At each think the AI also puts its own animation back.
- **Schedule**: a plan the AI follows (a list of tasks such as "stop moving, then wait"). `SCHED_WAIT_FOR_SCRIPT` is the game's "stand and wait" schedule. See [NPC AI](npc-ai.md).
- **Include (a model)**: a model can take more animations from other `.mdl` files it names (its include list). Bloodlines' character models take almost all their animations this way from the shared files in `models/character/shared/`.
- **Main thread, safe point**: Python code runs on the game's main thread. Events that happen deep inside the game are delivered to Python a moment later, at the next safe point (between two frames), not at the exact moment.
- **Payload**: the text an event hands to your handler: several fields separated by NUL characters (character 0), read with `data.split('\0')`.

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
| `blse.set_anim_event_rule(who, event, action)` | (0.7) Blocks or changes an animation event (a footstep, a sound) of matching entities. 1 or 0. See [Model animation events](#model-animation-events) |
| `blse.anim_event_rules()` | (0.7) `[(who, event, action), ...]` |
| `blse.viewmodels()` / `blse.report_viewmodel_picks(on=1)` | (0.7) The player's weapon and view models; first-person picks reported as `anim_chosen`. See [First person](#first-person-the-weapon-and-the-hands) |

`animation(entity)`: `sequence`, `name` and `activity` are what the model plays now; `npc_activity` and `ideal_activity` (characters only, else `None`) are the activity the AI plays and the one it wants; `cycle` runs from 0 to 1 through the sequence; `finished` is 1 once a sequence that does not loop reached its end; `held` is 1 while a mod's `play_animation` holds the NPC.

### `blse.sequences`

```python
blse.sequences(entity)   # -> [(index, name, activity, seconds, loops), ...] or None
```

Lists every animation the entity's model can play. Use it to find out which names a character has before you play one, for example in a console command that prints them while you write your mod.

- `entity`: index or handle of an entity with a model (a character, a prop, an item in the world).
- Returns a list with one tuple per sequence, in number order:
  - `index` (int): the sequence's number, from 0;
  - `name` (str): its name, as `play_animation` takes it;
  - `activity` (str): the activity it is marked with (`'ACT_IDLE'`), or `''` if none;
  - `seconds` (float): its length at normal speed (rate 1);
  - `loops` (int): 1 if it loops by itself, else 0.
- Returns `None` outside a level, for an entity that does not exist or has no model. Raises `RuntimeError` if memory runs out.

```python
# Print every dance a character has.
for index, name, activity, seconds, loops in blse.sequences(npc) or []:
    if name.lower().find('dance') >= 0:
        blse.log('%d %s %s %.1f s' % (index, name, activity, seconds))
```

Notes: a character has several hundred sequences (at most 4096 are listed). The list includes the sequences of the models it includes and of any [animation file a mod added](#new-animations-for-models).

### `blse.lookup_sequence`

```python
blse.lookup_sequence(entity, name)   # -> int or None
```

Finds one sequence's number by its name. Use it to check that a model has an animation before playing it, or to compare with the `sequence` number from `blse.animation`.

- `entity`: index or handle of an entity with a model.
- `name` (str): the sequence's name; case is ignored. A text of digits (`'312'`) is taken as a number and returned if the model has that many sequences.
- Returns the number (int), or `None` if the model has no such sequence, the name is empty or longer than 127 characters, the entity has no model, or no level runs.

```python
if blse.lookup_sequence(npc, 'lap_dance_01') is None:
    blse.log('this model cannot lap dance')
```

### `blse.play_animation`

```python
blse.play_animation(entity, sequence[, options[, rate]])   # -> 1 or 0
```

Plays one animation on an entity, from its start. On an NPC, BLSE keeps it playing against the AI (see [Playing on an NPC](#playing-on-an-npc)) until it ends, `stop_animation` ends it, or the game changes the NPC's animation itself.

- `entity`: index or handle of an entity with a model.
- `sequence`: the sequence's name (str, case ignored) or its number (int). Anything else raises `TypeError`.
- `options` (str, optional): words separated by spaces, commas or tabs, case ignored. `None` or `''` means none.
  - `'loop'`: play again and again until `stop_animation` (or until the game changes the animation). Without it the sequence plays once.
  - `'once'`: play once (the default; cancels a `'loop'` written before it).
  - `'still'`: an NPC first stops what it does (walking, for example) and stands while it plays. Ignored for other entities.
  - Any other word raises `ValueError`.
- `rate` (float, optional): speed, `0` to `16`; `1.0` (default) is normal speed, `0` freezes the first frame. Outside the range raises `ValueError`.
- Returns `1` if it plays (with `'still'`, it may start up to 1.5 seconds later, once the NPC stands), `0` otherwise: no level runs, the entity does not exist or has no model, the model has no such sequence, the NPC is dead, in a conversation or in a scripted scene, or the game refused.

```python
# A bystander dances on the spot until told to stop.
blse.play_animation(npc, 'pole_strole_01', 'loop still')

# Half-speed, once.
blse.play_animation(npc, 'Stance_Anger_Idle_1', '', 0.5)

# By number, from the list of sequences.
blse.play_animation(npc, 312)
```

Notes: playing again on the same NPC replaces the earlier play (its `'still'` wait too). With `'still'`, if the NPC cannot be made to stand (the game refuses its waiting schedule), the animation plays at once anyway and BLSE writes the reason to the log. The player and other non-NPC entities just get the sequence, without the holding (see below).

### `blse.stop_animation`

```python
blse.stop_animation(entity)   # -> 1 or 0
```

Ends an animation a mod started with `play_animation`. The NPC's own animation comes back at its next think; an NPC that was made to stand (`'still'`) ends its waiting schedule and goes back to its own plans.

- `entity`: index or handle.
- Returns `1` if a mod's animation was playing (or a `'still'` play was still waiting to start), `0` if none was, or no level runs.

```python
blse.stop_animation(npc)
```

Note: this does not stop the game's own animations; on props and the player there is nothing held to stop, so it returns `0`.

### `blse.animation`

```python
blse.animation(entity)   # -> dict or None
```

Reads what an entity plays right now. Use it to wait until a gesture is over, to check if your mod's animation still holds, or to find out which sequence the game picked.

- `entity`: index or handle of an entity with a model.
- Returns a dictionary, or `None` outside a level, for a missing entity or one without a model. Raises `RuntimeError` if memory runs out. The keys:
  - `'sequence'` (int): the number of the sequence the model plays;
  - `'name'` (str): its name;
  - `'activity'` (str or `None`): the activity that sequence is marked with, `None` if none;
  - `'npc_activity'` (str or `None`): the activity the AI plays now (characters only; `None` for other entities);
  - `'ideal_activity'` (str or `None`): the activity the AI wants to play next (characters only);
  - `'cycle'` (float): how far it has played, 0 to 1;
  - `'rate'` (float): the speed, 1.0 normal;
  - `'loops'` (int): 1 if it loops;
  - `'finished'` (int): 1 once a sequence that does not loop reached its end;
  - `'held'` (int): 1 while a mod's `play_animation` holds the NPC (also while a `'still'` play waits for the NPC to stand).

```python
a = blse.animation(npc)
if a and a['name'] == 'pole_strole_01' and a['finished']:
    blse.log('done')
```

### `blse.set_animation_rule` and `blse.animation_rules`

```python
blse.set_animation_rule(who, activity, sequences)   # -> 1 or 0
blse.animation_rules()                              # -> [(who, activity, sequences), ...]
```

A rule says: "when the game picks an animation for this activity on these NPCs, use one of mine instead". Unlike `play_animation`, the NPC keeps its AI: it walks, idles and fights as before, only with other animations. A mod uses it to give every prostitute a flirting idle, or one guard an aggressive walk. See [Rules: another animation for an activity](#rules-another-animation-for-an-activity) for the details.

- `who`: which NPCs, one of:
  - an entity (int, index or handle): that NPC only, until the level ends. An entity that does not exist returns `0`;
  - `'*'`: every NPC;
  - `'model:<text>'`: NPCs whose model path contains the text, case ignored (`'model:prostitute'`);
  - any other text: a classname (`'npc_VPedestrian'`) or a targetname (the name a map gives an entity), case ignored. At most 200 characters.
  - The player: only `'player'` (its classname), its name or the entity `1`; `'*'` and `'model:'` never match the player.
  - First person: `'viewmodel'`, `'viewmodel:<text>'`, `'hands'`, `'hands:<text>'` change the weapon's and the hands' animations you see in first person, and only those forms do; see [First person](#first-person-the-weapon-and-the-hands).
- `activity`: a name (`'ACT_WALK'`, case ignored) or a number (`9`, or `'9'`). An unknown activity returns `0`.
- `sequences`: one sequence name, or several separated by commas, spaces, tabs or `;` (one is chosen at random each time). `None` or `''` removes the rule for this `who` and activity.
- Returns `1` if the rule was set or removed (also when there was none to remove), `0` otherwise (unknown activity, missing entity, empty `who`, game version not recognized). Wrong argument types raise `TypeError`.
- **At the top of a script** (also after an engine restart), BLSE's animation support is not started yet: the game's `vampire.dll` finishes its setup after the scripts run. Rules made then are kept and applied, in order, once it starts; the call returns `1`, and `animation_rules()` lists them only from then on. The game registers its activity names only when the first level starts, so a rule naming an activity (`'ACT_IDLE'`) made before that waits until then (a number, `9`, applies at once). A rule whose activity turns out unknown, or all of them if animation is unavailable on this game build, is dropped then with a line in `blse.log`. The same holds for `set_anim_event_rule` and for plugins' filters added while they load.

`animation_rules()` lists the rules in the order they apply: `who` as given (an entity shows as `'#<handle>'`), the activity's name (or its number as text if it has no name), and the sequences joined with commas. Rules of plugins are listed too.

```python
blse.set_animation_rule('model:prostitute', 'ACT_IDLE', 'Stance_Flirt_Idle_1, Stance_Flirt_Idle_2')
blse.set_animation_rule(npc, 'ACT_WALK', 'knife_aggressive_walk')  # this NPC stalks
blse.set_animation_rule(npc, 'ACT_WALK', None)             # and walks again

for who, activity, sequences in blse.animation_rules():
    blse.log('%s %s -> %s' % (who, activity, sequences))
```

Notes: a rule can be set outside a level (at the top of a script, for example). Python's rules are removed when Python starts again with the engine; the scripts then set them again.

### `blse.activity_id` and `blse.activity_name`

```python
blse.activity_id(name)        # -> int or None
blse.activity_name(number)    # -> str or None
```

Turn an activity's name into its number and back. Useful to read numbers in the game's data or to check a name is right before making a rule.

- `name` (str): the activity's name, case ignored (`'act_walk'` works). A text of digits is taken as a number and returned if it is 0 to 8191.
- `number` (int): 0 to 8191.
- Return the number or the name, or `None` if the game does not know it (or the game version is not recognized).

```python
blse.activity_id('ACT_WALK')   # 9
blse.activity_name(9)          # 'ACT_WALK'
```

### Playing on an NPC

An NPC's AI puts its own animation back at every think. BLSE keeps a mod's animation against that until:

- it ends (played once), or `stop_animation`;
- the game changes the NPC's animation itself: it dies, flinches from a hit, is knocked back, starts a conversation or a scripted scene, or its schedule sets an activity;
- the level ends (loads and level changes included; animations are not saved).

Then the NPC's own animation comes back. Without `'still'` the NPC keeps doing what it did: one walking somewhere keeps walking while it plays (its feet slide). With `'still'` it stops at once and plays (the game's `SCHED_WAIT_FOR_SCRIPT`: it stands and waits; damage ends it); afterwards it goes back to its own schedules. A dead NPC, or one in a conversation or a scripted scene, refuses (0).

While the animation is held, BLSE also keeps the rate and the looping the mod asked for (the game resets both with every new sequence).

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

In detail: when one sequence is picked at random and this model does not have it, the game's own choice stays for that time. Plugins can also change the choice (after the rules); the [`blse.anim_chosen`](#blseanim_chosen) event tells you the final pick.

```python
blse.set_animation_rule('model:prostitute', 'ACT_IDLE', 'Stance_Flirt_Idle_1, Stance_Flirt_Idle_2')
blse.set_animation_rule(npc, 'ACT_WALK', 'knife_aggressive_walk')  # this NPC stalks
blse.set_animation_rule(npc, 'ACT_WALK', None)             # and walks again
```

A rule replacing a movement activity (`ACT_WALK`, `ACT_RUN`) with a sequence that does not move makes the NPC slide.

### Where rules apply

(0.7) A rule applies wherever the game picks a sequence **for an activity**, not only when an NPC's AI changes its activity:

| Where | Activities (examples) | Who |
|---|---|---|
| An NPC's activity change (b0.5.49) | `ACT_IDLE`, `ACT_WALK`, `ACT_RUN`, `ACT_DISPOSITION`, flinches, deaths, the knockback's first sequence (`ACT_KNOCKBACK_FLYING_INTO_BACK`) | NPCs |
| A gesture played over the body (the game's `AddGesture`) | a Discipline's `Gesture_Anim` on the characters it affects (Presence's `ACT_PRESENCE_DAZED`, Thaumaturgy's `ACT_CAST_..._LAYER_...`, from `vdata/system/disciplinetgt_*.txt`), the Tzimisce's tentacles | NPCs and the player |
| The melee attack a character makes (`ChooseMeleeAttackSequence`) | `ACT_MELEE_ATTACK` (75), `ACT_MELEE_ATTACK_2COMBO` (77), `ACT_MELEE_ATTACK_HEAVY` (78), `ACT_MELEE_ATTACK_FROMCROUCH` (79) | NPCs and the player (third person) |
| The rest of a knockback flight | `ACT_KNOCKBACK_FLYING_IDLE` (143), `ACT_KNOCKBACK_FLYING_LAND` (144), `ACT_KNOCKBACK_FLYING_WALL_HIT` (145), `_WALL_FALL` (146), `_WALL_LAND` (147) | NPCs |
| The player's own animations | its movement (`ACT_IDLE`, `ACT_WALK`, `ACT_RUN`, crouching, jumping), its knockbacks, its weapon layer | the player |

- **The player** is matched only by `'player'`, its name or the entity `1`: `blse.set_animation_rule('player', 'ACT_IDLE', 'my_idle')`. Its animations show in third person (and in mirrors); in first person the player's model is not drawn and you see the weapon's model and the clan hands, which have their [own rules](#first-person-the-weapon-and-the-hands).
- **Melee attacks**: the game picks among the attack sequences of the activity the one that can reach the target from where the attacker stands. For an NPC, a rule replaces that pick only when the game found an attack that can hit, and the game does not check the replacement's reach again: an attack with a shorter reach may miss. When the game finds none, the NPC asks for the activity itself and the activity rules apply there. The player uses its own chooser, intercepted at the weapon's committed choice call; valid picks follow rules even at the air. Player combo follow-ups are also covered: the requested activity is ACT_MELEE_ATTACK and the translated activity names the weapon. For example, `blse.set_animation_rule('player', 'ACT_MELEE_ATTACK_BASEBALLBAT', 'baseballbat_attack_W1')` replaces bat swings. The replacement must carry suitable attack events; reach is not rechecked. Damage and hit reactions come with the attack and its place in a combo: replacing every swing with the first, light attack (tested in game) also replaces the stronger combo hits, so keep replacements in the same tier (light for light, combo for combo, heavy for heavy) unless changing the balance is the point.
- **Knockback flights**: the game takes the next sequence of a flight by name from the sequence before it (the first sequence's description names its idle, the idle names its landing). A rule for the activity replaces that pick; when the model has no such link the game asks for the activity itself, where the same rule applies.
- [`blse.anim_chosen`](#blseanim_chosen) reports these picks too (with the same fields); tell them apart by the activity and, for the player, its handle.
- **First person**: the weapon's model and the clan hands you see in first person have their own rules, with their own `who` forms. See [First person: the weapon and the hands](#first-person-the-weapon-and-the-hands).
- Plugins can filter each kind of pick separately ([plugins](../plugins/world-and-data.md#add_animation_filter_ex)).
- Each place is checked by its bytes when the first rule is made; one that differs on your game version (a future patch) is skipped and named in `blse.log`, the others keep working.

```python
# The player stands with crossed arms when idle (a sequence a mod added to the player's models).
blse.set_animation_rule('player', 'ACT_IDLE', 'my_arms_crossed_idle')

# Every NPC's heavy melee attack becomes one of two new swings.
blse.set_animation_rule('*', 'ACT_MELEE_ATTACK_HEAVY', 'my_swing_a, my_swing_b')

# Knocked-back NPCs flail in the air with a mod's idle.
blse.set_animation_rule('*', 'ACT_KNOCKBACK_FLYING_IDLE', 'my_flail')
```

### First person: the weapon and the hands

(0.7) In first person you see two models: the weapon's own model (its `v_` model, for example `models/weapons/v_pistol.mdl`) and the clan hands that hold it. Each time a weapon plays an animation (draw, idle, fire, reload, a melee swing, holster), the game picks one sequence for the weapon and then one for the hands. Rules with these `who` forms apply there:

| `who` | Matches |
|---|---|
| `'viewmodel'` | every weapon's first-person model |
| `'viewmodel:<text>'` | a weapon whose classname is the text (`'viewmodel:item_w_colt_anaconda'`), or whose model path contains it (`'viewmodel:v_pistol'`); case ignored |
| `'hands'` | the clan hands, whatever the clan |
| `'hands:<text>'` | the hands whose model path contains the text, **or** the hands while they hold a weapon whose classname is the text (`'hands:item_w_thirtyeight'`) or whose model path contains it; case ignored |

- These forms apply **only** in first person, and in first person **only** these forms apply: `'*'`, `'model:'`, classnames, names, entities and `'player'` never change a first-person animation. (Before 0.7 `'viewmodel'` and `'hands'` were ordinary classnames or names; at the other places rules apply they still are.)
- `activity`: for the weapon, the activity the weapon sent (`ACT_VM_PRIMARYATTACK`, `ACT_VM_RELOAD`, `ACT_VM_IDLE`, `ACT_VM_DRAW`, ...). For the hands, the rule matches either the weapon's activity or the hands' own activity (the game turns the weapon's activity into one for the hands). Use `blse.sequences(weapon)` to see what a weapon model has; `blse.viewmodels()` gives the entities.
- Sequence names and numbers are the weapon's model's (for the weapon) and the hands model's (for the hands).
- **A plain `'hands'` rule changes every weapon's hands**, and a Discipline cast's too (all the game's clan hands share one model, `models/hands/male/shared/v_shared_male_hands.mdl` or the female one, with every weapon's hand animations in it). To change the hands of one weapon only, name the weapon: `'hands:item_w_thirtyeight'`.
- **Pair the weapon and the hands.** The game makes the hands follow the weapon: it picks the hands' variant with the same random number it used for the weapon. A rule only for the weapon leaves the hands on the game's variant, so the hands may not match the new weapon animation. Give a `'hands'` rule for the same activity too. When both rules list **the same number** of sequences, the hands take the sequence at the same position as the weapon's pick (first with first, second with second); otherwise each picks on its own.
- A rule sequence the model does not have keeps the game's choice. A view model's sequence number must be below 2048 (the game sends it to the screen in 11 bits); a higher one keeps the game's choice. When the game finds no sequence for an activity and a rule gives one, the weapon plays it.
- **Timing and events come with the sequence.** The weapon's next idle, and how soon it can fire or swing again, follow the length of the sequence it plays. Muzzle flashes, sounds, a reload's completion and a swing's hit come from the new sequence's events: a replacement without them has none. Keep replacements of the same kind (a fire for a fire, a reload for a reload).
- Only animations a weapon sends are covered. A Discipline cast goes through the same place (the game plays it through a casting weapon, for example `item_w_tzimisce2_head` with the `ACT_VM_PRIMARYATTACK_THAUMATURGY_*` activities), so rules apply to it too. When the model switches back after a cast or a weapon is put away, the game sets sequence 0 directly: that is not a pick, and rules do not change it.
- **New animations for the weapon**: `add_model_animations('models/weapons/v_pistol.mdl', 'models/mymod/v_pistol_extra.mdl')` adds sequences, which rules can then name; `replace=1` replaces the original sequences of the same name everywhere instead, without a rule. Register at the top of a script: weapon and hands models load when the map starts.
- Nothing is hooked until a first-person rule exists (or `report_viewmodel_picks` is on, or a plugin filters these picks). If the game's code there differs (another mod, another game version), `blse.log` says so and first-person rules do nothing; the other rules keep working.

```python
# A pistol fires with a mod's second firing sequence, and the hands follow it.
blse.set_animation_rule('viewmodel:v_pistol', 'ACT_VM_PRIMARYATTACK', 'my_fire_a, my_fire_b')
blse.set_animation_rule('hands:v_pistol', 'ACT_VM_PRIMARYATTACK', 'my_hands_fire_a, my_hands_fire_b')  # the pistol's hands only; same order: a with a, b with b

# New sequences come from an animation file registered at the top of the script.
blse.add_model_animations('models/weapons/v_pistol.mdl', 'models/mymod/v_pistol_extra.mdl')
```

| Function | |
|---|---|
| `blse.viewmodels()` | `(weapon, viewmodel, hands)`: the player's active weapon and its two view models (the weapon's, the clan hands') as entities, each `None` if missing; `None` without a level |
| `blse.report_viewmodel_picks(on=1)` | While on, first-person picks are also reported as [`blse.anim_chosen`](#blseanim_chosen). Counted: every `1` needs its own `0`. Returns 1, or 0 if first person cannot be hooked on this game version |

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

### `blse.add_model_animations`

```python
blse.add_model_animations(target, anim_mdl, replace=0)   # -> 1 or 0
```

Registers an animation file to be added to a model (or to every model that includes it) the next time the engine loads that model. Use it at the top of your script so it is in place before the first level loads.

- `target` (str): the model to change, a `.mdl` path as the game names it (`models/...`; case and `/` or `\` do not matter; `models/` is added if missing). A shared model that other models include means every model that includes it directly (see the list below).
- `anim_mdl` (str): your animation file, also a `.mdl` path.
- `replace` (int, optional): `0` (default) adds the sequences next to the model's own; `1` replaces the model's sequences of the same names (see "Replacing" below).
- Returns `1` when registered, `0` if the feature is not available on this game build. Raises `ValueError` if either path is not a `.mdl` path, or if `target` and `anim_mdl` are the same file. Registering the same pair again only changes `replace`.

```python
blse.add_model_animations('models/character/shared/female/npc_allsequences.mdl',
                          'models/mymod/female_idles.mdl', 1)
```

Note: if the model is already loaded, it gets the file only at its next load, usually the next game start (BLSE logs this).

### `blse.model_animations`

```python
blse.model_animations([text])   # -> [(target, file, mode, who, models), ...]
```

Lists the registered animation files: from Python, from plugins and from `blse/animations.txt` files. Use it to check that your registration took effect.

- `text` (str, optional): only registrations whose target or file path contains this text (case ignored). Left out: all.
- Returns a list of tuples:
  - `target` (str): the model path as BLSE stores it (lower case, `/`);
  - `file` (str): the animation file;
  - `mode` (str): `'add'` or `'replace'`;
  - `who` (str): who registered it: `'python'`, the plugin's name, or `'mod <folder>'` for a mod folder's `animations.txt`;
  - `models` (list of str): the loaded models it was actually added to so far.

```python
for target, file, mode, who, models in blse.model_animations('mymod'):
    blse.log('%s %s %s: %d models' % (mode, file, target, len(models)))
```

### How adding and replacing work

- **Targets**: paths as the game names them (`models/...mdl`; case and `/` or `\` do not matter; a path without `models/` gets it). A model other models include (any file under `models/character/shared/`, or one BLSE has seen in another model's include list) means **every model that includes it directly**: 58 male and 35 female NPC models include their `npc_allsequences.mdl`. The shared file itself never gets the include (the numbers inside every tree using it would shift). Any other target gets it itself.
- **Adding**: the new sequences are found by name (`play_animation`, `lookup_sequence`, `set_animation_rule`, scripted sequences, choreography) and, if they carry an activity, join the game's choice for that activity. Two mods adding the same name to one model: the first in load order is found (logged).
- **Replacing** (`replace=1`): every sequence of the animation file replaces the original of the same name, which BLSE renames `<name>@orig` (still playable by that name) and takes out of the activity choice. For a shared target the originals are hidden in the whole tree it includes (e.g. a male replacement in the male files only), and every model whose tree uses a file with a hidden original gets the replacement too (the player's model, characters that include such a file directly; logged). For an exact model only its own sequences are replaced: to replace an animation that comes from a shared file, target the shared model. Two mods replacing the same name: the later registration wins (logged).
- **When**: register before the model loads: at the top of a script (scripts run at startup), from a plugin's load, or with a data file (below). A model already loaded gets it at its next load, which is usually the next game start (the engine keeps models across maps and saves; BLSE logs it). Python's registrations are made again by the scripts at each Python start.
- **The file** must be a version 2531 (VTMB) `.mdl` with the bone names of the skeleton it animates (`Bip01 ...`): bones the target lacks are ignored (the engine prints `chained model ... has a bone ... that isn't in chaining model ...`), target bones the file lacks are not animated by it. At most 24 pose parameters. A missing file is skipped by the engine ("Model ... not found!").
- **Saves**: sequence numbers are saved. A save made with an animation mod and loaded without it may hold numbers past a model's end: after every load from a save BLSE gives such characters sequence 0 (logged; their AI picks its own animation at once). The game alone does not do this: load a save made while a character played an added animation with BLSE installed.
- Console: `anim_models [text]` lists the registrations and every loaded model BLSE changed, with its added files and hidden sequences.

### Without code: blse/animations.txt

A mod folder may hold `blse/animations.txt`, read at startup in load order (before plugins and scripts): one registration per line, `<target> <animation file> [replace]`; `#` or `//` start a comment; paths with spaces in `"quotes"`. The file may be at most 1 MB; lines that are not two `.mdl` paths are skipped and written to the log.

```
# my_mod/blse/animations.txt
models/character/shared/male/npc_allsequences.mdl     models/my_mod/male_dances.mdl
models/character/shared/female/npc_allsequences.mdl   models/my_mod/female_idles.mdl   replace
```

Making the animation file needs the model tools modders already use for whole-model animation mods (decompile with Crowbar, compile back to version 2531): keep the skeleton and the new sequences, drop the meshes.

### Console command `anim_models`

```
anim_models [text]
```

Typed in the game's console: lists every registration (from Python, plugins and `animations.txt` files) and every loaded model BLSE changed so far, with the files added to it and the sequences hidden by a replacement. With `text`, only lines containing it. Use it to see why your animation does not show up (wrong path, model not loaded yet).

## Events

Listen only while needed: the hooks behind them are installed with the first listener, and some are frequent. Python gets them at the next safe point.

| Event | Payload |
|---|---|
| `blse.anim_started` | `handle, cls, name, seq, seqname, activity, previous = data.split('\0')`: an entity's sequence (re)started (also the game's own); `activity` and `previous` (the sequence before) may be `''` |
| `blse.anim_ended` | `handle, cls, name, seq, seqname, activity, how = data.split('\0')`: `how` is `'finished'` (it reached its end) or `'interrupted'` (another sequence replaced it first). A looping sequence (walk, idle) never finishes: it ends when another one replaces it |
| `blse.anim_chosen` | `handle, cls, name, activity, translated, seqname, changed = data.split('\0')`: an NPC's AI picked a sequence for an activity; `translated` is the activity after the game's weapon translation, `changed` `'1'` if a rule or filter changed the game's choice. Since 0.7 also gestures, melee attacks, knockback flights and the player. Very frequent |
| `blse.anim_event` | (0.7) `handle, cls, name, seq, seqname, event, options, cycle, outcome = data.split('\0')`: a model's animation fired an event (a footstep, a sound); `outcome` is `'kept'`, `'changed'` or `'blocked'`. See [Model animation events](#model-animation-events) |

Every entity with a model sends `anim_started` and `anim_ended` (props too): compare the handle.

All fields are text. `handle` is the entity's handle as a number in text (use `int(handle)` to pass it to other functions); `cls` its classname; `name` its targetname (`''` if it has none); `seq` the sequence number as text; `seqname` its name; `activity` the activity it is marked with (`''` if none).

```python
def on_ended(topic, data):
    handle, cls, name, seq, seqname, activity, how = data.split('\0')
    if seqname == 'pole_strole_01' and how == 'finished':
        blse.log('%s finished dancing' % name)

blse.subscribe('blse.anim_ended', on_ended)
```

### `blse.anim_started`

Fires when any entity with a model starts a sequence (or starts the same one again), whether the game or a mod started it. Use it to react when a character begins a gesture.

Payload, in order: `handle`, `cls`, `name`, `seq`, `seqname`, `activity`, `previous` (the name of the sequence it played before, `''` if none or if the entity had not played a frame yet).

```python
def on_started(topic, data):
    handle, cls, name, seq, seqname, activity, previous = data.split('\0')
    if int(handle) == watched and activity == 'ACT_LAP_DANCE':
        blse.log('the dance begins')

blse.subscribe('blse.anim_started', on_started)
```

### `blse.anim_ended`

Fires when a sequence ends: either it reached its end (`how` is `'finished'`, only for sequences that do not loop) or another sequence replaced it first (`'interrupted'`). Use it to start the next step of a scene when a gesture is over.

Payload, in order: `handle`, `cls`, `name`, `seq`, `seqname`, `activity`, `how`. See the example under the [Events](#events) table.

Note: an animation that finished and is then replaced does not send a second `'interrupted'` event.

### `blse.anim_chosen`

Fires each time an NPC's AI picks a sequence for an activity, after BLSE's rules and plugins' filters. Use it while you write rules, to see which activities an NPC asks for and what it gets. It fires very often (many times a second per NPC): unsubscribe when you are done.

Since 0.7 it also fires for the other [places rules apply](#where-rules-apply): gestures, melee attacks, knockback flights and the player (compare the handle with `blse.look_target()` or the player's). For those, `translated` is the activity itself, except for the player: there `activity` is what the game asked for and `translated` what it turned it into (by weapon, crouching).

First person is reported only while some mod uses it: a first-person rule exists, `blse.report_viewmodel_picks(1)` is on, or a plugin filters first-person picks. Listening alone never turns it on, so a mod that only listens sees no new events. Then each weapon animation gives two events: the weapon (`handle` and `cls` of the weapon, `item_w_...`; `activity` and `translated` both the activity sent) and the hands (`cls` `'viewmodel'`; `activity` the weapon's, `translated` the hands'). Compare the handles with `blse.viewmodels()`. A weapon that sends the same idle again is reported each time.

Payload, in order: `handle`, `cls`, `name`, `activity` (what the AI asked for), `translated` (the activity after the game turned it into a weapon-specific one, e.g. a walk with a pistol), `seqname` (the sequence finally used), `changed` (`'1'` if a rule or filter changed the game's choice, else `'0'`).

```python
def on_chosen(topic, data):
    handle, cls, name, activity, translated, seqname, changed = data.split('\0')
    if int(handle) == npc:
        blse.log('%s -> %s (%s)' % (activity, seqname, changed))

blse.subscribe('blse.anim_chosen', on_chosen)
```

## Model animation events

(0.7) A model's animations carry **events**: points in a sequence where something happens, written into the model by its maker. When an animation passes such a point, the game handles the event: an NPC's foot makes a step sound, a scripted sequence fires an output, a weapon swing hits. With BLSE a mod can see these events, block them or turn them into other events, per NPC, class or model.

Come here when a mod should react to a precise moment of an animation (the hand reaches the door, the foot lands), silence or replace the steps of one character, or keep a new animation from firing the events of the one it replaces.

| Event numbers | What the game does with them |
|---|---|
| 2050, 2051 | NPC footsteps (left, right): a step sound |
| 2052, 2053 | NPC heavy footsteps |
| 1000-1010 | Script events: the end of a scripted sequence, a named output it fires, sounds and sentences |
| 2001-2053 (others) | Other NPC events; their meaning depends on the NPC kind |
| 2070, 2071 | Switch one of the model's swinging bone chains off and on (the options name its first bone) |
| 3000-3999 | Weapon events (the weapon in the hand handles them: a swing, a shot) |
| 4005 | Play a sequence of the activity given in the options |
| 4006, 4007, 4020, 4100-4102 | VTMB's own (4100-4102 attach an extra model named in the options) |

Numbers from 5000 up are **client events** (sounds the client plays, muzzle flashes, blood and other effects): the game runs them in another part of its code and they never pass BLSE. The player's own footsteps come from the game's movement code, not from events. Event numbers and options are what the model's maker wrote: look at a model's events with a model viewer or with `blse.anim_event` (below).

### `blse.set_anim_event_rule` and `blse.anim_event_rules`

```python
blse.set_anim_event_rule(who, event, action)   # -> 1 or 0
blse.anim_event_rules()                        # -> [(who, event, action), ...]
```

A rule says: "when an entity matching `who` fires `event`, do `action` instead".

- `who`: an entity (int, index or handle: that entity only, until the level ends), `'*'` (**every entity** with a model: NPCs, the player, props), `'model:<text>'` (models whose path contains the text; also the player's), or a classname or targetname, case ignored.
- `event` (int, or a text of digits): the event's number, 0 to 999999. Anything else raises `ValueError`.
- `action` (str):
  - `'block'`: the game does not handle the event (no step sound, no output);
  - `'<number>'`: the game handles it as that event instead (`'2052'`: a heavy step);
  - `'<number> <options>'`: that event with these options (at most 63 characters);
  - `'* <options>'`: the same event with these options;
  - `None` or `''`: removes the rule for this `who` and event.
  Another text raises `ValueError`.
- Returns `1` if set or removed, `0` if the events cannot be watched on this game version (logged), or the entity does not exist.

`anim_event_rules()` lists the rules in the order they apply: `who` as given (an entity shows as `'#<handle>'`), the event number, and the action as text. The first rule matching the event and the entity applies. Plugins' filters run after the rules and may change the result. Python's rules are removed when Python starts again with the engine; set them again from your script.

```python
# The guard named smith walks without a sound.
for step in (2050, 2051, 2052, 2053):
    blse.set_anim_event_rule('smith', step, 'block')

# Every prostitute's steps become heavy steps.
blse.set_anim_event_rule('model:prostitute', 2050, '2052')
blse.set_anim_event_rule('model:prostitute', 2051, '2053')
```

### `blse.anim_event`

Fires when a model's animation reaches an event, before the game handles it (and whether a rule or filter blocked or changed it). Python gets it at the next safe point, a moment later: it can react, not block (use a rule for that).

Payload, in order: `handle`, `cls`, `name`, `seq` (the sequence that fired it, as text; for a gesture over the body, the gesture's sequence), `seqname`, `event` (its number as text), `options` (its options text, `''` if none), `cycle` (where in the sequence, `'0.000'` to `'1.000'`), `outcome` (`'kept'`: the game handled it as it was; `'changed'`: a rule or filter changed it; `'blocked'`). `event` and `options` are the model's own, before any change.

```python
def on_event(topic, data):
    handle, cls, name, seq, seqname, event, options, cycle, outcome = data.split('\0')
    if seqname == 'my_door_open' and event == '1003':
        blse.fire_input(door, 'Open')      # the hand reached the handle

blse.subscribe('blse.anim_event', on_event)
```

Notes: it fires for every entity with a model and every event (many per second in a crowded street): subscribe only while you need it. A footstep event of a running NPC fires about twice a second. Nothing is hooked until the first rule or subscriber. Events of gestures (the layers played over the body) are reported too, when that part of the game's code is as BLSE knows it (else only the entity's own sequence's, logged once).

## Bones the game moves by itself

Hair, coat tails and breasts of many character models swing by themselves: the game's *physics chains*, a table in the model (not the `.phy`). Their console variables (`bc_override`, `bc_maxangle`, `bc_spring`, `bc_damp`, `bc_gravity`, `bc_ground`, `bc_fade`) can be set with `blse.set_cvar`; with `bc_override 1` the others replace every chain's own values.

```python
blse.set_cvar('bc_override', '1')   # the bc_ values below now apply to every chain
```
