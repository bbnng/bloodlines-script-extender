# Where mod files go

Every file of a BLSE mod goes somewhere inside one folder: `Bin/loader/blse/` in the game folder. This page shows where each kind of file belongs, how to recognise what you downloaded, and how modders should pack their mods so installing is easy.

The **game folder** is the folder with `Vampire.exe` in it, for example `C:\Games\Vampire The Masquerade - Bloodlines`. All paths on this page start there.

## The whole picture

```tree
Vampire The Masquerade - Bloodlines/   The game folder: the one with Vampire.exe in it
    Vampire.exe
    Unofficial_Patch/                   ! The game's own files: never put mods here
    Bin/
        loader/
            blse.vtm                    BLSE itself
            blse/                       Everything mods install goes in here
                mods/                   Mod folders: one folder per mod
                    loadorder.txt       The order of the mod folders (BLSE writes it)
                    my_mod/             A mod with game files and a script (more under "Inside a mod folder")
                        mod.ini         Its name, version and what it needs (optional)
                        models/         Game files, in the same folders as the game's own
                            my_mod/
                                my_sword.mdl
                        sound/
                            my_mod/
                                swing.wav
                        blse/           What BLSE reads: scripts, plugins, merges, new items
                            scripts/    The mod's Python scripts (.py)
                                my_mod.py
                    sprint/             The Sprint download: a mod that is one plugin
                        mod.ini         Its name and version
                        sprint.ini      Its settings, which you can edit (the mod writes it)
                        blse/
                            plugins/    The mod's native plugins (.dll)
                                sprint.dll
                translations/           Mods' texts in other languages
                    sprint_english.txt
                    sprint_german.txt
                data/                   Files mods write while you play (.json)
                cache/                  Made by BLSE; safe to delete
                blse.ini                BLSE's own settings (BLSE writes it)
                blse.log                What BLSE did: look here first when a mod does not work
```

Only `mods/` comes with BLSE. The other files and folders appear when something needs them.

## What did I download?

| The download has | It is | Put it in |
|---|---|---|
| A `Bin` folder | A mod packed the easy way (see [below](#for-modders-packing-your-mod)) | Extract it into the **game folder**, merging with the `Bin` folder already there |
| A folder with `mod.ini`, or folders such as `models`, `materials`, `sound`, `vdata`, `dlg`, `python`, `blse` inside | A mod folder | `Bin/loader/blse/mods/` (the whole folder) |
| Only a `.py` file | A Python script without its mod folder | Make a folder for the mod and put the file in its `blse/scripts/`: `Bin/loader/blse/mods/<mod>/blse/scripts/` |
| Only a `.dll` file | A native plugin without its mod folder. Only install plugins from people you trust: they can do anything a program can | Make a folder for the mod and put the file in its `blse/plugins/`: `Bin/loader/blse/mods/<mod>/blse/plugins/` |
| An `.ini` file next to a mod | The mod's settings | The mod's folder, `Bin/loader/blse/mods/<mod>/`, when the file has the folder's name (`<mod>.ini`); otherwise `Bin/loader/blse/config/` |
| Files named `<mod>_english.txt`, `<mod>_german.txt`, ... | The mod's texts for each language | `Bin/loader/blse/translations/` |

A mod can contain several of these (a mod folder plus its translations, for example). Its own page or readme says which.

## Inside a mod folder

A mod folder looks like a small copy of the game's own folders. Files in the game's folders (`models`, `materials`, `sound`, `vdata`, ...) **replace or add** game files. The `blse` folder inside holds what BLSE itself reads: changes to game files, new items, scripts, plugins. A mod uses only the parts it needs; most have just a few.

Why `blse` appears twice in a path like `Bin/loader/blse/mods/sprint/blse/plugins`: the first is BLSE's own folder, the second is the part of one mod that is not a game file. Everything else in a mod folder is read as a game file at the same path (the game has its own `scripts` folder, for example), so BLSE's parts sit in their own folder and never meet a game file.

```tree
my_mod/
    mod.ini                             Name, version, author and what it needs (optional)
    my_mod.ini                          Its settings, which players edit (the mod writes it)
    readme.txt                          Files at the top of the folder are ignored by the game
    models/                             Models
        my_mod/
            my_sword.mdl                With my_sword.dx80.vtx, .dx7_2bone.vtx and .phy beside it
            male_dances.mdl             An animation file: only animations, listed in blse/animations.txt
    materials/                          Materials and textures
        models/
            my_mod/
                my_sword.vmt            The material
                my_sword.tth            Its texture, always a pair: .tth and .ttz
                my_sword.ttz
    sound/                              Sounds (.wav, .mp3)
        my_mod/
            swing.wav
        character/
            dlg/
                my_mod/
                    my_npc/
                        line1_col_e.mp3  The voice of line 1 of dlg/my_mod/my_npc.dlg
                        line1_col_e.lip  Moves the mouth while it plays: same name, beside the sound
    vdata/                              Game data
        items/
            item_w_my_mod_sword.txt     A new item's file
    dlg/                                Whole conversations (.dlg)
        my_mod/
            my_npc.dlg                  A new character's conversation
    maps/                               New maps (.bsp)
    python/                             The game's own Python modules (replaced or new)
    blse/                               What BLSE itself reads
        items.txt                       New items: which game item each one behaves like
        animations.txt                  Animations added to the game's models
        outfits.txt                     Outfits (clothes) the player can wear
        scripts/                        The mod's BLSE Python scripts
            my_mod.py
        plugins/                        The mod's native plugins (32-bit .dll)
            my_mod.dll
        merge/                          Changes merged into game files, so several mods can change them
            vdata/
                system/
                    vendors.txt         Adds an item to a shop
            dlg/
                santa monica/
                    nurse.dlg           Changes lines of a conversation
        maps/                           Changes to a map's entities
            sm_pawnshop_1.txt
```

What each part does, and the exact rules: [Mod folders](python/mod-folders.md). A first mod, step by step: [Start here](start-here.md).

## Common mistakes

**A folder inside a folder.** Unzipping often makes one folder too many. The folder in `mods` must directly contain `mod.ini` or folders such as `models`, `vdata` and `blse`:

```tree Right
mods/
    my_mod/
        mod.ini
        models/
        blse/
```

```tree Wrong
mods/
    my_mod/
        my_mod/                         ! One folder too deep: nothing loads
            mod.ini
            models/
```

The same goes for a download that starts with `Bin`: `Bin` must land next to `Vampire.exe`, not in a folder of its own.

**Files loose in `mods/`.** Every mod in `mods` is a folder: `mods/my_sword.mdl` does nothing.

**Mod files copied into the game's own folders** (`Unofficial_Patch`, `Vampire`). That is the old way of modding: it replaces the game's files and is hard to undo. With BLSE, mods go only into `Bin/loader/blse/`.

**A script or plugin in the wrong place.** BLSE runs a mod's `.py` files only from its folder's `blse/scripts/`, and loads its `.dll` files only from `blse/plugins/`. Directly in the mod folder they would be game files: the game has a `scripts` folder of its own (weapon and HUD scripts), so a `.py` there is never run. `python/` in a mod folder is for the game's own modules, not for BLSE scripts.

```tree Right
my_mod/
    blse/
        scripts/
            my_mod.py
        plugins/
            my_mod.dll
```

```tree Wrong
my_mod/
    scripts/                            ! A game folder: the script is not run
        my_mod.py
    plugins/                            ! Not read: the plugin is not loaded
        my_mod.dll
```

## Did it work?

Start the game, open the console (`~`) and type `blse`. It shows BLSE's status, the mods' console commands and the mod folders in their order; a mod folder that is switched off is shown with the reason (a missing mod it needs, a BLSE that is too old). `Bin/loader/blse/blse.log` lists everything that was loaded: every script, plugin and mod folder, and any problem with them.

When two mod folders change the same thing, the one further down in `mods/loadorder.txt` wins. Move a line to change the order, or put `-` in front of a name to switch that mod off. See [Installing](installing.md#mod-folders).

## For modders: packing your mod

Pack your mod so players extract it into the game folder and are done: put everything in a zip **starting with `Bin`**, in the folders it belongs in:

```tree
my_mod_1.0.zip
    Bin/
        loader/
            blse/
                mods/
                    my_mod/
                        mod.ini
                        ...
                translations/
                    my_mod_english.txt  Only if your mod has translated texts
```

- Name every file and folder of yours after your mod (`my_mod`, `my_mod.ini`, `item_w_my_mod_sword`), so it never meets another mod's.
- Write in your mod's description: "Extract into the game folder (the folder with Vampire.exe)". Also name what it needs (BLSE's version, other mods), and put the same in `mod.ini` so BLSE can check it.
- If your mod adds items, warn players: a save that holds them cannot be loaded without the mod.
- Leave your settings `.ini` out of the zip: it would replace the player's own when they update your mod. Let your script or plugin write missing settings with their defaults instead; the file then appears in your mod folder as `mods/my_mod/my_mod.ini` (see [Settings](python/data.md#settings-files)). Deleting the mod folder deletes its settings too.
