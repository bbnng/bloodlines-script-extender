# BLSE documentation

BLSE is in beta, but its API is stable: later versions only add to it, so mods made for one version keep working with later ones. Each page notes the version a feature appeared in where that matters.

## Where to start

| You want to | Start with |
|---|---|
| See everything BLSE can do | [Features](features.md) |
| Install BLSE or mods that need it | [Installing and troubleshooting](installing.md) |
| Know where a mod's files go (scripts, plugins, mod folders, settings) | [Where mod files go](mod-structure.md) |
| Make your first mod, **without any programming** | [Start here: your first mod](start-here.md): a step-by-step guide that changes an item, adds a new sword and puts it in a shop |
| Make things happen in the game (react to events, show text, add commands) | [Getting started with Python mods](python/getting-started.md): starts from zero, no Python knowledge needed |
| Write native C++ plugins | [Plugins: getting started](plugins/getting-started.md) (for programmers) |
| Play or mod with Memory Limit Expansion (also its split mode) | [Memory Limit Expansion](memory-limit-expansion.md) |

Every mod is one folder in `Bin/loader/blse/mods`. It can hold three kinds of things, and one mod can mix them:

- **Game files and small text files**: no code. New and changed items, merchants, dialogue lines, quests, map changes, models, textures and sounds. [Mod folders](python/mod-folders.md)
- **Python scripts**: `.py` text files that react to what happens in the game. Most mods that need logic are scripts.
- **Native plugins**: compiled C++ DLLs, for programmers who need speed or to change the game's own code.

## Python mods

Python mods are `.py` files (the game's Python 2.1) in a mod folder's `blse/scripts`, which BLSE runs at game start. This is the easiest way to make a mod that does things.

| Page | Covers |
|---|---|
| [Getting started](python/getting-started.md) | Your first mod, how scripts are loaded, the basic functions, console commands |
| [Events](python/events.md) | Level, frame, save and load events, entity outputs, gameplay and combat events, entities appearing and disappearing, what the player looks at, character creation |
| [Dialogue](python/dialogue.md) | Reading dialogue, hiding replies, changing texts, new conversations, replies and journal quests from mods |
| [Items and inventories](python/items.md) | Inventory events, item data, giving, removing, dropping and equipping items, new items and weapons |
| [Combat, damage, stats and Disciplines](python/combat.md) | Damage rules, stat changes, Disciplines (blocking, cost), kills, pushes, the game's Python errors |
| [The world](python/world.md) | Spawning and teleporting entities, inventories of any character, finding entities, console variables, frame rate, camera, sounds |
| [NPC AI](python/npc-ai.md) | Relationships and enemies, schedules, moving and following, senses, why an NPC does not fire |
| [Models and appearance](python/appearance.md) | Scaling models and single bones, faces, skins, body groups, colour, materials, outfits for the player |
| [Animation](python/animation.md) | A model's sequences, playing one on any NPC, the current animation, start and end events, rules for an activity, new animations for the game's models, swinging bones |
| [Companions](python/companions.md) | NPCs that go with the player through level changes and fight beside them |
| [Saved data, settings and translations](python/data.md) | Save-game data, values on entities, the shared database, JSON, `.ini` settings, translated text |
| [Interface: text and the HUD overlay](python/interface.md) | On-screen text; hiding the game's HUD; text, boxes, images, shapes and text fields drawn over the game |
| [Effects](python/effects.md) | Particle effects in the world, on bones and on the screen; full-screen overlays drawn like the Disciplines' looks |
| [3D scenes](python/scenes.md) | Game models drawn in a HUD rectangle with their own camera and lights: lockpicking screens, item previews; lit like a spot in the world |
| [Screens and windows](python/screens.md) | The game's own screens: reading, restyling and adding to them; mods' windows, button sounds, blocked screens |
| [Keys and the mouse](python/input.md) | Key and control state, blocking and pressing keys, the mouse cursor in play |
| [Mod folders](python/mod-folders.md) | Mods as folders of game files, the load order (`mods/loadorder.txt`), merging data files, changing a map's entities, new items and animations without code |
| [Two game processes](python/process-split.md) | Memory Limit Expansion's split mode: which mods need changes, and how a script's world and screen halves talk |

## Native plugins

Plugins are 32-bit DLLs that use the C API in `include/blse_api.h`. Use one when you need speed, your own threads or direct hooks into game code.

| Page | Covers |
|---|---|
| [Getting started](plugins/getting-started.md) | The plugin contract, plugin information, the host API, messaging, building, examples |
| [Events, filters and game rules](plugins/events-and-filters.md) | Events, character creation, damage and Discipline filters, stat changes, dialogue, keys |
| [The world, saved data and settings](plugins/world-and-data.md) | Save-game data, settings, world functions, NPC AI, animation, models and appearance, player outfits, camera, sound |
| [Interface](plugins/interface.md) | On-screen text, game screens, the HUD overlay, hiding the game's HUD, translated text |
| [Drawing with Direct3D 9](plugins/drawing.md) | Draw callbacks before and after the HUD overlay, the game's device, device loss (b0.5.49) |
| [Effects](plugins/effects.md) | Particle effects and screen overlays, the C side |
| [3D scenes](plugins/scenes.md) | Game models in a HUD rectangle, the C side |
| [Hooks and crash reports](plugins/hooks-and-crashes.md) | Hooking game code through BLSE, plugin crashes, reading a crash log |
| [Working with the game's Python](plugins/python-bridge.md) | Calling the game's scripting from a plugin, adding Python functions, console commands |
| [Conversations](plugins/conversations.md) | Conversations and replies from plugins |
| [Two game processes](plugins/process-split.md) | Memory Limit Expansion's split mode: which plugins need changes, `split_role`, `split_linked`, `split_send` |

The header `include/blse_api.h` is the contract: its comments describe every function, field and message payload. The release zip ships it in the `SDK` folder with example plugins.

## Python or a plugin?

Most mods need only Python: it covers most of what the plugin API does; plugins add hooking game code directly, running your own threads and native speed. Python mods and plugins share one message bus, console commands, the shared database and entity values, so a plugin can add a function that a Python mod then calls.
