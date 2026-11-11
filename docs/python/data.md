# Saved data, settings and translations

## Settings files

Mods' settings in `.ini` files: `Bin\loader\blse\config\<mod>.ini`, which players edit with any text editor.

```ini
; a comment (also # at the start of a line)
[Sprint]
key = ALT
speed_factor = 1.6
```

| Function | |
|---|---|
| `blse.ini_get(mod, section, key[, default])` | The value as a string, or `default` (`None`) if the file or key is missing. With a number as `default`, the value comes as that type (`ini_get('sprint', 'Sprint', 'speed_factor', 1.6)` -> `1.6`), or the default if it is not a number |
| `blse.ini_set(mod, section, key, value)` | Writes the value (a string or a number; `None` removes the key, every copy of it in the section) and keeps the rest of the file as it was, comments included; makes the folder and file if needed. Returns 1 or 0 |
| `blse.ini_sections(mod)` / `blse.ini_keys(mod, section)` | The sections, or a section's keys, in the file's order; `None` if there is no such file |

`mod` is 1-63 of `A-Z a-z 0-9 _ - .`. Sections and keys are matched without regard to case; spaces around keys and values are ignored, and a value in double quotes keeps its own. Nothing after a value is a comment (`color = #FF0000` is a color). Files are UTF-8, up to 1 MB. Ship the file with comments explaining each setting (examples/config/sprint.ini), and write missing keys with their defaults so players can find them.

## Translated strings

Text for each language in files next to the mod: `Bin\loader\blse\translations\<mod>_<language>.txt`, one string a line, a key, a tab (or `=`), the text:

```
; sprint_english.txt
$TIRED	You are out of breath.
$READY = Ready to sprint\nagain
```

| Function | |
|---|---|
| `blse.translate(mod, key)` | The text for `key` (with or without `$`; case is ignored) from the language's file, else from `<mod>_english.txt`, else the key itself without `$`. UTF-8 |
| `blse.translation_keys(mod)` | The keys of the mod's file for the current language (or English) |
| `blse.language()` | The language: `'english'`, `'german'`, `'russian'`, ... |
| `blse.translate_text(text)` | A `'$KEY'` text translated from any mod's files (b0.5.43), or the text as given if no file has the key |

Files are UTF-8 (a BOM is fine) or UTF-16 LE with a BOM. Lines starting with `;`, `#` or `//` are comments; `\n`, `\t`, `\\` in the text are a line break, a tab and a backslash. Bloodlines has no language setting (each translation of the game replaces its files), so BLSE uses Windows' display language; players choose another one with `language = german` in `[Translations]` of `config\blse.ini` (BLSE writes `language = auto` there the first time). Files and the setting are read again when the scripts run again (an engine restart). The game's fonts lack some characters: in the HUD, an em dash (`—`) shows as a box, while letters like `é à ô` show.

Since b0.5.43:

- **Placeholders**: `$FOUND{3}{$GOLD}` looks up `FOUND` (`You found {} {}`) and fills each `{}` with the next value in braces, in order; a value starting with `$` is translated too. Works in `translate` and everywhere below.
- **Interface text is translated**: a text starting with `$` given to `hud_set` (and hints), `show_text`, `window_create` (the title), `menu_add_label`, `menu_add_button`, `menu_set_text` and `menu_set_hint` is looked up in every mod's files for the language (then English; files in name order, the first with the key wins). Text without a translation is shown as given, so `'$5 a night'` stays as it is.

```python
blse.hud_set('greet', '$MYMOD_HELLO{Kindred}', 0.5, 0.15, '#FFFFFF', 26, 'center')   # MYMOD_HELLO\tGood evening, {}.
```

## Values on entities

Named values on any entity (an NPC, the player, a prop), saved with the game and shared by every mod: one mod marks an NPC, another reads the mark.

| Function | |
|---|---|
| `blse.entity_set(entity, key, value)` | Stores a string, a number, or a list or dict (b0.5.42) (`None` removes it). Returns 1 or 0 |
| `blse.entity_get(entity, key[, default])` | The value (a string, an int or a float, as it was set), or `default` (`None`) |
| `blse.entity_keys(entity)` | The keys stored on the entity (`[]` if none), or `None` if there is no such entity |
| `blse.entity_clear(entity[, prefix])` | Removes the entity's values whose key starts with `prefix` (all without one); how many were removed |
| `blse.entity_find(key)` | The handles of this level's entities (and the player) that have `key` |

`entity` is an index (1 = the player) or a handle. Keys: 1-63 of `A-Z a-z 0-9 _ - .`, compared without regard to case; start them with your mod's name (`'mymod.fed_on'`). Values up to 4096 characters, 256 keys an entity. While a level runs.

Values follow the entity: the player's everywhere; another entity's while it exists, also after a load and when its level is entered again. A loaded save gives entities new indexes but puts them back where they were saved, so BLSE notes each entity's position whenever the game saves (a save, or the level's state at a transition) and finds it again by class, name and that position at the level's first frame. An entity that is removed (killed and cleaned up, picked up, deleted by a script) loses its values. Plugins use the same values as text (`entity_data_get`/`entity_data_set`).

```python
def on_fed(target):
    blse.entity_set(target, 'mymod.fed', blse.entity_get(target, 'mymod.fed', 0) + 1)
```

## The shared database

One JSON document saved with the game and shared by every mod, Python and plugins alike. `G` holds a Python mod's own data; this is where mods leave structured data for each other (and for plugins, which cannot read `G`).

| Function | |
|---|---|
| `blse.db_get(path[, default])` | The value at `path` (dicts, lists, strings, numbers), or `default` (`None`). `''` gives the whole database |
| `blse.db_set(path, value)` | Sets it, making the dicts on the way (`None` removes it). Returns 1 or 0 |
| `blse.db_keys([path])` | The keys of the dict at `path` (the top without one), or `None` |
| `blse.version_at_least(version)` | 1 if this BLSE is that version or newer (`'b0.5.42'`) |

Paths as for JSON files: `'mymod.stats.kills'`, `'mymod.names[1]'`; start them with your mod's name. Saved, loaded and cleared on a new game with the game's script globals; up to 1 MB. Plugins: `db_get`/`db_set` with JSON text.

```python
blse.db_set('mymod.stats', {'kills': 0, 'names': []})
blse.db_set('mymod.stats.kills', blse.db_get('mymod.stats.kills', 0) + 1)
```

Values on entities (`entity_set`) may also be lists and dicts since b0.5.42: `blse.entity_set(npc, 'mymod.info', {'met': 1, 'mood': 'angry'})`.

## JSON files

Structured data in `Bin\loader\blse\data\<file>.json`, shared by every save (statistics, unlocks, settings with lists). The game's Python (2.1) has no `json` module; BLSE reads and writes JSON itself.

| Function | |
|---|---|
| `blse.json_read(file[, path])` | The file's contents (or the value at `path`) as dicts, lists, strings, ints, floats and `None`; `None` if the file or value is missing. `ValueError` with the line for a broken file |
| `blse.json_write(file, value[, pretty])` | Writes dicts (string keys), lists, tuples, strings, numbers and `None` (`pretty` 1, the default, indents). Returns 1 or 0 |
| `blse.json_set(file, path, value)` | Sets one value and keeps the rest of the file (`None` removes it); makes the objects on the way. Returns 1 or 0 |
| `blse.json_files([folder])` | The JSON files (without `.json`) in `data` or a folder of it |

`file`: a name, with folders separated by `/` (`'mymod/stats'`), of `A-Z a-z 0-9 _ - .` (not starting or ending with `.`, and not a Windows device name such as `con`, `nul`, `aux`, `com1`). Values given to BLSE may be nested 64 deep (200000 values at most); files are read up to 160 deep. `path`: keys separated by `.`, list indexes in `[ ]` (`'stats.kills'`, `'list[2].name'`, `''` the whole file); setting the index one past the end appends. Python 2.1 has no booleans: JSON `true`/`false` read as 1 and 0 (and other values in the file stay as they were when `json_set` changes one). Whole numbers beyond a Python int come back as floats. Plugins: `json_get`/`json_set` with JSON text.

## Saving data

To store a mod's state exactly when the game saves, set it on `G` in a `blse.before_save` handler:

```python
import blse, __main__
state = {'kills': 0}
def on_save(topic, data):
    __main__.G.mymod_kills = state['kills']   # written into this save
blse.subscribe('blse.before_save', on_save)
```

Python mods do not need BLSE for this: attributes of the game's `__main__.G` object are saved with the game (the game pickles them into every save), so `G.mymod_counter = 3` persists. Values must be picklable. Native plugins' save data lives in `G.blse_data`, a dict of strings (a value longer than about 100 characters is kept as a list of short strings, b0.5.40); scripts may read it but should not replace it.

A bug of the game, fixed by BLSE (b0.5.40): the game reads `G` back from a save (and at every level transition) with its own line reader, which keeps only the first 128 characters of a line and writes past its buffer beyond 256. Every string in `G` is one line, so a string longer than about 125 characters broke the next load or transition (`cPickle.UnpicklingError`, then a crash). BLSE replaces that reader with one without the limit, so long strings in `G` are safe while BLSE runs; a save that has one cannot be loaded without BLSE. Always on: it is part of BLSE's save system, not a switchable fix (b0.5.49). A mod that should also work without BLSE keeps its `G` strings under about 120 characters. BLSE's own saved data (plugins' save data, values on entities, the shared database, kept looks and scales, companions) is always stored within the game's limit, so a save made with BLSE loads in the game without it.

Python's error output (tracebacks the game prints to its console) is also written to `blse.log` since b0.5.40, as `[python] python error output: ...` lines.

`blse.new_game` (b0.5.25): the first level of a game state that was not loaded from a save (a new character's first map, or a console `map` command from the main menu); `G` is fresh, so reset your module's in-memory state. Data: the map name. Sent before `blse.level_init` reaches other subscribers. BLSE detects it with a marker in `G.blse_data`; saves made before b0.5.25 get the marker when loaded. It is not sent for loads or level transitions.
