# Two game processes (Memory Expansion's split mode)

**Memory Limit Expansion** can run Bloodlines as two programs at once, so the game can use more memory. This is
its **split mode** (`[Split] enabled = 1` in `Bin\loader\memory_expansion.ini`; on by default since Memory
Limit Expansion 1.1). Many players will have it on, so it is worth knowing what it means for your mod.

The two programs (processes) are:

- **The world process** (no window): the game's world. Characters, the AI, items, quests, dialogue, damage,
  lockpicking and saves live here. Its log is `blse_server.log`.
- **The game window's process**: what the player sees and touches. Drawing, the HUD overlay, 3D scenes,
  keys, the mouse, sounds and the camera live here. Its log is the usual `blse.log`.

Each process starts BLSE. In single player (split mode off) there is only one process with everything,
and nothing on this page applies.

## Does my mod need changes? (0.8)

Starting in **0.8**, **most Python mods work in split mode out of the box without any changes**:

- **Single-instance execution by default:** unless a Python mod explicitly opts into running in both
  processes (below), BLSE runs its scripts **only in the world process** and skips them in the game
  window's process. That eliminates duplicate global state, duplicate timers, and two copies writing the
  same `.json` or `.ini` files.
- **Full automatic UI and world bridging:** BLSE automatically bridges Python calls made from the world
  process to the game window and mirrors window state and events back:
  - **HUD overlay and UI framework:** `hud_set`, `hud_box`, `hud_image`, `hud_sprite`, `hud_sprite_uv`,
    `hud_line`, `hud_polygon`, `hud_strip`, `hud_circle`, `hud_ring`, `hud_input`, `hud_focus`,
    `hud_input_text`, `hud_hint`, `hud_multiline`, `hud_clickable`, `hud_in_menus`, `hud_align`,
    `hud_rotate`, `hud_font`, `hud_z`, `hud_clip`, `hud_corner_radius`, `hud_gradient`, `hud_wrap`,
    `hud_remove`, `hud_clear`, `hud_size`, `hud_measure_text`, `hud_image_size`, `screen_size`,
    `hud_cursor`, and `hud_cursor_pos`.
  - **3D scenes:** `scene_set`, `scene_model`, `scene_camera`, `scene_projection`, `scene_light`,
    `scene_ambient`, `scene_clear`, `scene_tint`, `scene_animate`, `scene_cycle`, `scene_skin`,
    `scene_bodygroup`, `scene_bodygroups`, `scene_visible`, `scene_remove`, `scene_world_light`,
    `scene_available`, and `scene_status`.
  - **Menus, custom windows, backdrops and button sounds:** `open_menus`, `menu_panels`, `menu_value`,
    `menu_set_value`, `menu_set_text`, `menu_set_visible`, `menu_move`, `menu_set_image`, `menu_press`,
    `menu_command`, `menu_hover`, `menu_add_*`, `menu_list_*`, `menu_remove`, `menu_set_colors`,
    `menu_set_font`, `menu_set_border`, `menu_reset_style`, `menu_set_hint`, `menu_set_items`,
    `menu_block`, `window_create`, `window_show`, `window_remove`, `windows`, `menu_backdrop`,
    `loading_progress`, and `set_button_sound`.
  - **Input, bindings and terminals:** `is_key_down`, `is_control_down`, `key_binding`, `keys_for`,
    `block_key`, `clear_blocked_keys`, `press_key`, `terminal_state`, `terminal_input`,
    `terminal_set_input`, `terminal_screen`, `terminal_commands`, and `terminal_block_key`.
  - **World, looks, effects, dialogue and weapons:** bone changes, per-entity materials, alpha fades,
    player scale, particle effects, screen overlays, camera overrides, sounds, `hide_game_hud`,
    `time_scale`, `set_item`, `add_item_class`, `dialog_state`, `dialog_pick`, `weapon_selection`,
    `selected_discipline`, and `blse.chargen_*`.
  - **UI and input events:** `blse.key_down`, `blse.key_up`, `blse.control_down`, `blse.control_up`,
    `blse.key_simulated`, `blse.hud_click`, `blse.hud_hover`, `blse.hud_text_*`, `blse.menu_*`,
    `blse.window_closed`, and `blse.ui_frame` (forwarded only when subscribed, with `blse.ui_frame`
    capped at ~60 Hz; `blse.mouse_move` is not forwarded — use `blse.hud_cursor_pos()` instead).

All bridged UI state owned by world-process Python scripts is replayed automatically if the link
reconnects, and cleaned up automatically in the game window on script reload or disconnect.

## When to opt into split-aware mode (`split_aware`)

You only need `split_role`, `split_linked` and `split_send` when your mod intentionally wants code running
directly inside the game window's process — for example, a script that registers client-side
`add_file_filter` / `provide_file` hooks, needs zero-latency per-frame `blse.mouse_move` / `camera_view`
queries, or already manages its own world/window split.

BLSE decides whether to run a Python mod's scripts in the game window's process in two ways:

1. **Automatic detection (default):** if any `.py` script in a mod folder's `blse/scripts/` (or a loose
   script in `blse/scripts/`) references `split_role`, `split_linked`, `split_send`, or `'blse.split_link'`
   in code, BLSE treats it as split-aware and runs it in **both** processes. Otherwise it runs only in
   the world process. (Note: auto-detection scans only `blse/scripts/*.py`, not modules imported from
   `<mod>/python/`; if your entry script is a thin loader that imports split-aware code from `<mod>/python/`,
   set `split_aware = 1` in `mod.ini`.)
2. **Explicit `mod.ini` override:** set `split_aware` in `[mod]` inside `mod.ini`:
   - `split_aware = 1` (or `both`): run the mod's Python scripts in **both** processes.
   - `split_aware = 0` (or `world`): force running the mod's Python scripts **only in the world process**
     even if a script mentions `split_role`.
   - `split_aware = auto` (or omitted): use automatic detection.

Things to keep in mind for split-mode mods (0.8):

- **Static mod assets load in both processes automatically:** game files in mod folders, `blse/merge/`,
  `blse/animations.txt`, `blse/items.txt`, `blse/outfits.txt`, and `<mod>/python/` on `sys.path` are
  loaded by BLSE in both processes regardless of `split_aware`.
- **Decide by `blse.split_role()` at load, not `blse.split_linked()`** in split-aware scripts. When
  scripts first run, the two processes may not have finished connecting yet, so `split_linked()` can still
  be `0`. Subscribe to `blse.split_link` (payload `'1'` connected, `'0'` disconnected) if you need to
  react when the link comes up or drops.
- **Saved data (`save_set`, `db_set`, `entity_set`, `wear_outfit`) belongs to the world process.** Calling
  them from the linked window process is refused (`0` / `False`) so data is never silently lost.
- **Files (`json_write`, `ini_set`)**: non-split-aware mods run only in the world process, so they never
  write files twice. Split-aware mods running in both processes should still write shared files from one
  copy (`if blse.split_role() != 2:`).
- **Console variables (`set_cvar`, `get_cvar`)** are per process: each engine has its own copy.
- **Camera queries (`camera_view`, `camera_mode`) and `blse.mouse_move`** stay window-only; in the world
  process `camera_view` returns `None` and `camera_mode` returns `-1`. `hud_cursor_pos()` works in both
  processes while linked.
- **Bridged async caveats:** in the world process, `menu_set_*`, `menu_move`, `menu_press`, and
  `menu_command` are sent asynchronously and return `1` while linked without waiting for VGUI round-trips;
  `scene_sequences()` returns `None` (client studio interfaces live in the window process), and
  `scene_state()` / `scene_cycle()` getters report the last world-side values rather than live client
  animation ticks.
- **Native C++ `.dll` plugins** still load in both processes; see [Two game processes](../plugins/process-split.md).

## split_role, split_linked, split_send

(0.7.1; `blse.split_link` added in 0.7.2)

```python
role = blse.split_role()      # 0 single player, 1 the world process, 2 the game window's process
linked = blse.split_linked()  # 1 while the other process is connected
blse.split_send(topic, data)  # -> 1 sent, 0 not sent
```

- `split_role()`: which process your copy runs in. `0` means one process with everything (single player,
  or split mode off): do both halves yourself, as always.
- `split_linked()`: `1` while the other process is connected. In the window process (`2`) the world is in
  the other process only while this is `1`. If the world process could not start, the window process runs
  the world itself, as in single player.
- `split_send(topic, data)`: sends `data` (a string; it may hold any characters) to the other process. There
  every handler subscribed to `topic` with `blse.subscribe(topic, handler)` gets it at the next frame, as
  `handler(topic, data)`. Messages arrive in the order sent. Pick a topic of your own, such as
  `'mymod.money'`; topics starting with `blse.` are refused (`ValueError`). Returns `0` when the other
  process is not connected.
- `blse.split_link` event (0.7.2): published in both processes when the link connects (`'1'`) or disconnects (`'0'`).

## Example: the player's blood packs on the HUD

The inventory is in the world; the HUD is in the window. The world copy counts the blood packs and sends
the number when it changes; the window copy shows it. In single player one copy does both.

```python
import blse

last = [-1]

def show(count):
    blse.hud_set('mymod_packs', 'Blood packs: %s' % count, 0.02, 0.9, '#FF4040')

def on_frame(topic, data):          # world side (or single player)
    count = blse.item_count(1, 'item_g_bloodpack') or 0
    if count == last[0]:
        return                      # send only changes
    last[0] = count
    if blse.split_role() == 1:
        blse.split_send('mymod.packs', str(count))
    else:
        show(count)

def on_packs(topic, data):          # window side: a message from the world process
    show(data)

if blse.split_role() == 2:
    blse.subscribe('mymod.packs', on_packs)
else:
    blse.subscribe('blse.game_frame', on_frame)
```

The other direction works the same way: a button on the HUD in the window process sends
`blse.split_send('mymod.buy', 'item_g_bloodpack')`, and the world copy, subscribed to `'mymod.buy'`,
gives the item (or subscribes directly to `blse.hud_click`, which reaches the world copy in 0.7.2).

One more detail: after a level change the window copy should ask for the current value, since the world
copy only sends changes. Send a request from the window copy's `blse.level_init` handler
(`blse.split_send('mymod.ask', '')`) and have the world copy reset `last[0] = -1` when it gets it.

Native plugins have the same functions: [Two game processes](../plugins/process-split.md) on the
plugin pages.
