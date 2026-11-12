# killcount: an example BLSE Python mod (Python 2.1, the game's interpreter).
#
# Install: copy the folder examples\mods\killcount to <game>\Bin\loader\blse\mods\killcount
#
# Counts the NPCs the player kills, per kind (classname), and keeps the counts with the save game.
# Console command:
#   killcount         shows the counts for this playthrough
#
# Shows: blse.entity_output (the game's entity outputs, here OnDeath), keeping data in the game's
# own G object (saved with the game), and a console command.
import __main__
import blse


def counts():
    # G only exists once a game is running; the dict itself is saved with the game.
    try:
        c = __main__.G.killcount_kills
    except:
        c = None
    if not c:
        c = {}
        __main__.G.killcount_kills = c
    return c


def on_output(topic, data):
    output, cls, name, act_cls, act_name = data.split('\0')
    # An NPC died and the player caused it (activator). Delivered at the end of the frame, so the
    # NPC itself may already be gone: use the names in the message.
    if output == 'OnDeath' and act_cls == 'player' and cls[:4] == 'npc_':
        c = counts()
        c[cls] = c.get(cls, 0) + 1


def killcount(name, args):
    c = counts()
    total = 0
    for kind in c.keys():
        total = total + c[kind]
    blse.console_print('killcount: %d kill(s) in this playthrough' % total)
    kinds = c.keys()
    kinds.sort()
    for kind in kinds:
        blse.console_print('  %-24s %d' % (kind, c[kind]))


blse.subscribe('blse.entity_output', on_output)
blse.add_command('killcount', killcount, 'Shows how many NPCs you killed in this playthrough.')
blse.log('killcount loaded')
