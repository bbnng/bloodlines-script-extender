# Companions

An NPC that goes with the player through level changes and fights beside them. BLSE's core does the part a mod cannot: it makes the game carry the NPC to the next map, with its whole state. The behaviour (following, fighting, regrouping) is a mod's: `examples/scripts/companion.py` is a complete example built only on the functions below and on [NPC AI](npc-ai.md).

(b0.5.48)

## Going along through level changes

| Function | |
|---|---|
| `blse.set_companion(npc, on[, options])` | `on` 1: the NPC becomes a companion; 0: it is one no longer (it stays where it is). Kept in the save. 1 or 0; `ValueError` for an unknown option |
| `blse.companions([all_maps])` | `[(handle, map, class, name, options), ...]` for this level's companions; with `all_maps` 1 also those left on other maps (`handle` `None`) |
| `blse.companion_options(npc)` | Its options (`''` for none), or `None` if it is not a companion |
| `blse.block_companion_map(map[, block])` | No companion goes to that map (cutscene maps, scripted scenes); `block` 0 ends it. Not saved: set it when the script runs |
| `blse.level_change` (event) | `map, landmark = data.split('\0')`: a level change was asked for and happens on a later frame: block the map now if no companion may go there ([events](events.md)) |
| `blse.companion` (event) | `what, npc, cls, name, map = data.split('\0')`: `'arrived'` (it came along from `map`), `'stayed'` (it stayed on `map`: `stay`, a blocked map, out of range, dead), `'lost'` (it died or was removed and is no companion now). `npc` is empty when it is not on this level |

Options, words in one string:

| Word | |
|---|---|
| `follow` | BLSE's `follow_npc(npc, player)` again on every level and after loads (`follow_npc` alone is not kept) |
| `stay` | Stays a companion but does not go along (waiting somewhere). The player finds it there when coming back |
| `range=<units>` | Goes along only when it is within that distance of the player at the level change. Without it, it comes from anywhere on the map |

How it works: the game itself carries the player's items and Discipline effects to the next map, by marking them in the level's transition data. BLSE marks companions (and every item in their inventories) the same way, so everything the game saves about the NPC comes along: class, model, its keyvalues (name, dialogue file, ...), health, stats, inventory and the weapon in its hands, relationships it saved, its skin and body groups. It arrives where it stood relative to the level change's landmark. Bloodlines' interiors are separate maps that do not line up with the street at the landmark, so that place can be far from the player, or outside the rooms (about 1250 units away in the Santa Monica clinic). The mod puts it near the player: not right next to the player (that spot may be inside a desk), but on a spot the player stood on a moment ago, which is known to be free floor. `examples/scripts/companion.py` keeps a short trail of the player's positions for this. Its copy on the old map is removed by the game. BLSE moves its own data with it: entity values (`entity_set`), kept looks and scales (`keep`).

Every level change the game makes uses a landmark (doors and area exits, the taxi, the sewer map and the map screen), so all of them take companions. A load takes nothing anywhere: companions are where the save has them, and found again.

Things to know:

- **Names.** A companion keeps its targetname on the new map. Map and dialogue scripts that look NPCs up by name (`FindEntityByName`) find it, and may find it instead of their own NPC of that name. Give companions names of your own (`'mymod_companion_1'`); one of the game's NPCs can be renamed with `blse.set_keyvalue(npc, 'targetname', 'mymod_companion_1')`.
- **Making one of the game's own NPCs a companion** takes it out of its map for good: quests that need it there break. Prefer NPCs a mod spawns (`blse.spawn_entity`).
- **Scripted scenes** on the new map do not know the companion. Block maps where it must not appear with `block_companion_map`; it then stays behind and the player finds it again on the way back.
- An arriving companion is calmed (idle, the schedule it ran on the old map ended) and, with `follow`, follows again: its old map's route and goal mean nothing on the new one.
- A dead companion is not taken. One in a scripted sequence of its old map is taken; the game ends the sequence on arrival ("Scripted Sequence stripped on level transition").

## Fighting beside the player

What the game and BLSE give a companion mod:

| Need | How |
|---|---|
| A class that fights and talks | `npc_VHumanCombatant` (gangsters, guards, hunters: 558 in the game's maps, 53 with a dialogue file, e.g. Zygaena) or `npc_VVampire` (59 of 157 with dialogue, e.g. Barabus). Their weapon is the `additionalequipment` keyvalue (`'item_w_glock_17c'`, `'item_w_mac_10'`, `'item_w_katana'`). Pedestrians (`npc_VPedestrian`, `npc_VDialogPedestrian`) have no attack: they take cover. Spawn a fighter with a `stattemplate` (`'ClinicGuard'`; see `vdata/system/npctemplate*.txt`): without one it never sees its enemies |
| Who hurt the player, whom the player hit | `blse.hit` (below), with handles |
| Who starts a fight with the player | `blse.npc_combat` (`'start'`, target the player) |
| Attack someone | `set_relationship(npc, target, 'hate', 99)`, then `set_enemy(npc, target)`; then `start_schedule(npc, 'SCHED_TROIKA_FORCED_RANGE_ATTACK1')`: the game does not fire while the player is in the line of fire, and a companion follows behind the player (it draws its gun and never fires) |
| Why it does not shoot | `npc_conditions(npc)` (79 can fire, 99 a friend in the way, 64 no ammunition, ...) and `npc_weapon(npc)` ([NPC AI](npc-ai.md)) |
| Keep fighting | The game drops an enemy it lost sight of (`blse.npc_combat` `'stop'`); send it again while the enemy still fights (`combat_npcs`) |
| Not hostile to the player | `set_relationship(npc, 1, 'like', 99)` |
| No friendly fire | `set_damage_multiplier('#%d' % npc, 0, 'player')` and `set_damage_multiplier('player', 0, '#%d' % npc)`: `'#'` and the handle name this one NPC, also an unnamed one. Not saved, and a load gives entities new handles: set them again after `blse.after_load` and when a companion arrives |
| Regroup | `set_enemy(npc, -1)` calms it; `follow_npc` (or the `follow` option) carries on |
| Enemies fighting the companion back | `set_relationship(enemy, npc, 'hate', 50)` |

| Event | |
|---|---|
| `blse.hit` | `victim, vcls, vname, attacker, acls, aname, damage, kind = data.split('\0')`: every hit the game applies, as `blse.damage`, but with the handles of the victim and the attacker (decimal; empty for none). Only built while anyone listens |

```python
def on_hit(topic, data):
    victim, vcls, vname, attacker, acls, aname, damage, kind = data.split('\0')
    if vcls == 'player' and attacker:
        for handle, map, cls, name, options in blse.companions():
            blse.set_relationship(handle, int(attacker), 'hate', 99)
            blse.set_enemy(handle, int(attacker))
blse.subscribe('blse.hit', on_hit)
```

Kills by a companion count as its own: the game's attacker is the companion, not the player.
