# Effects: particles and screen overlays (plugins)

(0.7) Particle effects at a place, on an entity's bones or on the screen, and full-screen overlays drawn like the game's Discipline looks. The behaviour, places, options and limits (512 world and entity effects with BLSE's expanded 640-slot client pool, falling back to 64 on builds where pool expansion cannot install; 16 screen effects; 16 screen overlays) are those of [the Python page](../python/effects.md); this page gives the C side. The header `include/blse_api.h` documents every parameter.

Check that the host has the functions first: they were appended after `scene_available`.

```c
#include "blse_api.h"
#include <string.h>

static const BLSE_HostAPI *host;

/* Fire on the right hand of an NPC for 10 seconds, and a red tint. */
static void burn(uint32_t npc) {
    BLSE_FxPlace place;
    BLSE_FxOptions options;
    if (!BLSE_HOST_HAS(host, fx_available) || !host->fx_available(host->context, BLSE_FX_ENTITY, NULL, 0, NULL)) return;
    memset(&place, 0, sizeof(place));
    place.struct_size = sizeof(place);
    place.kind = BLSE_FX_ENTITY;
    place.entity = npc;
    place.attach = BLSE_FX_BONE;
    place.name = "Bip01 R Hand";
    memset(&options, 0, sizeof(options));
    options.struct_size = sizeof(options);
    options.set = BLSE_FX_SET_SIZE;
    options.size = 0.5f;
    options.life = 10.0f;
    host->fx_start(host->context, "myburn", "barrelfireemitter", &place, &options);
    host->screen_effect(host->context, "mytint", "effects/redvision", 0.6f, 0.005f, 0.0f, 0xFFFFFFu, BLSE_FX_FRAME_FULL, 0);
}
```

| Function | Python twin | Notes |
|---|---|---|
| `fx_start(ctx, id, definition, &place, &options)` | `fx_start` | `options` NULL: defaults. `place.struct_size`/`options.struct_size` set first |
| `fx_move(ctx, id, &place)` | `fx_move` | world to world moves the emitter; anything else starts it again |
| `fx_options(ctx, id, &options)` | `fx_options` | replaces all options (`set` bits say which scales apply) |
| `fx_stop(ctx, id, now)` | `fx_stop` | `now` 0: fade out; 1: at once |
| `fx_list(ctx, buffer, capacity, &size)` | `fx_list`, `screen_effects` | `"id\n"` per effect, then `"overlay:id\n"` per overlay |
| `precache_particle(ctx, definition)` | `precache_particle` | |
| `view_model(ctx, index)` | `view_model` | handle, or 0 |
| `screen_effect(ctx, id, material, alpha, blur, expand, rgb, frame, order)` | `screen_effect` | `material` NULL or `""` removes; `blur` a float radius 0-0.05; `rgb` 0xRRGGBB; `frame` `BLSE_FX_FRAME_FULL` (this frame, full size), `_DELAY` (the game's 512x512 delayed copy), `_NONE` |
| `screen_effect_alpha(ctx, id, alpha)` | `screen_effect_alpha` | |
| `fx_available(ctx, kind, buffer, capacity, &size)` | `fx_available`, `fx_status`, `screen_effect_status` | kind `BLSE_FX_WORLD`, `_ENTITY`, `_SCREEN`, or `BLSE_FX_OVERLAY` for overlays; 0 and the reason when unavailable |
| `fx_prop_highlight(ctx, &options)` | — | (0.8) D3D9 Gaussian silhouette-outline aura for hovered interactable props (`loot_rgb`, `grab_rgb`, `intensity` `0..1`, `material` solid-white VMT path); `NULL` or `intensity <= 0` clears. Owner-tracked, window/client process only |

`BLSE_FxPlace`:

| Field | Meaning |
|---|---|
| `kind` | `BLSE_FX_WORLD`, `BLSE_FX_ENTITY`, `BLSE_FX_SCREEN` |
| `position[3]`, `angles[3]` | world: position and pitch, yaw, roll |
| `entity` | entity: index (1 = the player) or handle |
| `attach` | entity: `BLSE_FX_ORIGIN`, `_BONE`, `_ATTACHMENT`, `_HITBOX`, `_TREE`, `_TREE_COLORS` |
| `name` | entity: the bone or attachment (NULL when the kind takes none) |
| `screen` | screen: `BLSE_FX_CENTER`, `_BORDER`, `_BOTTOM`, `_RANDOM` |

`BLSE_FxOptions`: `set` (bits `BLSE_FX_SET_RATE`, `_SIZE`, `_ALPHA`, `_COLOR` choose which of `rate` 0-16, `size` 0-4, `alpha` 0-1, `rgb` 0xRRGGBB apply), `third_person` (screen effects), `life` (seconds, 0 = until stopped), `until_death` (entity effects: 1 = stop when the entity dies while the effect runs; an entity without health, such as most props, or one dead already keeps it; 0 = stay on the body, also a corpse a mod keeps). `rgb` multiplies the definition's colours: a colour the particles do not have makes them dark.

- All return 1 on success and 0 on failure (the reason is in `blse.log`, lines starting with `fx:`); main thread only.
- Ids are the plugin's own: another plugin or Python using the same id has its own effect.
- Game functions another plugin hooked through BLSE (`hook_function`, such as Engine Fixes' particle fix on
  client.dll's particle simulate) are accepted: BLSE checks the code as it was before the hook (the patch
  registry keeps the original bytes) and calls the function's start, so the other plugin's hook runs.
  A hook made without BLSE turns effects off (`fx_available` says why); the check runs again at the next use.
- A plugin's effects and overlays end when it is unloaded or crashes. They stay across `_restart` (Python's do not: its scripts run again).
- Screen overlays are drawn by BLSE through the game's `ScreenFeedbackOverlay`, before its red-vision overlay (after the world and the view model). A plugin that draws with Direct3D itself uses [the draw callbacks](drawing.md); they run later in the frame, just before and after BLSE's HUD overlay.
- **Split mode (0.7.2):** particle effects and screen overlays work from either process (`BLSE_SPLIT_WORLD` or `BLSE_SPLIT_SCREEN`). World/entity effects and overlays started in the world are bridged to the game window; screen-place effects are created by the world. See [Two game processes](process-split.md).
