# 3D scenes (plugins)

(0.7) Game models drawn in a HUD overlay rectangle with the scene's own camera and lights. The behaviour, coordinates and limits are those of [the Python page](../python/scenes.md); this page gives the C side. The header `include/blse_api.h` documents every parameter.

Check that the host has the functions first: they were appended after `add_anim_event_filter`.

```c
#include "blse_api.h"

static const BLSE_HostAPI *host;

static void show_pick(void) {
    const float at[3] = {0, 0, 0}, turned[3] = {0, 45, 0};
    if (!BLSE_HOST_HAS(host, scene_available) || !host->scene_available(host->context, NULL, 0, NULL)) return;
    host->hud_box(host->context, "mypick_bg", 0.35f, 0.3f, 0.3f, 0.4f, 0x000000A0u, 0);
    host->scene_set(host->context, "mypick", 0.35f, 0.3f, 0.3f, 0.4f);
    host->scene_model(host->context, "mypick", "pick", "models/weapons/lockpicks/world/w_lockpicks.mdl", at, turned, 1.0f);
    host->scene_color(host->context, "mypick", BLSE_SCENE_AMBIENT, 0x303030FFu);
}
```

| Function | Python twin | Notes |
|---|---|---|
| `scene_set(ctx, id, x, y, w, h)` | `scene_set` | Options are separate functions |
| `scene_camera(ctx, id, position, angles)` | `scene_camera` | `position` NULL: automatic camera; `angles` NULL: 0, 0, 0 |
| `scene_projection(ctx, id, fov, ortho, znear, zfar)` | `scene_projection` | All four values are set |
| `scene_light(ctx, id, n, position, color, range, intensity)` | `scene_light` | `position` NULL removes the light; color 0xRRGGBBAA |
| `scene_color(ctx, id, what, color)` | `scene_ambient`, `scene_clear`, `scene_tint` | `what`: `BLSE_SCENE_AMBIENT`, `_CLEAR`, `_CLEAR_OFF`, `_TINT` |
| `scene_model(ctx, id, object, model, origin, angles, scale)` | `scene_model` | `model`, `origin`, `angles` NULL keep; `scale <= 0` keeps |
| `scene_animate(ctx, id, object, sequence, rate, cycle, mode)` | `scene_animate` | `sequence` NULL keeps; `cycle < 0` keeps; mode `BLSE_SCENE_MODEL`, `_LOOP`, `_HOLD` |
| `scene_cycle(ctx, id, object, cycle)` | `scene_cycle` | Sets it (read it with `scene_state`) |
| `scene_state(ctx, id, object, &state)` | `scene_state` | `BLSE_SceneState`, set `struct_size` first |
| `scene_skin(ctx, id, object, skin, body)` | `scene_skin` | -1 keeps either |
| `scene_body_group(ctx, id, object, group, value)` | `scene_bodygroup` | group by name or decimal number |
| `scene_visible(ctx, id, object, visible)` | `scene_visible` | `object` NULL: the whole scene |
| `scene_remove(ctx, id, object)` | `scene_remove` | `object` NULL: the whole scene |
| `scene_sequences(ctx, model, buffer, capacity, &size)` | `scene_sequences` | `"index\tname\tduration\tloops\n"` lines |
| `scene_available(ctx, buffer, capacity, &size)` | `scene_available`, `scene_status` | 0 and the reason when unavailable |

- All return 1 on success and 0 on failure; main thread only.
- Shiny materials in a scene reflect the game's neutral default reflection picture (cubemap), not the level around the player, so a model looks the same wherever you open it (0.8).

## Light from the world

Lights a scene like a spot in the level: the game's own lighting there (the light a model standing there gets: light from 6 sides and the strongest nearby lights) replaces or mixes with the scene's own lights. Use it when the model should look like it is in the player's surroundings (a lock in a dark alley looks dark). What it does, every parameter and when it is unavailable: [the Python page](../python/scenes.md#light-from-the-world-blsescene_world_light-blsescene_world_light_state). These two functions were appended after `scene_available`:

| Function | Python twin | Notes |
|---|---|---|
| `scene_world_light(ctx, id, source, entity, point, mix, scale, rate, turn)` | `scene_world_light` | `source`: `BLSE_SCENE_WORLD_OFF`, `_PLAYER`, `_ENTITY` (`entity`: index or handle) or `_POINT` (`point`: 3 floats, level coordinates; NULL otherwise). `mix` 0..1, `scale` 0..16 (1 = as bright as a model standing there), `rate` 1..60 samples a second, `turn` `BLSE_SCENE_TURN_VIEW` or `_WORLD`. 0 if the scene does not exist or a value is out of range (nothing changes). |
| `scene_world_light_state(ctx, id, &state)` | `scene_world_light_state` | `BLSE_SceneWorldLightState`, set `struct_size` first. `active` 0: the scene uses its own lights only, `status` says why. |

```c
static void light_lock_from_world(uint32_t door) {
    BLSE_SceneWorldLightState st;
    if (!BLSE_HOST_HAS(host, scene_world_light_state)) return; /* an older BLSE: the scene keeps its own lights */
    host->scene_world_light(host->context, "mylock", BLSE_SCENE_WORLD_ENTITY, door, NULL, 0.8f, 1.0f, 10.0f, BLSE_SCENE_TURN_VIEW);
    st.struct_size = sizeof(st);
    if (host->scene_world_light_state(host->context, "mylock", &st) && !st.active)
        host->log(st.status); /* e.g. no level is running yet; filled at the first frame the scene is drawn */
}
```

- `BLSE_SceneWorldLightState`: `source`, `entity`, `mix`, `scale`, `rate`, `turn` (the settings), `active`, `cube[6][3]` (the light from +X, -X, +Y, -Y, +Z, -Z in level axes, linear RGB), `lights` (nearby lights found), `brightness` (about 0 dark to 1 fully lit), `point` (the level position looked up last), `status` (`""` when active).
- Unset (or `BLSE_SCENE_WORLD_OFF`), a scene is lit exactly as before.
- A plugin's scenes are its HUD elements: they end when it unloads (and with `hud_remove`).
- Models a scene or `scene_sequences` loads stay loaded until the game exits; ending a scene or unloading the plugin does not free them (the engine has no safe way to). The engine knows at most 1024 models, so BLSE refuses a **new** model (`scene_model` and `scene_sequences` return 0, and nothing changes) once the engine knows 768 models or BLSE added 384 since the game started. Models the engine already knows are always allowed. Details, and what `blse_debug` shows: [the Python page](../python/scenes.md) ("Read this first").
- Scenes are drawn in BLSE's overlay pass, between the plugin draw callbacks `BLSE_DRAW_BEFORE_OVERLAY` and `BLSE_DRAW_AFTER_OVERLAY` ([Drawing with Direct3D 9](drawing.md)): a draw callback after the overlay draws over them.
