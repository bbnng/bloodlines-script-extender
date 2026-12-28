# Changelog

## 0.8.7 (2026-12-28)

- **Progress bar restore after lockpicking/hacking (`BLSE_HUD_PART_PROGRESS`):** unhiding HUD parts (for example on level transition or disabling a HUD mod) no longer re-enables `CProgBar` after the game has already ended it, preventing a black-screen hang in `CProgBar::Paint` on uninitialized stack text.

## 0.8.6 (2026-12-28)

- **Available Disciplines list (`slot1`):** plugins (`discipline_list`, `hide_discipline_list`) and Python (`blse.discipline_list()`, `blse.hide_discipline_list(on)`) can read and hide the game's Available Disciplines list (`category 0` of `CHudWeaponSelection`) in the game's exact `F1`–`F7` order, in one process and in split mode.
- **Third-person aim reticle, scoped zoom and player history:** `hud_live_state` now also reports the projected screen coordinates of the game's third-person 3D targeting point (`tp_crosshair`, `tp_crosshair_x`, `tp_crosshair_y`), distinguishes scoped zoom (`scoped_zoom`) from iron-sights ADS (`ironsights_ads`), and exposes the local player's history index (`player_history`).
- **Relative camera turning:** plugins (`camera_turn`) and Python (`blse.camera_turn(delta_yaw, delta_pitch)`) can turn the player's view angles smoothly in degrees (with pitch clamped to `[-89, 89]` and yaw wrapped to `[-180, 180]`), e.g. for controller look or head-tracking mods.

## 0.8.5 (2026-12-25)

This version fixes functions that did not work as documented, in one process and in split mode:

- **Scripts that print a lot** (or a script error that repeats) froze the game for good. What scripts print now also shows on the console at once.
- **Characters and props a map does not know:** `spawn_entity` with a model the map had not loaded made an invisible character or crashed the game.
- **Mod windows during play** (`window_create`) did not get the mouse: buttons, lists, sliders and text fields could not be used, and clicks fired the weapon. A window opened a second time takes clicks too (its X, check boxes, lists and text fields were dead). Check boxes and sliders work beside VTMB Dialogue Mouse too.
- **Text and sounds from `blse.level_init` and `blse.after_load`** were lost behind the loading screen. They now wait until it closes, in split mode too.
- **Keys blocked at the start** (`block_key` at the top of a script or while a plugin loads) work.
- **3D scenes:** `scene_animate` and `scene_sequences` use the animations' names, as documented, instead of their actions. In split mode, a scene made by a plugin can take the light around the player or a character.
- **Screen effects:** `effects/redvision` follows its strength and can be faded; a plain blur no longer freezes the picture during play.
- **Character creation:** `blse.chargen_finished` tells a character made with the questionnaire apart, and always names gender, clan and history.
- **Mod folders:** a `mod.ini` or `loadorder.txt` saved as "Unicode" (UTF-16) is read instead of ignored.
- **Split mode:** sounds and camera changes that a script makes from a key, menu or HUD event or from `blse.level_init` work; they did nothing, unless the mod ran in both processes. `play_ui_sound` from the world process is heard.
- **Camera:** `clear_camera_view` from a script no longer ends the camera of a plugin. The camera functions also work with CaineCam installed.
- **Character names with accents or other alphabets** ("Léon"): `player_name` and `blse.chargen_finished` give them in UTF-8, as documented. GiltUI showed a broken letter ([#1](https://github.com/bbnng/bloodlines-script-extender/issues/1)).
- **`set_camera_mode` from `blse.level_init`** switches the view once the loading screen has closed. It did nothing before.
- **Impossible angles:** `spawn_entity` and `teleport_entity` refuse them. A plugin that passed a number it had never set could freeze the game for good.
- **Docs:** a save that holds a mod's items loads without the mod; only the items are gone. The docs are corrected.
- Smaller ones: `hud_cursor_image` returns 0 for a missing file and keeps the pointer in use; `publish` without a topic no longer crashes the game; `screen_size` and `hud_measure_text` answer before anything was drawn; `loading_progress` is 0 during play; `add_dialog_reply` accepts row 0; `dialog_pick` returns 0 for a reply that is not there; `history_shown` is right; two examples in the docs did not work.

## 0.8.4 (2026-12-23)

- **Weapon Wheel, Phone, Cheat Menu and other mods that draw over the game** no longer stop working. Since 0.8, they disappeared for the rest of the session as soon as BLSE drew anything on screen for a mod, for example Gunplay's first hit marker or GiltUI's HUD.
- **Weapon Wheel with GiltUI:** the wheel did not open and the game stuttered while it searched for the player's weapons. It did not recognize the game once the larger inventory was on. Mods that wield a weapon by the game's own slot numbers (`inven_wield`) now also get the right one there.

## 0.8.3 (2026-12-23)

- **What a trait really costs, for character sheets:** plugins can ask for any Attribute, Ability or Discipline of the player: its value, its limits and the price of the next point (`player_trait`). The game itself answers, so changes made by other mods (Generation, for example) are included, and for `BloodPool` it tells how much blood the player can hold. See [player_trait](docs/plugins/world-and-data.md#player_trait).
- **The view and the game's crosshair:** `hud_live_state` also tells whether the player is seen in third person, with camera mods too, and whether the game itself has a crosshair for the middle of the screen.
- **Menus opened right after a level loads:** a menu mod that pauses the game (GiltUI) also stopped the loading screen's fade-out, and the menu stayed almost invisible until it was closed. The HUD overlay no longer waits for that fade longer than it normally takes.
- **Changed item prices in split mode:** `item_info` in the game window now sees prices, names and weights that a mod changed with `item_set`. It read them from the item's file before.

## 0.8.2 (2026-12-23)

- **Main menu buttons that did nothing, with button sounds:** as soon as a mod gave the main menu's buttons sounds (`set_button_sound`) or listened to `blse.menu_hover`, `menu_press` on them did nothing and still returned 1. With GiltUI, every button of the main menu except Mod Configuration was dead then.
- **Main menu buttons the game ignores:** the game ignores a press on its main menu while it believes that one of its windows, a question or its console is still open, and says nothing about it. When a mod presses such a button (GiltUI does) and nothing of that is on screen, BLSE now clears the leftover, tries again and at last runs the button's action itself. What blocked the press is written to `blse.log`. `menu_press` returns 0 when a window or question is really open.
- **Chinese and Japanese text in HUD mods** now breaks lines between any two characters, as it should, instead of only at spaces. No line starts with a full stop or ends with an opening quotation mark.

## 0.8.1 (2026-12-22)

- **Less work per frame:** what BLSE itself costs per frame with a HUD mod such as GiltUI is about a third of what it was in 0.8. Two occasional stalls in the HUD drawing and the mouse pointer check are gone.
- **Shorter hitch when new characters appear:** the more mods were installed, the longer the game took to look for the files of a character it shows for the first time, because it looked for every missing file in every mod folder. BLSE now remembers which folders each mod has and skips the mods that cannot have the file. With nine mods, on a street in downtown Los Angeles, the longest hitch went from 115 to 50 ms, and the level loads almost a second faster. New files and folders are still found while the game runs. Under Mod Organizer the game searches as before.
- **Pictures ready before they are shown:** plugins can have an image file decoded on another thread while a level loads (`hud_prepare_image`), so a HUD or menu mod's first frame no longer waits for it. See [hud_sprite](docs/plugins/interface.md#hud_sprite-hud_sprite_uv-hud_image_size-hud_prepare_image).
- **Head bob, sway and camera shake:** a plugin can move the game's own view a little each frame (`camera_shift`), and the hands and weapon move along. Shifts from several plugins add up. `player_motion` tells how fast the player moves and whether they stand on the ground. See [camera_shift](docs/plugins/world-and-data.md#camera_shift-player_motion).
- **Turned and curved text:** `hud_rotate` now turns text too, and `hud_text_arc` lays a text along a circle, for round menus, clocks and seals. Sharp at every resolution, for plugins and Python. See [hud_text_arc](docs/plugins/interface.md#hud_line-hud_polygon-hud_circle-hud_ring-hud_rotate-hud_font).
- **Main menu buttons that did nothing:** with `-console` in the game's launch options the game's own console stayed open behind a mod that draws its own (GiltUI), and the game ignores its main menu's buttons while that console is open. It is hidden now.
- **More room for HUD pictures:** up to 128 MB are kept ready (96 MB before).
- HUD boxes one pixel high or wide no longer vanish at some positions.
- **C++ plugins without a name:** two plugins that do not state a name no longer clash with each other. Each is now known by its file name, as documented.

## 0.8 (2026-12-22)

This version is about interface mods: a mod can now replace the game's HUD, menus and screens with its own. It also makes split mode work for Python mods without changes, and BLSE does less work per frame.

### For interface mods

- **A sharper, faster HUD overlay:** drawn anti-aliased with Direct3D 9, with up to 1024 elements (64 before) and texts up to 4095 bytes (255 before). New: circles and rings, layers, clipping for scrolling lists, rounded corners, gradients, wrapped text, text measuring, and image files (PNG, JPG and others) without a material. See [the HUD overlay](docs/python/interface.md).
- **Hiding single parts of the game's HUD:** health, blood, ammunition, the dialogue box, subtitles, tutorial popups, quest notices, the shop and more can be hidden one by one, while the inventory, menus and first-person hands keep working. `blse.hide_game_hud(1, parts)`, plugins `hide_game_hud_parts`.
- **What the game's own HUD shows, for your own:** the weapon list, the weapon in hand and its ammunition, the selected Discipline, the dialogue box and its replies (`blse.dialog_state`, `blse.dialog_pick`), whether the player is crouched (`blse.player_crouched`). Plugins also get the stealth meter, the ammunition of every carried weapon, subtitles, signs and popups, the shop and containers, feeding, and what the player is looking at.
- **Main menu, Esc menu and loading screens:** your own picture behind them (`blse.menu_backdrop`), the loading progress in percent, and `blse.ui_frame`, which also arrives at the main menu and while loading. Clicks and hover on your own elements are reported over the game's screens too.
- **Computer terminals:** read the screen, the commands and the input line of the game's computers and keypads, and change the input. See [Computer terminals](docs/python/screens.md#computer-terminals-08).
- **For plugins:** a glow around the object the player can use, a mouse pointer of your own, a console drawn by a mod, a short delay before loads and level changes for fades, keys blocked only in menus, and music that goes on while the game is paused.
- **3D scenes** reflect a neutral picture instead of the level around the player, so a model looks the same everywhere.

### Split mode (Memory Limit Expansion)

- **Python mods run once, in the world process,** and everything they use from the game window (HUD, menus, 3D scenes, keys, terminals, dialogue) is passed across. Most mods, including those that show world information on their own HUD, need no changes.
- **Note for split-aware mods:** a mod whose scripts use `split_role`, `split_linked`, `split_send` or `blse.split_link` still runs in both processes. If only a module it imports uses them, set `split_aware = 1` in its `mod.ini`. See [Two game processes](docs/python/process-split.md).

### Higher limits

- **Particle effects:** 512 effects in the world and on characters (64 before).
- **Inventory:** a plugin can raise the room to 256 items per inventory section (`set_inventory_cap`). Saves made with it also load without it.

### Fixes

- **Cursor mode:** clicks are no longer lost while the mouse stays still, double clicks count, and the pointer stays where the player left it after conversations, menus and loading screens.
- **`menu_press`** works on the buttons of the main menu and the Esc menu.
- **Blocked screens** no longer open when their key is pressed while a level is loading.
- **Hiding the dialogue box** no longer looks like the conversation has ended.
- **Engine restart (`_restart`):** more hooks and patches are applied again after the game reloads its files.

### Other changes

- **Less work per frame:** BLSE watches combat, stealth, the mouse and other things only while a mod uses them.
- **`blse_screenshot` console command:** saves the next frame as a PNG in `Bin/loader/blse/screenshots`.
- **Unofficial Patch:** its installer replaces the `Bin/loader` folder, so install BLSE again after updating the patch. See [Installing](docs/installing.md).

## 0.7.2 (2026-11-26)

### Split mode (Memory Limit Expansion)

Most single-player Python mods and plugins now work in Memory Limit Expansion's split mode without changes, while single-player behaviour is unchanged:

- **No crash on window `spawn_entity` and clear refusals:** server-only world calls (`spawn_entity`, etc.) are gated on the process running a server level, entity reads are fenced in the linked window process, and wrong-process calls (HUD overlay, menus and 3D scenes in the world; saved data, `db_set`, `entity_set` and `wear_outfit` in the linked window) return `0` / `None` / `False` with one explanation in the log.
- **Bridge core, save/load events, targets and link reliability:** added `blse.split_link` (`BLSE_MSG_SPLIT_LINK`, payload `'1'` / `'0'`), snapshot replay after the window shows a level, cleanup when the world disconnects, `saveload` hooks (save/load events, `look_target`, `stealth_state`) installed in the world process, fallback `blse.new_game` fixed, and queue/reconnect hardening.
- **Appearance and player scale across the split:** bone modifiers, per-entity material swaps, alpha fades and scaled player movement (`view` / `collision` prediction) set in the world process are drawn and predicted in the game window (including `keep` across saves and level changes).
- **Particle effects and screen overlays across the split:** world, entity and screen particle effects and full-screen overlays (`blse.fx_*`, `blse.screen_effect`) work from either process in split mode, with precache requests bridged to the world and no double-restart on mirrored calls.
- **Camera, sounds, game speed and hiding the game's HUD:** camera overrides/mode, sounds (with 1-second cross-process deduplication so mirrored calls play once), shared `time_scale` across both engines, and `hide_game_hud` work from the world process in split mode.
- **Window events and typed console commands reach the world copy:** key, HUD click and menu events (except `blse.mouse_move`) are forwarded to the world process when subscribed, `is_key_down` / `key_state` mirrors key state in the world, and typed console commands run in both copies with world output printed with a `[world] ` prefix. **Note for split-aware mods:** world copies that subscribe to key, click or menu events now receive them there; check `blse.split_role()` / `split_role` if the world copy should ignore them.
- **Character creation across the split:** all `blse.chargen_*` events arrive in both processes, clan rules and filters apply in the world, and accepting a character ends the window session cleanly without a false `chargen_cancelled`. The world process now reads the window's messages while it is paused or on the main menu (Character Creation, menus, typed commands), so they no longer wait until a level runs or resumes.
- **Clan list on the character sheet:** a blocked clan picked from the sheet's clan list now gives the next allowed clan after it (past the current one), as the arrows do, so the list never keeps showing a refused clan.
- **Item changes and new item classes in the window:** `set_item` / `reset_item` sync to `client.dll`'s item tree (barter and inventory) and new item classes (`add_item_class` / `blse/items.txt`) report their own names and icons in the window process.
- **Docs:** a [Memory Limit Expansion](docs/memory-limit-expansion.md) page for players and mod authors: what works in split mode and what to send when reporting a problem.

## 0.7.1 (2026-11-26)

### New for mod authors

- **Memory Limit Expansion's split mode:** BLSE works in both of its processes (the world's, with its own log `blse_server.log`, and the game window's) and connects them. Plugins (`split_role`, `split_linked`, `split_send`) and Python scripts (`blse.split_role()`, `blse.split_linked()`, `blse.split_send()`) can tell which process they run in and send messages to the other one. In the window's process, `blse.level_init`, `blse.level_shutdown` and `blse.game_frame` follow the level it shows. See "Two game processes" in the docs for which mods need changes.
- **Client-side bone callbacks:** native plugins can register `add_client_bone_callback` / `remove_client_bone_callback` (`BLSE_ClientBones`) to read animated bone matrices or overwrite them in world space inside `client.dll`'s `SetupBones` (for ragdolls, IK, and procedural animation), compatible with single-player and Memory Expansion's process split (`BLSE_SPLIT_SCREEN`).
- **Damage hit position, force and handles:** `BLSE_Damage` (passed to `add_damage_filter`) now appends `damage_position[3]`, `damage_force[3]`, `victim_handle`, and `attacker_handle` (check `struct_size` before reading).

## 0.7 (2026-11-20)

### New for mod authors

- **Particle effects:** the game's own particle effects at a place in the level, on a character's bones or attachments, or on the screen. BLSE keeps them through level changes and loads. An effect on a character can end when the character dies (`until_death`). Python `blse.fx_*`, plugins `fx_*`. See [Effects](docs/python/effects.md).
- **Screen overlays:** full-screen looks drawn the way the game draws the Disciplines' (a red tint, Obfuscate's shimmer, a blur), under the HUD, at full resolution. `blse.screen_effect`.
- **3D scenes:** game models drawn in a HUD rectangle with their own camera, lights and animations, over the world and without lag: lockpicking screens, item and character previews. A scene can be lit like a spot in the world. See [3D scenes](docs/python/scenes.md).
- **Game speed:** slow motion or a near stop of the world, shared by mods (the slowest request wins). The HUD overlay, 3D scenes and sounds keep their speed. `blse.time_scale`.
- **Camera held still in first person:** `blse.set_camera_view` with `keep_mode` 1 (plugins: `camera_override_ex`) holds the view without switching to third person.
- **Hiding the game's HUD:** `blse.hide_game_hud(1)` hides health, blood, the Disciplines, the use icon and the subtitles at once, for full-screen interfaces, photo modes and cut scenes. The HUD comes back when no mod needs it hidden, and at every level change or load.
- **Cursor mode without a pointer:** `blse.hud_cursor(1, 0)` frees the mouse but draws no pointer, for interfaces that use the mouse as their own control.
- **More animation rules:** rules now also apply to gestures, melee attacks, knockback flights and the player's own animations, and to the weapon and hands you see in first person (`'viewmodel'`, `'hands'`). Animation events such as footsteps and sounds can be blocked or changed (`blse.set_anim_event_rule`, event `blse.anim_event`). Plugins: `add_animation_filter_ex`, `add_anim_event_filter`.
- **`file_trace` console command:** logs every file the game looks for whose path contains a text, to find out why a mod's file is not used.

### Fixes

- **Voice lines:** a conversation given to an NPC with `set_keyvalue(..., 'dialogname', ...)` now plays its voice lines and lip sync. Before, it was silent.
- **Engine restart (`_restart`):** some launchers (the GOG `Vampire.exe`) load the game's engine and file system again. BLSE now notices and reconnects, so mod folders, provided files and the level change event keep working afterwards.
- **On-screen text:** more of the game's format codes are kept from being read in shown text, and the last letter of some non-Latin texts is no longer cut off.
- **Animation rules** work beside mods that hook the same game code (such as Protean Frenzy Improved).

### Other changes

- The release no longer contains example mods, and the Sprint and Companion downloads are discontinued. The SDK keeps the example plugins (`SDK/examples/*.cpp`).

## 0.6.3 (2026-11-13)

**Works with Unofficial Patch 12.0, and should keep working with future releases**

- BLSE now recognizes the game even after a newer Unofficial Patch edits its DLLs, so a new patch release shouldn't need a BLSE update. If a patch changes something BLSE relies on, only that feature switches off, and `blse.log` says which one and why.
- `blse.log` lists which game files a patch changed and where.
- Tested on the GOG and Steam versions of the game.

**For mod authors**

- New: `blse.build_edited()` (Python) and `build_edited` (plugins) tell you whether a patch edited the game's DLLs, and which ones. The `blse` console command shows it too.

**Fixes**

- Model scaling now checks the game code it calls before using it.

## 0.6.2 (2026-11-13)

- **Steam:** BLSE now recognizes the game when it is started through Steam's own `Vampire.exe`. Before, most features switched themselves off on Steam installs with the Unofficial Patch, even though the game files were the right ones.
- **On-screen text:** a `%s` or `%n` in text shown with `blse.show_text` could crash the game. Text like `50% done` and `100%!` now shows exactly as written.
- **Accented letters on screen:** text saved as UTF-8 (what most editors use) was cut off at the first accented letter. It is now converted to the game's character set; a character the game cannot show appears as `?`.
- **Companions:** a script can now add or remove companions while it is being told about an arrival, without risking a crash.
- **Plugin hooks:** removing a hook never overwrites another mod's patch, and a plugin can no longer hook a spot another mod has already patched.
- **Mod folders:** file names Windows treats specially (`save.`, `NUL`, a name ending in a space) are refused; a file that cannot be fully read is an error instead of being used half-read; linked folders are followed, and the scan stops 64 folders deep.
- **Saves and settings:** clearing an entity's values is undone if the game fails to save them, and a settings file is never written larger than BLSE can read back.
- **Plugin versions:** very large version numbers are compared correctly.

## 0.6.1 (2026-11-12)

- A mod's settings file `<name>.ini` lives in its own folder (`mods/<name>/<name>.ini`) when a mod folder of that name exists; other names stay in `config/`.
- `blse.ini` moves next to `blse.log`; the load order moves to `mods/loadorder.txt`.
- A 0.6 install is moved once at game start (logged); nothing is overwritten.

## 0.6 (2026-11-11)

The first public release.

- **Python mods and native plugins** in mod folders (`Bin/loader/blse/mods/<mod>`), with a load order, versions and requirements.
- **Mod folders** whose game files the game finds as its own, without replacing anything: merge files for the game's data, line-by-line dialogue merges, map patches.
- **Events** for levels, saves and loads, entity outputs, combat, quests, dialogue, Disciplines, items, input and game screens.
- **Changing the game:** damage, Disciplines, dialogue, entity inputs, items, NPC AI, spawning, character creation, camera and sound, console variables.
- **New content:** new items and weapons, conversations and quests, animations added to models, companions, player outfits.
- **Interface:** on-screen text, a HUD overlay with text, boxes, images, shapes and text fields, the game's own screens, windows, button sounds, Direct3D drawing for plugins.
- **Data:** values in saves and on entities, a shared database, settings files, JSON files, translations.
- **Robustness:** crash reports naming the mod, plugin isolation, build identification before any hook.
