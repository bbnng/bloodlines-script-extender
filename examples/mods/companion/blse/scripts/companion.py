# companion: an example companion library for BLSE (Python 2.1, the game's interpreter).
#
# Install: copy the folder examples\mods\companion to <game>\Bin\loader\blse\mods\companion
#
# Built only on public BLSE functions; BLSE's core gives it:
#   blse.set_companion       the NPC goes with the player through level changes (its whole state)
#   blse.companion (event)   arrived / stayed / lost
#   blse.hit (event)         every hit, with the victim's and attacker's handles
#   blse.npc_combat (event)  who starts fighting whom
#   follow_npc, set_relationship, set_enemy, set_damage_multiplier, teleport_entity, spawn_entity
#
# Console commands:
#   companion_spawn [weapon]  a fighting companion (npc_VHumanCombatant) next to you, armed with
#                             `weapon` (an item class, default item_w_glock_17c)
#   companion_hire            the nearest NPC (within 300 units) becomes a companion
#   companion_dismiss         the nearest companion stops being one (it stays where it is)
#   companion_list            lists the companions (also those left on other maps)
#   companion_stay / companion_come   the nearest companion waits here / follows again
#
# Behaviour (the library's, not BLSE's): companions follow the player, fight whoever attacks the
# player or a companion and whomever the player attacks, never hurt the player (and the player
# never hurts them), break off a fight that leads too far away, and come back near the player
# after a level change if they arrived far away.
#
# Where to put a companion: the game carries it to the new map at the same place relative to the
# level change's landmark, but Bloodlines' interiors are separate maps that do not line up with the
# street, so it can arrive far away or outside the rooms. A spot the player stood on a moment ago is
# known to be free floor: the library keeps a short trail of the player's positions and puts the
# companion on one the player has just left (never next to the player: that may be inside a desk).
import blse

MODEL = 'models/character/npc/unique/giovanni_mansion/bodyguard/bodyguard.mdl'  # an npc_VHumanCombatant model in the game's maps
# The NPC's stats (vdata/system/npctemplate*.txt): attributes, Perception, health, skills. Without
# one, a spawned combatant does not see its enemies (it only ever waits for an
# 'occluded' enemy, also 20 units away). ClinicGuard is the clinic's security guard.
STATS = 'ClinicGuard'
LEASH = 1200.0     # a fight further than this from the player is broken off
CATCH_UP = 2500.0  # further than this (out of a fight): put near the player
ARRIVED_FAR = 300.0  # an arrival further than this is put near the player
BEHIND = 72.0      # a trail spot at least this far from the player (the player's hull is 32 wide)
trail = []        # the player's recent positions (newest last), this level only
waiting = {}      # handle -> 1: companions to put near the player once a trail spot is free
fighting = {}     # handle -> the enemy the library sent it after
tries = {}        # handle -> how often it was sent back into the same fight
# The game fires only when the line of fire is free of characters the shooter does not hate: a
# companion behind the player holds its fire (conditions 99, and 46 when it lasts). It is then
# moved to the side, out of the player's way, and the game's own combat AI aims and fires. The
# forced attack schedule (faces the enemy once, fires until it dies) is only the last resort, and
# started again every second so it turns to where the enemy is now.
FORCED_ATTACK = 'SCHED_TROIKA_FORCED_RANGE_ATTACK1'
BLOCKED = (99, 46)  # a character it does not hate in the line of fire
STEP = 160.0       # how far to the side it steps
blocked_for = {}   # handle -> seconds blocked in a row
side = {}          # handle -> 1 or -1: the side it steps to next
names = [0]        # counter for unique names
ticks = [0]
listening = [0]


def say(text):
    blse.console_print('companion: ' + text + '\n')


def distance(a, b):
    pa = blse.entity_position(a)
    pb = blse.entity_position(b)
    if not pa or not pb:
        return 999999.0
    dx = pa[0] - pb[0]
    dy = pa[1] - pb[1]
    dz = pa[2] - pb[2]
    return (dx * dx + dy * dy + dz * dz) ** 0.5


def companions():
    found = blse.companions()
    if not found:
        return []
    out = []
    for handle, map, cls, name, options in found:
        out.append((handle, name))
    return out


def is_companion(handle):
    for h, name in companions():
        if h == handle:
            return 1
    return 0


ruled = {} # '#<handle>' -> 1: the friendly-fire rules set (rules are not saved; loads give new handles)


def friendly(handle, name):
    # Never hostile to the player; no damage either way. '#<handle>' names this one NPC, also an
    # unnamed one.
    blse.set_relationship(handle, 1, 'like', 99)
    key = '#%d' % handle
    if not ruled.has_key(key):
        blse.set_damage_multiplier(key, 0, 'player')
        blse.set_damage_multiplier('player', 0, key)
        ruled[key] = 1


def setup_all():
    found = companions()
    current = {}
    for handle, name in found:
        friendly(handle, name)
        current['#%d' % handle] = 1
    for key in ruled.keys():  # handles from before a load or of dismissed companions
        if not current.has_key(key):
            blse.set_damage_multiplier(key, 1, 'player')
            blse.set_damage_multiplier('player', 1, key)
            del ruled[key]
    listen(len(found) > 0)


def listen(on):
    # The frame check runs only while companions exist.
    if on and not listening[0]:
        listening[0] = blse.subscribe('blse.game_frame', on_frame)
    elif not on and listening[0]:
        blse.unsubscribe(listening[0])
        listening[0] = 0


def attack(target):
    if target is None or target == 1 or is_companion(target):
        return
    if blse.npc_state(target) == 'dead':
        return
    for handle, name in companions():
        if blse.npc_enemy(handle) == target:
            continue
        engage(handle, target)
        # The enemy fights back against the companion as well (enemies of the player do not
        # always hate other NPCs).
        if blse.npc_state(target) is not None:
            blse.set_relationship(target, handle, 'hate', 50)


def engage(handle, target):
    blse.set_relationship(handle, target, 'hate', 99)
    blse.set_enemy(handle, target)
    fighting[handle] = target
    blocked_for[handle] = 0


def is_blocked(handle):
    conditions = blse.npc_conditions(handle) or []
    for c in BLOCKED:
        if c in conditions:
            return 1
    return 0


def step_aside(handle, enemy):
    # A point to the side of the line from the companion to its enemy; the game finds the way
    # (a point inside a wall fails: the other side is tried next time).
    pc = blse.entity_position(handle)
    pe = blse.entity_position(enemy)
    if not pc or not pe:
        return
    dx = pe[0] - pc[0]
    dy = pe[1] - pc[1]
    length = (dx * dx + dy * dy) ** 0.5
    if length < 1.0:
        return
    s = side.get(handle, 1)
    side[handle] = -s
    blse.move_npc_to(handle, pc[0] - dy / length * STEP * s, pc[1] + dx / length * STEP * s, pc[2], 1)


def fight_tick(handle, enemy):
    # Once a second while it has an enemy.
    if not blse.npc_weapon(handle):
        return                       # unarmed: the game's own melee
    if not is_blocked(handle):
        blocked_for[handle] = 0
        return                       # the game's combat AI aims and fires
    blocked_for[handle] = blocked_for.get(handle, 0) + 1
    if blocked_for[handle] <= 4:
        if blocked_for[handle] % 2 == 1:
            step_aside(handle, enemy)    # out of the player's line
    else:
        blse.start_schedule(handle, FORCED_ATTACK)  # last resort, facing the enemy where it is now


def hostile(target):
    # The target still fights the player or a companion.
    if blse.npc_state(target) in (None, 'dead'):
        return 0
    for npc, cls, name, t, tcls, tname in blse.combat_npcs() or []:
        if npc == target and (tcls == 'player' or is_companion(t)):
            return 1
    return 0


def number(text):
    if not text:
        return None
    try:
        return int(text)
    except:
        return None


def on_hit(topic, data):
    victim, vcls, vname, attacker, acls, aname, damage, kind = data.split('\0')
    victim = number(victim)
    attacker = number(attacker)
    if victim is None or attacker is None or victim == attacker:
        return
    if vcls == 'player' and acls[:4] == 'npc_':
        attack(attacker)                 # someone hurt the player
    elif acls == 'player' and vcls[:4] == 'npc_' and not is_companion(victim):
        attack(victim)                   # the player attacked someone
    elif is_companion(victim) and acls[:4] == 'npc_' and not is_companion(attacker):
        attack(attacker)                 # someone hurt a companion


def on_combat(topic, data):
    what, npc, cls, name, target, tcls, tname = data.split('\0')
    npc = number(npc)
    if what == 'start' and tcls == 'player':
        attack(npc)
    elif what == 'stop' and is_companion(npc):
        target = fighting.get(npc)
        if target is not None and hostile(target) and tries.get(npc, 0) < 5:
            tries[npc] = tries.get(npc, 0) + 1
            engage(npc, target)          # the game dropped it, but the enemy still fights
        else:
            if fighting.has_key(npc):
                del fighting[npc]
            tries[npc] = 0
            blse.set_enemy(npc, -1)      # regroup
            if (blse.companion_options(npc) or '').find('follow') >= 0:
                blse.follow_npc(npc, 1)  # a step aside (move_npc_to) ended the following


def on_companion(topic, data):
    what, handle, cls, name, map = data.split('\0')
    if what == 'arrived':
        handle = number(handle)
        friendly(handle, name)
        if distance(handle, 1) > ARRIVED_FAR:
            waiting[handle] = 1      # placed by on_frame once the player has moved off the arrival spot
        say('%s came along from %s' % (name or cls, map))
    elif what == 'stayed':
        say('%s stayed on %s' % (name or cls, map))
    elif what == 'lost':
        say('%s is gone' % (name or cls))
    listen(len(companions()) > 0)


def near_player(handle):
    # The newest trail spot the player has left (BEHIND .. 600 units away). 0 if none yet.
    i = len(trail) - 1
    while i >= 0:
        x, y, z = trail[i]
        d = distance_to(1, x, y, z)
        if d >= BEHIND and d <= 600.0:
            blse.teleport_entity(handle, x, y, z + 4)
            return 1
        i = i - 1
    return 0


def distance_to(entity, x, y, z):
    p = blse.entity_position(entity)
    if not p:
        return 999999.0
    return ((p[0] - x) ** 2 + (p[1] - y) ** 2 + (p[2] - z) ** 2) ** 0.5


def note_trail():
    p = blse.entity_position(1)
    if not p:
        return
    if trail and distance_to(1, trail[-1][0], trail[-1][1], trail[-1][2]) < 32.0:
        return
    trail.append(p)
    if len(trail) > 12:
        del trail[0]


def on_frame(topic, data):
    ticks[0] = ticks[0] + 1
    if ticks[0] % 10 != 0:
        return
    note_trail()
    for handle in waiting.keys():
        if not is_companion(handle) or near_player(handle):
            del waiting[handle]
    if ticks[0] % 60 != 0:   # about once a second
        return
    for handle, name in companions():
        far = distance(handle, 1)
        enemy = blse.npc_enemy(handle)
        if enemy is not None and far > LEASH:
            blse.set_relationship(handle, enemy, 'neutral', 0)
            blse.set_enemy(handle, -1)   # back to the player
            if (blse.companion_options(handle) or '').find('follow') >= 0:
                blse.follow_npc(handle, 1)
        elif enemy is None and far > CATCH_UP and blse.npc_state(handle) == 'idle':
            near_player(handle)
        elif enemy is not None:
            fight_tick(handle, enemy)


def nearest(radius, only_companions):
    x, y, z = blse.entity_position(1)
    for handle, cls, name, d in blse.find_entities(x, y, z, radius, 'npc_*', 'alive noplayer', 16):
        if only_companions and not is_companion(handle):
            continue
        if not only_companions and blse.npc_state(handle) is None:
            continue
        return handle, cls, name
    return None, None, None


def ready():
    # Companions need a game build BLSE recognizes; on others these functions return None.
    if blse.entity_position(1) is None:
        say('not available: BLSE does not recognize this game build, or no level is running (see blse.log)')
        return 0
    return 1


def cmd_spawn(name, args):
    if not ready():
        return
    weapon = args.strip() or 'item_w_glock_17c'
    x, y, z = blse.entity_position(1)
    names[0] = names[0] + 1
    target = 'blse_companion_%d_%d' % (names[0], int(x) & 0xffff)
    handle = blse.spawn_entity('npc_VHumanCombatant', x + 64, y, z + 8, 0,
                               {'model': MODEL, 'targetname': target, 'additionalequipment': weapon, 'stattemplate': STATS})
    if handle is None:
        say('could not spawn (see blse.log)')
        return
    if blse.set_companion(handle, 1, 'follow'):
        friendly(handle, target)
        listen(1)
        say('%s follows you (%s)' % (target, weapon))
    else:
        say('spawned, but could not make it a companion')


def cmd_hire(name, args):
    if not ready():
        return
    handle, cls, target = nearest(300, 0)
    if handle is None:
        say('no NPC within 300 units')
        return
    if blse.set_companion(handle, 1, 'follow'):
        friendly(handle, target)
        listen(1)
        say('%s %s follows you' % (cls, target))


def cmd_dismiss(name, args):
    if not ready():
        return
    handle, cls, target = nearest(600, 1)
    if handle is None:
        say('no companion near')
        return
    blse.set_companion(handle, 0)
    blse.follow_npc(handle, -1)
    say('%s %s stays here' % (cls, target))
    listen(len(companions()) > 0)


def cmd_list(name, args):
    if not ready():
        return
    found = blse.companions(1) or []
    if not found:
        say('none')
    for handle, map, cls, target, options in found:
        say('%s %s on %s (%s) %s' % (cls, target, map, options, str(handle)))


def cmd_stay(name, args):
    if not ready():
        return
    handle, cls, target = nearest(600, 1)
    if handle is not None:
        blse.set_companion(handle, 1, 'stay')
        blse.follow_npc(handle, -1)
        say('%s waits here' % (target or cls))


def cmd_come(name, args):
    if not ready():
        return
    handle, cls, target = nearest(4000, 1)
    if handle is not None:
        blse.set_companion(handle, 1, 'follow')
        say('%s follows you again' % (target or cls))


def on_level(topic, data):
    del trail[:]             # positions of the last map mean nothing here
    setup_all()


blse.subscribe('blse.hit', on_hit)
blse.subscribe('blse.npc_combat', on_combat)
blse.subscribe('blse.companion', on_companion)
blse.subscribe('blse.level_init', on_level)
blse.subscribe('blse.after_load', on_level)
blse.add_command('companion_spawn', cmd_spawn, 'A fighting companion next to you: companion_spawn [weapon item class]')
blse.add_command('companion_hire', cmd_hire, 'The nearest NPC becomes a companion')
blse.add_command('companion_dismiss', cmd_dismiss, 'The nearest companion stops being one')
blse.add_command('companion_list', cmd_list, 'Lists the companions')
blse.add_command('companion_stay', cmd_stay, 'The nearest companion waits here')
blse.add_command('companion_come', cmd_come, 'The nearest companion follows you again')
