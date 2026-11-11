# Bloodlines Script Extender (BLSE)

BLSE is a script extender for *Vampire: The Masquerade – Bloodlines*. It was made with the Skyrim Script Extender (SKSE) as its inspiration: a small, shared layer that lets modders do things the game's own scripting cannot, and lets several mods work side by side instead of each patching the game on its own.

On its own BLSE changes nothing in the game. It gives other mods (Python scripts and native plugins) events to react to, functions to call, and a safer way to change the game's behaviour. If you only want to play mods that need it, installing BLSE is all you have to do.

**Documentation website:** [bigbannng.github.io/blse-dev](https://bigbannng.github.io/blse-dev/) (the same guides and references as in [docs/](docs/README.md), easier to browse).

## Highlights

- **Python mods without touching game files** – drop a `.py` file into a folder and it runs at game start, in the game's own Python.
- **Native C++ plugins** – DLLs with the same features as Python mods, plus safe hooks into the game's code and crash isolation.
- **Mod folders** – a mod is one folder of models, sounds, maps, dialogue and data. Several mods can add to the same data file or the same map, and deleting the folder removes the mod.
- **Over 70 kinds of game events** – deaths, damage, kills, quests, dialogue, Disciplines, items, level changes, saves, keys, character creation.
- **Rule changes** – damage, Discipline use and cost, dialogue lines and replies, item data, NPC AI, entity inputs.
- **Ability to add new content** – new conversations, replies, journal quests, new items and weapons, new animations for the game's models, and NPCs that follow the player as companions.
- **Characters and animation** – scale models and single bones, faces, skins, tints, materials; play any animation on any NPC, or change which one the game picks.
- **UI** – text, boxes, images, clickable elements and text fields over the game, mod windows, restyled game screens, button sounds, and Direct3D drawing for plugins.
- **Saved data** – values kept in the save game, on any NPC or object, in a shared database, in JSON files and in player-editable settings.
- **Crash reports that name the mod** – BLSE adds what it knows to the game's crash log and catches crashes the game doesn't report.

## Requirements

- *Vampire: The Masquerade – Bloodlines* with the **Unofficial Patch** (Basic or Plus). BLSE loads through the mod loader that the patch provides.

BLSE recognizes the game build the Unofficial Patch produces. On a build it does not recognize, the Python API, plugins and the events that do not depend on the game's code still work, and the rest switches itself off (see `blse.log`).

## Installing

1. Download the release zip and extract it anywhere.
2. Copy the `Bin` folder from the zip into your game folder (the one that contains `Vampire.exe`), merging it with the existing `Bin` folder. This adds `Bin/loader/blse.vtm` and the folders `Bin/loader/blse/scripts` (Python mods), `Bin/loader/blse/plugins` (native plugins) and `Bin/loader/blse/mods` (mod folders).
3. Start the game. Open the console and type `blse`: it shows BLSE's status, the loaded plugins and mods, and the console commands that mods added.
4. Install mods that need BLSE the way their authors describe: usually a `.py` file in `scripts`, a `.dll` in `plugins` or a folder in `mods`.

A Companion mod and a Sprint mod are available as separate optional downloads. A log is written to `Bin/loader/blse/blse.log` (the previous run's is `blse.log.old`); include it when you report a problem.

**Uninstalling:** delete `Bin/loader/blse.vtm` and the `Bin/loader/blse` folder.

## Features in detail

### Mods and how they load

**Python mods.** Every `.py` file in `Bin/loader/blse/scripts` runs at game start, without editing any game file. Bloodlines already runs its own scripts in Python, but there's nowhere to add yours: modding it means replacing game files, and scripts only run when a map, a dialogue line or the engine calls one of the game's own script functions. BLSE gives that same Python a mod folder, plus events (deaths, damage, items, quests, level changes, key presses) and functions that reach what the game's scripts can't (damage rules, Disciplines, dialogue, NPC AI, spawning, on-screen UI). Mods can add their own console commands, and a script that fails is logged without stopping the others.

**Native plugins.** 32-bit DLLs in `Bin/loader/blse/plugins` with a name, a version and dependencies on other plugins, for mods that need the speed or reach of C++. A BLSE plugin is a DLL, like any `.vtm`, but you don't have to find the game's code, hook it by hand or build everything from scratch. BLSE gives plugins the same events and functions as Python mods, a shared message system so plugins and Python mods can work together, and a hook system that checks the game's code first and refuses patches that would overlap another mod's. If a plugin crashes while BLSE is calling it, BLSE disables that plugin and logs which one it was, so the game can usually continue. Crashes elsewhere (a plugin's own threads, or code it patched itself) can still crash the game, and then the crash log names the plugin.

**Mod folders.** A mod can be one folder in `Bin/loader/blse/mods`. Its game files (models, materials, sounds, maps, dialogue, data) are found by the game as if they were its own, without replacing anything in the game folder. Several mods can change the same file at once:
- **Merge files** add to the game's data files (quests, items, merchants' stock, character creation, stats) instead of replacing them, key by key.
- **Dialogue lines** can be merged line by line, and plain text files can be extended at the start or end.
- **Map patches** add, remove or change a map's entities when it loads.
- `config/loadorder.txt` sets the load order (a later mod wins), `mod.ini` gives a mod its name and version, and a mod can bring its own Python modules and scripts.
- BLSE refuses changes that would break the game, such as a `stats.txt` with a different number of Disciplines, and says why in the log.

**Cooperation between mods.** Python mods and plugins publish and subscribe to the same messages. Rules from several mods (damage, Disciplines, dialogue, animation) are combined in a fixed, documented order, and conflicts between mod folders are listed in the log.

### Events

- **Level and frame events** – level changes (and where the next one goes), every frame, game saved, loaded, load failed, new game, engine restart.
- **Entity outputs** – every output a game entity fires (`OnDeath`, `OnTrigger`, ...), with who caused it.
- **Combat** – attacks, damage, kills, pushes, combat and stealth state changes, each NPC's fight.
- **Gameplay** – quests, dialogue lines and choices, Discipline use, stat changes, items picked up, given, equipped and used, entities appearing and disappearing, what the player is looking at or using.
- **Character creation** – each questionnaire screen and answer, the clan, gender, history and points chosen, and the finished character.
- **Animation** – an animation starting and ending on any character.
- **Input and screens** – keys, mouse buttons and the game's controls (whatever key they are bound to), game screens and menus opening and closing, console variable changes.

### Changing the game

- **Damage** – change, scale or cancel damage before it lands, by attacker, victim, weapon or damage type.
- **Disciplines** – block a Discipline for the player, a kind of NPC or one character, or change what it costs.
- **Dialogue** – hide replies, rewrite lines, read the conditions of a conversation. Add whole new conversations, and replies under the game's own lines, side by side with other mods, with Python functions as conditions and actions. Journal quests are added by merging the game's quest files.
- **Entity inputs** – block or change the inputs sent to entities (doors, buttons, scripted sequences).
- **Items** – read and change names, descriptions, prices and weights; give, remove, drop, move and equip items for the player, NPCs and containers.
- **NPC AI** – set relationships and enemies, start schedules, send NPCs to a place or have them follow, freeze them in place, set sight and hearing, calm or provoke them.
- **Spawning and teleporting** – create entities, move any entity, change its keyvalues (rename an NPC, give it a conversation).
- **Character creation** – change which clans can be chosen, or what a clan becomes.
- **Camera and sound** – field of view, camera position and view, play and stop sounds and UI sounds.
- **Console variables** – read and set the game's settings, and be told when they change.

### New content

- **New items and weapons** – a new item behaves like one of the game's items (a katana, a pistol, a blood pack, a key) but has its own data: name, description, models, pictures, price, damage, magazine and sounds. It works everywhere the game creates items: maps, merchants, the console's `give`, saves. Mods without code list their items in a text file (`blse/items.txt`) next to each item's data file.
- **New conversations and quests** – see Dialogue above; several mods can add to the same NPC.
- **New animations** – animation files are added to the game's models when they load, without editing any model. The new animations come after the game's own, so saves and the game's animations keep working, and several mods can add to the same model. A mod can also replace an animation by name.
- **Companions** – an NPC goes with the player through level changes with its whole state, follows, fights beside the player and waits when told.

### Characters and animation

- **Models** – scale whole models, and scale, move and turn single bones.
- **Faces** – hold facial expressions.
- **Looks** – change skins, body groups, tint and transparency, and give one character other materials. Optionally kept in the save.
- **Animation** – list a model's animations, play any of them on any NPC (once, looping or held), read what a character is playing, and set rules that change which animation the game picks for an activity.

### Interface

- **On-screen text** – messages in the middle or top of the screen, or in the console.
- **HUD overlay** – text, boxes, images, shapes, clickable elements and text fields drawn over the game, optionally also over its menus, with your own fonts.
- **The game's own screens** – read, restyle and add to the game's panels: labels, buttons, images, text fields, checkboxes, sliders, drop-downs, progress bars and scrolling lists.
- **Windows and replaced screens** – a mod can open its own windows, or keep a game screen from opening and show its own.
- **Button sounds** – give any button of the game's menus its own hover, press and click sounds.
- **Direct3D drawing** – native plugins can draw with the game's own Direct3D 9 device, under or over BLSE's overlay: blurred backgrounds, glow, custom shapes. Works with the game's normal renderer and with DXVK.
- **Keys and mouse** – read keys and controls, block keys, press keys for the player, show a mouse cursor in play.

### Data

- **Save-game data** – values mods keep inside the save game.
- **Values on entities** – named values attached to any NPC or object, saved with the game and shared between mods.
- **Shared database** – one structured document, saved with the game, that Python mods and plugins both read and write.
- **Settings files** – `.ini` files in `Bin/loader/blse/config` that players can edit.
- **JSON files** – structured data files shared by every save.
- **Translations** – text for each language, chosen from the player's Windows language.

### Robustness

- **Crash reports** – the game's own crash log gets a BLSE section saying which mod was running, and crashes the game does not report get a BLSE log with a minidump. Both say what the registers and the stack point to.
- **Plugin isolation** – a plugin that crashes inside BLSE's code is disabled instead of taking the game down.
- **Build identification** – BLSE checks the game's files before touching its code, and each feature that needs the game's code checks it again before it hooks.
- **Light when unused** – the bigger features install their hooks only when a mod first uses them, and the rest do no more than a quick check, so BLSE with no mods costs the game almost nothing.
- **Leak check** – the console command `blse_debug` shows the game's memory and what BLSE holds, to compare across loads.

## Making mods

Documentation for modders is on the [website](https://bigbannng.github.io/blse-dev/) and in [docs/](docs/README.md). New to modding? [Start here](docs/start-here.md): a step-by-step first mod with no programming. References: [Python mods](docs/python/getting-started.md), [native plugins](docs/plugins/getting-started.md), [mod folders](docs/python/mod-folders.md) and the [installing and troubleshooting guide](docs/installing.md). The release zip has an `SDK` folder with the plugin header and examples, including a Sprint mod as a Python script and as a plugin; the same files are in `include/` and `examples/` here.

## Building

Requirements: Visual Studio with the C++ x86 tools.

```bat
build.cmd          :: build everything and run all offline tests
build.cmd notest   :: build only
```

`build.cmd` finds the Visual Studio environment itself and works from any shell. Output goes to `build/`. `tools\Make-Release.ps1` builds, runs the tests and packages `build\release\BLSE-<version>.zip`.

## AI disclosure

The majority of BLSE’s code was written with the help of AI. A project this size, involving this much reverse engineering of the game, was not something I could have done on my own, so the code and documentation were written together with an AI assistant. I directed development, made edits and adjustments, tested the mod in-game, and reported issues for correction.

## Credits

- The **SKSE team**, for the Skyrim Script Extender, which showed what a script extender should offer modders and which BLSE takes as its model.
- **JContainers**, **PapyrusUtil** and **PapyrusExtender**, Skyrim mods that inspired BLSE's shared database, entity values, JSON files and settings files, and its extra entity functions.
- **Crash Logger**, which inspired the detail in BLSE's crash reports.
- The **Unofficial Patch** team, whose loader makes BLSE possible.
- Troika Games, for the game. BLSE is a fan project and is not affiliated with Troika, Activision or Paradox Interactive.

## License

BLSE is released under the [MIT License](LICENSE).
