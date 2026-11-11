# Models and appearance

The size of a model and its single bones, faces, skins, colour and materials. Entities are found and created as in [the world](world.md).

## Models: bones and scale

`entity` is a server entity's index (1 = the player) or its handle (`look_target()[2]`). Entities with a model: characters, props, items lying in the world. While a level runs.

| Function | |
|---|---|
| `blse.bones(entity)` | The names of the model's bones in the model's order (`'Bip01'`, `'Bip01 Pelvis'`, ..., `'Bip01 Head'`), or `None` |
| `blse.bone_position(entity, bone)` | `(x, y, z, pitch, yaw, roll)` of a bone in the world, by name (case is ignored), or `None` |
| `blse.model_scale(entity)` | The model's scale: `1.0` normal; `0.0` if it was never set (drawn as 1); `None` without a model |
| `blse.set_model_scale(entity, scale[, parts])` | Draws the model larger or smaller, 0.05 to 8 (`ValueError` outside). Returns 1 or 0 |
| `blse.model_scale_parts(entity)` | The parts scaled with the model, e.g. `'view collision'`; `''` for the picture only |

By default only the picture changes: the game's eye height, collision box and hit boxes stay as they were. `parts` adds them, as options, in any combination (`'view hitboxes'`, or `'all'`):

| Part | Characters | The player |
|---|---|---|
| `view` | The eye height (where they see and aim from) | The eye height, standing and crouched |
| `hitboxes` | The bones hits, attachments and `bone_position` use | The same |
| `collision` | The box others bump into, and that the game names under the crosshair | The box, and the hulls the player moves with (doorways, ceilings, crouching) |

How long a scale lasts (b0.5.39), the same for the player and other characters:

| `parts` word | Saves and level changes |
|---|---|
| *(neither, the default)* | Until the level ends. Saves, and a level's state when the player leaves it, hold the entity at the size it had before, so it loads at that size; the parts end with the level |
| `keep` | Always. BLSE keeps the scale and its parts in the save (its own data in the game's script globals) and applies them again after a load, when the level is entered again, and for the player after every level change (`'all keep'`) |

Saves never hold the parts' values themselves: while the game writes a save or a level's state, BLSE takes them out, with the picture's scale, and puts them back after (`keep` brings them back after a load). A kept entry names the map, the entity's index, class and name (a loaded save gives entities their old indexes); one that no longer matches is dropped. `set_model_scale(entity, scale)` without `keep` ends a kept scale; a new game starts without any.

The game's client draws every entity's scale now; Bloodlines sets one itself only for gibs from an `env_shooter` with a `scale` keyvalue, which none of the game's or the Unofficial Patch's maps use. Limits: NPCs still find their paths as normal-sized characters (the game has only fixed navigation hulls, and each map's paths exist only for the hulls its own NPCs use), so a scaled-up NPC with `collision` can get stuck in doorways and under low ceilings: scale its look, view and hit boxes without `collision` when it has to walk around; a large player in a low room is pushed back to a fitting size by the game's own movement code (the camera with it); the crosshair names a scaled character only where its box is, so a giant without `collision` is named only near its feet.

```python
# A giant for good: drawn, seen, hit and bumped into at 1.8x, after loads too.
blse.set_model_scale(handle, 1.8, 'all keep')
# A Discipline's effect: the player 1.3x until the level ends (saves keep the normal size).
blse.set_model_scale(1, 1.3, 'view collision')
```

## Appearance: bones, faces, skins, colour, materials

For character editors and other mods that change how one character looks (b0.5.47). `entity` as above; while a level runs. Each setter returns 1 or 0 (0: no such entity, model, bone or controller, or unavailable on this build) and raises `ValueError` for numbers out of range or unknown option words.

### Bones

A bone's *modifier* changes it in its own space after the game has posed the skeleton: a scale along the bone's axes, an offset (model units along its axes) and a turn. The bones below it follow, as if it had been modelled that way.

| Function | |
|---|---|
| `blse.set_bone_scale(entity, bone, scale[, options])` | Scales a bone, 0.05 to 8, keeping its offset and turn |
| `blse.set_bone_offset(entity, bone, x, y, z[, options])` | Moves a bone, -256 to 256 units along its own axes, keeping its scale and turn |
| `blse.set_bone_angles(entity, bone, pitch, yaw, roll[, options])` | Turns a bone (degrees, -360 to 360), keeping its scale and offset |
| `blse.set_bone_transform(entity, bone, sx, sy, sz, ox, oy, oz, pitch, yaw, roll[, options])` | The whole modifier at once (scale per axis); `1 1 1 0 0 0 0 0 0` removes it |
| `blse.bone_transform(entity, bone)` | `(sx, sy, sz, ox, oy, oz, pitch, yaw, roll, options)`; `1 1 1 0 0 0 0 0 0 ''` for a bone without one; `None` without the model or bone |
| `blse.reset_bones(entity[, bone])` | Removes one bone's modifier, or all of the entity's |
| `blse.modified_bones(entity)` | The bones that have modifiers |

Options, words in one string; `None` or leaving them out keeps the bone's options:

| Word | |
|---|---|
| `alone` | The bones below keep their own size and place (a larger head without a larger hat bone; without it, a scaled thigh scales the whole leg) |
| `hitboxes` | Also the bones hits, attachments and `bone_position` use (shots at a larger head hit it) |
| `keep` | Kept in the save and applied again after a load and when the level is entered again (the player's on every level); otherwise a modifier ends with the level |

Eyes follow: when a head (or the whole model) is scaled, BLSE scales the irises, the eye glints and the eyelids' movement with it, which the game draws at a fixed size otherwise. Bone names are compared without case. Children of a bone scaled differently along its axes are sheared, as in any 3D program: for "longer legs" move the lower bones (`set_bone_offset` on the calf) instead of stretching the thigh. A ragdoll is a new entity and is drawn without the modifiers.

```python
head = 'Bip01 Head'
blse.set_bone_scale(npc, head, 1.3, 'alone keep')  # a bigger head, the hat bone as it was, after loads too
blse.set_bone_offset(npc, 'Bip01 L Calf', 4, 0, 0)  # a longer left shin
```

### Faces (flex controllers)

| Function | |
|---|---|
| `blse.flex_names(entity)` | The model's flex controllers (facial expressions), or `None` if it has none |
| `blse.flex(entity, name)` | A controller's value in its own units |
| `blse.flex_range(entity, name)` | Its `(minimum, maximum)` |
| `blse.set_flex(entity, name, value[, options])` | Holds the controller at the value (clamped to its range) against the game's own expressions until `release_flex` or the level ends; `'keep'`: kept in the save |
| `blse.release_flex(entity[, name])` | The game's expressions again, for one controller or all of the entity's |

The value reaches the picture in 64 steps across the range. Blinking and the mouth's lip-sync still play on top.

### Skins, body groups, colour

The game keeps all of these in its own saves; `keep` applies them again after a load and when the level is entered again (the player's on every level), for example after a script gave the character another model.

| Function | |
|---|---|
| `blse.entity_skin(entity)` / `blse.skin_count(entity)` | The model's skin, and how many it has |
| `blse.set_entity_skin(entity, skin[, options])` | 0 to `skin_count - 1`; `'fade'`: the game's cross-fade instead of at once; `'keep'` |
| `blse.body_groups(entity)` | `[(name, count, value), ...]`: the model's body groups, how many sub-models each has and the one shown |
| `blse.set_body_group(entity, group, value[, options])` | Shows sub-model `value` (0 to `count - 1`) of a group, by name; `'keep'` |
| `blse.render_color(entity)` / `blse.render_mode(entity)` | `(r, g, b, a)`, 0-255; `(mode, fx)` |
| `blse.set_render_color(entity, r, g, b[, a[, options]])` | Tints the model (255 255 255 is none) and fades it; -1 keeps a value; `'keep'` |
| `blse.set_render_mode(entity, mode[, fx[, options]])` | The render mode and effect, 0-255 (-1 keeps); `'keep'` |

An alpha below 255 fades the entity: BLSE draws it see-through the way the game fades a character during a skin cross-fade (the game itself ignores the colour's alpha for characters). The fade lasts until the entity is gone or the level ends; with `'keep'` also after loads and level changes. Without `'keep'` the alpha value itself stays on the entity (the game saves it), so `render_color` still reports it after a load or a return to the level, while the entity is drawn solid again: set it back to 255 when the fade should end. Colour and mode work on any entity, also ones without a model. Bloodlines' own character models have few body groups (most groups have one sub-model); props and mods' models use them more.

The game's Python already reads and writes `ent.skin` and has the inputs `SetBodygroup`, `Color` and `Alpha`; BLSE adds names and counts, reading alpha, render mode and FX, and `keep`.

### Materials

One character drawn with other materials, without changing any other entity that uses the same model:

| Function | |
|---|---|
| `blse.model_materials(entity)` | The material paths the model draws with, e.g. `'models/character/npc/common/blood_doll/bd_asp/blooddollbodyasp'` |
| `blse.set_entity_material(entity, original, replacement[, options])` | Draws the meshes that use `original` (a path from `model_materials`, or just its last part) with `replacement` instead: a material path, without `materials/` and `.vmt`. `''` hides those meshes, `None` removes the replacement. `'keep'` |
| `blse.entity_materials(entity)` | `[(original, replacement), ...]` set by mods |
| `blse.clear_entity_materials(entity)` | The model's own materials again |

A replacement is a material (a `.vmt` file the mod ships, for example a copy of the original with another `$basetexture`), not a bare texture. The game's own effect passes on the character (Disciplines, Obfuscate) draw as before. Effects that need see-through materials on an otherwise solid model may not show.
