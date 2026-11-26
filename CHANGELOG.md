# Changelog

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
