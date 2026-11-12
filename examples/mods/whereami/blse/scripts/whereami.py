# whereami: an example BLSE Python mod (Python 2.1, the game's interpreter).
#
# Install: copy the folder examples\mods\whereami to <game>\Bin\loader\blse\mods\whereami
#
# Console commands:
#   whereami          shows the current map, how you got here, and how many areas you
#                     entered in this playthrough
#
# Shows: running from a mod folder, game events, a console command, and saving a
# value with the game through the game's own G object.
import __main__
import blse

state = {'map': '', 'old': '', 'landmark': ''}


def on_level_init(topic, data):
    map, old, landmark, loaded = data.split('\0')
    state['map'] = map
    state['old'] = old
    state['landmark'] = landmark
    if old:
        # A transition to another area. Counted in G, which the game saves with the game.
        G = __main__.G
        try:
            count = G.whereami_areas
        except:
            count = 0
        if not count:
            count = 0
        G.whereami_areas = count + 1


def on_game_loaded(topic, data):
    blse.console_print('whereami: save loaded on %s; type whereami for details' % data)


def whereami(name, args):
    if not state['map']:
        blse.console_print('whereami: no level loaded yet')
        return
    text = 'whereami: you are on %s' % state['map']
    if state['old']:
        text = text + ' (came from %s via %s)' % (state['old'], state['landmark'])
    blse.console_print(text)
    try:
        count = __main__.G.whereami_areas
    except:
        count = 0
    blse.console_print('whereami: areas entered in this playthrough: %s' % (count or 0))


blse.subscribe('blse.level_init', on_level_init)
blse.subscribe('blse.game_loaded', on_game_loaded)
blse.add_command('whereami', whereami, 'Shows the current map and how you got here.')
blse.log('whereami loaded')
