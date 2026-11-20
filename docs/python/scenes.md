# 3D scenes: game models in the HUD overlay

(0.7) A scene is a rectangle of the [HUD overlay](interface.md) in which BLSE draws game models (`.mdl`) with the scene's own camera and lights. Use it for a lockpicking screen with a 3D lock and picks, an item turning in a menu, a character preview, a trophy, a map pin made of a model.

Scenes are drawn every rendered frame, on top of the world, by the client only:

- **No lag, no walls.** A model staged in the world (a `prop_dynamic` teleported in front of the camera) lags behind the view and can go into walls; a scene does neither.
- **Nothing is spawned or saved.** The models exist only in the scene. Saving, loading and level changes do not touch them.
- **Animated in real time**, also while a menu pauses the game.

A first example: a lockpick turning in the middle of the screen.

```python
import blse

def show(name, args):
    blse.hud_box('demo_bg', 0.35, 0.3, 0.3, 0.4, '#000000A0')
    blse.scene_set('demo', 0.35, 0.3, 0.3, 0.4)                      # framed from all its models
    blse.scene_model('demo', 'pick', 'models/weapons/lockpicks/world/w_lockpicks.mdl')
    blse.subscribe('blse.game_frame', turn)

angle = [0.0]
def turn(topic, data):
    angle[0] = (angle[0] + 2.0) % 360.0
    blse.scene_model('demo', 'pick', None, 0, 0, 0, 0, angle[0], 0)  # None: keep the model, move it

blse.add_command('demo3d', show, 'demo3d: a turning lockpick')
```

**Read this first**

- **Scenes are HUD overlay elements.** The id space, drawing order (later elements on top), `hud_remove`, `hud_clear`, `hud_in_menus` and `hud_clickable` work for them as for boxes. Draw a `hud_box` first for a backdrop and text after the scene to put it on top of the models.
- **Only the depth is cleared**: what was drawn before the scene (a box, the world) shows behind the models unless you set a clear colour (`scene_clear`).
- **Models must exist.** `scene_model` checks the file (in the game's folders, `.vpk` packs and mod folders) and returns `0` with a line in `blse.log` if it is missing or not a studio model. It never falls back to the game's error model.
- **Loading is synchronous.** The first `scene_model` of a model the level does not use loads it at once (a short hitch). Add the models when your screen opens, not in the first frame you need them.
- **Main thread only**, like all `blse` functions. Scenes work at the main menu too (`hud_in_menus`), but most mods show them in a level.
- **Unavailable on a game build BLSE does not recognize.** Then `blse.scene_available()` is `0`, `blse.scene_status()` says why, every scene stays empty and the rest of the HUD overlay keeps working.
- **Limits**: 16 scenes in all, 16 models a scene, 4 point lights a scene.
- **Loaded models stay loaded until the game exits.** The engine keeps a table of every model it has loaded, at most 1024, and stops the game when it is full. Removing a scene or an object does not free a model's place: the engine itself only frees model places when the game exits (and `_restart`). BLSE cannot safely give places back, so it limits what it adds instead:
  - A model the engine already knows (the map uses it, or it was shown before) is always allowed.
  - A **new** model is refused once the engine knows 768 models, or once BLSE added 384 new models since the game started. The rest is left for the maps.
  - A refused `scene_model` returns `0` and changes nothing; `scene_sequences` returns `None`; an included animation file that is refused is skipped (the model draws, without those animations). `blse.log` says why (the first 32 times) and `blse_debug` shows the numbers on its `models:` line.
  - So a mod that shows many different models (a clothing shop, a model browser) should reuse a small set, not show hundreds of different models in one session. `scene_bodygroups` does not load the model at all (it reads the file).

## Coordinates

A scene has its own space in game units (Source's axes: +X forward, +Y left, +Z up). Models are placed in it; the camera looks at them. Nothing in the scene relates to the level's coordinates.

- `pitch, yaw, roll` in degrees, as everywhere in the game. A camera at yaw 0 looks along +X; at yaw 180 along -X.
- Without `scene_camera`, the camera frames all visible models together the way the game's character-sheet model panel does: it sits on the model's +X side, looking back at it (yaw 180), far enough for all of them (as they are turned and scaled) to fit the picture, also in a wide rectangle.
- Without `scene_light`, one point light sits above and in front of the framed model (the model panel's light).
- With [light from the world](#light-from-the-world-blsescene_world_light-blsescene_world_light_state), the level's lights are placed around the middle of the models, turned to match the player's view.

## Functions

### `blse.scene_set`

```python
blse.scene_set(id, x, y, w, h[, options])   # -> 1 or 0
```

Makes the scene or moves its rectangle (`x, y, w, h` are fractions of the screen, like `hud_box`). An element of another kind with the same id becomes a scene.

`options` (dict, all optional):

| Key | Value |
|---|---|
| `'fov'` | Horizontal field of view in degrees, 1-170 (default 40) |
| `'ortho'` | `> 0`: orthographic view, this many units high (default `0`: perspective) |
| `'near'`, `'far'` | Clipping distances (default 1 and 4096; the near distance shrinks for small framed models) |
| `'camera'` | `(x, y, z, pitch, yaw, roll)` or `(x, y, z)`, or `None` for the automatic camera |
| `'ambient'` | Light from every side, `'#RRGGBB'` (default `'#404040'`; `'#000000'` none) |
| `'clear'` | `'#RRGGBB'` / `'#RRGGBBAA'`: fill the rectangle before drawing; `None`: show what is behind (default) |
| `'tint'` | `'#RRGGBBAA'`: colour and opacity of the models (default white, opaque) |
| `'world_light'` | `'player'`, an entity, `(x, y, z)` or `None`: light the scene like that spot in the level (see "Light from the world" below; default `None`) |
| `'world_mix'` | 0 to 1: the world's share of the light (default 1) |

Returns `0` when 16 scenes or 64 HUD elements exist. Raises `ValueError` for a bad rectangle or option.

### `blse.scene_camera`, `blse.scene_projection`

```python
blse.scene_camera(id, x, y, z[, pitch, yaw, roll[, fov]])   # -> 1 or 0
blse.scene_camera(id, None)                                 # back to the automatic camera
blse.scene_projection(id, fov[, ortho[, near[, far]]])      # -> 1 or 0
```

`0` if the scene does not exist. Values out of range raise `ValueError`.

### `blse.scene_light`, `blse.scene_ambient`, `blse.scene_clear`, `blse.scene_tint`

```python
blse.scene_light(id, n, x, y, z[, color[, range[, intensity]]])   # -> 1 or 0
blse.scene_light(id, n, None)                                     # removes light n
blse.scene_ambient(id, '#RRGGBB')
blse.scene_clear(id, '#RRGGBB[AA]' or None)
blse.scene_tint(id, '#RRGGBB[AA]')
```

- Lights are point lights, `n` 0-3, at a position in the scene. `color` defaults to `'#CCCCFF'` (the model panel's), `range` to `0` (automatic: the whole scene), `intensity` 0-16 (default 1). The first `scene_light` replaces the automatic light; remove them all and the models are lit by the ambient colour only.
- The engine lights each model at its own origin. Lights beyond the engine's limit of local lights are folded into the ambient light by the engine itself.
- Directional lights are not offered: place a point light far away instead.

### Light from the world: `blse.scene_world_light`, `blse.scene_world_light_state`

Normally a scene is its own little studio: only its own lights and ambient colour light it, so a lock looks the same in a sunny street and in a dark sewer. With **light from the world**, BLSE asks the game how a model standing at a spot in the level would be lit, and lights the scene's models that way. A lock you pick in a dark alley then looks dark, a lamp to your left lights its left side, and a flickering light flickers on it too.

Use it for screens that show something "in your hands" or "in front of you" (a lock, an item you inspect, a map in your hands). Leave it off for menus and character previews that should always look the same.

```python
blse.scene_world_light(id, source[, mix[, scale[, rate[, turn]]]])   # -> 1 or 0
blse.scene_world_light(id, None)                                    # off again (the scene's own lights only)
blse.scene_world_light_state(id)                                    # -> dict or None
```

| Parameter | Type and range | Meaning |
|---|---|---|
| `source` | `'player'`, an entity (number: index or handle), `(x, y, z)`, or `None` | Where in the level the light is taken from. `'player'`: where the player stands (the usual choice). An entity: that entity, followed as it moves (a door you are picking, an NPC). `(x, y, z)`: a fixed point in level coordinates. `None`: off. |
| `mix` | float, 0 to 1 (default `1`) | How much of the light comes from the world. `1`: only the world (the scene's own lights, its automatic light and its `'ambient'` colour are not used). `0.7`: mostly the world, a little of the scene's own lighting, so the model never goes completely black. `0`: only the scene's own lighting (the world sample is still taken). |
| `scale` | float, 0 to 16 (default `1`) | Brightness of the world's part. `1`: as bright as a model (a character, a prop) standing at that spot looks in the level. `1.5` brightens a dark UI a little. Not exactly linear: like the game, BLSE lets the engine apply its own lighting curve, which lifts dark light more than bright light, so `2` is less than twice as bright. |
| `rate` | float, 1 to 60 (default `10`) | How many times a second the light is looked up. 10 is plenty; the ambient light changes smoothly between samples. |
| `turn` | `'view'` (default) or `'world'` | How directions in the level map into the scene. `'view'`: as the player sees it, so light coming from the player's left lights the side of the model on the scene camera's left, and the light turns with the view. `'world'`: the scene's axes are the level's axes (light from the level's +X side lights the models' +X side, whatever the player looks at). |

Returns `1`, or `0` if the scene does not exist. Wrong types raise `TypeError`, values out of range `ValueError`. Changing only `mix`, `scale`, `rate` or `turn` keeps the current light; a new source is looked up at the next frame.

The same as `scene_set` options: `'world_light'` (a source as above) and `'world_mix'` (0 to 1):

```python
blse.scene_set('lp', 0.25, 0.2, 0.5, 0.6, {'world_light': 'player', 'world_mix': 0.8})
```

`scene_world_light_state(id)` returns `None` if the scene does not exist, else a dict:

| Key | Meaning |
|---|---|
| `'source'` | `'player'`, the entity, `(x, y, z)`, or `None` when off |
| `'active'` | `1` while the world's light is used; `0` means the scene is lit by its own lights only |
| `'status'` | `''` when active, `'off'`, or why not: no level is running (main menu, loading), the entity does not exist, or this game build's lighting could not be checked (then it says what differs) |
| `'brightness'` | How bright the spot is, about `0` (dark) to `1` (fully lit by white light); more under strong lights. Useful for gameplay too: "too dark to see the pins". |
| `'cube'` | The light from 6 sides as `((r, g, b), ...)` in the order +X, -X, +Y, -Y, +Z, -Z (level axes; linear values, 1 = full) |
| `'lights'` | How many nearby lights were found (the game uses the 2 strongest, the rest are added to the light from all sides) |
| `'point'` | The level position that was looked up last |
| `'mix'`, `'scale'`, `'rate'`, `'turn'` | The settings |

Good to know:

- **Only while a level runs.** At the main menu, while a level loads, or when the entity no longer exists, the scene is lit by its own lights (as if world lighting were off) and `'status'` says why. It comes back by itself.
- **The spot is where the source stands**, like the game lights a character: its feet, not its eyes. A small offset rarely matters (the game's light varies in 32-unit steps sideways); pass a point to choose exactly.
- **Light is placed around the middle of your models**: the nearby lights keep their distance and direction from the spot. A light 100 units to the player's left is 100 units to the left of your models.
- **Flickering and switched lights** in the level flicker and switch in the scene too.
- **Same brightness as the level.** The game draws models with a lighting curve (it brightens dim light and depends on the `mat_overbright` setting). A scene lit from the world goes through the same curve as a model standing there, so with `scale` 1 they match. A scene's own lights (`scene_light`, `scene_ambient`) are not put through it, exactly as before; with a `mix` below 1 only the world's part is.
- **If this game build is not recognized** (another engine.dll), `blse.log` says `scenes: light from the world: unavailable: ...` once, `'status'` gives the reason, and scenes keep working with their own lights.

Example: a lock that is as dark as the alley you pick it in, but never fully black:

```python
import blse

def open_lock(door):
    blse.scene_set('lp', 0.25, 0.2, 0.5, 0.6, {'fov': 35, 'ambient': '#404040'})
    blse.scene_model('lp', 'lock', 'models/mymod/lock.mdl')
    blse.scene_world_light('lp', door, 0.8)        # the door's light, 20% of the scene's own
    st = blse.scene_world_light_state('lp')
    if st['active'] and st['brightness'] < 0.05:
        blse.hud_set('lp_hint', 'Too dark to see the pins...', 0.3, 0.82, '#C0C0C0', 18)
```

(`brightness` is filled at the first frame the scene is drawn; read it a frame later, for example from `blse.game_frame`.)

### `blse.scene_model`

```python
blse.scene_model(id, obj, model[, x, y, z[, pitch, yaw, roll[, scale]]])   # -> 1 or 0
```

Adds object `obj` (1-63 characters) or changes it.

- `model`: a path such as `'models/weapons/lockpicks/world/w_lockpicks.mdl'` (`models/` is added if missing; case and `\` do not matter), or `None` to keep the object's model (to move it).
- Position, angles and `scale` (0.01-100) not given keep their values (a new object starts at the origin, unturned, scale 1).
- Another model resets the object's sequence, cycle, skin and body.
- `0`: the scene does not exist, 16 objects exist, the file is missing or not a model (logged), or a new object was given `None`.

### `blse.scene_animate`, `blse.scene_cycle`

```python
blse.scene_animate(id, obj, sequence[, rate[, cycle[, mode]]])   # -> 1 or 0
blse.scene_cycle(id, obj[, cycle])                               # -> the cycle (float) or None
```

- `sequence`: a name (case ignored), a number, or `None` to keep the current one (change only the rate or mode). Sequences of included animation models count, numbered as the game numbers them. A new sequence starts at cycle 0 (or 1 when `rate` is negative).
- `rate`: -16 to 16 (default 1; `0` holds the pose).
- `cycle`: 0-1 to jump to (default: keep, or the start of a new sequence).
- `mode`: `'model'` (default: loop if the sequence loops in the model), `'loop'`, or `'hold'` (stop at the end; `scene_state` then shows `'finished'`).
- Returns `0` if the model has no such sequence (logged; the object keeps sequence 0).

**Posing by animation.** A mod that ships an animation "turn the pick from -90 to +90 degrees" can show any angle with `rate 0` and a cycle: `blse.scene_animate('lp', 'pick', 'turn', 0, (angle + 90) / 180.0)`. This needs no bone control.

### `blse.scene_state`

```python
blse.scene_state(id, obj)   # -> dict or None
```

`{'model', 'sequence', 'name', 'cycle', 'rate', 'mode', 'finished', 'skin', 'body', 'scale', 'visible', 'loaded'}`. `'loaded'` is `1` once the model is loaded and ready to draw.

### `blse.scene_skin`, `blse.scene_bodygroup`

```python
blse.scene_skin(id, obj, skin[, body])        # -> 1 or 0
blse.scene_bodygroup(id, obj, group, value)    # -> 1 or 0
```

`skin` must be below the model's skin count. `body` is the model's raw body value (all groups packed); `scene_bodygroup` sets one group by name or number.

### `blse.scene_visible`, `blse.scene_remove`

```python
blse.scene_visible(id, on[, obj])   # -> 1 or 0
blse.scene_remove(id[, obj])        # -> 1 or 0
```

Hide or show the whole scene or one object. `scene_remove` removes one object, or the whole scene (the same as `hud_remove(id)`).

### `blse.scene_sequences`, `blse.scene_bodygroups`

```python
blse.scene_sequences(model)    # -> [(index, name, duration, loops), ...] or None
blse.scene_bodygroups(model)   # -> ([(name, count), ...], skins) or None
```

What a model offers. `scene_sequences` loads the model for this (with its included animation files), so it counts for the model limit above; `scene_bodygroups` only reads the file and loads nothing. `None` when the model is missing, scenes are unavailable, or (`scene_sequences`) the model limit refuses a new model.

Character models keep most of their animations in a separate shared file (for example `models/character/shared/female/npc_allsequences.mdl`). BLSE loads those files too, so the list and `scene_animate` include their animations, even on a map where no character uses them.

### `blse.scene_available`, `blse.scene_status`

```python
blse.scene_available()   # -> 1 or 0
blse.scene_status()      # -> '' or the reason
```

## Example: a lockpicking screen

The shape of a mouse-driven lock screen:

```python
import blse

PICK = 'models/mymod/lockpick.mdl'     # a pick with a 'turn' sequence: -90 to +90 degrees
LOCK = 'models/mymod/lock.mdl'         # a lock with a 'open' sequence: the cylinder turning
state = {'pick': 0.0, 'turn': 0.0, 'sweet': 20.0}

def open_lock():
    blse.hud_box('lp_bg', 0.25, 0.2, 0.5, 0.6, '#000000C0')
    blse.scene_set('lp', 0.25, 0.2, 0.5, 0.6, {'fov': 35, 'camera': (40, 0, 0, 0, 180, 0), 'ambient': '#202020'})
    blse.scene_light('lp', 0, 25, -15, 20, '#FFE0C0')
    blse.scene_model('lp', 'lock', LOCK)
    blse.scene_model('lp', 'pick', PICK, 0, 0, 2)
    blse.scene_animate('lp', 'lock', 'open', 0, 0)      # posed: the cycle is the turn
    blse.scene_animate('lp', 'pick', 'turn', 0, 0.5)
    blse.hud_cursor(1)                                  # the mouse moves a pointer, not the view
    blse.block_key('d')
    blse.subscribe('blse.mouse_move', on_mouse)
    blse.subscribe('blse.game_frame', on_frame)

def on_mouse(topic, data):
    dx = float(data.split('\0')[0])
    state['pick'] = max(-90.0, min(90.0, state['pick'] + dx * 0.3))
    blse.scene_cycle('lp', 'pick', (state['pick'] + 90.0) / 180.0)

def on_frame(topic, data):
    limit = 90.0 - min(90.0, abs(state['pick'] - state['sweet']) * 3.0)
    if blse.is_key_down('d'):
        state['turn'] = min(state['turn'] + 3.0, limit)
    else:
        state['turn'] = max(0.0, state['turn'] - 6.0)
    blse.scene_cycle('lp', 'lock', state['turn'] / 90.0)
```

## Words used on this page

- **Model**: a `.mdl` file with its `.vtx`/`.vvd` parts and textures, as the game ships them.
- **Sequence**: one animation of a model; **cycle**: how far through it, 0 to 1.
- **Body value, body group**: models made of swappable parts keep the choice of each part packed in one number; a body group is one of those parts.

## Later

Not in this version; the scene and object structures leave room for them:

- **Bone control**: turning, moving or scaling single bones of a scene's model (`scene_bone`). The renderable's bone build is already wrapped by BLSE (that is how `scale` works); overrides will be applied there.
- **Particles in a scene** (`scene_particle`): the game's particle definitions drawn inside the rectangle.
- Pose parameters and directional lights.
