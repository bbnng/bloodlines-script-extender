# sprint: an example BLSE Python mod (Python 2.1, the game's interpreter).
#
# Install: copy the folder examples\mods\sprint to <game>\Bin\loader\blse\mods\sprint
# Settings: <game>\Bin\loader\blse\mods\sprint\sprint.ini (this mod folder\'s sprint.ini, with comments; if
# it is missing, the mod makes one with the defaults). Edit it with any text editor, then type
# "sprint reload" in the console.
# The same mod as a DLL plugin: examples/sprint_plugin.cpp (install one of the two, not both).
#
# Hold the sprint key (Alt by default) while running forward to sprint: the player runs faster
# while stamina lasts. Stamina drains while sprinting and comes back when you stop; an empty bar
# has to refill a little before you can sprint again. A small bar above the HUD shows it while it
# is not full.
# Console commands:
#   sprint            shows the settings and the current stamina
#   sprint on|off     turns the mod on or off (kept in sprint.ini)
#   sprint reload     reads sprint.ini again
#   sprint_key KEY    another sprint key (names as in the bind command: ALT, MOUSE4, f, ...), kept in sprint.ini
#
# Shows: settings files (blse.ini_get / ini_set), reading and changing a game setting
# (blse.get_cvar / set_cvar), key and control state (blse.is_key_down / is_control_down), the
# per-frame event (blse.game_frame), HUD boxes (blse.hud_box), level events, console commands with
# arguments, and putting everything back when the level ends.
import blse

try:
    import time
    clock = time.time
except:
    clock = None

MOD = 'sprint'      # sprint.ini in the mod folder named sprint
SECTION = 'Sprint'
SPEED_SETTING = 'sv_runscale'  # the game's running speed scale (1.0; vampire.dll builds the run speeds from it)

# The settings and their defaults (sprint.ini in this mod folder explains each one).
DEFAULTS = [
    ('enabled', 1),
    ('key', 'ALT'),
    ('speed_factor', 1.6),
    ('sprint_seconds', 6.0),
    ('refill_seconds', 8.0),
    ('resume_at', 0.3),
]

settings = {}
state = {
    'base': None, 'sprinting': 0, 'stamina': 1.0, 'exhausted': 0, 'last': None, 'shown': -1,
}


def load_settings():
    # Missing keys (or a missing file) get the defaults, which are written into the file so players
    # can see and change them.
    for name, default in DEFAULTS:
        value = blse.ini_get(MOD, SECTION, name)
        if value is None:
            blse.ini_set(MOD, SECTION, name, default)
            settings[name] = default
        else:
            settings[name] = blse.ini_get(MOD, SECTION, name, default)  # converted to the default's type
    if settings['resume_at'] < 0 or settings['resume_at'] > 1:
        settings['resume_at'] = 0.3
    for name in ('sprint_seconds', 'refill_seconds'):
        if settings[name] <= 0:
            settings[name] = 1.0
    try:
        blse.is_key_down(settings['key'])  # checks the name
    except ValueError:
        blse.log('sprint: unknown key %s in sprint.ini, using ALT' % settings['key'])
        settings['key'] = 'ALT'
    except RuntimeError:
        pass  # input is not ready yet while scripts load; the name was checked when it was set


def base_speed():
    # The game's own value, read once (while not sprinting).
    if state['base'] is None:
        value = blse.get_cvar(SPEED_SETTING)
        if value is None:
            return None
        try:
            state['base'] = float(value)
        except:
            return None
    return state['base']


def set_sprinting(on):
    if on == state['sprinting']:
        return
    base = base_speed()
    if base is None:
        return
    speed = base
    if on:
        speed = base * settings['speed_factor']
    blse.set_cvar(SPEED_SETTING, '%g' % speed)
    state['sprinting'] = on


def show_bar():
    # Shown only while not full; updated only when the drawn width changes (cheap HUD calls).
    stamina = state['stamina']
    width = int(stamina * 100)
    if stamina >= 1.0:
        width = -1
    if width == state['shown']:
        return
    state['shown'] = width
    if width < 0:
        blse.hud_remove('sprint_back')
        blse.hud_remove('sprint_fill')
        return
    color = '#D8C070E0'
    if state['exhausted']:
        color = '#B03030E0'
    blse.hud_box('sprint_back', 0.42, 0.90, 0.16, 0.012, '#00000090', '#00000000')
    blse.hud_box('sprint_fill', 0.42, 0.90, 0.16 * stamina, 0.012, color)


def wants_to_sprint():
    return (settings['enabled'] and blse.is_key_down(settings['key']) and blse.is_control_down('+forward')
            and not blse.is_control_down('+duck') and not blse.is_control_down('+speed'))


def on_frame(topic, data):
    if data != '1':  # paused (a menu, the console): nothing changes
        state['last'] = None
        return
    now = None
    if clock:
        now = clock()
    dt = 1.0 / 30
    if now is not None and state['last'] is not None:
        dt = now - state['last']
        if dt < 0 or dt > 0.5:
            dt = 1.0 / 30
    state['last'] = now
    sprint = wants_to_sprint() and not state['exhausted']
    if sprint:
        state['stamina'] = state['stamina'] - dt / settings['sprint_seconds']
        if state['stamina'] <= 0:
            state['stamina'] = 0.0
            state['exhausted'] = 1
            sprint = 0
    else:
        state['stamina'] = min(1.0, state['stamina'] + dt / settings['refill_seconds'])
        if state['exhausted'] and state['stamina'] >= settings['resume_at']:
            state['exhausted'] = 0
            state['shown'] = -1  # redraw in the normal color
    set_sprinting(sprint)
    show_bar()


def reset(topic=None, data=None):
    # The level ends (a load, a level change, quitting): the game's own speed again.
    set_sprinting(0)
    state['stamina'] = 1.0
    state['exhausted'] = 0
    state['last'] = None
    show_bar()


def cmd_sprint(name, args):
    args = args.strip()
    if args in ('on', 'off'):
        settings['enabled'] = (args == 'on')
        blse.ini_set(MOD, SECTION, 'enabled', settings['enabled'])
        if not settings['enabled']:
            reset()
    elif args == 'reload':
        reset()
        load_settings()
    blse.console_print('sprint: %s, key %s, running speed scale %s, sprinting x%g, stamina %d%% (%gs, refill %gs)'
                       % (settings['enabled'] and 'on' or 'off', settings['key'], base_speed(), settings['speed_factor'],
                          int(state['stamina'] * 100), settings['sprint_seconds'], settings['refill_seconds']))


def cmd_key(name, args):
    key = args.strip()
    if not key:
        blse.console_print('sprint_key: the sprint key is %s' % settings['key'])
        return
    try:
        blse.is_key_down(key)  # checks the name
    except ValueError:
        blse.console_print('sprint_key: no key named %s' % key)
        return
    settings['key'] = key
    blse.ini_set(MOD, SECTION, 'key', key)
    blse.console_print('sprint_key: the sprint key is now %s (saved in sprint.ini)' % key)


load_settings()
blse.subscribe('blse.game_frame', on_frame)
blse.subscribe('blse.level_shutdown', reset)
blse.add_command('sprint', cmd_sprint, 'Sprint mod: shows its settings; sprint on|off turns it on or off; sprint reload reads sprint.ini again.')
blse.add_command('sprint_key', cmd_key, 'Sprint mod: sets the key to hold for sprinting.')
blse.log('sprint loaded (key %s, x%g)' % (settings['key'], settings['speed_factor']))
