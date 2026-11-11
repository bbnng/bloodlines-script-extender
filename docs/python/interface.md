# Interface: on-screen text and the HUD overlay

The game's own screens, mod windows and button sounds are in [Screens and windows](screens.md); keys and the mouse in [Keys and the mouse](input.md).

## On-screen text

`blse.show_text(text[, kind])` (b0.5.16, recognized builds) shows text to the player through the game's own text messages:

| `kind` | Where |
|---|---|
| `'center'` (default) | The middle of the screen, for a few seconds |
| `'top'` | A line at the top left, in the HUD's small-caps font (several lines stack) |
| `'console'` | A line in the console |

```python
import blse
blse.show_text('Your sire would be proud.')
blse.show_text('Blood: 100% restored', 'top')
```

Any characters are safe (`%` is escaped for the game's formatting); text longer than about 190 bytes is cut. A word starting with `#` is replaced if the game has a localization entry with that name. Raises `RuntimeError` if no level is running.

## HUD overlay

Text elements that stay on screen while a level runs, drawn every frame on top of the game's interface (b0.5.18, requires the analyzed `vguimatsurface.dll`, which both the original game and the Unofficial Patch ship):

| Function | |
|---|---|
| `blse.hud_set(id, text[, ...])` | `hud_set(id, text, x, y[, color[, size]])` shows or updates element `id`. `x`, `y`: the top-left corner as fractions of the screen (0..1). `color`: `'#RRGGBB'` or `'#RRGGBBAA'` (default white). `size`: font height in pixels, 8..96 (default 24). Returns 1 |
| `blse.hud_remove(id)` | Removes it; 1 if it existed |
| `blse.hud_clear()` | Removes every element set from Python |

```python
import blse
blse.hud_set('blood', 'Blood packs: 3', 0.02, 0.9, '#FF4040')
blse.hud_set('blood', 'Blood packs: 2', 0.02, 0.9, '#FF4040')   # update in place
blse.hud_remove('blood')
```

Up to 64 elements in all; text up to 255 bytes (UTF-8). Elements are hidden while a game screen is open (the game menu, inventory, character screen, dialogs; not the console) and are not saved: they stay until removed, also across loads and level changes. Elements from Python are cleared on an engine restart; set them again when your script runs.

### Text, alignment and sizes

`blse.hud_set(id, text, x, y[, color[, size[, align[, valign]]]])`: `valign` (b0.5.26) is `'top'` (default: `y` is the top edge), `'middle'` or `'bottom'`, for example to center a label on a box; `align` is `'left'` (default: `x` is the left edge), `'center'` (`x` is the middle) or `'right'` (`x` is the right edge). Left out, they stay as they were (a new element is left/top), so updating the text of an aligned element does not undo `hud_align`. `blse.hud_align(id, align[, valign])` changes them; `blse.hud_size(id)` returns `(w, h)` as fractions of the screen (text as last drawn; `None` before the first draw), for laying out boxes around text.

The overlay is shown and hidden in step with the game's own HUD: hidden under game screens, the Esc menu and loading screens, and faded in together with the HUD as the loading screen fades out after "click to continue", also when loading a save.

### Boxes, images and clicks

| Function / topic | |
|---|---|
| `blse.hud_box(id, x, y, w, h[, color[, border]])` | A filled box; `w`, `h` are fractions of the screen. `color` default `'#00000080'` (half-transparent black; alpha `00` = no fill), `border` the color of a 1-pixel outline (default none). Returns 1 |
| `blse.hud_image(id, material, x, y, w, h[, color])` | The material file `materials/<material>.vmt` stretched over the rectangle, e.g. `'interface/mainmenu/vtm_title'`, tinted by `color` (default white = unchanged). Mods can ship their own `.vmt`/`.vtf` (an `UnlitGeneric` material with `$translucent`, `$vertexcolor` and `$vertexalpha`, like the game's interface materials). A missing material is drawn as the game's error texture. Up to 32 different materials at once. Returns 1 |
| `blse.hud_clickable(id[, on])` | Makes any element clickable (or not, `on=0`); 1 if it exists |
| `blse.hud_cursor([on])` | Cursor mode on (default) or off. While it is on (for any mod), the mouse stops turning the view, a pointer is drawn, mouse buttons do not reach the game, and clicks are published as `blse.hud_click`. Ends at every level change. Raises `RuntimeError` when no level runs |
| `blse.hud_click` | `id, button, x, y, owner = data.split('\0')`: a click (`MOUSE1`..`MOUSE3`; the wheel as `MWHEELUP` / `MWHEELDOWN`, e.g. to scroll a list) at `x`, `y` (fractions of the screen) on the topmost clickable element `id` (`''` for none) of `owner` (`'python'` or a plugin's name) |

Elements are drawn in the order they were first created, so later ones are on top; setting an id again keeps its place, even when its kind changes (`hud_set` on a box id turns it into text). The clickable area of a text element is its drawn size.

```python
import blse
def open_menu():
    blse.hud_box('menu', 0.3, 0.3, 0.4, 0.3, '#101018C0', '#C0A060')
    blse.hud_box('ok', 0.42, 0.5, 0.16, 0.06, '#205020E0', '#FFFFFF')
    blse.hud_set('ok_label', 'OK', 0.48, 0.515)
    blse.hud_clickable('ok')
    blse.hud_cursor(1)
def on_click(topic, data):
    elem, button, x, y, owner = data.split('\0')
    if owner == 'python' and elem == 'ok':
        for i in ('menu', 'ok', 'ok_label'): blse.hud_remove(i)
        blse.hud_cursor(0)
blse.subscribe('blse.hud_click', on_click)
```

`blse.hud_hover`: `id, owner = data.split('\0')`, the clickable element (or input) under the pointer in cursor mode changed (`''` when it left every element); checked every game frame (b0.5.25).

### Lines, shapes, rotation and fonts

Since b0.5.49, drawn with the game's own surface functions (`DrawLine` and `DrawTexturedPolygon`), so a mod can draw a wheel, a gauge or an arrow in code. Shapes are elements like the others: same ids, drawing order, `hud_remove`, `hud_clickable`, `hud_in_menus`. Their points are fractions of the screen and may lie between -1 and 2, so a shape can reach past the screen's edges (the surface clips it). Nothing is drawn or made unless a mod creates such an element.

| Function | |
|---|---|
| `blse.hud_line(id, x0, y0, x1, y1[, color[, width]])` | A line from `(x0, y0)` to `(x1, y1)`. `color` default white, `width` 1..32 pixels (default 1). Returns 1 |
| `blse.hud_polygon(id, points[, color[, border]])` | A filled **convex** polygon: `points` a list of `(x, y)` pairs, 3..128. `color` the fill (default white; alpha `00` = none), `border` a 1-pixel outline (default none). Concave shapes are drawn wrong (the surface fills them as a fan from the first point): split them, or use `hud_strip`. Returns 1 |
| `blse.hud_strip(id, points[, color[, border]])` | A strip of quads, for rings, arcs and thick curves: an even number of points (4..128) taken in pairs, typically (outer, inner); each two neighbouring pairs make a quad. The border runs along the outer points and back along the inner ones. Returns 1 |
| `blse.hud_rotate(id, degrees)` | Turns a box or an image around its centre, clockwise (`0` = upright). Kept when the element is set again (so you can move it every frame and turn it once). 1, or 0 for other kinds |
| `blse.hud_font(id, face[, weight[, options]])` | The font of a text element or input: a Windows font face (`'Georgia'`, `'Courier New'`) or one the game installed, `weight` 100..900 (default 400; the default font is Tahoma 700), `options` any of `'italic'`, `'underline'`, `'strikeout'` (space-separated; the two lines are drawn by BLSE in the text's color, on text elements only: inputs show italic only). The size stays the element's `size`. `face` `None` or `''` gives the default font back. Kept when the text is set again. A face Windows does not know falls back to a default face (Windows' choice). 1, or 0 if it is not a text element or input |

Clicks on shapes hit the shape itself (a polygon's inside, a strip's quads, a line within a few pixels, a turned box or image by its turned outline), not their bounding box. `hud_size` gives a shape's bounding box. `blse.screen_size()` (b0.5.49) returns `(width, height)` in pixels as the overlay last drew (`None` before the first frame): positions are fractions of a screen that is usually not square, so multiply a round shape's x offsets by `height / width`.

Fonts are made through the game's surface once it has drawn a frame and kept (up to 64 face/size/weight/option combinations, shared with `menu_set_font`); each font is an ANSI font (characters 0-255), like the default one. Until it can be made, or if it cannot be made, the text uses the default font.

A ring segment (an arc of a radial menu) as a strip, and a wheel built from such segments (Python 2.1, no `math` needed beyond `sin`/`cos`):

```python
import blse, math
def arc_points(cx, cy, r_outer, r_inner, a0, a1, steps):
    # Pairs (outer, inner) from angle a0 to a1 (degrees, 0 = up, clockwise). The screen is wider than
    # tall: x radii are scaled by the aspect ratio so the ring is round (0.75 for 4:3).
    aspect = 0.75
    points = []
    i = 0
    while i <= steps:
        a = (a0 + (a1 - a0) * i / float(steps)) * math.pi / 180.0  # no math.radians in Python 2.1
        s, c = math.sin(a), math.cos(a)
        points.append((cx + r_outer * s * aspect, cy - r_outer * c))
        points.append((cx + r_inner * s * aspect, cy - r_inner * c))
        i = i + 1
    return points

def show_wheel(selected):
    i = 0
    while i < 8:
        color = '#30303090'
        if i == selected: color = '#C02020C0'
        blse.hud_strip('wedge%d' % i, arc_points(0.5, 0.5, 0.3, 0.12, i * 45 + 2, i * 45 + 43, 8), color, '#FFFFFF60')
        blse.hud_clickable('wedge%d' % i)
        i = i + 1
    blse.hud_line('needle', 0.5, 0.5, 0.5, 0.3, '#FFFFFF', 3)
    blse.hud_set('label', 'Radio', 0.5, 0.5, '#FFFFFF', 28, 'center', 'middle')
    blse.hud_font('label', 'Georgia', 700, 'italic')
```

Slow motion needs nothing new: `blse.set_cvar('host_timescale', '0.3')` slows the game. BLSE has no full-screen effects for Python (blur, colour filters): a game effect material drawn as a full-screen `hud_image` is low resolution and covers the HUD. A tint is a full-screen `hud_box`; native plugins can draw effects with Direct3D 9 (see the plugin page "Drawing with Direct3D 9").

### Text entry fields

| Function / topic | |
|---|---|
| `blse.hud_input(id, x, y, w, h[, text[, size[, max]]])` | A text entry field: a dark box with an outline. `text` sets its text (`None`, the default, keeps the current one; a new field starts empty), `size` the font height (default 20), `max` the longest text in characters (1..1023 since b0.5.36, 255 before; default 64). Returns 1 |
| `blse.hud_multiline(id[, on])` | (b0.5.36) The field takes several lines: words wrap, Enter starts a new line, Up/Down move between lines, Home/End go to the line's ends, Ctrl+Enter submits. 1 or 0 |
| `blse.hud_hint(id, hint)` | (b0.5.36) A hint shown faintly while the field is empty, gone as soon as there is text (`''`: none). 1 or 0 |
| `blse.hud_focus([id])` | Gives the field the keyboard (as a click on it does); no id or `''` ends text entry for your own field. 1 if focused |
| `blse.hud_input_text(id)` | Its current text |
| `blse.hud_text_changed` | `id, text, owner = data.split('\0')` after each typed character or Backspace |
| `blse.hud_text_submit` | Same fields: Enter (Ctrl+Enter in a several-line field) was pressed; the field loses focus. The text stays: set it to `''` with `hud_input` to clear it |
| `blse.hud_text_cancel` | Same fields: Escape, or a left click outside the field; the field loses focus, the text stays |

Since b0.5.36, dragging with the left button in a field selects text, and Shift+click extends the selection. The console key closes the field's text entry and opens the console. With the console open, its window takes the mouse: HUD elements cannot be clicked until it is closed (as in b0.5.24). Esc ends text entry; to close your own panel with Esc, block it while the panel is open (see below).

A left click on a field in cursor mode focuses it (white outline, blinking caret) and puts the caret where it was clicked. Editing (b0.5.26): Left/Right, Ctrl+Left/Right (by word), Home, End, Backspace and Delete (held keys repeat; the numpad keys with Num Lock off); Shift with those selects, Ctrl+A selects all; Ctrl+C, Ctrl+X and Ctrl+V copy, cut and paste through the Windows clipboard (pasted line breaks become spaces); typing replaces the selection. Long text scrolls to keep the caret in view. While a field has focus, keys pressed in play type into it and do not reach the game (they are still sent as `blse.key_down` with `where` `'text'`), so the player does not move or jump while typing; long text scrolls to show its end. Changing focus with `hud_focus` sends no events.

To let Esc close your panel instead of opening the game menu, block it while the panel is open: `blse.block_key('ESCAPE')`, and react to `blse.key_down` with `'ESCAPE'` and `'game'`; unblock it when the panel closes.
