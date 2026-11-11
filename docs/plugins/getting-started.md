# Getting started with native plugins

A plugin is a 32-bit x86 DLL in `Bin/loader/blse/plugins/` that exports:

```c
#include "blse_api.h"

BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host);
```

Return nonzero to stay loaded, or zero to be unloaded. Plugins are loaded in alphabetical order of their file names, once, at game startup, on the main thread. Loaded plugins stay loaded until the game exits. The full contract is in the comments of `include/blse_api.h`; this page summarizes it.

The other pages are the reference for what plugins can read and change: [events, filters and game rules](events-and-filters.md), [the world, saved data and settings](world-and-data.md), [interface](interface.md), [drawing with Direct3D 9](drawing.md), [conversations](conversations.md), [hooks and crash reports](hooks-and-crashes.md) and [working with the game's Python](python-bridge.md). Most behaviour is described once, in the matching page of the [Python reference](../python/getting-started.md); plugin pages list the function names and the differences.

## Plugin information and dependencies

Since b0.5.26 a plugin can declare who it is and what it needs, with one line (blse_api.h):

```c
BLSE_PLUGIN_INFO("mymod", "1.2.0", "Your name", "What it does", "b0.5.26", "otherplugin>=1.0, thirdplugin");
```

The fields are the plugin's name (its id for dependencies and queries; `NULL` uses the file name), its version (dotted numbers), author, description, the oldest BLSE version it works with (`NULL`: any) and the plugins it needs (`NULL`: none), each optionally with `>=version`. BLSE reads this before running any plugin code (the DLL is mapped without running it, then released), then:

- loads dependencies before the plugins that need them (otherwise plugins load by file name);
- refuses a plugin, with the reason in the log, when BLSE is too old, a dependency is not installed, too old, refused itself or part of a cycle, or another plugin already has the name:

```
plugin meta_missing.dll: not loaded: needs the plugin 'nothere', which is not installed
plugin meta_tooold.dll: not loaded: needs 'metabase' 2.0 or newer (installed: 1.2.0)
plugin meta_base.dll: loaded (metabase 1.2.0 by BLSE tests)
plugin aaa_dependent.dll: loaded (dependent 0.1 by BLSE tests)
```

From `BLSE_PluginLoad` on, `plugin_version(context, name, buffer, capacity, size)` tells whether another plugin is loaded (by its declared or file name, any case) and copies its version; `list_plugins` gives all of them as `name version` lines. Python: `blse.plugin_version(name)` (a string, `''` without a version, `None` if not loaded) and `blse.plugins()` (a list of `(name, version)`). The console command `blse` lists the plugins with versions and authors. Plugins without `BLSE_PLUGIN_INFO` load as before, named by their file name.

## Host API

| Field | Since | Purpose |
|---|---|---|
| `struct_size`, `api_version` | 0.1 | Compatibility checks |
| `log(message)` | 0.1 | Writes a line to `blse.log`, prefixed with the plugin's file name (e.g. `[savenotes_plugin] ...`) when called from the plugin's load function, message callbacks or console commands; `[plugin]` otherwise |
| `context` | 0.1 | Pass back to the messaging functions |
| `subscribe(context, topic, callback, user)` | 0.1 | Returns a nonzero token, or 0 on failure |
| `unsubscribe(context, token)` | 0.1 | Removes one of the calling plugin's subscriptions |
| `publish(context, topic, payload, size)` | 0.1 | Delivers synchronously to all subscribers, native and Python |
| `runtime_version` | 0.2 | For example `"0.6"` |
| `build_profile` | 0.2 | ID of the recognized game build, or `NULL` |
| `save_set(context, key, data, size)` | 0.3 | Stores bytes in the save game; `NULL`/0 removes the key |
| `save_get(context, key, buffer, capacity, &size)` | 0.3 | Reads a stored value (pass `NULL`/0 to query its size) |
| `add_command(context, name, help, callback, user)` | 0.4 | Adds a console command |
| `console_print(context, text)` | 0.4 | Prints text to the game console as is |
| `python_exec(context, code)` | b0.5.2 | Runs Python statements in the game's `__main__` (1 ran, 2 queued, 0 error) |
| `python_eval(context, expression, buffer, capacity, &size)` | b0.5.2 | Evaluates a Python expression and returns `str(result)` |
| `add_damage_filter(context, filter, user)` | b0.5.3 | Sees and may change every hit before the game applies it |
| ... | | Later fields: see `blse_api.h` and the sections below |
| `add_task(context, task, user)` | b0.5.27 | Runs `task(user)` on the main thread; callable from any thread |
| `player_target(context, kind, buffer, capacity, &size)` | b0.5.27 | The entity under the crosshair, being used, or the Discipline target; kind 3 (b0.5.34): the console's `!picker` |
| `hook_function`, `hook_call`, `hook_pointer`, `unhook`, `find_pattern` | b0.5.28 | Hooks through BLSE, checked and recorded (see Hooks) |
| `cvar_get`, `cvar_set`, `item_info`, `list_items`, `add_input_filter` | b0.5.29 | Console variables, item data, input filters |
| `open_menus`, `menu_panels`, `menu_set_text`, `menu_set_visible`, `menu_move`, `camera_get`, `camera_set`, `play_sound`, `stop_sound` | b0.5.30 | What game screens show; camera and field of view; sounds |

Compatibility rules:

- `api_version` changes only on incompatible changes. New fields are only ever appended. Since 0.6 this is a promise: later versions never change or remove a field, a function's arguments or a message's payload, so a plugin built for one version keeps working with later ones.
- Check `BLSE_HOST_HAS(host, field)` for every field after `log` that you use. Do not require `struct_size == sizeof(BLSE_HostAPI)`: that would reject both older and newer hosts.
- The structure (and `context`) stay valid for the whole game session, so you may keep the `host` pointer (since b0.5.6).

## Messaging

- Callbacks receive `(topic, payload, size, user)`. Topic and payload are borrowed for the duration of the call; copy anything you need later.
- All host calls must be made on the main thread; calls from other threads fail and return 0. The one exception is `add_task` (below).
- Delivery is synchronous. Subscribers added during a dispatch do not receive that dispatch, and a subscriber removed before its turn is skipped. Nested publishing is limited to 16 levels. Messages are not queued or replayed.
- Topics starting with `blse.` are reserved for BLSE: plugins can subscribe to them but not publish them. See `include/blse_api.h` for the event topics and their payloads; they are the same as in [the Python events](../python/events.md).
- A plugin that returns 0 or throws a C++ exception from `BLSE_PluginLoad` has its subscriptions removed before it is unloaded. It must not leave threads or hooks behind.

A crash in a callback (an access violation or another native fault) or a C++ exception that leaves it disables the plugin (see [When a plugin crashes](hooks-and-crashes.md#when-a-plugin-crashes)); a C++ exception thrown from `BLSE_PluginLoad` declines the load. Catch your own exceptions.

### Work from other threads

`add_task(context, task, user)` may be called from any thread. It queues `task(user)` to run on the game's main thread at the next game frame, or the next paint while no level runs (main menu, loading), in the order queued. Inside the task every host function is available. Returns 1 if queued, 0 if the plugin was disabled, the arguments are invalid or 4096 tasks are already waiting. A task that crashes disables its plugin like any other callback; its remaining tasks are dropped. Keep `user` alive until the task has run.

```c
static void BLSE_CALL show(void *user) { host->console_print(host->context, (const char *)user); }
/* on a worker thread: */ host->add_task(host->context, show, (void *)"download finished\n");
```

## Examples

- `examples/hello_plugin.cpp`: logs one line.
- `examples/messaging_plugin.cpp`: subscribes to BLSE events and exchanges messages.
- `examples/sprint_plugin.cpp`: the Sprint mod as a plugin (settings file, key and control state, the per-frame event, HUD boxes, console commands).
- `examples/savenotes_plugin.cpp`: a complete small mod. Console commands (`savenotes_add`, `savenotes_list`, `savenotes_remove`, `savenotes_clear`) keep notes in the current save game, and loading a save reports how many notes it holds. Shows commands, save data and `blse.game_loaded` working together; a good starting point for a new mod.

Build a plugin with an x86 MSVC prompt:

```bat
cl /nologo /EHsc /LD /MT /Iinclude myplugin.cpp /Femyplugin.dll
```
