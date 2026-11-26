# Memory Limit Expansion

BLSE works together with **Memory Limit Expansion**, including its **split mode**, which runs the game as two
programs so it can use more memory. Since BLSE 0.7.2, most mods work in split mode without any changes.

## For players

- **Nothing to set up.** Install BLSE and Memory Limit Expansion as usual. BLSE notices split mode by itself and
  runs in both programs.
- **Split mode on or off: both work.** With split mode off (`[Split] enabled = 0` in
  `Bin\loader\memory_expansion.ini`), BLSE behaves exactly as without Memory Limit Expansion.
- **Two logs in split mode.** The world program writes `Bin\loader\blse\blse_server.log`, the game window writes
  the usual `Bin\loader\blse\blse.log`. When you report a problem with split mode on, send both.
- **A mod that shows world information on its own HUD or menu** (health bars, counters, NPC details) has to be
  written for split mode. If such a mod shows nothing or wrong numbers with split mode on, tell its author, or turn
  split mode off for it.

## What works in split mode (0.7.2)

BLSE connects the two programs and passes the work to the one that does it, so a mod written for single player
usually just works:

| Area | In split mode |
|---|---|
| The world: NPCs, items, inventories, quests, dialogue, damage, stats, saved data | Works (the world program runs it) |
| Looks: bones, materials, transparency, player size | Works, drawn in the game window |
| Particle effects, screen overlays, camera, sounds, game speed, hiding the game's HUD | Works from either program |
| Keys, HUD clicks, menu events, typed console commands | Reach both copies of a script |
| Character creation events and clan rules | Work, also with the clan list on the character sheet |
| Item changes (prices, names) and new item classes | Shown right in the inventory and the barter screen |
| Saving and loading, save and load events | Work (the world program saves and loads) |
| BLSE's own HUD overlay, menus, windows and 3D scenes | Work in the game window; a mod that fills them with world information sends it across (see below) |

If the world program stops (for example it crashes), the game window notices at once, removes what the world had
switched on (effects, a hidden HUD, slow motion) and connects again when you load a game.

## For mod authors

Every Python script and plugin runs in **both** programs. Most mods need no changes. Only a mod whose screen part
shows world information needs to send that information from the world copy to the window copy; BLSE has three small
functions for that (`split_role`, `split_linked`, `split_send`).

- Python mods: [Two game processes](python/process-split.md)
- Plugins: [Two game processes](plugins/process-split.md)
