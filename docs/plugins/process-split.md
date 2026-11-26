# Two game processes (Memory Expansion's split mode)

Memory Limit Expansion can run Bloodlines as two processes (`[Split] enabled = 1` in
`Bin\loader\memory_expansion.ini`; on by default since Memory Limit Expansion 1.1), so each half of the
game has its own memory:

- the **world process** (`Vampire.exe -memx_server`, no window): `vampire.dll` with the entities, the AI,
  damage, dialogue, skill attempts and the save games. Its log is `blse_server.log`.
- the **game window's process**: `client.dll` with the drawing, the HUD overlay, 3D scenes, keys, the
  mouse, sounds and the camera. It plays on the world process through the engine's network code, on this PC.

Each process loads BLSE, **every plugin** and **every Python script**. BLSE connects the two copies (the
split link), so a plugin that needs both halves runs its world part where the world is and its screen part
where the window is, and the two parts send each other messages. In single player (one process) none of
this applies and nothing changes.

## Does my plugin need changes?

| Your plugin... | In split mode |
|---|---|
| works only on the world: damage filters, NPC AI, items, dialogue, entity events, saved data | **Nothing to do.** Its copy in the world process does the work; in the window process the same calls find no world (they return 0 or nothing). |
| works only on the screen: HUD, 3D scenes, draw callbacks, keys, the camera, client bone callbacks | **Usually nothing.** Its copy in the window process does the work. If it sets up something heavy at load, skip that when `split_role` is `BLSE_SPLIT_WORLD` (no window there). |
| needs both: a screen that shows world data or changes the world (a lockpicking screen, a shop, a HUD with the player's stats) | **Use `split_role`, `split_linked` and `split_send`** (below): world logic where the role is `BLSE_SPLIT_WORLD`, the screen where it is `BLSE_SPLIT_SCREEN`, messages between them, and everything in one process for `BLSE_SPLIT_NONE`. |

Things to keep in mind for every plugin:

- In the window process with `split_linked` 1, the window process's own `vampire.dll` runs **no** world:
  do not read entities, stats or items there and expect the game's state.
- Saved data (`save_set`, `before_save`) belongs to the world process; the window process's copy is never
  saved.
- Python scripts follow the same rules: [the Python page](../python/process-split.md).

## split_role, split_linked, split_send

```c
int split_role(void *context);     /* BLSE_SPLIT_NONE, BLSE_SPLIT_WORLD or BLSE_SPLIT_SCREEN */
int split_linked(void *context);   /* 1 while the other process is connected */
int split_send(void *context, const char *topic, const void *payload, size_t size);
```

(0.7.1; check `BLSE_HOST_HAS(host, split_send)`. Python: `blse.split_role()`, `blse.split_linked()`,
`blse.split_send(topic, data)`.)

- `split_role` is fixed for the process. `BLSE_SPLIT_NONE`: single player, everything is here.
  `BLSE_SPLIT_WORLD`: the world, no window (no scenes, HUD, keys or sounds work here). `BLSE_SPLIT_SCREEN`:
  the window; the world is in the other process **while `split_linked` is 1**. Without the link (the
  world process could not start) this process runs its own world, as in single player.
- `split_send` publishes `topic` with a copy of the payload to the subscribers of that topic **in the other
  process** (plugins and Python alike), on its main thread at its next frame, in the order sent. Topics
  starting with `blse.` are reserved. Returns 1 when sent; 0 when not linked, for a bad topic, more than
  1 MB, or when the other process has stopped reading (10,000 messages waiting).

What each process gets from BLSE:

| | world process | game window's process (linked) |
|---|---|---|
| `blse.level_init`, `blse.level_shutdown` | the world's level | client.dll's level (the payload is the world's when it is the same map) |
| `blse.game_frame` | every world frame | every painted frame while a level is shown |
| `blse.game_loaded`, `blse.new_game`, `blse.before_save`, `blse.level_change`, damage, dialogue, skill attempts, entity and gameplay events | yes | no: send what the other side needs |
| entities, items, `skill_*`, `time_scale`, `show_text`, saved data | yes | no |
| HUD overlay, scenes, input, sounds, camera, draw callbacks, client bone callbacks | no | yes |
| Python scripts | run | run |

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
