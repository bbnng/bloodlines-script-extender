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
                scripts/                Python mods: single .py files
                    sprint.py
                plugins/                Native plugins: .dll files
                    sprint_plugin.dll
                mods/                   Mod folders: one folder per mod
                    my_mod/
                    another_mod/
                config/                 Settings
                    loadorder.txt       The order of the mod folders (BLSE writes it)
                    blse.ini            BLSE's own settings (BLSE writes it)
                    sprint.ini          A mod's settings, which you can edit
                translations/           Mods' texts in other languages
                    sprint_english.txt
                    sprint_german.txt
                data/                   Files mods write while you play (.json)
                cache/                  Made by BLSE; safe to delete
                blse.log                What BLSE did: look here first when a mod does not work
```

Only `scripts/`, `plugins/` and `mods/` come with BLSE. The other folders appear when something needs them.

## What did I download?

| The download has | It is | Put it in |
|---|---|---|
| A `Bin` folder | A mod packed the easy way (see [below](#for-modders-packing-your-mod)) | Extract it into the **game folder**, merging with the `Bin` folder already there |
| A `.py` file | A Python mod | `Bin/loader/blse/scripts/` |
| A `.dll` file | A native plugin. Only install plugins from people you trust: they can do anything a program can | `Bin/loader/blse/plugins/` |
| A folder with `mod.ini`, or folders such as `models`, `materials`, `sound`, `vdata`, `dlg`, `python`, `blse` inside | A mod folder | `Bin/loader/blse/mods/` (the whole folder) |
| An `.ini` file next to a mod | The mod's settings | `Bin/loader/blse/config/` |
| Files named `<mod>_english.txt`, `<mod>_german.txt`, ... | The mod's texts for each language | `Bin/loader/blse/translations/` |

A mod can contain several of these (a mod folder plus its `.ini`, for example). Its own page or readme says which.

## Inside a mod folder

A mod folder looks like a small copy of the game's own folders. Files in the game's folders (`models`, `materials`, `sound`, `vdata`, ...) **replace or add** game files. The `blse` folder inside holds what BLSE itself reads: changes to game files, new items, scripts. A mod uses only the parts it needs; most have just a few.

```tree
my_mod/
    mod.ini                             Name, version, author and what it needs (optional)
    readme.txt                          Files at the top of the folder are ignored by the game
    models/                             Models
        my_mod/
            my_sword.mdl                With my_sword.dx80.vtx, .dx7_2bone.vtx and .phy beside it
    materials/                          Materials and textures
        models/
            my_mod/
                my_sword.vmt            The material
                my_sword.tth            Its texture, always a pair: .tth and .ttz
                my_sword.ttz
    sound/                              Sounds (.wav, .mp3)
        my_mod/
            swing.wav
    vdata/                              Game data
        items/
            item_w_my_mod_sword.txt     A new item's file
    dlg/                                Whole conversations (.dlg)
    maps/                               New maps (.bsp)
    python/                             The game's own Python modules (replaced or new)
    blse/                               What BLSE itself reads
        items.txt                       New items: which game item each one behaves like
        animations.txt                  Animations added to the game's models
        scripts/                        The mod's BLSE Python scripts
            my_mod.py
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

**A script in the wrong place.** A `.py` in `scripts/` runs when the game starts. One inside a mod folder runs only from that folder's `blse/scripts/`; `python/` in a mod folder is for the game's own modules, not for BLSE scripts.

## Did it work?

Start the game, open the console (`~`) and type `blse`. It shows BLSE's status, the mods' console commands and the mod folders in their order; a mod folder that is switched off is shown with the reason (a missing mod it needs, a BLSE that is too old). `Bin/loader/blse/blse.log` lists everything that was loaded: every script, plugin and mod folder, and any problem with them.

When two mod folders change the same thing, the one further down in `config/loadorder.txt` wins. Move a line to change the order, or put `-` in front of a name to switch that mod off. See [Installing](installing.md#mod-folders).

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
                config/
                    my_mod.ini          Only if your mod has settings
                translations/
                    my_mod_english.txt  Only if your mod has translated texts
```

- Name every file and folder of yours after your mod (`my_mod`, `my_mod.ini`, `item_w_my_mod_sword`), so it never meets another mod's.
- Write in your mod's description: "Extract into the game folder (the folder with Vampire.exe)". Also name what it needs (BLSE's version, other mods), and put the same in `mod.ini` so BLSE can check it.
- If your mod adds items, warn players: a save that holds them cannot be loaded without the mod.
- A settings `.ini` in the zip replaces the player's own when they update your mod. To keep their settings, let your script write missing settings with their defaults instead (see [Settings](python/data.md)).
