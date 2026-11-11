# Getting started with Python mods

A Python mod is a text file ending in `.py`. You put it in `Bin/loader/blse/scripts/`, and BLSE runs it when the game starts. In it you tell BLSE what to do when something happens in the game: the player enters a level, kills someone, picks something up, types a console command. No game files are edited, and you need no tools besides a text editor.

You do not need to know Python to start: copy the examples on this page and change them. Mods that only change data (items, merchants, dialogue lines, maps) need no script at all: see [Start here](../start-here.md).

(Technically: BLSE registers a built-in module named `blse` in the game's Python 2.1 interpreter before game scripts run, and runs every `.py` file in `Bin/loader/blse/scripts/` at game start.)

This page covers writing and installing a mod, then the functions every mod uses (subscribing to events, publishing, console commands). The other pages are the reference for what you can read and change:

| Page | Covers |
|---|---|
| [Events](events.md) | Level changes, frames, saving and loading, entity outputs, combat and gameplay events, entities appearing and disappearing, character creation |
| [Dialogue](dialogue.md) | Reading dialogue, hiding replies, changing texts, new conversations, replies and journal quests |
| [Items and inventories](items.md) | Inventory events, item data, giving, removing, dropping, equipping, new items and weapons |
| [Combat, damage, stats and Disciplines](combat.md) | Damage rules, stat changes, Discipline blocking and costs, kills, pushes, the game's Python errors |
| [The world](world.md) | Spawning, teleporting, finding entities, console variables, frame rate, camera, sound |
| [NPC AI](npc-ai.md) | Relationships, enemies, schedules, moving, following, senses |
| [Models and appearance](appearance.md) | Scaling models and bones, faces, skins, colour, materials |
| [Animation](animation.md) | Playing animations on NPCs, animation events and rules, new animations for models |
| [Companions](companions.md) | NPCs that go with the player through level changes |
| [Saved data, settings and translations](data.md) | Save-game data, values on entities, the shared database, JSON, `.ini` settings, translated text |
| [Interface: text and the HUD overlay](interface.md) | On-screen text and elements drawn over the game |
| [Screens and windows](screens.md) | The game's own screens, mods' windows, button sounds |
| [Keys and the mouse](input.md) | Keys, controls and the mouse |
| [Mod folders](mod-folders.md) | Mods as folders of game files, merged data files, map patches |

## Your first mod

Save this as `Bin/loader/blse/scripts/hello.py`:

```python
import blse

def on_level_init(topic, data):
    map, old_map, landmark, loaded = data.split('\0')
    blse.log('entered %s' % map)

def hello(name, args):
    blse.console_print('Hello from a BLSE mod. You said: %s' % args)

blse.subscribe('blse.level_init', on_level_init)
blse.add_command('hello', hello, 'hello <text>: prints text')
```

Start the game, open the console (`~`) and type `hello world`. The mod's lines in `Bin/loader/blse/blse.log` are marked `[python]`: walk into another area and the log gets a line `entered <map name>`.

What each part does:

| Lines | Mean |
|---|---|
| `import blse` | Makes BLSE's functions available as `blse.<name>`. Every mod starts with it |
| `def on_level_init(topic, data):` and the indented lines below it | A *function*: a named piece of code that runs only when called. The indented lines (4 spaces) belong to it |
| `data.split('\0')` | BLSE sends an event's details as one piece of text; this cuts it into its parts: the new map's name, the old map's, ... Each event's parts are listed in [Events](events.md) |
| `blse.log(...)` | Writes a line to `blse.log`, the easiest way to see what your mod is doing |
| `blse.subscribe('blse.level_init', on_level_init)` | "Whenever a level starts, call `on_level_init`." This is how a mod reacts to the game: pick an event from [Events](events.md) and give the function to run |
| `blse.add_command('hello', hello, ...)` | Adds the console command `hello`, which calls the function `hello` with the text typed after it |

Two mistakes beginners make most: mixing tabs and spaces for indenting (use 4 spaces everywhere), and forgetting the `:` at the end of a `def` line. Either one stops the script; the console then shows a *traceback*, an error message that names the file and the line.

Things to know:

- The interpreter is Python 2.1. Strings are bytes, there is no `json` or `with`, and `print` does not reach the console: use `blse.console_print`.
- Events are plain messages: `blse.subscribe(topic, function)`, and `function(topic, data)` is called with the data as a string whose fields are separated by NUL characters (`data.split('\0')`).
- Mods are loaded before the main menu. The game's own objects (`__main__.G`, entities) do not exist yet, so do that work in a handler such as `blse.level_init` or `blse.game_loaded`.
- Keep a mod's state in `G` (the game's saved globals) when it should be saved with the game, or use [values on entities](data.md#values-on-entities) and the [shared database](data.md#the-shared-database).
- Start the names of your topics, entity values, files and console commands with your mod's name so mods do not collide.
- Working examples: `examples/scripts/killcount.py`, `whereami.py`, `companion.py` and `sprint.py` (with `examples/config/sprint.ini`), and the mod folders `examples/mods/blse_sample` and `examples/mods/guardtalk` (the release zip has them under `SDK/examples`).

## Python mods (scripts folder)

Put a mod's `.py` file in `Bin/loader/blse/scripts/`. BLSE runs every script there at game start, in alphabetical order, after native plugins have loaded and before `blse.post_load` is published. No changes to the game's own scripts are needed.

- Each file runs once as its own module, `blsemod_<name>` in `sys.modules` (so `whereami.py` becomes `blsemod_whereami`, and other scripts can `import blsemod_whereami`).
- File names must be letters, digits and `_`, not starting with a digit; other `.py` files are skipped with a log line.
- Scripts run before the main menu: the game's `__main__.G` and level entities do not exist yet. Do that work in event handlers such as `blse.level_init` or `blse.game_loaded`.
- An error in one script prints its traceback to the game console, is logged in `blse.log`, and does not stop the other scripts. `SystemExit` is ignored.
- After an engine restart the game discards all Python state; BLSE runs the scripts again, so they re-subscribe and re-add their commands.
- Files must be plain Python 2.1; Windows or Unix line endings and a UTF-8 BOM are accepted; size limit 4 MiB.

`examples/scripts/killcount.py` counts the NPCs the player kills (from `OnDeath` entity outputs), keeps the counts in `G` and adds the `killcount` console command. `examples/scripts/whereami.py` is another complete example: it tracks level transitions, keeps a counter in `G` (saved with the game) and adds the `whereami` console command.

Game scripts that want to work without BLSE installed can guard the import:

```python
try:
    import blse
except ImportError:
    blse = None
```

All functions must be called on the game's main thread, which is where game scripts normally run. Calls from other threads raise `RuntimeError`.

## Functions

| Function | Result |
|---|---|
| `blse.version()` | Runtime version string, e.g. `'0.6'` |
| `blse.build_id()` | ID of the recognized game build, or `None` for an unknown build |
| `blse.log(message)` | Writes `[python] message` to `Bin/loader/blse/blse.log` |
| `blse.subscribe(topic, callable)` | Calls `callable(topic, data)` for every message on `topic`; returns an integer token |
| `blse.unsubscribe(token)` | Removes a subscription; returns 1, or 0 if the token was unknown |
| `blse.publish(topic[, data])` | Delivers `data` (a string, may contain NUL bytes; default `''`) to all subscribers, Python and native, before returning |
| `blse.add_command(name, callable[, help])` | Adds a console command; `callable(name, args)` runs when it is entered (`args` is the text after the name). Returns 1 |
| `blse.console_print(text)` | Prints `text` and a newline to the game console. Python's `print` does not reach the console in this game |

Topics are case-sensitive strings of 1–128 bytes. Use a prefix for your mod (`'mymod.something'`). Topics starting with `blse.` are reserved: subscribing to them is how you receive game events, but publishing to them raises `ValueError`.

If a subscriber raises an exception, the traceback is printed to the game console and delivery continues with the next subscriber. `SystemExit` raised from a subscriber is ignored, so it cannot quit the game.

## Console commands

```python
import blse

def heal(name, args):
    amount = 10
    if args: amount = int(args.split()[0])
    blse.console_print('%s: healing %d' % (name, amount))

blse.add_command('mymod_heal', heal, 'Heals the player. Usage: mymod_heal [amount]')
```

Names are 1-63 characters from letters, digits and `_`; prefix them with your mod name (`blse_` is reserved). Adding a name again from Python replaces its handler. A name the game or a native plugin already uses raises `RuntimeError`; an invalid name raises `ValueError`. Exceptions raised by the handler are printed to the console. The built-in command `blse` lists BLSE's status and all mod commands.

After an engine restart the command stays in the console but answers "not available" until the script calls `add_command` again, which happens automatically if it runs again on startup.

## Functions from native plugins (`blse_native`)

Native plugins can add functions to Python (b0.5.7). They are in the module `blse_native`, which is also available in `__main__` without an import, so game scripts and dialogue conditions can call them directly:

```python
import blse_native
bonus = blse_native.mymod_bonus(FindPlayer().GetName(), 2)
print blse_native.mymod_bonus.__doc__
```

- Arguments and results are `None`, ints (longs that fit), floats and strs (NUL bytes allowed). Anything else raises `TypeError`.
- A function that fails raises `RuntimeError` with the plugin's message.
- `dir(blse_native)` lists the functions that are loaded. A function whose plugin was disabled after a crash raises `RuntimeError` ("not available"), even through a reference kept earlier.
- The functions run synchronously, in the calling Python code.

## Native plugins

`blse.plugin_version(name)` returns the version of a loaded native plugin (by its declared or file name, any case; `''` if it declares none) or `None` if it is not loaded; `blse.plugins()` lists `(name, version)` for every loaded plugin (b0.5.26). Use them to work together with a plugin only when it is there.
