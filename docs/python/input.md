# Keys and the mouse

## Keys and mouse buttons

Since b0.5.24 (recognized builds): every key and mouse button that reaches the game, named as in the console's `bind` command: `'a'`, `'5'`, `'F5'`, `'SPACE'`, `'ENTER'`, `'SHIFT'`, `'CTRL'`, `'ALT'`, `'TAB'`, `'UPARROW'`, `'MOUSE1'`..`'MOUSE5'`, `'MWHEELUP'`, `'MWHEELDOWN'`, `'KP_ENTER'`, `'KP_HOME'`, ... (letters in lower case; any case is accepted). Keys without a name are reported as `'KEY<number>'` and accepted in that form. Laptop Fn keys for Home, End, PgUp and so on usually arrive as the numpad names (`KP_HOME`, `KP_END`, `KP_PGUP`).

| Function / topic | |
|---|---|
| `blse.key_down`, `blse.key_up` | `key, where = data.split('\0')`. `where`: `'game'` (playing), `'cursor'` (a mouse button in cursor mode), `'text'` (typing into a focused HUD input, b0.5.25), `'console'` (typing in the console) or `'menu'` (a game screen or the Esc menu is open, or no level runs). Auto-repeat is not reported. Keys pressed in the Esc menu are reported since b0.5.25. Delivered immediately |
| `blse.control_down`, `blse.control_up` | `command, key = data.split('\0')`: a key press in play ran its binding (`'+jump'`, `'+attack'`, `'+use'`, `'slot1'`, ...), whichever key the player bound to it; `control_up` when that key is released (b0.5.26). Not sent for blocked keys, typing, the console or menus. Prefer this to fixed keys for reacting to game actions |
| `blse.is_control_down(command)` | 1 while a key whose press ran `command` is held (b0.5.26). A key already held when play resumes (pressed during a loading screen, a menu or the console) counts from its first repeat in play (0.6) |
| `blse.is_key_down(key)` | 1 if the key is held, else 0 |
| `blse.key_binding(key)` | The command bound to it (`''` if none), e.g. `key_binding('F5')` → `'slot4'` |
| `blse.keys_for(command)` | The keys bound to `command`, e.g. `keys_for('+jump')` → `['SPACE']`. Use it instead of hard-coding keys the player may have changed |
| `blse.block_key(key[, blocked])` | While blocked (by any mod), pressing the key during play does not reach the game; `blse.key_down` is still sent, so the mod can give the key its own meaning. `blocked=0` unblocks. Not applied in the console or menus |
| `blse.clear_blocked_keys()` | Unblocks every key blocked from Python |
| `blse.press_key(key[, mode])` | Simulates the key: `'tap'` (default: pressed now, released after the next game frame), `'down'` (pressed until `'up'`; released for you if the mod is disabled or the scripts run again after an engine restart), `'up'`. Its binding runs as for a real press. Simulated keys are not reported as `key_down`/`key_up` and are never blocked. While the console or a menu pauses the game there are no game frames: a tap is released when play goes on |
| `blse.key_simulated` (event) | (b0.5.34) `key, what, mod = data.split('\0')`: a mod's `press_key`; `what` is `'down'` or `'up'`, `mod` is `'python'` or the plugin's name |
| `blse.mouse_move` (event) | (b0.5.34) `dx, dy, x, y, where = data.split('\0')`: the mouse moved, at most once per rendered frame, while the game window is in front. `dx`, `dy`: pixels since the last event (right and down are positive; while the game looks around with the mouse it puts the cursor back in the middle every frame, which is not counted). `x`, `y`: the cursor in the window (0..1; in play it sits in the middle). `where`: `'game'`, `'menu'`, `'console'` or `'cursor'`. Many events: keep the handler short |

Unknown key names raise `ValueError`; on unrecognized builds these functions raise `RuntimeError`.

```python
import blse
def on_key(topic, data):
    key, where = data.split('\0')
    if where == 'game' and key == 'F7':
        blse.show_text('Hotkey!')
blse.subscribe('blse.key_down', on_key)
```
