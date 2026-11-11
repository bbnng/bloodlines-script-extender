# Screens and windows

The game's menus and screens: reading and restyling them, adding to them, mods' own windows, button sounds and blocked screens. Text and elements drawn over the game are in [the HUD overlay](interface.md#hud-overlay).

## Menus and screens

On builds with the analyzed `vgui2.dll` (b0.5.17):

| Topic | `data` |
|---|---|
| `blse.menu_opened` | `cls, name = data.split('\0')`: a game screen opened |
| `blse.menu_closed` | Same fields: it closed (only after it was reported open; tabs close with their screen) |

| `name` | Screen (`cls`) |
|---|---|
| `game_menu` | The Esc menu (`CVMainMenu`) |
| `inventory` | Inventory, also used for trading (`VBarterUI`) |
| `character` | Character screen, the C key (`CharEditPanel`) |
| `journal` | The journal tab of the character screen (`QuestLogPanel`) |
| `load_game`, `save_game`, `options`, `new_game`, `help` | The game menu's dialogs |
| `map`, `hotkeys`, `character_creation`, `dialog`, `console`, `loading` | Other screens |

Delivered immediately (menus run outside game logic).

### What a screen shows

Every game screen is a tree of panels (VGUI). Mods can read it, change texts, images, visibility and positions, press its buttons, give it commands and add their own labels while the screen is open:

| Function | |
|---|---|
| `blse.open_menus()` | The open screens' names, e.g. `['inventory']` |
| `blse.menu_panels(screen)` | `[(path, class, visible, x, y, w, h, text, kind, image, command), ...]`: the screen (path `''`) and every panel in it, in pixels. `text`: the text of a label, button or text field, else `None`. `kind`: `'label'`, `'button'`, `'text_entry'`, `'image'`, `'panel'` (another VGUI panel) or `''`. `image`: an image panel's image, else `None`. `command`: the command a button sends (b0.5.32; `'ActionClicked'`, `'Close'`, ...), else `None`. `None` if the screen is not open |
| `blse.menu_set_text(screen, path, text)` | Changes the text of a label, button or text field (b0.5.31); 1 or 0 |
| `blse.menu_set_visible(screen, path, visible)` | Shows (1) or hides (0) a panel; 1 or 0 |
| `blse.menu_move(screen, path, x, y[, w, h])` | Moves a panel (and resizes it); 1 or 0 |
| `blse.menu_press(screen, path)` | Presses a button as a mouse click does: it does whatever the button does (b0.5.31); 1 or 0 |
| `blse.menu_command(screen, path, command)` | Gives a panel a command, the way its buttons do (`Panel::OnCommand`). Source's standard dialogs take `'Close'` (Options, Load, Save, ...); Bloodlines' own screens (Esc menu, inventory, character) do not use commands: press their buttons instead (b0.5.31); 1 or 0 |
| `blse.menu_set_image(screen, path, image)` | Shows another image in an image panel (`kind == 'image'`): a name below `materials/vgui/`, as in the game's `.res` files (b0.5.31). The game's own image names look like `'hud/signs/ventrue'` |
| `blse.menu_add_label(screen, parent_path, name, text, x, y, w, h)` | Adds a label below the panel at `parent_path` (`''`: the screen), or updates the one added before with that name (b0.5.31); 1 or 0. It stays as long as the screen does; labels from Python go when Python restarts |
| `blse.menu_add_button(screen, parent_path, name, text, x, y, w, h)` | Adds a button (b0.5.32): clicking it sends `blse.menu_button`. Updates the one added before with that name |
| `blse.menu_add_image(screen, parent_path, name, image, x, y, w, h)` | Adds an image panel showing `image` (b0.5.32); change it with `menu_set_image` |
| `blse.menu_add_text_entry(screen, parent_path, name, text, x, y, w, h[, multiline])` | Adds a text field of the game's own kind (b0.5.36); `multiline=1`: several lines, Enter starts a new one. Read its text with `menu_panels` (kind `text_entry`), change it with `menu_set_text`. `text` is real text the player has to delete; for a faint hint use `menu_set_hint` (b0.5.37) |
| `blse.menu_remove(screen, path)` | Removes a label, button, image or text field this mod added (b0.5.31) |
| `blse.menu_button` (event) | `screen, path = data.split('\0')`: a button this or another mod added was clicked (b0.5.32). Delivered at the next painted frame, outside the game's click handling, so a handler may remove the button or its window. In Bloodlines' Esc menu, which keeps the mouse to its own buttons, an added button does not light up, but its clicks are reported all the same |

A `path` names a panel by the panel names from the screen down, joined by `/` (`'ActionButton'`, `'StatsPanel/HumanityLabel'`); any panel can also be named by its position, `#0`, `#1`, ... (for unnamed panels). Case does not matter. Log `menu_panels` once to find the names.

The game may refill a screen when it opens or updates it (selecting an item, switching tabs): change it again from `blse.menu_opened` or after the player's action. A label keeps its size when its text changes, so longer text is cut off unless the label is also made wider with `menu_move`.

```python
def on_open(topic, data):
    cls, name = data.split('\0')
    if name == 'game_menu':
        blse.menu_set_text('game_menu', 'BTN_OPTIONS', 'Settings')
blse.subscribe('blse.menu_opened', on_open)
```

### Windows of the game's own kind

| Function / topic | |
|---|---|
| `blse.window_create(name, title, x, y, w, h)` | A window like the game's own dialogs (a vgui2 `Frame`: title bar, close button, moved and resized by the player), shown, at `x, y` with size `w, h` (pixels). It takes the mouse and keyboard while shown, as the inventory does. `name` (1-63 of `A-Z a-z 0-9 _ -`) works as the screen for every `menu_` function: `menu_add_label('mywin', '', ...)`, `menu_add_button`, `menu_add_image`, `menu_add_text_entry`, `menu_panels('mywin')`, ... (`''` is the window itself). Called again for your window: a new title, position and size, and shown again if the player closed it (b0.5.37). Returns 1 or 0 |
| `blse.window_show(name, visible)` / `blse.window_remove(name)` | Hide or show it again; delete it with what is in it. Only your own windows |
| `blse.windows()` | The mods' windows' names |
| `blse.window_closed` (event) | `name`: the player closed it with its close button (it is hidden; `window_show(name, 1)` shows it again) |

A Python restart removes Python's windows (scripts make them again), and a plugin's go when it is unloaded. The windows look like the game's other Valve-style dialogs and the console, from the game's scheme files; their colors and fonts can be changed (see Restyling below). A shown window has the keyboard: the console cannot be typed into until it is hidden or closed, so give it a button to close it. For a look entirely of your own, draw a panel with the HUD overlay instead (boxes, images, text and fields).

```python
def open_notes(name, args):
    blse.window_create('notes', 'Notes', 120, 100, 460, 330)
    blse.menu_add_text_entry('notes', '', 'text', '', 20, 40, 420, 220, 1)
    blse.menu_add_button('notes', '', 'save', 'Save', 20, 275, 120, 30)
blse.add_command('notes', open_notes)
```

A window stays until your mod hides or removes it, also over the Esc menu, the main menu and loading screens. To hide it with the game's menus, use the screen and level events:

```python
def on_menu(topic, data):
    if data.split('\0')[1] == 'game_menu':                       # the Esc menu
        blse.window_show('notes', topic == 'blse.menu_closed')   # hidden while it is open
blse.subscribe('blse.menu_opened', on_menu)
blse.subscribe('blse.menu_closed', on_menu)
blse.subscribe('blse.level_shutdown', lambda topic, data: blse.window_remove('notes'))
```

### Restyling

Colors and fonts of any panel: the game's screens (the Esc menu's buttons, the inventory's and character screen's labels) and mods' own panels and windows. A screen applies its scheme (its colors and fonts) when it is shown, sometimes again later: BLSE keeps the style and sets it again whenever the game changes it, for as long as the panel exists. A screen the game makes anew (some are made each time they open) needs it again: restyle in `blse.menu_opened`. The latest change wins when two mods restyle the same panel.

| Function | |
|---|---|
| `blse.menu_set_colors(screen, path, fg[, bg])` | The text color (`fg`) and the background (`bg`) as `'#RRGGBB'` or `'#RRGGBBAA'`; `None` keeps one. A background with alpha `00` is not drawn. Labels, buttons and text fields color their text; windows and other panels their background. Returns 1 or 0 |
| `blse.menu_set_font(screen, path, face, size[, weight])` | A font for a label, button or text field: any Windows font (`'Georgia'`, `'Courier New'`) or one the game installed, `size` in pixels (6-128), `weight` 100-900 (400 normal, 700 bold). Works once the game has drawn its first frame (fonts are made through its drawing surface). Returns 1 or 0 |
| `blse.menu_set_border(screen, path, visible)` | Whether the panel draws its outline. Returns 1 or 0 (a window's frame lines are drawn by the window itself and stay) |
| `blse.menu_reset_style(screen, path)` | The game's own colors, font and outline again (what the game itself last set). Returns 1, or 0 if the panel was not restyled from Python |
| `blse.menu_set_hint(screen, path, hint)` | A hint shown faintly while a text field added from Python is empty (`''` removes it). Only fields mods added (the game's own text fields draw themselves). Returns 1 or 0 |

A Python restart gives every panel Python restyled its own look back; a plugin's go when it is unloaded or disabled.

```python
def on_opened(topic, data):
    if data == 'game_menu':
        for name in ('BTN_CONTINUE', 'BTN_SAVEGAME'):
            blse.menu_set_colors('game_menu', name, '#E0C060')
            blse.menu_set_font('game_menu', name, 'Georgia', 22, 700)
blse.subscribe('blse.menu_opened', on_opened)
```

Round corners and other shapes: VGUI draws rectangles only. A window can still look rounded: make its background transparent (`menu_set_colors(name, '', None, '#00000000')`) and put an image with rounded corners behind its contents (`menu_add_image` with your own material).

### Button sounds

(b0.5.49) The game's buttons have no sounds of their own (only the main menu plays a few, its
own way). Mods give any button sounds, the game's own (main and Esc menu, Options and the other
GameUI dialogs, the character sheet, the inventory, ...) and mods' own, also on the main menu with
no level loaded:

| Function | |
|---|---|
| `blse.set_button_sound(screen, button, kind, file[, volume[, pitch]])` | When a button on `screen` matching `button` does `kind`, `file` (below `sound/`) plays. `screen`: a screen name (`'game_menu'` is the main menu and the Esc menu, `'options'`, `'character'`, ...; a mod's window name) or a pattern. `button`: the path as `menu_panels` shows it, or just the button's own name, or a pattern. `kind`: `'hover'` (it lights up under the pointer), `'leave'` (it goes dark), `'press'` (the left mouse button goes down on it), `'click'` (it does its action: mouse release, keys, `menu_press`). `volume` 0..1 (default 1), `pitch` 100 normal. `file` `''` or `None` removes the rule. 1 or 0 |
| `blse.button_sounds([screen])` | `[(screen, button, kind, file, volume, pitch, mine), ...]`: every mod's rules (those whose screen pattern matches `screen`), oldest first; `mine` is 1 for Python's. For finding out who set what |
| `blse.play_ui_sound(file[, volume[, pitch]])` | Plays an interface sound the way the game's main menu plays its own: also at the main menu with no level loaded and over the paused Esc menu. 1 or 0 |
| `blse.menu_hover` (event) | `screen, path = data.split('\0')`: a button lit up under the pointer (any button of an open screen or window). Delivered at the next painted frame |

Patterns: `*` any characters (`/` included), `?` one character; case does not matter. A pattern
without `/` matches a button's whole path or its own name (`'BTN_*'` matches `'Panel/BTN_OPTIONS'`).
When several rules name the same button and kind, one naming it without wildcards wins over a
wildcard one; otherwise the rule set later wins (whichever mod set it). Setting a rule again
replaces your own and makes it the latest. Rules from Python go when Python restarts; a plugin's
when it is unloaded or disabled.

Rules apply to buttons as they appear: a screen the game builds anew each time it opens gets them
again by itself (no need to set them in `blse.menu_opened`). Buttons the player cannot use (disabled)
are silent. A button press runs before the button's action, so a press sound plays even when the
action closes the screen.

The main menu's own sounds stay (`interface/mm_cursor_over.wav`, `mm_cursor_left.wav`,
`mm_click_on.wav`): to change or silence them, replace those files in a mod folder. A hover rule on
the main menu plays together with the game's own hover sound.

Core rule: nothing is attached to any button while no rule exists and nobody listens to
`blse.menu_hover`; listening to `blse.menu_hover` attaches BLSE to every button of the open screens.

```python
blse.set_button_sound('*', '*', 'hover', 'interface/bubble_click_on.wav', 0.6)
blse.set_button_sound('*', '*', 'click', 'interface/bubble_click_off.wav')
blse.set_button_sound('game_menu', 'BTN_QUIT', 'hover', 'mymod/ui/creak.wav')  # beats the '*' rule
```

### Controls, lists and blocked screens

The game's own controls, added like `menu_add_button` (to a game screen or a mod's window; they live as long as it does). Positions and sizes in pixels. Each returns 1 or 0.

| Function | |
|---|---|
| `blse.menu_add_checkbox(screen, parent_path, name, text, checked, x, y, w, h)` | A checkbox |
| `blse.menu_add_slider(screen, parent_path, name, minimum, maximum, value, x, y, w, h)` | A slider of whole numbers. A click on it moves the knob there |
| `blse.menu_add_dropdown(screen, parent_path, name, items, selected, x, y, w, h)` | A drop-down list (1-256 strings); its value is the chosen text |
| `blse.menu_add_progress(screen, parent_path, name, value, x, y, w, h)` | A progress bar, 0 to 1 |
| `blse.menu_add_list(screen, parent_path, name, x, y, w, h)` | A scrolling list (scroll bar and mouse wheel) |
| `blse.menu_list_add(screen, list_path, row, text[, height])` | A row at the end (24 pixels high by default), or new text for an existing row. Rows are buttons: a click is `blse.menu_button` with the path `'<list>/<row>'` |
| `blse.menu_list_clear(screen, list_path)` | Removes every row |
| `blse.menu_value(screen, path)` | A control's value as text: `'1'`/`'0'`, a slider's number, a progress bar's `'0.400'`, a drop-down's text; also the game's own controls (the options screens). `None` for other panels |
| `blse.menu_set_value(screen, path, value)` | Sets a checkbox, slider, progress bar or drop-down (also the game's own) |
| `blse.menu_set_items(screen, path, items)` | New choices for a drop-down this mod added |
| `blse.menu_changed` (event) | `screen, path, value = data.split('\0')`: the player changed a checkbox, slider or drop-down a mod added (not changes made with `menu_set_value`) |
| `blse.menu_block(screen[, on])` | Keeps a game screen from opening so a mod shows its own: `'inventory'`, `'character'`, `'journal'`, `'map'`, `'hotkeys'` or `'game_menu'` (`ValueError` for others). The key that opens it does nothing while the player is in the game (found by the command bound to it, so it follows the player's own keys; Escape for the game menu); a screen open already stays open. Several mods may block a screen; it opens again when none does. Blocking the inventory also blocks bartering (the same screen) |
| `blse.menu_blocked` (event) | `cls, name = data.split('\0')`: the player pressed the key of a blocked screen: show the mod's own now |
| `blse.hud_in_menus(id[, on])` | A HUD element (text, box, image, input) also drawn, and clicked, while game screens are open, the game's menu is up and in the main menu |

Notes: this game's scroll bars and sliders cannot be dragged (also the game's own, in its options); they move by clicking and the mouse wheel. Sliders BLSE adds show a track but no knob; their value is set by clicking along them and read with `menu_value`.

```python
def open_bag(topic, data):
    blse.window_create('bag', 'Bag', 200, 100, 420, 520)
    blse.menu_add_list('bag', '', 'items', 10, 40, 400, 470)
    for cls in blse.inventory():
        blse.menu_list_add('bag', 'items', cls, cls)
blse.menu_block('inventory')
blse.subscribe('blse.menu_blocked', open_bag)
```
