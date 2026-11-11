# Interface for plugins

## On-screen text

`show_text(context, text, kind)` (b0.5.16) shows text to the player: `BLSE_TEXT_CENTER` (middle of the screen), `BLSE_TEXT_TOP` (top-left line) or `BLSE_TEXT_CONSOLE`. Returns 0 if no level is running or the build is not recognized. See [the Python reference](../python/interface.md#on-screen-text).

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

## Translated interface text

`translate_text(context, text, buffer, capacity, &size)`: a `$KEY` text (with `{param}` placeholders) translated from any mod's translation files, or the text as given; returns 1, 0 on bad arguments. BLSE's interface functions translate the texts they get themselves, so this is only for text a plugin draws on its own. Any thread.

## HUD overlay

`hud_set(context, id, text, x, y, color, size)` and `hud_remove(context, id)` (b0.5.18) manage your plugin's HUD text elements: position as fractions of the screen, `color` 0xRRGGBBAA, `size` the font height in pixels (8..96). Element ids are per plugin; the elements are removed if the plugin is disabled. See [the Python reference](../python/interface.md#hud-overlay).

Since b0.5.24: `hud_box(context, id, x, y, w, h, color, border)` (border 0 = no outline), `hud_image(context, id, material, x, y, w, h, color)`, `hud_clickable(context, id, clickable)` and `hud_cursor(context, on)`. Clicks in cursor mode are published as `BLSE_MSG_HUD_CLICK` (`blse.hud_click`); its last field is the element's owner, your plugin's name for your elements. Cursor mode is on while any mod asks for it and ends at level shutdown; a disabled plugin's request is dropped. See [the Python reference](../python/interface.md#boxes-images-and-clicks).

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

(b0.5.49) `int set_chargen_clan_rule(ctx, clan, replacement)` and `int add_chargen_clan_filter(ctx, filter, user)`: clans while a character is made, as `blse.set_chargen_clan_rule` in Python (`replacement` NULL blocks, "" removes). The filter gets a `BLSE_ChargenClan` (`clan` in/out as a clan number, `clan_name`, `old_clan` the clan applied last while this character is made or -1, `block` out) for every pick after the rules. When the sheet's arrows reach a clan that is blocked (or turned into the current one), BLSE tries the next clans that way, so a filter is also asked about those. A plugin's rules and filters go when it is disabled or declines to load. Main thread.
