# Interface for plugins

This page is the plugin reference for everything the player sees and clicks:

- **on-screen text**: a message in the middle of the screen, the top-left corner or the console;
- **the game's menus and screens** (the Esc menu, inventory, character sheet, Options): reading what they show, changing their labels, buttons, colours and fonts, adding your own labels, buttons, images, text fields and controls, making windows of the game's own kind, giving buttons sounds, keeping a screen from opening;
- **the HUD overlay**: text, boxes, images, lines and shapes BLSE draws over the game while a level runs, with clicks and text entry fields;
- **clans while a character is made**.

Come here to show something to the player or to let the player choose something. The Python pages ([interface](../python/interface.md), [screens](../python/screens.md)) describe the same features with Python examples; this page gives the C side.

A minimal example: a console command that shows a message, and a HUD line that stays in the top-left corner.

```c
#include "blse_api.h"

static const BLSE_HostAPI *host;

static void BLSE_CALL hello_cmd(int argc, const char *const *argv, const char *args, void *user) {
    if (!host->show_text(host->context, "Hello from my plugin", BLSE_TEXT_CENTER))
        host->console_print(host->context, "no level is running\n");
    /* green text, 2% from the left and top, 24 pixels high */
    host->hud_set(host->context, "status", "My mod is on", 0.02f, 0.02f, 0x40FF40FFu, 24);
}

BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI *h) {
    host = h;
    if (h->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(h, hud_set)) return 0;
    h->add_command(h->context, "mymod_hello", "Shows a greeting", hello_cmd, NULL);
    return 1;
}
```

Important, before you start:

- **Main thread only.** Every function on this page returns 0 from another thread, except `translate_text` (any thread). Use [`add_task`](getting-started.md#add_task) to get onto the main thread.
- **`show_text`, `hud_cursor` (turning it on) and the HUD need a running level** for what they show to be seen; the HUD overlay is hidden under game screens unless you ask otherwise ([`hud_in_menus`](#hud_in_menus)).
- **Your elements, panels, windows, styles and sounds belong to your plugin.** Other plugins and Python cannot change them by id, and they are removed when your plugin is disabled or unloaded (HUD elements when it is disabled).
- **The game may rebuild a screen** when it opens or updates it (selecting an item, switching tabs): make your changes again from [`blse.menu_opened`](#blsemenu_opened-blsemenu_closed).
- **Features depend on the game's interface DLLs**: menu functions need the analyzed `vgui2.dll`, the HUD overlay the analyzed `vguimatsurface.dll` (both the original game and the Unofficial Patch ship them). Otherwise the functions return 0.

## Words used on this page

| Word | Meaning |
|---|---|
| Screen | One of the game's menus or dialogs, named by BLSE: `game_menu` (the Esc menu, also the main menu), `inventory`, `character`, `journal`, `options`, ... (full list under [`blse.menu_opened`](#blsemenu_opened-blsemenu_closed)). A window your plugin makes also works as a screen, by its name |
| Panel | One part of a screen: a label, a button, an image, a text field, or a container of other panels. The game's interface (VGUI) is a tree of panels |
| Path | Which panel of a screen you mean: the panel names from the screen down, joined by `/` (`"StatsPanel/HumanityLabel"`); any panel can also be named by its position among its siblings, `#0`, `#1`, ... `""` is the screen itself. Case does not matter |
| Pixels, fractions | Menu functions take positions and sizes in pixels. HUD functions take fractions of the screen: x 0 is the left edge, 1 the right edge; y 0 the top, 1 the bottom |
| HUD overlay | BLSE's own drawing layer over the game: your *elements* (text, boxes, images, lines, shapes, input fields), each with an *id* you choose |
| Colour `0xRRGGBBAA` | A 32-bit number: red, green, blue, alpha (opacity), one byte each. `0xFF0000FF` is opaque red, `0x00000080` half-transparent black, alpha `00` invisible |
| Cursor mode | A state in which the mouse moves a pointer over the HUD instead of turning the view; clicks go to HUD elements |
| Material | A `.vmt` file below `materials/` naming a texture and how it is drawn. HUD images take a material path without `materials/` and `.vmt` |
| `$KEY` text | A translation key: text starting with `$` is replaced by its translation from the mods' translation files (see [Translated interface text](#translated-interface-text)) |
| Owner | Who made an element: `"python"` or a plugin's name. Events about HUD elements end with the owner, so you can ignore other mods' elements |

## On-screen text

`show_text(context, text, kind)` (b0.5.16) shows text to the player: `BLSE_TEXT_CENTER` (middle of the screen), `BLSE_TEXT_TOP` (top-left line) or `BLSE_TEXT_CONSOLE`. Returns 0 if no level is running or the build is not recognized. See [the Python reference](../python/interface.md#on-screen-text).

### show_text

```c
int show_text(void *context, const char *text, int kind);
```

Shows a short message through the game's own text messages. (b0.5.16)

When to use it: tell the player something happened ("Your sire would be proud.", "Blood restored").

- `text`: UTF-8, up to about 190 bytes (longer text is cut). Any characters are safe (`%` is escaped for the game's formatting; on screen a `%s`-like directive gets a separator shown as a dot, see the Python reference). Text that starts with `#` is replaced by the game's message of that name from its message table (`scripts/titles.txt`), if there is one; only the first character counts.
- `kind`: `BLSE_TEXT_CENTER` (4) in the middle of the screen for a few seconds, `BLSE_TEXT_TOP` (3) a line at the top left in the HUD's small-caps font (several lines stack), `BLSE_TEXT_CONSOLE` (2) a line in the console.
- Returns 1 if sent, 0 if no level is running, `kind` is invalid, `text` is `NULL`, or the build is not recognized. Main thread.

```c
host->show_text(host->context, "Blood: 100% restored", BLSE_TEXT_TOP);
```

## Menus and screens

`blse.menu_opened` and `blse.menu_closed` (b0.5.17): the screen's class name and BLSE's name for it (`game_menu`, `inventory`, `character`, `journal`, `load_game`, ...). See [the Python reference](../python/screens.md#menus-and-screens).

What a screen shows (b0.5.30), main thread only:

- `open_menus(context, buffer, capacity, &size)`: the open screens' names, separated by `'\n'`.
- `menu_panels(context, screen, buffer, capacity, &size)`: the screen and every panel in it. Records are separated by `'\x1e'`, fields by `'\x1f'`: path, class, visible, x, y, w, h, label (0/1), text (UTF-8). 0 if the screen is not open.
- `menu_set_text(context, screen, path, text)`, `menu_set_visible(context, screen, path, visible)`, `menu_move(context, screen, path, x, y, w, h)` (a negative `w` or `h` keeps the size): 1 or 0.
- b0.5.31: `menu_panels` records gain two fields, kind (`label`, `button`, `text_entry`, `image`, `panel` or empty) and image; `menu_set_text` also changes buttons and text fields; `menu_set_image(context, screen, path, image)`, `menu_press(context, screen, path)`, `menu_command(context, screen, path, command)`, `menu_add_label(context, screen, parent_path, name, text, x, y, w, h)` and `menu_remove(context, screen, path)` (labels this plugin added; they go when it is unloaded): 1 or 0.
- b0.5.32: `menu_panels` records gain a twelfth field, the command a button sends; `menu_add_button(context, screen, parent_path, name, text, x, y, w, h)` (a click publishes `BLSE_MSG_MENU_BUTTON`: screen, path) and `menu_add_image(context, screen, parent_path, name, image, x, y, w, h)`.

- b0.5.36: `window_create(context, name, title, x, y, w, h)`, `window_show(context, name, visible)`, `window_remove(context, name)` (windows of the game's own kind whose name works as a screen; topic `BLSE_MSG_WINDOW_CLOSED`) and `menu_add_text_entry(context, screen, parent_path, name, text, x, y, w, h, multiline)`.

- b0.5.37: `menu_set_colors(context, screen, path, fg, bg)` ("#RRGGBB" or "#RRGGBBAA", NULL keeps one), `menu_set_font(context, screen, path, face, size, weight)`, `menu_set_border(context, screen, path, visible)`, `menu_reset_style(context, screen, path)` and `menu_set_hint(context, screen, path, hint)`; a plugin's styles are undone when it is disabled or unloaded. `window_create` for an existing window of the plugin also shows it again.

- b0.5.49, button sounds: `set_button_sound(context, screen, button, kind, file, volume, pitch)` (kind `"hover"`, `"leave"`, `"press"` or `"click"`; `screen` and `button` names or patterns with `*` and `?`; `file` below `sound/`, `""` removes this plugin's rule), `clear_button_sounds(context)` (all of this plugin's rules; also done when the plugin is disabled or declines to load) and `play_ui_sound(context, file, volume, pitch)` (as the game's main menu plays its sounds, also with no level loaded). A rule naming the button without wildcards beats a wildcard one, otherwise the later rule wins, across plugins and Python. Topic `BLSE_MSG_MENU_HOVER` (`"blse.menu_hover"`): a button lit up; payload screen, path (NUL-separated), published at the next paint while anyone subscribes. Main thread. See [Button sounds](../python/screens.md#button-sounds).

Paths and behaviour as in [the Python reference](../python/screens.md#what-a-screen-shows).

All menu functions: main thread; each returns 1 or 0 unless an entry says otherwise. `screen` is BLSE's name of an open game screen, or the name of a window your plugin made. A label keeps its size when its text changes, so longer text is cut off unless you also make the label wider with `menu_move`.

```c
/* Rename the Esc menu's Options button whenever the menu opens. */
static void BLSE_CALL on_open(const char *topic, const void *payload, size_t size, void *user) {
    char name[32];
    if (payload_field(payload, size, 1, name, sizeof name) && !strcmp(name, "game_menu"))
        host->menu_set_text(host->context, "game_menu", "BTN_OPTIONS", "Settings");
}
host->subscribe(host->context, BLSE_MSG_MENU_OPENED, on_open, NULL);
```

(`payload_field` is the helper from [Payloads](getting-started.md#payloads).)

### blse.menu_opened, blse.menu_closed

Topics `BLSE_MSG_MENU_OPENED` and `BLSE_MSG_MENU_CLOSED` (b0.5.17). A game screen opened or closed. Payload, two fields: the screen's class name and BLSE's name for it. A close is published only after an open; tabs close with their screen. Delivered at once (menus run outside game logic). Needs the analyzed `vgui2.dll`.

| BLSE's name | Screen (class) |
|---|---|
| `game_menu` | The Esc menu (`CVMainMenu`) |
| `inventory` | Inventory, also used for trading (`VBarterUI`) |
| `character` | Character screen, the C key (`CharEditPanel`) |
| `journal` | The journal tab of the character screen (`QuestLogPanel`) |
| `load_game`, `save_game`, `options`, `new_game`, `help` | The game menu's dialogs |
| `map`, `hotkeys`, `character_creation`, `dialog`, `console`, `loading` | Other screens |

### open_menus

```c
int open_menus(void *context, char *buffer, size_t capacity, size_t *size);
```

Copies the names of the screens open now, separated by `'\n'` (no `'\n'` after the last), following the [output buffer rules](getting-started.md#output-buffers-buffer-capacity-size). `""` if none is open. (b0.5.30)

### menu_panels

```c
int menu_panels(void *context, const char *screen, char *buffer, size_t capacity, size_t *size);
```

Copies a description of the screen and every panel in it, the screen first. Use it once to find the names of the panels you want to change. (b0.5.30; more fields b0.5.31 and b0.5.32)

- Records are separated by the byte `'\x1e'`, fields within a record by `'\x1f'`. Twelve fields per record:

| # | Field | Meaning |
|---|---|---|
| 0 | path | The panel's path (`""` the screen itself) |
| 1 | class | Its VGUI class name |
| 2 | visible | `1` or `0` |
| 3-6 | x, y, w, h | Position and size in pixels |
| 7 | label | `1` if it is a label, else `0` |
| 8 | text | The text of a label, button or text field (UTF-8), else empty |
| 9 | kind | `label`, `button`, `text_entry`, `image`, `panel` or empty (b0.5.31) |
| 10 | image | An image panel's image (b0.5.31) |
| 11 | command | The command a button sends, such as `ActionClicked` or `Close` (b0.5.32) |

- A `'\x1e'` or `'\x1f'` inside a field (a label's text could hold one) is given as a space.
- Returns 1, or 0 if the screen is not open.

```c
size_t n = 0;
host->menu_panels(host->context, "game_menu", NULL, 0, &n);
char *all = (char *)malloc(n + 1);
if (all && host->menu_panels(host->context, "game_menu", all, n + 1, &n)) {
    for (char *rec = all; rec && *rec; ) {
        char *next = strchr(rec, '\x1e');
        if (next) *next++ = 0;
        char *path = rec, *end = strchr(rec, '\x1f');
        if (end) *end = 0;
        host->log(path);   /* one panel path per line in the plugin's log */
        rec = next;
    }
}
free(all);
```

### menu_set_text, menu_set_visible, menu_move

```c
int menu_set_text(void *context, const char *screen, const char *path, const char *text);
int menu_set_visible(void *context, const char *screen, const char *path, int visible);
int menu_move(void *context, const char *screen, const char *path, int x, int y, int w, int h);
```

Change one panel of a screen. (b0.5.30; `menu_set_text` on buttons and text fields b0.5.31)

- `menu_set_text`: the new text of a label, button or text field (UTF-8; `$KEY` text is translated). `text` must not be `NULL`.
- `menu_set_visible`: 1 shows, 0 hides.
- `menu_move`: the new position in pixels (relative to the parent panel); `w` and `h` the new size, a negative `w` or `h` keeps the size.
- Return 1, or 0 if the screen is not open or the path names no panel.

### menu_set_image, menu_press, menu_command

```c
int menu_set_image(void *context, const char *screen, const char *path, const char *image);
int menu_press(void *context, const char *screen, const char *path);
int menu_command(void *context, const char *screen, const char *path, const char *command);
```

(b0.5.31)

- `menu_set_image` shows another image in an image panel (kind `image`): a name below `materials/vgui/`, as in the game's `.res` files (the game's own look like `"hud/signs/ventrue"`).
- `menu_press` presses a button as a mouse click does: it does whatever the button does. On the main menu and Esc menu (`game_menu`) it returns 0 while a window or question is open there, because the game ignores the button then.
- `menu_command` gives a panel (usually the screen, path `""`) a command, the way its buttons do (`Panel::OnCommand`). Source's standard dialogs take `"Close"` (Options, Load, Save, ...). Bloodlines' own screens (Esc menu, inventory, character) do not use commands: press their buttons instead.

### menu_hover

```c
int menu_hover(void *context, const char *screen, const char *path, int entered);
```

(0.8)

- Tells a panel that the mouse came over it (`entered` 1) or left it (0), as the game's own mouse handling does. Nothing moves: the panel only reacts as it would to the mouse.
- Some of the game's controls act on hover, not only on clicks. On the character sheet a dot button (`v 3 charisma`) buys a point only after the mouse came over its row: a mod that presses the dots with `menu_press` calls `menu_hover` on the same button first.
- Return 1, or 0 if the screen is not open or the path names no panel.

### menu_add_label, menu_add_button, menu_add_image, menu_remove

```c
int menu_add_label(void *context, const char *screen, const char *parent_path, const char *name, const char *text, int x, int y, int w, int h);
int menu_add_button(void *context, const char *screen, const char *parent_path, const char *name, const char *text, int x, int y, int w, int h);
int menu_add_image(void *context, const char *screen, const char *parent_path, const char *name, const char *image, int x, int y, int w, int h);
int menu_remove(void *context, const char *screen, const char *path);
```

Add your own panels to a screen or to your window. (labels b0.5.31; buttons and images b0.5.32)

- `parent_path`: the panel to add it to (`""`: the screen itself).
- `name`: your panel's name; its path is then `parent_path/name` (or `name`). Calling again with the same name updates the panel your plugin added (text or image, position, size) instead of adding another; it must be of the same kind.
- `text` (label, button): UTF-8, `$KEY` text is translated. `image`: a name below `materials/vgui/`.
- `x, y, w, h`: pixels, relative to the parent.
- A click on your button publishes [`blse.menu_button`](#blsemenu_button).
- `menu_remove` removes a label, button, image, text field or control your plugin added (not the game's panels; hide those with `menu_set_visible`).
- Your panels live as long as the screen does; a plugin's go when it is unloaded.

```c
host->menu_add_button(host->context, "game_menu", "", "mymod_btn", "My mod", 40, 400, 160, 30);
```

### blse.menu_button

Topic `BLSE_MSG_MENU_BUTTON` (b0.5.32). A button a mod added was clicked (yours or another mod's: compare the screen and path). Payload, two fields: the screen's name and the button's path. Delivered at the next painted frame, outside the game's click handling, so a handler may remove the button or its window. In Bloodlines' Esc menu, which keeps the mouse to its own buttons, an added button does not light up, but its clicks are reported all the same. A row of a [list](#menu_add_list-menu_list_add-menu_list_clear) is a button too: its path is `<list>/<row>`.

### window_create, window_show, window_remove

```c
int window_create(void *context, const char *name, const char *title, int x, int y, int w, int h);
int window_show(void *context, const char *name, int visible);
int window_remove(void *context, const char *name);
```

A window like the game's own dialogs (a vgui2 Frame: title bar, close button, moved and resized by the player). (b0.5.36)

When to use it: a settings dialog, a notes window, a shop list of your own.

- `name`: 1-63 characters of `A-Z a-z 0-9 _ -`. It then works as the `screen` for every `menu_` function (`""` is the window itself): add labels, buttons, images, text fields and controls to it.
- `title`: the title bar's text. `x, y, w, h`: position and size in pixels.
- The window is shown at once and takes the mouse and keyboard while shown, as the inventory does (the console cannot be typed into until it is hidden: give it a button that closes it).
- Calling `window_create` again for your window changes its title, position and size, and shows it again if the player closed it (b0.5.37).
- `window_show` hides (0) or shows (1) it; `window_remove` deletes it with everything in it. Only your own windows.
- A window stays over the Esc menu, the main menu and loading screens until you hide it: hide it from `blse.menu_opened` / `blse.level_shutdown` if it should not.
- A plugin's windows go when it is unloaded.

```c
host->window_create(host->context, "mymod_notes", "Notes", 120, 100, 460, 330);
host->menu_add_text_entry(host->context, "mymod_notes", "", "text", "", 20, 40, 420, 220, 1);
host->menu_add_button(host->context, "mymod_notes", "", "close", "Close", 20, 275, 120, 30);
```

### blse.window_closed

Topic `BLSE_MSG_WINDOW_CLOSED` (b0.5.36). The player closed a mod's window with its close button; it is hidden (`window_show(name, 1)` shows it again). Payload: the window's name.

### menu_add_text_entry

```c
int menu_add_text_entry(void *context, const char *screen, const char *parent_path, const char *name, const char *text,
                        int x, int y, int w, int h, int multiline);
```

Adds a text field of the game's own kind (b0.5.36), like `menu_add_label`. `multiline` 1: several lines, Enter starts a new one. `text` is real text the player has to delete; for a faint hint use [`menu_set_hint`](#menu_set_colors-menu_set_font-menu_set_border-menu_reset_style-menu_set_hint). Read its text with `menu_panels` (kind `text_entry`, field 8), change it with `menu_set_text`.

### menu_set_colors, menu_set_font, menu_set_border, menu_reset_style, menu_set_hint

```c
int menu_set_colors(void *context, const char *screen, const char *path, const char *fg, const char *bg);
int menu_set_font(void *context, const char *screen, const char *path, const char *face, int size, int weight);
int menu_set_border(void *context, const char *screen, const char *path, int visible);
int menu_reset_style(void *context, const char *screen, const char *path);
int menu_set_hint(void *context, const char *screen, const char *path, const char *hint);
```

Restyle any panel: the game's screens and mods' own panels and windows. (b0.5.37)

- `menu_set_colors`: the text colour `fg` and the background `bg` as `"#RRGGBB"` or `"#RRGGBBAA"` text; `NULL` keeps one. A background with alpha `00` is not drawn. Labels, buttons and text fields colour their text; windows and other panels their background. An invalid colour returns 0.
- `menu_set_font`: a font for a label, button or text field. `face`: any Windows font (`"Georgia"`) or one the game installed; `size` in pixels, 6-128; `weight` 100-900 (400 normal, 700 bold). Fonts are made through the game's drawing surface, so this works only after the game has drawn its first frame.
- `menu_set_border`: whether the panel draws its outline (1) or not (0). A window's frame lines are drawn by the window and stay.
- `menu_reset_style`: the game's own colours, font and outline again for a panel your plugin restyled; 0 if your plugin did not restyle it.
- `menu_set_hint`: a hint shown faintly while a text field a mod added is empty (`""` or `NULL`: none). Only fields mods added (the game's own text fields draw themselves).
- A screen applies its colours and fonts when it is shown, sometimes again later: BLSE keeps your style and sets it again whenever the game changes it, for as long as the panel exists. A screen the game makes anew each time it opens needs it again: restyle in `blse.menu_opened`. The latest change wins when two mods restyle one panel. Your styles are undone when your plugin is disabled or unloaded.

```c
host->menu_set_colors(host->context, "game_menu", "BTN_CONTINUE", "#E0C060", NULL);
host->menu_set_font(host->context, "game_menu", "BTN_CONTINUE", "Georgia", 22, 700);
```

### set_button_sound, clear_button_sounds

```c
int set_button_sound(void *context, const char *screen, const char *button, const char *kind, const char *file, float volume, int pitch);
int clear_button_sounds(void *context);
```

Sounds for any button: the game's own (main and Esc menu, Options and the other dialogs, the character sheet, the inventory, ...) and mods' own, also on the main menu with no level loaded. (b0.5.49)

- `screen`: a screen name (`"game_menu"` is the main menu and the Esc menu, `"options"`, `"character"`, ...; a mod's window name) or a pattern.
- `button`: the path as `menu_panels` writes it, or just the button's own name, or a pattern. Patterns: `*` any characters (`/` included), `?` one; case ignored. A pattern without `/` matches a button's whole path or its own name (`"BTN_*"` matches `"Panel/BTN_OPTIONS"`).
- `kind`: `"hover"` (it lights up under the pointer), `"leave"` (it goes dark), `"press"` (the left mouse button goes down on it), `"click"` (it does its action: mouse release, keys, `menu_press`).
- `file`: below `sound/`; `""` removes your rule. `volume` 0 to 1, `pitch` 100 normal.
- Which rule wins for one button and kind: one naming it without wildcards beats a wildcard one; otherwise the rule set later wins (from any plugin or Python). Setting your rule again replaces it and makes it the latest.
- Rules apply to buttons as they appear (no need to set them again in `blse.menu_opened`). Disabled buttons are silent. A press sound plays even when the action closes the screen.
- The main menu's own sounds stay (replace their files in a mod folder to change them).
- `clear_button_sounds` removes all of your plugin's rules (also done when it is disabled or declines to load). Returns 1.
- Nothing is attached to any button while no rule exists and nobody listens to `blse.menu_hover`.

```c
host->set_button_sound(host->context, "*", "*", "hover", "interface/bubble_click_on.wav", 0.6f, 100);
host->set_button_sound(host->context, "game_menu", "BTN_QUIT", "hover", "mymod/ui/creak.wav", 1.0f, 100);
```

`play_ui_sound`, which plays an interface sound the same way, is on the world page: [play_sound, stop_sound, play_ui_sound](world-and-data.md#play_sound-stop_sound-play_ui_sound).

### blse.menu_hover

Topic `BLSE_MSG_MENU_HOVER` (b0.5.49). A button lit up under the pointer: any button of an open screen or a mod's window, the game's own included. Payload, two fields: the screen's name and the button's path (as `menu_panels` writes it). Published at the next paint, and only while someone subscribes (BLSE watches the open screens' buttons only then, or while button sounds exist).

## Controls, lists and blocked screens

The game's own controls, added like `menu_add_button` to a game screen or a mod's window (they live as long as it does), plus blocking screens and showing HUD elements over menus. (b0.5.46) Positions and sizes in pixels. Main thread; each returns 1 or 0. Behaviour as in [the Python reference](../python/screens.md#controls-lists-and-blocked-screens).

This game's scroll bars and sliders cannot be dragged (the game's own neither); they move by clicking and the mouse wheel. Sliders BLSE adds show a track but no knob: the player clicks along them, and you read the value with `menu_value`.

```c
/* A mod's own inventory: block the game's, and open a window with a list instead. */
static void BLSE_CALL on_blocked(const char *topic, const void *payload, size_t size, void *user) {
    host->window_create(host->context, "bag", "Bag", 200, 100, 420, 520);
    host->menu_add_list(host->context, "bag", "", "items", 10, 40, 400, 470);
    host->menu_list_add(host->context, "bag", "items", "bloodpack", "Blood pack", 24);
}
host->menu_block(host->context, "inventory", 1);
host->subscribe(host->context, BLSE_MSG_MENU_BLOCKED, on_blocked, NULL);
```

### menu_add_checkbox, menu_add_slider, menu_add_dropdown, menu_add_progress

```c
int menu_add_checkbox(void *context, const char *screen, const char *parent_path, const char *name, const char *text,
                      int checked, int x, int y, int w, int h);
int menu_add_slider(void *context, const char *screen, const char *parent_path, const char *name,
                    int minimum, int maximum, int value, int x, int y, int w, int h);
int menu_add_dropdown(void *context, const char *screen, const char *parent_path, const char *name,
                      const char *const *items, size_t item_count, const char *selected, int x, int y, int w, int h);
int menu_add_progress(void *context, const char *screen, const char *parent_path, const char *name,
                      float value, int x, int y, int w, int h);
```

Settings controls for an options window. `screen`, `parent_path`, `name`, `x, y, w, h` as for [`menu_add_label`](#menu_add_label-menu_add_button-menu_add_image-menu_remove).

- Checkbox: `text` beside it; `checked` 1 or 0.
- Slider: whole numbers from `minimum` to `maximum` (`maximum` must be greater than `minimum`), starting at `value`. A click on it moves the value there.
- Drop-down: `items` is an array of `item_count` strings (1 to 256); `selected` the text chosen at first. Its value is the chosen text.
- Progress bar: `value` from 0 to 1 (values outside are clamped).
- When the player changes a checkbox, slider or drop-down, [`blse.menu_changed`](#blsemenu_changed) is published.

```c
static const char *speeds[] = { "Slow", "Normal", "Fast" };
host->menu_add_checkbox(host->context, "mymod_opts", "", "enabled", "Enabled", 1, 20, 40, 200, 24);
host->menu_add_slider(host->context, "mymod_opts", "", "volume", 0, 100, 80, 20, 80, 200, 24);
host->menu_add_dropdown(host->context, "mymod_opts", "", "speed", speeds, 3, "Normal", 20, 120, 200, 24);
```

### menu_add_list, menu_list_add, menu_list_clear

```c
int menu_add_list(void *context, const char *screen, const char *parent_path, const char *name, int x, int y, int w, int h);
int menu_list_add(void *context, const char *screen, const char *list_path, const char *row, const char *text, int height);
int menu_list_clear(void *context, const char *screen, const char *list_path);
```

A scrolling list (scroll bar and mouse wheel) whose rows are buttons.

- `menu_list_add` adds a row at the end, or gives an existing row new text. `row`: the row's name (not empty, no `/`, not starting with `#`); `text` what it shows; `height` 8 to 512 pixels (24 is the usual).
- A click on a row publishes [`blse.menu_button`](#blsemenu_button) with the path `<list>/<row>`.
- `menu_list_clear` removes every row.

### menu_value, menu_set_value, menu_set_items

```c
int menu_value(void *context, const char *screen, const char *path, char *buffer, size_t capacity, size_t *size);
int menu_set_value(void *context, const char *screen, const char *path, const char *value);
int menu_set_items(void *context, const char *screen, const char *path, const char *const *items, size_t item_count);
```

- `menu_value` copies a control's value as text: `"1"`/`"0"` for a checkbox, a slider's number, a progress bar's `"0.400"`, a drop-down's text. It also reads the game's own controls (the Options screens). Returns 0 for other panels.
- `menu_set_value` sets a checkbox, slider, progress bar or drop-down (also the game's own) from text. It does not publish `blse.menu_changed`.
- `menu_set_items` gives a drop-down your plugin added new choices (at most 256).

```c
char v[16];
if (host->menu_value(host->context, "mymod_opts", "volume", v, sizeof v, NULL)) { int volume = atoi(v); }
```

### blse.menu_changed

Topic `BLSE_MSG_MENU_CHANGED` (b0.5.46). The player changed a checkbox, slider or drop-down a mod added (not changes made with `menu_set_value`). Payload, three fields: screen, path, the new value (`"1"`/`"0"`, the slider's number, the drop-down's text). Checked at every paint.

### menu_block

```c
int menu_block(void *context, const char *screen, int blocked);
```

Keeps a game screen from opening, so your mod can show its own instead. (b0.5.46)

- `screen`: `"inventory"`, `"character"`, `"journal"`, `"map"`, `"hotkeys"` or `"game_menu"`; others return 0.
- `blocked` 1 blocks, 0 ends your block. The key that opens the screen does nothing while the player is in the game (BLSE finds it by the command bound to it, so it follows the player's own keys; Escape for the game menu). A screen open already stays open.
- Several mods may block a screen; it opens again when none does. Blocking the inventory also blocks bartering (the same screen).

### blse.menu_blocked

Topic `BLSE_MSG_MENU_BLOCKED` (b0.5.46). The game tried to open a screen a mod blocks (the player pressed its key); it stayed closed. Payload, two fields: the screen's class name, then BLSE's name for it (as `blse.menu_opened`). Show your own screen now.

### hud_in_menus

```c
int hud_in_menus(void *context, const char *id, int on);
```

`on` 1: your HUD element `id` (text, box, image, input, shape) is also drawn, and clickable, while game screens are open, the game's menu is up and in the main menu. (0.8) Clicks there and hover are reported as `BLSE_MSG_HUD_CLICK` / `BLSE_MSG_HUD_HOVER` like in cursor mode, but only for clicks that hit such an element; the game's own interface gets the click as well. 0 returns to the default (hidden under screens). Returns 1, or 0 if the element does not exist. (b0.5.46)

## Translated interface text

`translate_text(context, text, buffer, capacity, &size)`: a `$KEY` text (with `{param}` placeholders) translated from any mod's translation files, or the text as given; returns 1, 0 on bad arguments. BLSE's interface functions translate the texts they get themselves, so this is only for text a plugin draws on its own. Any thread.

### translate_text

```c
int translate_text(void *context, const char *text, char *buffer, size_t capacity, size_t *size);
```

(b0.5.43) Any thread.

- `text`: a `$KEY` (`"$MYMOD_GREETING"`), possibly with `{param}` placeholders, or any other text.
- Copies the translation from any mod's translation files in the player's language, or `text` unchanged if it is not a key or has no translation; [output buffer rules](getting-started.md#output-buffers-buffer-capacity-size).
- Returns 1, or 0 if `text` is `NULL`.
- To read one mod's file by key, see [`translate`](world-and-data.md#translate-translation_language). File format: [Translated strings](../python/data.md#translated-strings).

## HUD overlay

`hud_set(context, id, text, x, y, color, size)` and `hud_remove(context, id)` (b0.5.18) manage your plugin's HUD text elements: position as fractions of the screen, `color` 0xRRGGBBAA, `size` the font height in pixels (8..96). Element ids are per plugin; the elements are removed if the plugin is disabled. See [the Python reference](../python/interface.md#hud-overlay).

Since b0.5.24: `hud_box(context, id, x, y, w, h, color, border)` (border 0 = no outline), `hud_image(context, id, material, x, y, w, h, color)`, `hud_clickable(context, id, clickable)` and `hud_cursor(context, on)`. Clicks in cursor mode are published as `BLSE_MSG_HUD_CLICK` (`blse.hud_click`); its last field is the element's owner, your plugin's name for your elements. Cursor mode is on while any mod asks for it and ends at level shutdown; a disabled plugin's request is dropped. See [the Python reference](../python/interface.md#boxes-images-and-clicks).

Since 0.7 (check `BLSE_HOST_HAS(host, hud_cursor_pointer)`): `hud_cursor_pointer(context, shown)` with `shown` 0 hides the pointer BLSE draws while your plugin has cursor mode on (1 shows it again). The mouse still moves freely and clicks are still reported; the pointer is drawn while any mod in cursor mode wants it. The game's own menus and screens (the Esc menu, the console, the inventory, a conversation) always show their pointer. Returns 1, or 0 if cursor mode is not available. Your choice is kept when you turn cursor mode off and on again, but not past a level change (which ends cursor mode): call it again after `hud_cursor` in the new level.

b0.5.36: `hud_multiline(context, id, multiline)` and `hud_hint(context, id, hint)`; inputs take up to 1023 characters.

b0.5.49 (appended to `BLSE_HostAPI`; check `struct_size` before use): `hud_line(context, id, x0, y0, x1, y1, color, width)` (width 1..32 pixels), `hud_polygon(context, id, xy, count, color, border, strip)` (`xy` holds `count` x, y pairs; strip 0 = a filled convex polygon of 3..128 points, strip 1 = a strip of quads, an even count 4..128, for rings and arcs), `hud_rotate(context, id, degrees)` (boxes and images, clockwise around the centre) and `hud_font(context, id, face, weight, flags)` (text and inputs; `face` NULL or "" = the default font, weight 100..900, flags `BLSE_FONT_ITALIC | BLSE_FONT_UNDERLINE | BLSE_FONT_STRIKEOUT`). Shape points may lie between -1 and 2 (fractions of the screen). All return 1 or 0. See [the Python reference](../python/interface.md#lines-shapes-rotation-and-fonts).

```c
/* A quarter ring (radial menu wedge) from 12 to 3 o'clock, 8 steps, on a 4:3 screen. */
float xy[2 * 18];
for (int i = 0; i <= 8; ++i) {
    float a = (float)(i * 90.0 / 8 * 3.14159265 / 180), s = sinf(a), c = cosf(a);
    xy[4 * i + 0] = 0.5f + 0.30f * s * 0.75f; xy[4 * i + 1] = 0.5f - 0.30f * c; /* outer */
    xy[4 * i + 2] = 0.5f + 0.12f * s * 0.75f; xy[4 * i + 3] = 0.5f - 0.12f * c; /* inner */
}
if (host->struct_size >= offsetof(BLSE_HostAPI, hud_font) + sizeof(host->hud_font))
    host->hud_polygon(host->context, "wedge", xy, 18, 0xC02020C0u, 0xFFFFFF60u, 1);
```

(b0.5.49) Effects the overlay cannot draw (a blurred background, glow, 3D shapes): draw with the game's Direct3D 9 device just before or after the overlay, see [Drawing with Direct3D 9](drawing.md).

(b0.5.49) `int screen_size(ctx, int* width, int* height)`: the screen in pixels as the HUD overlay last drew (0 before the first frame). Positions are fractions of a screen that is usually not square: multiply a round shape's x offsets by `height / width`.

(b0.5.49) `int set_chargen_clan_rule(ctx, clan, replacement)` and `int add_chargen_clan_filter(ctx, filter, user)`: clans while a character is made, as `blse.set_chargen_clan_rule` in Python (`replacement` NULL blocks, "" removes). The filter gets a `BLSE_ChargenClan` (`clan` in/out as a clan number, `clan_name`, `old_clan` the clan applied last while this character is made or -1, `block` out) for every pick after the rules. When the sheet's arrows reach a clan that is blocked (or turned into the current one), BLSE tries the next clans that way, so a filter is also asked about those. A pick from the sheet's clan list goes on the same way to the clans after it, past the current one (0.7.2). A plugin's rules and filters go when it is disabled or declines to load. Main thread.

### How the overlay works

- **Elements.** Each element has an id you choose, 1-63 characters (no control characters), separate per plugin (your `"title"` and another plugin's `"title"` are different elements). Setting an id again updates the element in place and keeps its drawing place, even when its kind changes (`hud_set` on a box id turns it into text).
- **Order.** Elements are drawn by layer ([`hud_z`](#hud_z-hud_clip-hud_corner_radius-hud_gradient-hud_wrap), default 0; higher on top), and within a layer in the order they were first created: later ones are on top. Clicks go to the topmost.
- **Limits.** Up to 1024 elements in all (every plugin and Python together; 64 before 0.8); text up to 4095 bytes (UTF-8; 255 before 0.8); up to 32 different image materials at once; 64 image files (sprites, 128 MB; 96 MB before 0.8.1).
- **When it shows.** While a level runs, in step with the game's own HUD: hidden under game screens, the Esc menu and loading screens (unless [`hud_in_menus`](#hud_in_menus)), faded in with the HUD after a loading screen. Not hidden by the console.
- **Lifetime.** Elements are not saved; they stay until you remove them, also across loads and level changes. Your plugin's elements are removed when it is disabled.
- **Position.** Fractions of the screen: `x`, `y` 0 to 1; widths and heights above 0 up to 1; shape points -1 to 2. Values outside make the call return 0. The screen is usually wider than tall: see [`screen_size`](#screen_size).
- **Availability.** The overlay needs the analyzed `vguimatsurface.dll`; without it every `hud_` function returns 0.

### hud_set, hud_remove

```c
int hud_set(void *context, const char *id, const char *text, float x, float y, uint32_t color, int size);
int hud_remove(void *context, const char *id);
```

Shows or updates a text element. (b0.5.18)

- `text`: UTF-8, up to 4095 bytes (255 before 0.8; counted after a `$KEY` text is translated). A line break starts a new line (0.8).
- `x`, `y`: where the text starts, as fractions of the screen; by default the top-left corner (see [`hud_align`, `hud_valign`](#hud_align-hud_valign-hud_size)). Updating the text keeps an element's alignment.
- `color`: `0xRRGGBBAA`. `size`: the font height in pixels, 8 to 96.
- Returns 1, or 0 if an argument is invalid, 1024 elements exist, or the overlay is unavailable.
- `hud_remove` removes any of your elements (text or another kind); returns 1 if it existed.

```c
char text[64];
snprintf(text, sizeof text, "Blood packs: %d", packs);
host->hud_set(host->context, "packs", text, 0.02f, 0.9f, 0xFF4040FFu, 24);
```

### hud_box, hud_image

```c
int hud_box(void *context, const char *id, float x, float y, float w, float h, uint32_t color, uint32_t border);
int hud_image(void *context, const char *id, const char *material, float x, float y, float w, float h, uint32_t color);
```

(b0.5.24)

- `hud_box`: a filled rectangle; `x, y` its top-left corner, `w, h` its size, all fractions of the screen. `color` the fill (alpha 0: no fill), `border` the colour of a 1-pixel outline (0: none).
- `hud_image`: the material `materials/<material>.vmt` stretched over the rectangle (`"interface/mainmenu/vtm_title"`), tinted by `color` (`0xFFFFFFFF` unchanged). Mods can ship their own `.vmt`/`.vtf` (an `UnlitGeneric` material with `$translucent`, `$vertexcolor` and `$vertexalpha`, like the game's interface materials). A missing material is drawn as the game's error texture. Up to 32 different materials at once.
- Return 1 or 0.

```c
host->hud_box(host->context, "panel", 0.3f, 0.3f, 0.4f, 0.3f, 0x101018C0u, 0xC0A060FFu);
```

### hud_clickable, hud_cursor

```c
int hud_clickable(void *context, const char *id, int clickable);
int hud_cursor(void *context, int on);
```

(b0.5.24)

- `hud_clickable` makes an element clickable (1) or not (0); returns 0 if it does not exist. The clickable area of a text element is its drawn size; shapes are hit by their own outline.
- `hud_cursor` turns cursor mode on (1) or off (0) for your plugin. While it is on for any mod, the mouse stops turning the view, a pointer is drawn, mouse buttons do not reach the game, and clicks are published as [`blse.hud_click`](#blsehud_click-blsehud_hover). It ends at level shutdown; a disabled plugin's request is dropped. Returns 0 if unavailable, or when turning it on while no level runs.
- With the console open, its window takes the mouse: HUD elements cannot be clicked until it is closed.

### blse.hud_click, blse.hud_hover

- `BLSE_MSG_HUD_CLICK` (b0.5.24): a click in cursor mode. Payload, five fields: the id of the topmost clickable element under the pointer (`""` if none), the button (`MOUSE1` to `MOUSE3`, or `MWHEELUP`/`MWHEELDOWN` for the wheel), x and y as fractions of the screen, and the element's owner (`"python"` or a plugin's name; `""` if none). Check the owner: your ids may equal another mod's.
- `BLSE_MSG_HUD_HOVER` (b0.5.25): the clickable element (or input) under the pointer changed. Payload, two fields: id and owner, both `""` when the pointer left every element. Checked every game frame.

```c
static void BLSE_CALL on_click(const char *topic, const void *payload, size_t size, void *user) {
    char id[64], owner[64];
    if (!payload_field(payload, size, 0, id, sizeof id) || !payload_field(payload, size, 4, owner, sizeof owner)) return;
    if (!strcmp(owner, "myplugin") && !strcmp(id, "ok")) {   /* your plugin's name */
        host->hud_remove(host->context, "ok");
        host->hud_cursor(host->context, 0);
    }
}
```

### hud_align, hud_valign, hud_size

```c
int hud_align(void *context, const char *id, int align);
int hud_valign(void *context, const char *id, int valign);
int hud_size(void *context, const char *id, float *w, float *h);
```

- `hud_align` (b0.5.25): how a text element sits on its `x`: 0 left (x is the left edge), 1 centre (x is the middle), 2 right (x is the right edge). Text elements only.
- `hud_valign` (b0.5.26): the same for `y`: 0 top, 1 middle, 2 bottom. Useful to centre a label on a box.
- `hud_size` (b0.5.25) stores the element's width and height as fractions of the screen (text as last drawn), for laying out boxes around text. `w`, `h` may be `NULL`. Returns 0 if the element does not exist or was not drawn yet.
- Values outside 0-2 return 0.

### hud_input, hud_focus, hud_input_text, hud_multiline, hud_hint

```c
int hud_input(void *context, const char *id, float x, float y, float w, float h, const char *text, int size,
              int max_chars, uint32_t background, uint32_t border, uint32_t text_color);
int hud_focus(void *context, const char *id);
int hud_input_text(void *context, const char *id, char *buffer, size_t capacity, size_t *size);
int hud_multiline(void *context, const char *id, int multiline);
int hud_hint(void *context, const char *id, const char *hint);
```

A text entry field on the HUD: a box with editable text. (b0.5.25; `hud_multiline`, `hud_hint` b0.5.36)

When to use it: a name prompt, a search box, a chat line.

- `hud_input`: `x, y, w, h` the box (fractions of the screen); `text` sets the text (UTF-8; `NULL` keeps the current one; a new field starts empty); `size` the font height (8 to 96); `max_chars` the longest text, 1 to 1023 characters (255 before b0.5.36); `background`, `border`, `text_color` as `0xRRGGBBAA`.
- A left click on the field in cursor mode focuses it (white outline, blinking caret). While a field has focus, keys pressed in play type into it and do not reach the game (they are still published as `blse.key_down` with the context `"text"`). Editing keys: arrows, Ctrl+arrows by word, Home, End, Backspace, Delete, Shift to select, Ctrl+A, Ctrl+C/X/V through the clipboard; dragging selects (b0.5.36).
- `hud_focus` gives a field the keyboard; `id` `NULL` or `""` ends text entry if one of your fields has it. Returns 1, or 0 if there is no such input.
- `hud_input_text` copies the field's current text ([output buffer rules](getting-started.md#output-buffers-buffer-capacity-size)); 0 if there is no such input.
- `hud_multiline` 1: several lines; words wrap, Enter starts a new line, Up/Down move between lines, Ctrl+Enter submits.
- `hud_hint`: a hint shown faintly while the field is empty (`""` or `NULL`: none).
- Esc ends text entry. To let Esc close your panel instead of opening the game menu, [block](events-and-filters.md#block_key) `ESCAPE` while the panel is open.

```c
host->hud_input(host->context, "name", 0.35f, 0.45f, 0.3f, 0.05f, NULL, 20, 32, 0x000000C0u, 0xFFFFFFFFu, 0xFFFFFFFFu);
host->hud_hint(host->context, "name", "Your name");
host->hud_focus(host->context, "name");
```

### blse.hud_text_changed, blse.hud_text_submit, blse.hud_text_cancel

Topics `BLSE_MSG_HUD_TEXT_CHANGED`, `BLSE_MSG_HUD_TEXT_SUBMIT`, `BLSE_MSG_HUD_TEXT_CANCEL` (b0.5.25). Payload, three fields: the input's id, its text (UTF-8), its owner (`"python"` or a plugin's name).

- changed: after each typed character or Backspace;
- submit: Enter was pressed (Ctrl+Enter in a several-line field); focus ends, the text stays (clear it with `hud_input` and `""`);
- cancel: Escape, or a left click outside the field; focus ends, the text stays.

Changing focus with `hud_focus` sends no events.

### hud_line, hud_polygon, hud_circle, hud_ring, hud_rotate, hud_font

```c
int hud_line(void *context, const char *id, float x0, float y0, float x1, float y1, uint32_t color, int width);
int hud_polygon(void *context, const char *id, const float *xy, size_t count, uint32_t color, uint32_t border, int strip);
int hud_circle(void *context, const char *id, float cx, float cy, float radius, uint32_t color, uint32_t border);
int hud_ring(void *context, const char *id, float cx, float cy, float radius, float inner_radius, uint32_t color, uint32_t border, float start_angle, float end_angle);
int hud_rotate(void *context, const char *id, float degrees);
int hud_text_arc(void *context, const char *id, float radius, float angle, float spacing, int flags);   /* 0.8.1 */
int hud_font(void *context, const char *id, const char *face, int weight, int flags);
```

Shapes and fonts, drawn anti-aliased on D3D9 (with VGUI fallback): a wheel, a gauge, an arrow. Points are fractions of the screen and may lie between -1 and 2, so a shape can reach past the screen's edges (it is clipped).

- `hud_line`: a line from `(x0, y0)` to `(x1, y1)`, `width` 1 to 32 pixels.
- `hud_polygon`: `xy` holds `count` points as x, y pairs (so `2 * count` floats).
  - `strip` 0: a filled **convex** polygon of 3 to 128 points. Concave shapes are drawn wrong (filled as a fan from the first point): split them.
  - `strip` 1: a strip of quads for rings, arcs and thick curves: an even count of 4 to 128 points taken in pairs, typically (outer, inner); points 0 1 3 2 make the first quad, 2 3 5 4 the next, ...
  - `color` fills it (alpha 0: no fill), `border` a 1-pixel outline (0: none).
- `hud_circle` (0.8): an anti-aliased circle centred at `(cx, cy)` with `radius` as a fraction of screen height (`0..2`, so circles stay round on any aspect ratio).
- `hud_ring` (0.8): an anti-aliased ring or arc (`0 < inner_radius < radius <= 2`); `start_angle` and `end_angle` are in degrees (`0` = 12 o'clock, increasing clockwise; `0..360` draws a full closed ring; equal angles draw nothing).
- `hud_rotate`: turns a box, image, sprite (0.8) or text (0.8.1) around its centre by `degrees`, clockwise (0 upright). Kept when the element is set again. Returns 0 for other kinds.
- `hud_text_arc` (0.8.1; check `BLSE_HOST_HAS(host, hud_text_arc)`): lays a text along a circle, for round menus, clocks and seals. The text's `x`, `y` becomes the **centre of the circle**.
  - `radius`: where the middle of the letters runs, a fraction of screen height (0 to 2; 0 makes the text straight again).
  - `angle`: where the text sits, in degrees clockwise from the top. [`hud_align`](#hud_align-hud_valign-hud_size) decides whether it starts, is centred or ends there.
  - `spacing`: extra room between the letters, as a part of the letter size (0 none, 0.1 a tenth of it; -0.5 to 4).
  - `flags`: `BLSE_ARC_INSIDE` turns the letters' heads to the centre. Use it for text at the bottom of the circle, which would be upside down otherwise.
  - Only the first line is drawn, without underline or strikeout. `hud_rotate` moves it on round the circle. Without Direct3D 9 it is drawn straight, at its place on the circle.
- `hud_font`: the font of a text element or input. `face`: a Windows font face or one the game installed (`NULL` or `""`: the default font, Tahoma 700); `weight` 100 to 900; `flags` any of `BLSE_FONT_ITALIC`, `BLSE_FONT_UNDERLINE`, `BLSE_FONT_STRIKEOUT` (inputs show italic only). The size stays the element's. Returns 0 if the element does not exist, is another kind or a value is invalid. Fonts are made once the game has drawn a frame (up to 64 combinations, shared with `menu_set_font`); until then the default font is used.
- Clicks on shapes hit the shape itself (a line within a few pixels); `hud_size` gives a shape's bounding box.

```c
/* A name along the top of a round menu, and one along its bottom. */
host->hud_set(host->context, "top", "STRENGTH", 0.5f, 0.5f, 0xF0DCB4FFu, 20);
host->hud_align(host->context, "top", BLSE_ALIGN_CENTER);
host->hud_text_arc(host->context, "top", 0.21f, 0.0f, 0.15f, 0);
host->hud_set(host->context, "bottom", "WITS", 0.5f, 0.5f, 0xF0DCB4FFu, 20);
host->hud_align(host->context, "bottom", BLSE_ALIGN_CENTER);
host->hud_text_arc(host->context, "bottom", 0.21f, 180.0f, 0.15f, BLSE_ARC_INSIDE);
```

### hud_z, hud_clip, hud_corner_radius, hud_gradient, hud_wrap

```c
int hud_z(void *context, const char *id, int z);
int hud_clip(void *context, const char *id, float x, float y, float w, float h);
int hud_corner_radius(void *context, const char *id, float radius);
int hud_gradient(void *context, const char *id, uint32_t color2, int direction);
int hud_wrap(void *context, const char *id, float max_width, float line_spacing);
```

Layers, clipping and styles for a whole interface (0.8; check `BLSE_HOST_HAS(host, hud_cursor_pos)`). Each works on any of your elements and is kept when the element is set again. All return 1, or 0 if the element does not exist, is the wrong kind or a value is invalid.

- `hud_z`: the layer, -10000 to 10000 (default 0). Higher layers are drawn on top and clicked first; within a layer, creation order. For tooltips, dropdowns and dialog boxes over panels.
- `hud_clip`: only the part inside the rectangle (fractions of the screen; `x`, `y` -1 to 2, `w`, `h` up to 3) is drawn and clicked; `w` or `h` 0 removes it. For scrolling lists: clip each row to the list and rows scrolled out of it are neither drawn nor clicked (the click goes to what is below).
- `hud_corner_radius`: rounded corners for a box or input, `radius` a fraction of screen height (0 to 0.5; 0 square), anti-aliased; clicks follow the rounded shape.
- `hud_gradient`: a box's fill blends from its color to `color2`: `BLSE_GRADIENT_VERTICAL` (top to bottom), `BLSE_GRADIENT_HORIZONTAL` (left to right), `BLSE_GRADIENT_NONE` (one color again).
- `hud_wrap`: a text element wraps at spaces to `max_width` (a fraction of the screen width; 0: only at line breaks); `line_spacing` 0.5 to 4 (0 is taken as 1). Each line is aligned as `hud_align` says; `hud_size` gives the whole block.

Exact with Direct3D 9 (the normal case). Through the game's surface (no Direct3D 9): gradients use the first color, rounded boxes have no anti-aliasing, clipped upright boxes and images are cut, other clipped elements are skipped when wholly outside and drawn whole otherwise.

### hud_measure_text

```c
int hud_measure_text(void *context, const char *text, int size, const char *face, int weight, int flags,
                     float max_width, float line_spacing, float *w, float *h);
```

The size (fractions of the screen) `text` would take as a text element with that `size` (8 to 96), `face` (NULL or "": the default Tahoma bold), `weight` (0: the face's default; else 100 to 900), `BLSE_FONT_*` flags, wrapped as `hud_wrap` would (`max_width` 0 to 1, `line_spacing` 0 is taken as 1). Measured with the same character widths and line breaking the Direct3D 9 renderer draws with, so layouts made with it match. Returns 1, or 0 if a value is invalid or before the first drawn frame (the screen size is not known yet). (0.8)

```c
float w, h;
if (host->hud_measure_text(host->context, "Ankaran Sarcophagus", 28, NULL, 0, 0, 0.0f, 1.0f, &w, &h))
    host->hud_box(host->context, "title_bg", 0.5f - w / 2 - 0.01f, 0.1f, w + 0.02f, h, 0x000000A0u, 0);
```

### hud_sprite, hud_sprite_uv, hud_image_size, hud_prepare_image

```c
int hud_sprite(void *context, const char *id, const char *path, float x, float y, float w, float h, uint32_t color);
int hud_sprite_uv(void *context, const char *id, float u0, float v0, float u1, float v1);
int hud_image_size(void *context, const char *path, int *w, int *h);
int hud_prepare_image(void *context, const char *path); /* 0.8.1 */
```

Image files drawn directly by Direct3D 9, no material needed. (0.8)

- `hud_sprite`: `path` in the game's file system (mod folders first, then the game's folders and `.vpk` packs), relative, 1 to 259 characters of `A-Z a-z 0-9 _ / \ . -` and space, ending in `.png`, `.bmp`, `.jpg`, `.jpeg`, `.gif`, `.tif`, `.tiff` or `.tga`; at most 4096 x 4096 pixels. `color` tints it (`0xFFFFFFFF` unchanged). The file is read and made into a mipmapped texture at its first draw and kept (64 images or 96 MB; those not drawn for longest go first); a missing or broken file is logged once and not drawn. Without Direct3D 9 sprites are not drawn. `hud_rotate` turns them.
- `hud_sprite_uv`: the part of the image drawn, `(u0, v0)` to `(u1, v1)` as fractions of the image (-4 to 4; `u1 < u0` mirrors): icon sheets, animation frames. Back to the whole image when the path changes.
- `hud_image_size`: the file's size in pixels (the header is read once and remembered). 1, or 0 if it is missing or not an image. Main thread.
- `hud_prepare_image` (0.8.1): gets a picture ready before it is shown. Turning a picture file into pixels takes from about a millisecond (a small icon) to dozens (a large sheet), and without this it happens in the first frame that shows the picture, which the player sees as a hitch. This reads the file at once and does the rest on another thread. Call it while a pause does not matter, for example when a loading screen appears. Prepared pictures count towards the 64 images and 96 MB that are kept. 1 if it is under way or already loaded, else 0. Main thread.

### hud_cursor_pos

```c
int hud_cursor_pos(void *context, float *x, float *y);
```

The mouse in the game window as fractions (0 to 1), also outside cursor mode: dragging, hover effects. Returns 1, or 0 if there is no game window (or in the world process of the split). (0.8)

### screen_size

```c
int screen_size(void *context, int *width, int *height);
```

The screen in pixels as the HUD overlay last drew it. (b0.5.49) Returns 1, or 0 (and 0 sizes) before the first frame. HUD positions are fractions of a screen that is usually not square: multiply a round shape's x offsets by `height / width`.

```c
int w = 0, h = 0;
float aspect = host->screen_size(host->context, &w, &h) && w ? (float)h / (float)w : 0.75f;
```

### hide_game_hud, game_hud_hidden

```c
int hide_game_hud(void *context, int hide);
int game_hud_hidden(void *context);
```

(0.7; check `BLSE_HOST_HAS(host, hide_game_hud)`.) `hide_game_hud(ctx, 1)` hides the game's own HUD while your full-screen interface is up, at once, with no fade; `hide_game_hud(ctx, 0)` withdraws your request. The HUD stays hidden while any mod asks and comes back when the last one lets go; your request also ends when your plugin unloads or crashes, and at every level end (also loading a save). Hiding needs a running level. Main thread. Returns 1, or 0 if refused (logged). `game_hud_hidden` returns 1 if some mod has it hidden.

What hides: the health ankh, the blood bar, the stealth meter, the Disciplines, the use icon, info texts, timers and the subtitles. The dialogue, signs and credits stay, and so do BLSE's HUD overlay, scenes and effects. Details: [the Python reference](../python/interface.md#hiding-the-games-hud).

To keep it hidden through level changes and loads (a "no HUD" option), call `hide_game_hud(ctx, 1)` again in your `BLSE_MSG_LEVEL_INIT` handler: it comes at every level change and every load.

Hiding everything also stops the inventory, character sheet, quest log and weapon selection from drawing and hides the first-person hands and weapon. Use it for screens that take over (a lock screen, a cut scene), not for a HUD that stays up during play.

### hide_game_hud_parts (0.8)

```c
int hide_game_hud_parts(void *context, int parts);
```

Hides only the HUD parts in `parts` (`BLSE_HUD_PART_*` flags OR'd together, listed in `blse_api.h` and in [the Python reference](../python/interface.md#hiding-only-some-parts-hud-replacements)) and leaves the inventory, menus, weapon selection and first-person hands working: for HUD replacements. `0` withdraws your request. Your plugin has one request: this call and `hide_game_hud` replace each other. A part stays hidden while any mod asks for it; if any mod asks for everything, everything hides. Same rules otherwise: a running level, the main thread, requests end with the plugin and at every level end. Returns 1, or 0 if refused (logged; also when `parts` names no known part). Check `BLSE_HOST_HAS(host, hide_game_hud_parts)` first.

```c
host->hide_game_hud_parts(host->context, BLSE_HUD_PART_HEALTH | BLSE_HUD_PART_BLOOD | BLSE_HUD_PART_AMMO);
```

Don't hide the HUD yourself (through `hidehud`, `cl_drawhud` or client.dll's HUD manager): two mods doing that each on their own bring it back while the other still needs it hidden.

`BLSE_HUD_PART_WEAPON_LIST` (0.8) hides the weapon lists that F1, F2 and the mouse wheel open. The Discipline list still shows, and choosing a weapon keeps working. Draw your own list with `weapon_selection` (below).

`BLSE_HUD_PART_DIALOG` hides the dialogue box. Since 0.8 the game only stops drawing it: the conversation goes on and keys 1 to 4 still pick replies. Draw your own box with `dialog_state` (below).

Additional 0.8 HUD part flags: `BLSE_HUD_PART_SUBTITLES` (`0x800000`, ambient NPC subtitles; read with `subtitle_state`), `BLSE_HUD_PART_POPUP` (`0x1000000`, tutorial popups; read with `sign_state`), `BLSE_HUD_PART_QUEST_NOTICE` (`0x2000000`, InfoBar banners: Quest Log Updated, Quest Complete, Humanity Lost), `BLSE_HUD_PART_BARTER` (`0x4000000`, shop/loot `VBarterUI` + `VItemInfoUI` without breaking solo inventory; driven via `barter_state` / `barter_action`), `BLSE_HUD_PART_USE_LOOT` (`0x8000000`), `BLSE_HUD_PART_USE_TALK` (`0x10000000`), and `BLSE_HUD_PART_USE_GRAB` (`0x20000000`) for selective bottom-center `CHudUseIcon` suppression. Hiding `BLSE_HUD_PART_TARGET` (`0x8000`) also hides the third-person targeting reticle and legacy sprite crosshair.

### weapon_selection, selected_discipline (0.8)

```c
typedef struct BLSE_WeaponSelection {
    uint32_t struct_size;   /* set to sizeof(BLSE_WeaponSelection) before calling */
    int32_t open;           /* 1 while the list is up */
    int32_t category;       /* 0 Disciplines, 1 melee (F1), 2 ranged (F2), 3 thrown, 4 armor, 7 maintenance */
    int32_t index;          /* the highlighted row of the Discipline list (category 0) */
    int32_t item_count;     /* how many names are in items */
    int32_t highlighted;    /* which entry of items the game has highlighted, -1 none */
    char items[8][64];      /* the weapons' classnames, top to bottom (categories 1-6) */
    char active[64];        /* the weapon in the player's hands ("" none) */
    int32_t clip;           /* its rounds in the clip (-1: it uses no ammunition) */
    int32_t clip_size;      /* how many rounds the clip holds (-1: no ammunition) */
    int32_t reserve;        /* rounds carried besides the clip (-1: no ammunition) */
} BLSE_WeaponSelection;

int weapon_selection(void *context, BLSE_WeaponSelection *out);
int selected_discipline(void *context, char *name, size_t capacity, int *level);
```

For a HUD that draws its own weapon list and Discipline icon. `weapon_selection` fills `out` with what the game's weapon selection list shows. `highlighted` is the weapon the player gets when the list closes. `active`, `clip`, `clip_size` and `reserve` tell you the weapon in the player's hands and its ammunition (the game's own HUD shows them as "5/6" and "24"), so a HUD replacement can draw them without the game's. The category keeps its value after the list closes. `selected_discipline` copies the name of the Discipline the player has selected (the one the cast key uses) into `name`: its stats.txt name in lower case, such as `"celerity"`, or `""` when none is selected. It also sets `*level` (which may be NULL) to the power of it that is chosen, counted from 0: `2` is the third power of Dementation. Disciplines without separate powers, such as Celerity, give 0 or -1; `discipline_list` tells you the level the character has.

Both need the main thread and a running level, and work in the game window's process only (not the world process of the split). Call them every frame while drawing. They return 1, or 0 when the information is not available (also with an unknown client.dll, which is logged once). Check `BLSE_HOST_HAS(host, weapon_selection)` first.

```c
BLSE_WeaponSelection ws = {sizeof(ws)};
if (host->weapon_selection(host->context, &ws) && ws.open) {
    for (int i = 0; i < ws.item_count; ++i)
        draw_weapon_row(ws.items[i], i == ws.highlighted);
}
char disc[64];
int level = 0;
if (host->selected_discipline(host->context, disc, sizeof(disc), &level) && disc[0])
    draw_discipline_icon(disc, level);
```

### discipline_list, hide_discipline_list

```c
int discipline_list(void *context, BLSE_DisciplineList *out);
int hide_discipline_list(void *context, int hide);
```

For a HUD that replaces the game's Available Disciplines list (`slot1`, category 0 of `CHudWeaponSelection`). `discipline_list` fills `out` (set `struct_size` to `sizeof(BLSE_DisciplineList)` first) with `open` (1 while the list is up), `highlighted` (the highlighted row, or -1), and `entries[0..count-1]` in the game's exact `F1`–`F7` order (`name` from `stats.txt` in lower case, `level` (the levels the character has), `usable`, `selected` (the cast key uses it), `stat_id`). `hide_discipline_list(1)` hides the game's own list while keeping selection working; `hide_discipline_list(0)` lets it show again (also released on level end or plugin unload). Both work in one process and in split mode. Check `BLSE_HOST_HAS(host, discipline_list)` first.

### weapon_ammo (0.8)

```c
typedef struct BLSE_WeaponAmmo {
    uint32_t struct_size;   /* set to sizeof(BLSE_WeaponAmmo) before calling */
    int32_t clip;           /* rounds loaded in the weapon (-1: it uses no ammunition) */
    int32_t clip_size;      /* how many rounds fit in it (-1: no ammunition) */
    int32_t reserve;        /* rounds carried besides those (-1: no ammunition) */
} BLSE_WeaponAmmo;

int weapon_ammo(void *context, const char *classname, BLSE_WeaponAmmo *out);
```

Tells you the ammunition of any weapon the player carries, also while it is holstered (`weapon_selection` only knows the weapon in hand). For inventory screens. `classname` is the item's name, such as `"item_w_thirtyeight"`. In this game ammunition is not an item: the player only has a number of rounds for each kind of weapon, which is why the inventory's item list has none.

Main thread, a running level, the game window's process only. Returns 1, or 0 when the player does not carry the weapon or the information is not available.

```c
BLSE_WeaponAmmo ammo = {sizeof(ammo)};
if (host->weapon_ammo(host->context, "item_w_thirtyeight", &ammo) && ammo.clip >= 0)
    printf("%d / %d", ammo.clip, ammo.reserve);   /* 6 / 24 */
```

### dialog_state, dialog_pick (0.8)

```c
typedef struct BLSE_DialogState {
    uint32_t struct_size;     /* set to sizeof(BLSE_DialogState) before calling */
    int32_t active;           /* 1 during a conversation */
    int32_t replies_shown;    /* 1 while the replies are up; 0 after the player picked one */
    int32_t picked_shown;     /* 1 while the game shows the picked reply (the NPC answers) */
    int32_t history_shown;    /* 1 while the conversation history is open (mouse wheel) */
    int32_t malkavian;        /* 1 when the game shows the replies in its Malkavian font */
    int32_t reply_count;      /* how many replies (0-4) */
    int32_t reply_kind[4];    /* BLSE_DIALOG_REPLY_*: what each reply uses */
    int32_t reply_level[4];   /* the level each reply needs (the game's dots), 0 none */
    int32_t picked;           /* the picked reply's index while picked_shown, else -1 */
    int32_t picked_kind, picked_level;
    uint32_t serial;          /* changes whenever any text or flag does */
    char npc_text[2048];      /* what the NPC is saying */
    char replies[4][1024];    /* the replies, top to bottom */
    char picked_text[1024];   /* the picked reply */
} BLSE_DialogState;

int dialog_state(void *context, BLSE_DialogState *out);
int dialog_pick(void *context, int index);
```

For a HUD that draws its own dialogue box (hide the game's with `BLSE_HUD_PART_DIALOG`). `dialog_state` fills `out` with what the game's box shows. The texts are UTF-8. A reply's kind is one of `BLSE_DIALOG_REPLY_NORMAL`, `_PERSUASION`, `_INTIMIDATION`, `_SEDUCTION`, `_DOMINATE`, `_DEMENTATION`, `_PRESENCE` (Unofficial Patch / Brujah / Toreador) and `_SKILL` (another skill check). Its level is the level of the skill the reply needs, which the game shows as dots before the text. A reply that ends the conversation without words reads `"...."`. Use `serial` to notice a new line and start an animation.

`dialog_pick` picks reply `index` (0 is the first), as keys 1 to 4 do. While the picked reply is shown, it skips the rest of the NPC's line instead. Like the keys, a pick within half a second of the last one does nothing.

Both need the main thread and a running level, and work in the game window's process only (not the world process of the split). They return 1, or 0 when the information is not available (also with an unknown client.dll, which is logged once) or, for `dialog_pick`, when no conversation runs or no reply has that number. Check `BLSE_HOST_HAS(host, dialog_state)` first.

```c
BLSE_DialogState* ds = calloc(1, sizeof(*ds));   /* about 7 KB: keep it off small stacks */
ds->struct_size = sizeof(*ds);
if (host->dialog_state(host->context, ds) && ds->active) {
    draw_npc_line(ds->npc_text);
    if (ds->replies_shown)
        for (int i = 0; i < ds->reply_count; ++i)
            draw_reply(i + 1, ds->replies[i], ds->reply_kind[i], ds->reply_level[i]);
}
/* on a click on reply i: host->dialog_pick(host->context, i); */
```

### menu_backdrop, loading_progress, blse.ui_frame (0.8)

```c
int menu_backdrop(void *context, const char *screen, const char *image);
int loading_progress(void *context);
```

For a mod that restyles the main menu or the loading screens.

`menu_backdrop` shows a picture instead of what the game draws behind a screen. `screen` is `"game_menu"` (the main menu and the Esc menu: the picture replaces the 3D scene and the title; passing `"transparent"` hides the menu picture and 3D smoke so the live 3D world renders behind the pause menu), `"character"` / `"character_creation"` (the character sheet, also while a character is made, and the creation questionnaire; the screen's own panels stay on top, hide its background pictures with `menu_set_visible`) or `"loading"` (the loading screen: the picture covers the tip's background image and the game's loading bar). `image` is an image file in your mod, as for `hud_sprite`: `"materials/mymod/menu.jpg"` (PNG, JPG, ...). The picture fills the screen and keeps its shape (the edges that do not fit are cut off). `NULL` or `""` takes your picture away again. If several mods set one, the last one wins; when it goes, the one before it comes back. Your pictures go when your plugin is unloaded. Returns 1, or 0 for an unknown screen (refused in `BLSE_SPLIT_WORLD`).

- The buttons of the menu and the loading tip's text are not part of the picture: they stay. Hide them with `menu_set_visible` if you draw your own. The loading tip can still be read from the `TxtHelp` panel with `menu_panels`: the game keeps setting it.
- Set a new loading picture in `blse.menu_opened` for `loading` to show a different one at each load.
- Dialogs opened from the menu (Options, Load, ...) are drawn over the picture.

`loading_progress` returns how far the game has loaded, in percent (what the game's loading bar shows), 0 when nothing loads, or -1 while the loading screen is fading out after a load or with an `engine.dll` BLSE does not know.

Topic `BLSE_MSG_UI_FRAME` (`"blse.ui_frame"`) is published once each time the screen is drawn, also at the main menu and while a level loads, when `blse.game_frame` does not come. Payload: one byte, `'1'` while a level runs, else `'0'`. Draw a menu or a loading screen with the HUD overlay from here; set `in_menus` on your elements so they show over the game's screens.

```c
host->menu_backdrop(host->context, "game_menu", "materials/mymod/menu.jpg");
host->menu_backdrop(host->context, "loading", "materials/mymod/loading.jpg");
/* in blse.ui_frame while loading: */
int percent = host->loading_progress(host->context);
```

### player_stealth (0.8)

```c
int player_stealth(void *context, int *level, int *meter, int *crouched);
```

For a HUD that draws its own stealth indicator. It tells you, at the moment you call it:

- `level`: 0 when nobody has noticed the player, 1 when someone has noticed them, 2 when they have been detected.
- `meter`: from 0 to 100, how close the player is to being noticed. It is the same value the game's own stealth meter shows, and it changes all the time.
- `crouched`: 1 while the player is crouched, 0 while they stand.

You can pass NULL for any value you do not need. The `blse.stealth_changed` message only arrives when the level changes; call this function every frame when you need the meter or the stance.

It needs the main thread and a running level, and it works in the process that runs the game world. Without the split that is the only process; in Memory Limit Expansion's split it is the world process, so send the values to the game window's process yourself (for example with `split_send`). It returns 1, or 0 when the values are not available. Check `BLSE_HOST_HAS(host, player_stealth)` first.

```c
int level = 0, meter = 0, crouched = 0;
if (BLSE_HOST_HAS(host, player_stealth) && host->player_stealth(host->context, &level, &meter, &crouched))
    update_stealth_eye(crouched, level, meter);
```

### set_chargen_clan_rule, add_chargen_clan_filter

```c
int set_chargen_clan_rule(void *context, const char *clan, const char *replacement);

typedef struct BLSE_ChargenClan {
    int clan;              /* in/out: the clan number the game is about to apply */
    const char *clan_name; /* in: its name */
    int old_clan;          /* in: the clan applied last while this character is made, -1 none yet */
    int block;             /* out: 1 keeps the current clan */
} BLSE_ChargenClan;
typedef void (BLSE_CALL *BLSE_ChargenClanFilterFn)(BLSE_ChargenClan *c, void *user);
int add_chargen_clan_filter(void *context, BLSE_ChargenClanFilterFn filter, void *user);
```

Control which clans a new character can be. (b0.5.49) Every way the clan is set goes through these: the questionnaire, the sheet's clan arrows, the console; only while a character is being made.

- `set_chargen_clan_rule`: picking `clan` (a name such as `"Brujah"`; case is ignored) gives `replacement` instead; `replacement` `NULL` blocks it (the current clan stays); `""` removes the rule. The later rule for the same clan wins.
- `add_chargen_clan_filter`: your filter sees every pick after the rules and may set `clan` (a clan number) or `block`. A blocked pick leaves the game's current clan, and the sheet shows it. The sheet's arrows skip a blocked clan (or one turned into the current one): the filter is then also asked about the next clans that way. A pick from the clan list goes on to the clans after it, past the current one (0.7.2), so the list never keeps showing a refused clan.
- A plugin's rules and filters go when it is disabled or declines to load. A crash in the filter disables the plugin (the pick then goes through unchanged). Main thread. Return 1 or 0.
- What the player chose is reported by the [character creation events](events-and-filters.md#character-creation).

```c
static void BLSE_CALL no_malkavians(BLSE_ChargenClan *c, void *user) {
    if (c->clan_name && strstr(c->clan_name, "Malkavian")) c->block = 1;
}
host->add_chargen_clan_filter(host->context, no_malkavians, NULL);
```

## Computer terminals (0.8)

In-game computers and keypads (`C_BaseTerminal`) are 3D world entities rendered to a procedural monitor texture rather than VGUI panels. They appear as `"terminal"` in `open_menus`, `BLSE_MSG_MENU_OPENED` and `BLSE_MSG_MENU_CLOSED` (`menu_panels` returns 0 for `"terminal"`). Check `BLSE_HOST_HAS(host, terminal_block_key)` before calling these.

```c
int terminal_state(void *context, BLSE_TerminalState *out);
int terminal_set_input(void *context, const char *text, int caret);
int terminal_screen(void *context, char *buffer, size_t capacity, size_t *size);
int terminal_commands(void *context, char *buffer, size_t capacity, size_t *size);
int terminal_block_key(void *context, const char *key, int blocked);
```

- `terminal_state`: set `out->struct_size = sizeof(BLSE_TerminalState)` before calling. Returns 1 when available (even when `out->open == 0`), 0 on unknown build, wrong process or fault. Fields: `open`, `awaiting_input`, `columns`, `rows`, `cursor_col`, `cursor_row`, `prompt_col`, `caret`, `max_input`, `hack_flags`, `allow_dir_keys`, `input` (UTF-8), `mode` (`""`, `"menu"`, `"subdir"`, `"email_list"`, `"email_read"`, `"password"`, `"hacking"`, `"continue"`, `"keypad"`), `subdir`, `entity_handle`, `entity_name`.
- `terminal_set_input`: replaces the active terminal's input line with `text` (UTF-8, safely clamped to `max_input`, control characters stripped, digits enforced when `hack_flags & 2`), places the caret at `caret` (`< 0` places it at the end), redraws the prompt row and marks the monitor dirty. Returns 1 or 0.
- `terminal_screen`: copies visible screen rows separated by `'\n'` (UTF-8, trailing spaces trimmed; [output buffer rules](getting-started.md#output-buffers-buffer-capacity-size)). Returns 1 while a terminal is open, else 0.
- `terminal_commands`: copies the commands currently accepted by the open terminal as `'\x1e'`-separated records of `command\x1fkind\x1flabel` (`kind`: `"builtin"`, `"subdir"`, `"function"`, `"email"`; never exposes passwords). Returns 1 while open, else 0.
- `terminal_block_key`: blocks `key` only while a computer terminal is open (`BLSE_MSG_KEY_DOWN` / `BLSE_MSG_KEY_UP` still fire with context `"menu"`). Does not affect gameplay, the console, the Esc menu, or focused HUD inputs. Unblocked when the plugin unloads or is disabled.

In split mode, `terminal_state`, `terminal_set_input`, `terminal_screen` and `terminal_block_key` are window-only (refused in `BLSE_SPLIT_WORLD`), while server-side terminal metadata (`mode`, `subdir`, `entity_handle`, `entity_name`, `terminal_commands`) is automatically mirrored from `BLSE_SPLIT_WORLD` to `BLSE_SPLIT_SCREEN`.

## Additional UI replacement helpers (0.8)

Check `BLSE_HOST_HAS(host, <field>)` before calling any of these (all are main-thread only; window/client queries are refused in `BLSE_SPLIT_WORLD` unless noted):

```c
int menu_set_alignment(void *context, const char *screen, const char *path, int align);
int menu_set_model_center_x(void *context, const char *screen, const char *path, float center_x_norm);
int menu_block_key(void *context, const char *key, int blocked);
int menu_input_flags(void *context);
int chargen_can_accept(void *context);
int hud_cursor_image(void *context, const char *path);
int game_hud_suppressed(void *context);
int transition_defer(void *context, int enabled);
int transition_commit(void *context);
int player_name(void *context, char *buffer, size_t capacity, size_t *size);
int subtitle_state(void *context, BLSE_SubtitleState *out);
int sign_state(void *context, BLSE_SignState *out);
int barter_state(void *context, BLSE_BarterState *out);
int barter_action(void *context, int action, int entity_index);
int close_sign(void *context);
int set_inventory_cap(void *context, int slots_per_section);
int music_while_paused(void *context, int on);
int hud_live_state(void *context, BLSE_HudLiveState *out);
```

- `menu_set_alignment`: sets VGUI `Label`/`Button` content alignment (`0=nw .. 4=center .. 8=se`) and clears legacy dotted button focus boxes (saved and restored on reset/unload). Also `menu_set_colors(ctx, screen, "__title", &fg, NULL)` sets a `vgui2::Frame`'s title bar text colour.
- `menu_set_model_center_x`: projects a `CStudiomodelPanel` 3D character model to normalized screen X (`0..1`).
- `menu_block_key`: blocks `key` only in `"menu"` context (`BLSE_MSG_KEY_DOWN`/`UP` still fire with context `"menu"`); does not affect gameplay, the console, or focused HUD inputs. Cleared on plugin unload/crash.
- `menu_input_flags`: returns a bitmask (`BLSE_MENU_INPUT_TEXT_FOCUS = 1`, `BLSE_MENU_INPUT_CAPTURE = 2`) while a VGUI menu has text entry focus or key-binding capture active.
- `chargen_can_accept`: returns 1 when the open character creation sheet satisfies all point-pool and name requirements to start the game.
- `hud_cursor_image`: loads a Windows `.cur` file from a game/mod path (`NULL` or `""` restores the system arrow) as the native hardware cursor in menus and cursor mode. Returns 0 if the file is missing or not a `.cur`: the pointer stays as it was. Restored on plugin unload/crash.
- `game_hud_suppressed`: non-zero bitmask while the game suppresses the HUD (`1` camera override/cutscene, `2` `HIDEHUD_ALL`, `4` cinematic bars, `8` `v_hidevgui`).
- `transition_defer` / `transition_commit` & `BLSE_MSG_TRANSITION_REQUEST`: defers `Load Game` (`"load_game"`) and `ChangeLevel` (`"changelevel\0<map>\0<landmark>"`) up to 2.5 s so a UI plugin can fade out before calling `transition_commit()`. Released immediately if the plugin unloads or crashes.
- `player_name`: copies the live player character name (`CPlayerState::netname`, UTF-8) into `buffer` (single-player / world process).
- `subtitle_state`: reads up to 6 active ambient NPC subtitle lines (`CHudChatLine`) with fade alpha and RGB; pair with `BLSE_HUD_PART_SUBTITLES`.
- `sign_state`: reads the active `CSignUI` tutorial popup or readable sign text, background path and fade alpha; pair with `BLSE_HUD_PART_POPUP`.
- `barter_state` / `barter_action`: reads active Shop, Loot, or Hover-Loot (`BLSE_BARTER_MODE_*`) inventories and dispatches `BLSE_BARTER_ACTION_*` (`CLOSE`, `BUY`, `SELL`, `TAKE`, `GIVE`, `USE`); pair with `BLSE_HUD_PART_BARTER`.
- `close_sign`: closes the open sign, note or tutorial popup the way the game does it (the game is unpaused and the player stops "using" the note). Useful to let Esc close a note before it opens the pause menu. Returns 1 if one was open and is closed.
- `set_inventory_cap`: gives every character room for more items: 256 slots in each of the 7 inventory sections instead of the game's own (7 or 24 for the player, 32 for everybody else). Call it with `256` in `blse_plugin_load`, before a level runs: the game sends item slots to its window in a format that cannot change during a level. Returns the number of slots now active (1792, or 224 when nothing changed), or 0 when it will be applied later (called before the game's DLLs are ready) or is not available. Call it with `32` to only ask.
  **Saved games:** they work both ways. Saves made without the expansion load normally with it, and while the game writes a save BLSE puts the items in the slots the game itself uses, so a save made *with* it also loads after the mod is removed. Only items beyond the game's own room for a section may not show up then; they are still in the save.
- `music_while_paused`: normally all sounds except the menus' own stop while the Esc menu, a note or the console pauses the game. Call it with `1` and the music (the sound files in `sound/music/`: area themes, combat music, club music) keeps playing there. Everything else still stops: steps, voices, traffic. Call it with `0` to turn it off again; BLSE also does that when your plugin is unloaded. If several mods ask for it, it stays on until none does. Returns 1, or 0 when it is not available.
- `hud_live_state`: reads the active crosshair interactable (`use_target`, `use_icon`), live feeding progress (`feeding_active`, `is_feeding`, `feeding_ratio`, `feeding_blood`, `feeding_max`), and aiming-down-sights state (`aiming_sights`: vanilla scope zoom `m_iFOV < 55` or compatible ADS mod such as `vtmb-ironsights.vtm`). Since 0.8.3 also `third_person` (1 while the player is seen from outside, camera mods included) and `crosshair` (1 while the game itself has a crosshair for the middle of the screen; in third person it normally has none, so a crosshair of your own should not show there either). Newer fields: `tp_crosshair` / `tp_crosshair_x` / `tp_crosshair_y` (projected screen position 0..1 of the game's third-person 3D aim point when active), `scoped_zoom` (1 while zoomed with a scoped weapon), `ironsights_ads` (1 while aiming down sights with `vtmb-ironsights.vtm`), and `player_history` (the player's `histories000.txt` index, -1 for none).
- **Console overhaul bridge (bus topics):** a UI plugin can enable custom console capture by publishing `"1"`/`"0"` to `"console_ui.overhaul"` (owner-tracked; vanilla console is restored automatically on plugin unload/crash), report open state on `"console_ui.state"`, replay buffered lines via `"console_ui.sync"`, run commands via `"console_ui.exec"`, and request CVar/command completions via `"console_ui.complete_req"`. BLSE publishes `"blse.console.line"`, `"blse.console.clear"`, `"blse.console.toggle"`, `"blse.console.key"`, `"blse.console.char"`, and `"blse.console.complete_res"`.

## Split mode (0.7.2)

- **HUD overlay, menus, windows and 3D scenes** are window-only (refused in `BLSE_SPLIT_WORLD`).
- **Camera overrides, sounds and `hide_game_hud`** work from `BLSE_SPLIT_WORLD` too (bridged to the window; matching sounds played by both copies within 1 s play once). Camera calls made inside a mirrored trigger (key, click, menu or typed command) in `BLSE_SPLIT_WORLD` are skipped so they do not fight the window copy; for a camera move driven by world data from such a handler, send it with `split_send` or apply it from a world-only event. Camera queries (`camera_view`, `camera_get` third-person) and `hud_input_text` stay window-only.
- **Window events and keys:** key, HUD click and menu events (except `blse.mouse_move`) are forwarded to `BLSE_SPLIT_WORLD` when a mod subscribes there, and `key_state` answers from mirrored key state while linked. See [Two game processes](process-split.md).
