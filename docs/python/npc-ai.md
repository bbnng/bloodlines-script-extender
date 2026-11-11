# NPC AI

Relationships, enemies, schedules, moving and following, perception, and events when an NPC's schedule or state changes. Everything goes through the game's own code: the functions its maps and its `aiscripted_schedule` entity use. `npc` is an NPC's index or handle; other entities likewise, `-1` for none. While a level runs; functions return 1 or 0 unless noted.

| Function | |
|---|---|
| `blse.fire_input(entity, input[, value[, activator]])` | Sends an input to any entity, also an unnamed one, as the map's I/O does: `fire_input(npc, 'Kill')`, `fire_input(door, 'Open')`. Input rules, filters and `blse.entity_input` see it. `activator`: an entity, or -1 (the default) for the player. 1 if the entity handled it |
| `blse.set_relationship(npc, target, disposition[, priority])` | How the NPC feels about one entity: `'hate'`, `'fear'`, `'like'` or `'neutral'`; `priority` (default 0) decides between enemies, higher first. Saved with the game |
| `blse.relationship(npc, target)` | `(disposition, priority)`, e.g. `('neutral', 0)`; also the game's own (by class), or `None` |
| `blse.set_enemy(npc, target)` | Makes `target` (a character: the player or an NPC) the NPC's enemy and tells it where the target is. `-1` clears the enemy and calms the NPC: back to idle, its current schedule (taking cover, chasing) ended, so it talks again |
| `blse.npc_enemy(npc)` | The handle of its enemy, or `None` |
| `blse.start_schedule(npc, schedule)` | Runs one of the NPC's schedules once (`'SCHED_TROIKA_FLEE'` or `'TROIKA_FLEE'`), then its own AI carries on. It starts when the NPC's running schedule ends, as the map's `ChangeSchedule` input does: a walking NPC first finishes its step of the path (up to about 1.5 s). 0 if its kind has no such schedule, or it is dead, in a scripted scene or a conversation |
| `blse.npc_schedule(npc)` | The schedule it runs now (`'SCHED_TROIKA_IDLE_PATROL'`; `''` if none), or `None` |
| `blse.npc_state(npc)` | `'idle'`, `'alert'`, `'combat'`, `'fleeing'`, `'cowering'`, `'hunting'`, `'dialog'`, `'script'`, `'dead'`, ... (the game's own names), or `None` |
| `blse.move_npc(npc, goal[, run])` | Sends the NPC to where an entity is now, walking or running (`run` 1) |
| `blse.move_npc_to(npc, x, y, z[, run])` | Sends the NPC to a point |
| `blse.follow_npc(npc, leader)` | The NPC follows the leader (the player, another NPC, any entity): when it is more than 160 units away it is sent after it, running beyond 420. `-1` stops. It also stops when the NPC dies, the level ends, or it is moved with `move_npc`; fights (also while it looks for an enemy it still hates), scripted scenes and conversations pause it. Not kept in saves: a mod that wants a lasting follower stores that (`entity_set`) and calls it again after `blse.after_load` and `level_init` |
| `blse.npc_leader(npc)` | The handle of the entity it follows, or `None` |
| `blse.npc_conditions(npc)` | (b0.5.48) The AI conditions set on the NPC now, as numbers (below): why it does or does not shoot. `None` if not an NPC |
| `blse.npc_weapon(npc)` | (b0.5.48) `(classname, clip)`: the weapon in its hands and the rounds in its clip, or `None` |
| `blse.npc_senses(npc)` | `{'sight': 3072.0, 'fov': 156.9, 'vision': 440.0, 'hearing': 1.0, 'vision_set': 0, 'hearing_set': 0, 'inspection': 3}`, or `None` |
| `blse.set_npc_sense(npc, sense, value)` | `'sight'`: how far it sees, in units. `'fov'`: its field of view in degrees (1-360). `'vision'`, `'hearing'`: the multipliers of the game's stealth system (how quickly it notices a sneaking player); a negative value gives the game's own back (from the NPC's stealth level; a value the map set is not restored: read it with `npc_senses` first). Kept in saves |
| `blse.npc_schedule` (event) | `npc, cls, name, old, new = data.split('\0')`: an NPC started a schedule (every change, also the game's own; frequent, so only listen while needed) |
| `blse.npc_state` (event) | `npc, cls, name, old, new = data.split('\0')`: an NPC's state changed (checked ten times a second while anyone listens) |

Notes:

- **Who fights.** Hate makes an NPC fight only if its kind can: civilians (pedestrians, bluebloods, prostitutes, patients) have no attack and take cover from an enemy instead. Thugs, gangsters, guards and cops attack.
- **Why an NPC does not shoot** (b0.5.48, from the game's code): it fires only while it has condition 79 (can fire). Others it can have instead: 64 no ammunition in the clip, 8 or 95 too close (under 100 units, or under the weapon's minimum), 96 too far, 97 not facing the enemy, 99 a character it does not hate is in the line of fire (the player, for a companion behind the player; 46 when that lasts over 2.5 s), 102 sight blocked, 71 it lost its enemy. `start_schedule(npc, 'SCHED_TROIKA_FORCED_RANGE_ATTACK1')` makes it face its enemy and fire regardless, until the enemy dies. Other attack schedules: `SCHED_TROIKA_RANGE_ATTACK1`, `SCHED_TROIKA_TAKE_COVER_PEEK_OUT_FIRE`, `SCHED_TROIKA_STEP_BACK_RANGE_ATTACK1`, `SCHED_TROIKA_COMBAT_DODGE`.
- **Enemies stay while hated.** The game drops an enemy the NPC does not hate; to start a fight, `set_relationship(npc, target, 'hate', 99)` first, then `set_enemy`. To end one, make it neutral again and `set_enemy(npc, -1)`.
- **Schedule names** are the game's (`SCHED_TROIKA_COWER`, `SCHED_TROIKA_FLEE`, `SCHED_VCOP_WANDER_PATROL`, ...); each kind of NPC knows its own set. `npc_schedule` and the `blse.npc_schedule` event show which ones an NPC uses.
- **Moves** go to a marker BLSE places (an `info_target` named `blse_goal`, reused, never removed), because the game keeps the goal as a plain pointer and reads it again while walking: a goal entity removed meanwhile would crash it.
- **The game's own follower system is not used**: for NPCs in a squad (cops) it ends the game ("Followers can not be in squads"), and pedestrians ignore it.
- `fire_input` keeps every different input text for the rest of the game (an entity may keep it), at most 20000.

```python
def make_bodyguard(npc):
    blse.follow_npc(npc, 1)
    blse.set_npc_sense(npc, 'sight', 4096)

def on_damage_to_player(attacker, npc):
    blse.set_relationship(npc, attacker, 'hate', 99)
    blse.set_enemy(npc, attacker)
```
