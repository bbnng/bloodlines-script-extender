# guardtalk: an example BLSE mod folder (Python 2.1, the game's interpreter).
#
# Install: copy the folder examples\mods\guardtalk to <game>\Bin\loader\blse\mods\guardtalk
#
# Shows conversations and a journal quest added by a mod, without replacing any game file:
#   - a whole conversation under a virtual dialogue name, used by an NPC the mod spawns;
#   - a new reply in Jack's tutorial conversation that leads into the mod's own lines and back;
#   - a journal quest, added by the merge file blse\merge\vdata\system\quests_santamonica.txt and
#     set by the conversation with the game's own pc.SetQuest.
#
# Console commands:
#   guard             spawns the guard in front of you (talk to him with Use)
#   guardtalk         makes the guard start the conversation himself (StartPlayerDialog)
import blse

DLG = 'blse/guardtalk/guard.dlg' # a virtual name: no such file exists
QUEST = 'GuardTalk_Pass'         # the quest's "Title" in the merge file


def humane(pc, npc):
    # A Python callable as a condition: called with the player and the NPC, true or false.
    return pc.humanity >= 5


# The conversation: (line, text, next[, condition[, action[, female text[, Malkavian text]]]]).
# next '#' marks an NPC line (its condition is ignored; its action runs when the NPC says it); the
# replies that follow it are the player's answers; a reply's next is the NPC line it leads to, 0
# ends the conversation. Conditions and actions are Python code strings or callables.
blse.add_dialog(DLG, [
    (1, 'Halt. Nobody passes here without a good reason.', '#', None, 'pc.GetQuestState("%s") == 0 and pc.SetQuest("%s", 1)' % (QUEST, QUEST)),
    (2, 'I have a very good reason.', 5),
    (3, 'Is that how you greet a friend?', 7, humane),
    (4, 'Never mind.', 0),
    (5, 'Then go on. And make it quick.', '#', None, 'pc.SetQuest("%s", 2)' % QUEST),
    (6, 'Thanks.', 0),
    (7, 'My apologies. Go ahead.', '#', None, 'pc.SetQuest("%s", 2)' % QUEST),
    (8, 'Thanks.', 0),
])

# A reply added to Jack's tutorial conversation: after his first line (11) the player can ask
# about the guard; Jack answers with the mod's own NPC line (10001, numbers from 10000 on), whose
# only reply goes back to Jack's line 21. Other mods can add replies to the same line too.
blse.extend_dialog('jack_tutorial.dlg', [
    (10001, 'The guard down the street? Talk to him nice and he\'ll let you through. Anyway...', '#'),
    (10002, 'Got it.', 21),
])
blse.add_dialog_reply('jack_tutorial.dlg', 11, ('Seen the guard down the street?', 10001))

state = {'guard': None}


def on_guard(name, args):
    x, y, z = blse.entity_position(1)
    guard = blse.spawn_entity('npc_VDialogPedestrian', x + 80, y, z, 180, {
        'model': 'models/character/npc/common/blueblood/male/Blueblood_Male.mdl',
        'targetname': 'guardtalk_guard',
        'dialogname': DLG, # the virtual conversation above
        'stattemplate': 'Blueblood',
        'default_disposition': 'Neutral',
    })
    state['guard'] = guard
    blse.console_print('guard: %s' % (guard is not None and 'spawned' or 'not spawned (see blse.log)'))


def on_talk(name, args):
    if state['guard'] is None:
        blse.console_print('spawn the guard first: guard')
        return
    blse.fire_input(state['guard'], 'StartPlayerDialog', '0') # the game's own input


blse.add_command('guard', on_guard, 'Spawns a guard with a conversation from the guardtalk mod.')
blse.add_command('guardtalk', on_talk, 'The guard starts talking to you.')
