# Effects: particles and screen overlays

(0.7) Two kinds of effects:

- **Particle effects** (`blse.fx_*`): the game's own particle definitions (the files in `particles/`, such as `barrelfireemitter` or `d_bloodbuff_view_emitter`) shown at a place in the level, on a character's bone, or on the screen. Fire on an NPC's hand, a glowing aura around the player, blood spraying from a wound, ravens flying across the screen.
- **Screen overlays** (`blse.screen_effect`): a full-screen material drawn the way the game draws its Discipline looks (the red tint of blood vision, Obfuscate's shimmer, Auspex's blur), under the HUD, at full resolution. A frenzy tint, a poison haze, a "you are hidden" shimmer.

A first example: fire on the head of the character you look at, and a red tint for three seconds.

```python
import blse

def burn(name, args):
    t = blse.picker_target()                       # what the crosshair is on
    if not t or t[2] <= 1:
        return blse.console_print('look at a character\n')
    blse.fx_start('burn', 'barrelfireemitter', ('entity', t[2], 'bone', 'Bip01 Head'), {'life': 10})
    blse.screen_effect('tint', 'effects/redvision', 0.6)

blse.add_command('burn', burn, 'burn: sets the target on fire')
```

**Read this first**

- **Ids belong to your script.** Each effect and each overlay has an id you choose (1-63 characters). Starting an effect with an id you already use replaces it. Other mods have their own ids: two mods never stop or replace each other's effects.
- **Nothing is saved.** Effects live in BLSE, not in the save. What happens at level changes and loads depends on the place (table below). A mod that wants an effect back after a load starts it again at `blse.after_load`.
- **The definition must exist** as `particles/<name>.txt` (the game's folders, `.vpk` packs or a mod folder). BLSE checks the file first and tells the game about it (precaching). A new definition reaches the drawing side one frame later: BLSE waits for it by itself.
- **The game's precache table holds 256 definitions** and the game stops (Host_Error) when a level adds one too many. BLSE never fills the last 16 places: when the table is that full, `fx_start` returns `0` and `blse.log` says so.
- **Main thread only**, like all `blse` functions. Effects need a running level; screen effects and overlays may be started before (they show once a level runs).
- **Unavailable on a game build BLSE does not recognize.** Then `blse.fx_available()` is `0`, `blse.fx_status()` says why, and nothing is drawn. The rest of BLSE keeps working.
- **Limits**: 512 world and entity effects (BLSE expands `client.dll`'s 128-slot particle pool to 640 total slots, leaving 128 slots of headroom for the game's own client effects; falls back to 64 on builds where pool expansion cannot install), 16 screen effects in all (every mod together), and 16 screen overlays.

| Place | Example | Drawn | Level change | Load | Saved |
|---|---|---|---|---|---|
| `world` | a fire on a table | with the world: hidden by walls | ends | ends | no |
| `entity` | sparks on a hand | follows the bones | ends | ends | no |
| `screen` | blood drops on the screen | over the world, under the HUD, first person | kept (made again) | kept (made again) | no (BLSE keeps it) |
| overlay | a red tint | over everything but the HUD | kept | kept | no (BLSE keeps it) |

"Ends" means BLSE removes the effect from its list (`fx_list` no longer has it); "kept" means BLSE makes it again by itself in the next level.

## Particle effects

### `blse.fx_start(id, definition, place[, options])`

Starts a particle effect. Returns `1` when it runs (or is about to: a definition precached this frame and an entity spawned this frame are waited for, up to 2 seconds; a screen effect started while no level runs waits for the next level). Returns `0` when it cannot run, with the reason in `blse.log`: no level, no such definition file, no such entity or bone, the precache table nearly full, too many effects.

- `id` (string, 1-63 characters): your name for the effect.
- `definition` (string): the particle definition's name, the file name in `particles/` without `.txt`. Letters, digits, `_`, `.` and `-`.
- `place` (tuple): where it shows. One of:
  - `('world', x, y, z)` or `('world', x, y, z, pitch, yaw, roll)`: a position in the level (units; see `blse.entity_position`, `blse.camera_view`). The angles turn emitters that spray in one direction (default `0, 0, 0`).
  - `('entity', entity, kind)` or `('entity', entity, kind, name)`: on an entity (an index such as `1` for the player, or a handle). `kind`:
    - `'origin'`: at the entity's origin (usually its feet); BLSE moves the effect with it every frame.
    - `'bone'`: on the bone `name` (`'Bip01 Head'`, `'Bip01 R Hand'`; list them with `blse.bones(entity)`). Follows the animation.
    - `'attachment'`: on the model attachment `name` (a point the model defines, such as a weapon's `'muzzle'`).
    - `'hitbox'`: over the hit boxes (`name`: a bone; leave it out for the first).
    - `'tree'`: along the whole skeleton (an aura); `'tree_colors'`: the same with the definition's colours per bone.
  - `('screen',)` or `('screen', kind)`: on the screen, through the player's hands. `kind`: `'center'` (default), `'border'`, `'bottom'` (bottom and sides), `'random'`. Drawn in first person; `third_person` adds third person.
- `options` (dict, optional; all keys optional):
  - `'rate'` (0-16, default 1): how many particles it emits, as a multiple of the definition's own rate.
  - `'size'` (0-4, default 1): particle size, as a multiple.
  - `'alpha'` (0-1, default 1): opacity.
  - `'color'` (`'#RRGGBB'`, default `'#FFFFFF'`): multiplies the definition's colours (white keeps them; `'#FF0000'` keeps only red). It tints, it does not repaint: a colour the particles do not have turns them dark, so green on red blood particles is almost invisible. For a strongly different colour, use a definition with light (white or grey) particles.
  - `'third_person'` (0 or 1, screen effects only): also draw it when the camera is in third person.
  - `'life'` (seconds, 0-3600; `0` = until stopped): the effect stops by itself after this time (game time: pauses do not count). Its particles then fade out.
  - `'until_death'` (0 or 1, entity effects only; default 0): `1` stops the effect when the entity dies (its health reaches 0). With `0` an effect stays on the body until the entity is removed: a dead NPC's corpse usually fades away, but with a mod that keeps corpses (such as a no-despawn tweak) it stays, and so does the effect. Use `1` for things like a burning aura that should go out with the NPC. Only a death while the effect runs counts: on something that has no health (most props) or is dead already (a corpse), the effect simply stays.

Raises `ValueError` or `TypeError` for a malformed place or option, an invalid id or definition name.

```python
p = blse.entity_position(1)
blse.fx_start('campfire', 'barrelfireemitter', ('world', p[0] + 100, p[1], p[2]))
blse.fx_start('aura', 'd_bloodbuff_view_emitter', ('entity', 1, 'tree'), {'color': '#FF2020', 'rate': 0.5})
blse.fx_start('blood', 'd_bloodbuff_view_emitter', ('screen', 'border'), {'life': 4})
```

### `blse.fx_move(id, place)`

Moves an effect. A `world` effect moved to another `world` place moves the emitter (its particles already in the air stay where they are). Any other change of place (another entity, another bone, the screen) starts the effect again there, with its definition and options. Returns `1` or `0` (no such effect, the new place failed).

### `blse.fx_options(id, options)`

Changes the options given (same keys as `fx_start`); the others keep their values. `rate`, `size`, `alpha` and `color` change a running effect; `third_person` starts a screen effect again. Returns `1` or `0`.

### `blse.fx_stop(id[, now])`

Stops an effect. Without `now` (or `now=0`) it stops emitting and its particles fade out as they would; with `now=1` it disappears at once. Returns `1`, or `0` if there is no such effect.

### `blse.fx_list()` and `blse.fx_state(id)`

`fx_list()` returns the ids of your script's effects. `fx_state(id)` returns a dict, or `None` if there is no such effect:

| Key | Meaning |
|---|---|
| `'definition'` | the definition |
| `'place'` | the place, as a tuple like the one given |
| `'running'` | `1` when the game shows it now |
| `'pending'` | `1` when it waits (a new precache, a load) |
| `'age'` | seconds it has run |
| `'life'`, `'rate'`, `'size'`, `'alpha'`, `'color'`, `'third_person'`, `'until_death'` | the options |
| `'error'` | why the last try to make it failed (`''` if none) |

An effect leaves the list when it stops by itself: a one-shot definition finished, its `life` ran out, its entity was removed, or its level ended.

### `blse.precache_particle(definition)`

Tells the game about a definition before you need it (the first `fx_start` then shows it in the same frame). Returns `1` (it is precached now or was already), or `0` (no level, no such file, the table nearly full).

### `blse.view_model([index])`

The handle of the player's view model (`0`, the default: the first-person hands and weapon; `1`: the second one), or `None` outside a level. Use it with `spawn_entity` to put a server effect on the hands.

### `blse.fx_available([kind])` and `blse.fx_status([kind])`

`fx_available` returns `1` if effects of that kind work on this game build (`'world'`, the default, and `'entity'` use the same code; `'screen'` other code). `fx_status` returns `''` or why not.

## Screen overlays

### `blse.screen_effect(id, material[, alpha[, options]])`

Draws `material` over the whole screen, after the world and the first-person hands, under the HUD and BLSE's own overlay, at full resolution. The game's Discipline looks are drawn the same way and at the same point. Overlays of every mod are drawn, in `order`, so two mods never take the screen from each other.

- `id` (string, 1-63 characters): your name for the overlay.
- `material` (string or `None`): a material path without `materials/` and `.vmt`, such as `'effects/redvision'` or `'mymod/frost_edge'`. `None` removes the overlay.
- `alpha` (0-1, default 1): opacity.
- `options` (dict, optional):
  - `'color'` (`'#RRGGBB'`, default white): colour multiplied in.
  - `'blur'` (a radius, 0-0.05, default 0): how far the picture is smeared, in fractions of the screen. Only materials with `$blur` blur (`blse.log` says so when the material has none). The game uses 0.005 for red vision, 0.002 for Obfuscate and Blood Shield, 0.004 for Auspex.
  - `'expand'` (0-1, default 0): pulls the picture in from the edges (a zoom; Celerity uses this).
  - `'frame'` (default `'full'`): what a material that shows the screen itself (tinted, blurred, distorted) sees:
    - `'full'`: this frame at full resolution, as the game's red vision does. Sharp and anti-aliased; one full-screen copy per frame for all overlays together.
    - `'delay'`: the game's 512x512 copy, refreshed a few times a second, as Obfuscate, Blood Shield and Auspex use it: soft and slightly trailing, the game's own look for those. With anti-aliasing switched on in the game, the graphics card may refuse this copy (it then shows an old picture): prefer `'full'`.
    - `'none'` (or `0`): no copy, for materials that only draw their own texture.
  - `'order'` (-100 to 100, default 0): lower numbers draw first (under the others); equal numbers in the order made.

Calling it again with the same id changes the overlay (options not given keep their values). Returns `1`, or `0` (no such material, on a build without overlays). Raises `ValueError` for a malformed id, material path (no `..`, no drive) or option.

A mod's own material is a `.vmt` in its mod folder (`materials/mymod/frost_edge.vmt`), for example an `UnlitGeneric` texture with transparency. The game's own overlay materials, with the settings the game itself uses:

| Material | Look | Settings the game uses |
|---|---|---|
| `effects/redvision` | red tint of the whole picture | alpha 1, `'blur': 0.005`, `'frame': 'full'` |
| `effects/Obfuscate_overlay` | shimmering, washed-out picture | alpha 0.6, `'blur': 0.002`, `'frame': 'delay'` |
| `effects/Bloodshield_overlay` | Blood Shield tint | alpha 0.6, `'blur': 0.002`, `'frame': 'delay'` |
| `effects/insight_blur` | Auspex's soft blur | alpha up to 0.99, `'blur': 0.004`, `'frame': 'delay'` (or `'full'`). **Without a blur radius it draws the picture unchanged: nothing to see** |
| `effects/motion_blur` | Celerity's streaks | `'expand'` around 0.15 (the game: 0.5 times its Celerity level fraction) |

```python
blse.screen_effect('frenzy', 'effects/redvision', 0.8, {'order': 5})
blse.screen_effect('hidden', 'effects/Obfuscate_overlay', 0.5, {'color': '#8080FF'})
blse.screen_effect('frenzy', None)              # removes it
```

### `blse.screen_effect_alpha(id, alpha)`

Changes only the opacity (0-1) of an existing overlay: cheap enough to call every frame for a fade. Returns `1` or `0`.

```python
left = [2.0]
def fade_out(topic, data):
    left[0] = left[0] - 1.0 / 60
    if left[0] <= 0:
        blse.screen_effect('flash', None)
        blse.unsubscribe(token[0])
    else:
        blse.screen_effect_alpha('flash', left[0] / 2.0)
token = [blse.subscribe('blse.game_frame', fade_out)]
```

### `blse.screen_effects()` and `blse.screen_effect_status()`

`screen_effects()` returns the ids of your script's overlays. `screen_effect_status()` returns `''` when overlays work on this build, or why not.

## Behaviour in detail

- **Level change and load.** World and entity effects end: the game empties its list of client-side emitters. Screen effects and overlays stay: at the first frame of the next level BLSE removes any screen effect entities of its own that came along (or back, from a save) and makes them again.
- **Saves.** Screen effects are made through the game's player input `PlayHUDParticle`, which creates an entity; BLSE switches those off just before a save and on again right after, so a save made with BLSE never shows an effect that nothing would stop when loaded without BLSE.
- **Engine restart (`_restart`).** Your script runs again and its effects and overlays are gone: make them again when the script starts. Plugins' effects stay.
- **An entity that goes away** takes its effects with it (the game stops a bone effect whose parent is gone; BLSE stops an `origin` effect).
- **The game's own `PlayHUDParticle`** (maps and Disciplines use it, one effect at a time) keeps working: BLSE gives the player's effect slot back after each of its own. Mods see BLSE's calls as `blse.entity_input` events with the input `PlayHUDParticle`.
- **Other mods' hooks.** A plugin that hooks one of the game functions effects use, through BLSE (Engine Fixes' orphan particle fix hooks client.dll's particle simulate at the first level), does not turn effects off: BLSE checks the code as it was before the hook and calls the function through it. Engine Fixes then also frees BLSE's entity effects whose entity is gone, which BLSE does anyway.
- **Particles are cut by walls** for world and entity effects (they are drawn with the world). Screen effects are not.
- **Not available yet**: effects at a place in camera space (`'view'`), effects inside a [3D scene](scenes.md) (`'scene'`), coloured dynamic lights without an entity. A light that follows an NPC: spawn the game's `light_dynamic` with `spawn_entity` and parent it to the NPC.

## Examples

A torch in the player's hand that burns for a minute, visible in third person and mirrors:

```python
blse.fx_start('torch', 'barrelfireemitter', ('entity', 1, 'bone', 'Bip01 R Hand'), {'life': 60, 'size': 0.4})
```

A frenzy look: red overlay and blood at the screen's edge, made again after loads by BLSE, ended by the mod:

```python
def frenzy(on):
    if on:
        blse.screen_effect('frenzy', 'effects/redvision', 0.7)
        blse.fx_start('frenzy_blood', 'd_bloodbuff_view_emitter', ('screen', 'border'))
    else:
        blse.screen_effect('frenzy', None)
        blse.fx_stop('frenzy_blood')
```

## Split mode (0.7.2)

- **Works from either process:** world effects, entity effects (origin, bones, attachments, hit boxes, skeletons), screen effects and screen overlays (`screen_effect`) work whether called from the world copy or the game window copy.
- **Screen places** are made by the world process (window-local calls are forwarded there; mirrored calls do not duplicate them).
- **World `fx_state` / `fx_list`:** in the world process, `fx_state` reports what was sent to the game window (`running` is `1` once sent while linked). Screen overlays survive level changes and are replayed to the window automatically. See [Two game processes](process-split.md).
