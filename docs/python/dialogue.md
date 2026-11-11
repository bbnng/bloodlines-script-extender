# Dialogue

## Dialogue

On recognized game builds, BLSE reports conversations line by line (b0.5.10):

| Topic | `data` |
|---|---|
| `blse.dialog_line` | `file, npc_class, npc_name, line, text_male, text_female = data.split('\0')`: the NPC is about to say `line` of the dialogue `file` |
| `blse.dialog_choice` | `file, npc_class, npc_name, choice, reply_line, next_line, text_male, text_female = data.split('\0')`: the player picked reply number `choice` (1-based, as shown), which is `reply_line` in the file; the NPC continues with `next_line` (`'0'` when the conversation ends) |

`file` is the game's path of the .dlg file, e.g. `dlg/main characters/jack_tutorial.dlg`; line numbers are the ones in that file. The texts are the file's columns for a male and a female player character (the game shows one of them). Both are delivered at the end of the frame.

```python
import blse
def on_choice(topic, data):
    f = data.split('\0')
    if f[0].endswith('jack_tutorial.dlg') and f[4] == '25':
        blse.log('the player asked Jack what happened')
blse.subscribe('blse.dialog_choice', on_choice)
```

### Hiding replies and changing texts

`blse.hide_dialog_reply(file, line[, hidden])` (b0.5.22) hides the player's reply `line` of a dialogue file; `hidden=0` shows it again. It works on top of the game's own .dlg conditions: a reply the game would not show stays hidden, the others move up (the reply numbers the player sees, and `dialog_choice`'s `choice`, count only the visible ones). The last visible reply is never hidden: the game would otherwise show "I do not have a valid reply." and BLSE keeps them all (logged once).

`blse.set_dialog_text(file, line, text)` shows `text` instead of an NPC line or a reply (up to 1000 bytes; `None` or `''` removes the replacement). Only the text on screen changes: the voice-over, the line's conditions and actions and where it leads stay the same, and `dialog_line` / `dialog_choice` still report the .dlg text. A skill reply keeps its skill dots.

`file` is matched case-insensitively against the end of the game's path: `'jack_tutorial.dlg'`, `'main characters/jack_tutorial.dlg'` or the full path; `'*'` matches any file. `blse.clear_dialog_rules()` removes Python's rules (also cleared on an engine restart).

```python
import blse
blse.hide_dialog_reply('jack_tutorial.dlg', 25)                       # no "What happened in there?"
blse.set_dialog_text('jack_tutorial.dlg', 24, 'Just the basics, Jack.')
```

## Conversations from mods

(b0.5.48) Mods add conversations without replacing any .dlg file, and several mods can add to the same conversation. The game reads an NPC's conversation anew each time a conversation starts, so additions apply from the next conversation on.

| Function | |
|---|---|
| `blse.add_dialog(name, rows)` | A whole conversation under a virtual dialogue name (`'mymod/guard.dlg'`: a-z, 0-9, `_ . / -` and spaces, ending in `.dlg`; no such file has to exist). An NPC uses it when its `dialogname` is that name: a spawned one (`spawn_entity(..., {'dialogname': name})`) or any NPC after `blse.set_keyvalue(npc, 'dialogname', name)`. Line numbers are the mod's own. Calling it again replaces the rows; when another mod registers the same name, the later registration wins (scripts run in load order; logged) |
| `blse.extend_dialog(file, rows)` | Whole nodes (an NPC line and its replies) added to a conversation: the game's (`'jack_tutorial.dlg'`, matched like `hide_dialog_reply`'s file) or a virtual one. Numbers from 10000 on (the game's files end below 2000). A number another mod already added: the later registration wins (logged); a number the file has keeps the file's row (logged). The same rows again from the same mod are kept once (b0.5.49) |
| `blse.add_dialog_reply(file, npc_line, reply[, first])` | A reply offered under the NPC line `npc_line` of a conversation, `reply = (text, next[, condition[, action[, female_text[, malkavian_text]]]])`. BLSE numbers it itself (after the file's last line, below 10000). The game shows at most 4 replies: a reply is added only if there is room, unless `first=1`, which puts it first (a game reply may then drop off the end). Several mods: `first` replies first, then in the order they were added. The same reply again from the same mod is offered once (b0.5.49) |
| `blse.remove_dialog(name)` | Removes this script's virtual conversation |

`rows` is a list of tuples `(line, text, next[, condition[, action[, female_text[, malkavian_text]]]])`, or a string in the .dlg format itself (13 `{ }` columns per row, as the game's files), e.g. a file the mod ships and reads with `blse.read_file`.

- `next` `'#'` makes the row an NPC line. The replies that follow an NPC line (by number, up to the next NPC line) are the player's answers to it. A reply's `next` is the NPC line it leads to; `0` ends the conversation.
- `condition` (replies) decides whether the reply is shown; `action` runs when the reply is picked. For an NPC line the condition is ignored and the action runs when the NPC says the line. Both are Python code strings, as in the game's files (`'G.Guard == 1'`, `'pc.SetQuest("MyQuest", 2)'`, `'IsClan(pc, "Brujah")'`), run in the game's `__main__` with `pc` and `npc` set, or Python callables `f(pc, npc)` (a condition's result counts as true or false).
- Limits of the game: a condition or action is cut at 255 bytes, an action is split at every `;` and `&` (each part runs on its own; a `;` inside a string breaks it), a condition is split at one `|` or `&`. Use a callable for longer code.
- `female_text`: shown to a female player (default: `text`); `malkavian_text`: a reply's text for a Malkavian (default: `text`). Braces and line breaks in texts become `( )` and spaces. The game itself removes text between `[` and `]` from dialogue lines (notes in its files), so such text never shows.
- Voice: the game looks for `sound/character/<name without .dlg>/line<N>_col_<c>.mp3` (or .wav, .vcd), so a mod can voice its lines with loose files: for `mymod/guard.dlg` line 1 a male player hears `sound/character/mymod/guard/line1_col_e.mp3` (compare the column letters with the game's own files in `sound/character`). Without a file the text is shown.
- Starting a conversation from a script: the game's own input, `blse.fire_input(npc, 'StartPlayerDialog', '0')` (the game's Python: `npc.StartPlayerDialog(0)`).
- `hide_dialog_reply`, `set_dialog_text`, `dialog_line` and `dialog_choice` work with added rows like with the game's (a reply added with `add_dialog_reply` has the number BLSE gave it; `dialog_choice` reports it).

```python
import blse
blse.add_dialog('mymod/guard.dlg', [
    (1, 'Halt. Who goes there?', '#'),
    (2, 'A friend.', 3),
    (3, 'Pass, friend.', '#', None, 'pc.SetQuest("MyMod_Guard", 2)'),
    (4, 'Thanks.', 0),
])
blse.extend_dialog('jack_tutorial.dlg', [(10001, 'A guard? Talk nice to him.', '#'), (10002, 'Got it.', 21)])
blse.add_dialog_reply('jack_tutorial.dlg', 11, ('Seen the guard?', 10001))
```

Giving an existing NPC a conversation: `blse.set_keyvalue(npc, 'dialogname', name)` ([world](world.md)). The name is saved with the NPC: a save made afterwards still names the mod's conversation; without the mod the NPC has nothing to say (the game logs "Could not load dialog file").

A conversation can also be a real .dlg file in a [mod folder](mod-folders.md) (`<mod>/dlg/mymod/guard.dlg`), and nodes can be added to a game file with a `.dlg.append` merge file; a reply under one of the game's NPC lines always needs `add_dialog_reply`, because the game lists the replies that follow an NPC line by number.

`examples/mods/guardtalk` is a complete example mod folder (a spawned NPC with its own conversation, a reply in Jack's tutorial conversation, and a quest).

## Quests from mods

A mod adds journal quests with a merge file in its [mod folder](mod-folders.md), not by replacing the game's quest files: `<mod>/blse/merge/vdata/system/quests_<area>.txt` (`santamonica`, `downtown`, `hollywood`, `chinatown`: the journal's tabs) with `+Quest { ... }` blocks in the game's own format. Several mods can add to the same file. The game's own `pc.SetQuest(title, n)`, `pc.GetQuestState(title)`, dialogue actions and `blse.quest_changed` then work with the quest as with the game's.

```
QuestTable
{
	+Quest
	{
		"Title"		"MyMod_Guard"
		"DisplayName"	"A Word With The Guard"
		CompletionState { "ID" "1" "Description" "A guard blocks the way." "Type" "incomplete" }
		CompletionState { "ID" "2" "Description" "The guard let you pass." "Type" "success" "AwardMoney" "50" }
	}
}
```

- The game finds a quest by the START of its name: a `Title` that begins with one of the game's titles (`Gargoyle_x`) finds the game's quest instead. Use a prefix of your mod.
- Setting a quest that is in a `botch` state to another state ends the game with an error (the game's own rule): avoid `botch` states.
- Saves: the player's quests are saved by title. A save loaded after the mod was removed has no such quest any more; the journal may then show that quest's state on another quest (the game's own behaviour for an unknown title). Players should keep the mod while they play a game started with it.
