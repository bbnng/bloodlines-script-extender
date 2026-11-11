# Conversations from plugins

(b0.5.48) The same functions as Python's `blse.add_dialog`, `extend_dialog`, `add_dialog_reply` and `set_keyvalue` (see [the Python page](../python/dialogue.md) for the rules: numbering, the 4-reply limit, conditions and actions, voice files, saves; journal quests are merge files in a mod folder, described there too). Check `BLSE_HOST_HAS(host, add_dialog)` first: they were added at the end of `BLSE_HostAPI`.

Rows are .dlg text, exactly as the game's files: one row per line, 13 `{ }` columns (number, male text, female text, next line or `#` for an NPC line, condition, action, then seven clan columns, the last a Malkavian text). For an NPC line, column 4 is the action the game runs when the line is shown; for a reply, column 4 is its condition and 5 its action. Rows with an empty male text are skipped, as the game does. Conditions and actions are Python code (up to 255 bytes; see the game's limits on the Python page). A plugin that wants C code in a condition adds a Python function with `add_python_function` and calls it from the condition (`blse_native.mymod_test()` or `mymod_test()` in `__main__`).

| Field | |
|---|---|
| `int add_dialog(ctx, name, rows)` | A conversation under a virtual name (`"mymod/guard.dlg"`); NPCs with that `dialogname` use it |
| `int extend_dialog(ctx, file, rows)` | Nodes numbered from 10000 on added to a conversation (`"jack_tutorial.dlg"`) |
| `int add_dialog_reply(ctx, file, npc_line, row, first)` | One reply row (its number is ignored) offered under NPC line `npc_line`; `first` puts it first |
| `int set_keyvalue(ctx, entity, key, value)` | One keyvalue of an entity, as maps set them: `"dialogname"` gives an NPC another conversation, `"targetname"` renames it |

All return 1 on success and 0 for bad input; the reason is written to the log under the plugin's name. A plugin's conversations are removed when it declines to load or is disabled after a crash.

```c
static const char guard_rows[] =
    "{ 1 }{ Halt. }{ Halt. }{ # }{ }{ }{ }{ }{ }{ }{ }{ }{ }\n"
    "{ 2 }{ A friend. }{ A friend. }{ 3 }{ }{ }{ }{ }{ }{ }{ }{ }{ A fiend. }\n"
    "{ 3 }{ Pass. }{ Pass. }{ # }{ pc.SetQuest(\"MyPlugin_Guard\", 2) }{ }{ }{ }{ }{ }{ }{ }{ }\n"
    "{ 4 }{ Thanks. }{ Thanks. }{ 0 }{ }{ }{ }{ }{ }{ }{ }{ }{ }\n";

if (BLSE_HOST_HAS(host, add_dialog))
    host->add_dialog(host->context, "myplugin/guard.dlg", guard_rows);
```
