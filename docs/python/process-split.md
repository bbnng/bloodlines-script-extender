# Two game processes (Memory Expansion's split mode)

**Memory Limit Expansion** can run Bloodlines as two programs at once, so the game can use more memory. This is
its **split mode** (`[Split] enabled = 1` in `Bin\loader\memory_expansion.ini`; on by default since Memory
Limit Expansion 1.1). Many players will have it on, so it is worth knowing what it means for your mod.

The two programs (processes) are:

- **The world process** (no window): the game's world. Characters, the AI, items, quests, dialogue, damage,
  lockpicking and saves live here. Its log is `blse_server.log`.
- **The game window's process**: what the player sees and touches. Drawing, the HUD overlay, 3D scenes,
  keys, the mouse, sounds and the camera live here. Its log is the usual `blse.log`.

Each process starts BLSE and runs **every Python script**. So in split mode your script runs twice, once in
each process, and each copy can only do the half of the game its process has. Without split mode (single
player) there is one process with everything, and nothing on this page applies.

## Does my mod need changes?

| Your mod... | In split mode |
|---|---|
| only changes the world: items, quests, dialogue, NPCs, damage, saved data | **Nothing to do.** The world process's copy does the work. In the window process the same calls find no world and do nothing (functions return `0` or `None`). |
| only draws or listens: HUD text, boxes, 3D scenes, keys, the camera, sounds, with nothing it needs from the world | **Nothing to do.** The window process's copy does the work. |
| has both halves: a screen that shows world data, or a key or button that changes the world | **Needs the functions below.** Each copy does its half, and they send each other what the other half needs. |

Most mods are in the first two rows. Examples of the third: a HUD that shows the player's health or money, a
shop menu that gives items, a lockpicking minigame (the lock is in the world, the screen in the window).

Two things to keep in mind even for the first two rows:

- **Saved data** (`save_set`, values on entities, the shared database) is kept by the world process. The
  window process's copy can read and write its own, but that copy is never saved.
- **Events go where they happen.** The world process gets the world's events: `game_loaded`, `new_game`,
  `before_save`, damage, dialogue, entity outputs, lockpicking. The window process gets the screen's: keys,
  clicks on the HUD, game screens opening. Both get `blse.level_init`, `blse.level_shutdown` and
  `blse.game_frame` for the level that is running or shown.

## split_role, split_linked, split_send

(0.7.1)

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
gives the item.

One more detail: after a level change the window copy should ask for the current value, since the world
copy only sends changes. Send a request from the window copy's `blse.level_init` handler
(`blse.split_send('mymod.ask', '')`) and have the world copy reset `last[0] = -1` when it gets it.

Native plugins have the same three functions: [Two game processes](../plugins/process-split.md) on the
plugin pages.
