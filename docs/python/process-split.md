# Two game processes (Memory Expansion's split mode)

**Memory Limit Expansion** can run Bloodlines as two programs at once, so the game can use more memory. This is
its **split mode** (`[Split] enabled = 1` in `Bin\loader\memory_expansion.ini`; on by default since Memory
Limit Expansion 1.1). Many players will have it on, so it is worth knowing what it means for your mod.

The two programs (processes) are:

- **The world process** (no window): the game's world. Characters, the AI, items, quests, dialogue, damage,
  lockpicking and saves live here. Its log is `blse_server.log`.
- **The game window's process**: what the player sees and touches. Drawing, the HUD overlay, 3D scenes,
  keys, the mouse, sounds and the camera live here. Its log is the usual `blse.log`.

Each process starts BLSE and runs **every Python script**. In single player (split mode off) there is only one
process with everything, and nothing on this page applies.

## Does my mod need changes? (0.7.2)

Starting in **0.7.2**, BLSE bridges most cross-process features automatically, so **most single-player mods now
work in split mode without any changes**:

- **World mods that also show effects or change looks:** bone changes, per-entity materials, alpha fades, player
  scale (`view` and `collision`), particle effects, screen overlays, camera views, sounds, hiding the game's HUD,
  game speed (`time_scale`), item changes (`set_item`) and new item classes (`add_item_class` / `blse/items.txt`)
  all reach the game window automatically when called from the world process.
- **Hotkeys and console commands that change the world:** keys (`blse.key_down`, `blse.key_up`, `blse.is_key_down`),
  HUD clicks, menu events and typed console commands all reach the world copy too. (If you wrote a split-aware
  mod before 0.7.2 and subscribed to key, click or menu events in your world copy, check `blse.split_role()` if
  the world copy should ignore them.)
- **Character creation:** all `blse.chargen_*` events arrive in both processes, and clan rules work.
- **Saves and targets:** save/load events (`game_saved`, `before_load`, `after_load`), `look_target`,
  `stealth_state` and saved data all work in the world process.

You only need `split_role`, `split_linked` and `split_send` (below) when your mod has a **window-only screen
built from world data**:

| Your mod... | In split mode (0.7.2) |
|---|---|
| changes the world, looks, effects, camera, sounds, game speed, items, or reacts to keys and commands | **Usually nothing to do.** BLSE bridges the world copy's calls to the window and forwards keys, clicks, menus and typed commands back. |
| draws a HUD, custom window or 3D scene that only uses window data (FPS counter, clock, static overlay) | **Nothing to do.** The window copy draws it; the same HUD/menu/scene calls in the world copy are safely refused (`0` / `None`). |
| draws a HUD, menu or 3D scene that **shows world data** (player health, blood packs, NPC stats), or handles **skill attempts with a custom lock screen** | **Use `split_role`, `split_linked` and `split_send`** (below): read the world in the world copy (`1`), draw the screen in the window copy (`2`), and send only the values between them. |

Things to keep in mind for every mod (0.7.2):

- **Decide by `blse.split_role()` at load, not `blse.split_linked()`.** When scripts first run, the two processes
  may not have finished connecting yet, so `split_linked()` can still be `0`. Subscribe to `blse.split_link`
  (payload `'1'` connected, `'0'` disconnected) if you need to react when the link comes up or drops.
- **HUD overlay, menus and 3D scenes are window-only.** Calling them from the world process returns `0` / `None`
  and logs one explanation line in `blse_server.log`.
- **Saved data (`save_set`, `db_set`, `entity_set`, `wear_outfit`) belongs to the world process.** Calling them
  from the linked window process is refused (`0` / `False`) so data is never silently lost.
- **Files (`json_write`, `ini_set`)**: because both copies run your script, write shared files from **one** copy
  (for game data, write only when `blse.split_role() != 2`) so a counter is not written twice.
- **Model animations, file filters and map filters**: register them at script load (outside a `split_role()`
  check) so both processes see the same files and animations.
- **Console variables (`set_cvar`, `get_cvar`)** are per process: each engine has its own copy.
- **Camera queries (`camera_view`, `camera_mode`), mouse position (`cursor_position`) and `hud_input_text`** are window-only: in the world process `camera_view` and `cursor_position` return `None`, `camera_mode` returns `-1`, and `hud_input_text` raises `ValueError`. `is_key_down` works in both processes while linked.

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
