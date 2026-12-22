# Two game processes (Memory Expansion's split mode)

Memory Limit Expansion can run Bloodlines as two processes (`[Split] enabled = 1` in
`Bin\loader\memory_expansion.ini`; on by default since Memory Limit Expansion 1.1), so each half of the
game has its own memory:

- the **world process** (`Vampire.exe -memx_server`, no window): `vampire.dll` with the entities, the AI,
  damage, dialogue, skill attempts and the save games. Its log is `blse_server.log`.
- the **game window's process**: `client.dll` with the drawing, the HUD overlay, 3D scenes, keys, the
  mouse, sounds and the camera. It plays on the world process through the engine's network code, on this PC.

Each process loads BLSE and **every native C++ plugin**; BLSE connects the two copies (the split link).
Starting in **0.8**, non-split-aware **Python scripts** run only in the world process with automatic
UI/HUD/menu/scene/input bridging (see [the Python page](../python/process-split.md)). In single player
(one process) none of this applies and nothing changes.

## Does my plugin need changes? (0.7.2)

Starting in **0.7.2**, BLSE bridges most cross-process features automatically:

- **World plugins that also touch drawing, audio or items:** bone modifiers, per-entity materials, alpha fades,
  player movement scale (`view`/`collision`), particle effects, screen overlays, camera overrides, sounds,
  hiding the game's HUD, `time_scale`, `set_item` and new item classes (`add_item_class`) all cross to the
  game window automatically.
- **Window events and typed commands:** key, HUD click and menu events subscribed to in the world process are
  forwarded there (never `blse.mouse_move`); `key_state` answers from mirrored key state in the world; typed
  console commands also run in the world copy with output printed back prefixed with `[world] `. (If a
  split-aware plugin already subscribed to key, click or menu events in its world copy, check `split_role` if
  it should ignore them.)
- **Character creation:** all `BLSE_MSG_CHARGEN_*` events arrive in both processes, and clan rules/filters work.

| Your plugin... | In split mode (0.7.2) |
|---|---|
| works on the world, looks, effects, camera, sounds, speed, items, or listens to keys/menus/commands | **Usually nothing to do.** BLSE bridges those calls and events across the split. |
| works only on the screen: HUD, 3D scenes, draw callbacks, client bone callbacks | **Usually nothing.** Its copy in the window process does the work; HUD, menu and scene calls in the world process are refused (`0`). Skip heavy setup when `split_role` is `BLSE_SPLIT_WORLD`. |
| builds a HUD, custom window or 3D scene from world data, or runs a custom lockpicking screen for skill attempts | **Use `split_role`, `split_linked` and `split_send`** (below): world logic in `BLSE_SPLIT_WORLD`, screen in `BLSE_SPLIT_SCREEN`, messages between them, and everything in one process for `BLSE_SPLIT_NONE`. |

Things to keep in mind for every plugin (0.7.2):

- **Decide by `split_role` at load, not `split_linked`.** `split_linked` may still be `0` while plugins load;
  subscribe to `BLSE_MSG_SPLIT_LINK` (`"blse.split_link"`, payload `'1'` or `'0'`) to react when the link
  changes.
- **Wrong-process calls are refused cleanly:** HUD overlay, menus and scenes are window-only (refused in
  `BLSE_SPLIT_WORLD`); saved data (`save_set`, `db_set`, `entity_set`, `wear_outfit`) and server-only world
  calls (`spawn_entity`, etc.) are world-only (refused in linked `BLSE_SPLIT_SCREEN`).
- **Files (`json_*`, `ini_*`)**: write shared files from one copy only (the world copy for game data) so
  updates do not run twice.
- **Model animations, file filters and map filters**: register at load in both processes.
- **Console variables** are per process (each engine has its own copy).
- **Camera queries (`camera_view`, `camera_get` third-person)** stay window-only.
- **Python mods (0.8):** non-split-aware Python scripts run only in the world process with automatic
  HUD, menu, 3D scene, backdrop, input and terminal bridging; set `split_aware = 1` in `mod.ini` (or call
  `blse.split_role()` / `blse.split_send()`) to run a Python mod in both processes. See
  [the Python page](../python/process-split.md).

## split_role, split_linked, split_send

```c
int split_role(void *context);     /* BLSE_SPLIT_NONE, BLSE_SPLIT_WORLD or BLSE_SPLIT_SCREEN */
int split_linked(void *context);   /* 1 while the other process is connected */
int split_send(void *context, const char *topic, const void *payload, size_t size);
```

(0.7.1; `BLSE_MSG_SPLIT_LINK` added in 0.7.2; check `BLSE_HOST_HAS(host, split_send)`. Python:
`blse.split_role()`, `blse.split_linked()`, `blse.split_send(topic, data)`.)

- `split_role` is fixed for the process. `BLSE_SPLIT_NONE`: single player, everything is here.
  `BLSE_SPLIT_WORLD`: the world, no window. `BLSE_SPLIT_SCREEN`: the window; the world is in the other process
  **while `split_linked` is 1**. Without the link (the world process could not start) this process runs its
  own world, as in single player.
- `split_send` publishes `topic` with a copy of the payload to the subscribers of that topic **in the other
  process** (plugins and Python alike), on its main thread at its next frame, in the order sent. Topics
  starting with `blse.` are reserved. Returns 1 when sent; 0 when not linked, for a bad topic, more than
  1 MB, or when the other process has stopped reading (10,000 messages waiting).

What each process gets from BLSE (0.7.2):

| | world process | game window's process (linked) |
|---|---|---|
| `blse.level_init`, `blse.level_shutdown`, `blse.split_link` | yes | yes (client.dll's level) |
| `blse.game_frame` | every world frame | every painted frame while a level is shown |
| `blse.game_loaded`, `blse.new_game`, `blse.before_save`, `blse.game_saved`, `blse.before_load`, `blse.after_load`, `blse.level_change`, damage, dialogue, skill attempts, entity/gameplay events, targets | yes | no: send what the other side needs |
| `blse.chargen_*` | yes (all events; clan rules/filters) | yes (all events) |
| keys, HUD clicks, menu events, `blse.ui_frame` (except `mouse_move`) | yes (forwarded when subscribed) | yes |
| entities, items, `skill_*`, `show_text`, saved data | yes | no (refused; item changes & new classes sync to client) |
| bone mods, materials, fades, player scale, particles, screen overlays, camera overrides, sounds, `hide_game_hud`, `time_scale` | yes (bridged to window) | yes |
| HUD overlay, menus/windows, 3D scenes, draw callbacks, client bone callbacks (native plugins) | no (refused; use `split_send`) | yes |
| Python scripts (0.8) | run (HUD/menus/scenes/input bridged) | skipped unless split-aware (`split_aware = 1` or `split_role`/`split_send`) |

## Example: a lock screen

A lockpicking mod takes the door knobs' attempts in the world process. When one starts there, it
decides what only the world knows (a jammed lock, a lock above the player's skill), then sends
`mymod.open` with the lock's data; the game window's process opens the screen, and
sends back `mymod.result` (`success` / `fail` / `cancel`), which the world process
passes to `skill_result`:

```c
int role = BLSE_HOST_HAS(host, split_send) ? host->split_role(host->context) : BLSE_SPLIT_NONE;
if (role == BLSE_SPLIT_WORLD) host->subscribe(host->context, "mymod.result", on_result, NULL);
if (role == BLSE_SPLIT_SCREEN) host->subscribe(host->context, "mymod.open", on_open, NULL);
/* world, on an attempt: */
if (role == BLSE_SPLIT_WORLD && host->split_linked(host->context))
    host->split_send(host->context, "mymod.open", payload, size);
/* single player (BLSE_SPLIT_NONE): open the screen right here, as before */
```
