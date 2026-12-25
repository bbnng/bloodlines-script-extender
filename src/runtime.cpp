// BLSE runtime (blse.vtm). Loaded by the Bloodlines "Advanced EXE" loader from Bin/loader/,
// which calls exported loaded_<module>() functions after each game DLL loads. We act on
// loaded_vampire: the game's Python interpreter is initialized by then.
// The loader can restart the engine in-process; it then discards sys.modules and __main__
// and loads vampire.dll again, so loaded_vampire runs once per engine start.
#include "build_profile.h"
#include "console.h"
#include "console_ui.h"
#include "crash_report.h"
#include "damage.h"
#include "dialog.h"
#include "disciplines.h"
#include "dialog_control.h"
#include "dialog_content.h"
#include "entity_events.h"
#include "game_entities.h"
#include "input.h"
#include "saveload.h"
#include "gameplay_events.h"
#include "cvars.h"
#include "items.h"
#include "camera_sound.h"
#include "ini_files.h"
#include "menu_contents.h"
#include "inventory.h"
#include "hud_text.h"
#include "menus.h"
#include "hud_overlay.h"
#include "entity_outputs.h"
#include "game_events.h"
#include "host_info.h"
#include "log.h"
#include "message_bus.h"
#include "plugin_manager.h"
#include "patch_registry.h"
#include "python_module.h"
#include "save_store.h"
#include "script_loader.h"
#include "stats.h"
#include <windows.h>
#include <psapi.h> // PROCESS_MEMORY_COUNTERS_EX (the function is looked up in kernel32: blse_debug)
#include "models.h"
#include "appearance.h"
#include "chargen.h"
#include "entity_data.h"
#include "json_files.h"
#include "python_strings.h"
#include "shared_db.h"
#include "translations.h"
#include "npc_ai.h"
#include "companions.h"
#include "world.h"
#include "mod_files.h"
#include "mod_files_python.h"
#include "animation.h"
#include "animation_python.h"
#include "model_anims.h"
#include "item_classes.h"
#include "item_classes_python.h"
#include "outfits.h"
#include "outfits_python.h"
#include "scene_python.h"
#include "fx.h"
#include "fx_screen.h"
#include "fx_python.h"
#include "scene_view.h"
#include "draw_callbacks.h"
#include "split_link.h"
#include "split_bridge.h"
#include "split_python.h"
#include "menu_sounds.h"
#include "skill_attempts.h"
#include "skill_python.h"
#include "time_scale.h"
#include "game_hud.h"
#include "weapon_select.h"
#include "dialog_hud.h"
#include "subtitle_hud.h"
#include "sign_hud.h"
#include "barter_hud.h"
#include "player_trait.h"
#include "main_menu_press.h"
#include "screen_backdrop.h"
#include "screen_capture.h"
#include "terminal.h"
#include "terminal_python.h"
#include <cstdint>
#include <cstring>
#include <string>
static_assert(sizeof(void*) == 4, "BLSE must be built for 32-bit x86");

namespace {
using namespace blse;

struct State {
    unsigned starts = 0;
    std::wstring root; // <dir of blse.vtm>\blse\  (log + plugins)
    HostInfo info = {runtime_version, nullptr};
    MessageBus bus;
    py::Api python = {};
    bool python_bound = false;
    PythonModule* module = nullptr;
    bool module_installed = false; // per engine start
    GameSaveStore* saves = nullptr; // null without Python
    ConsoleRegistry* console = nullptr;
    bool console_done = false; // per engine start
    PluginManager* plugins = nullptr;
    DWORD main_thread = 0;
    bool hooks_done = false; // per engine start
    // engine.dll and filesystem_stdio.dll as they were at the last engine start (the GOG
    // Vampire.exe loads both again at an engine restart, the Steam one keeps them).
    HMODULE engine_dll = nullptr, filesystem_dll = nullptr;
    DamageRules damage_rules;
    DamageFilters damage_filters;
    DisciplineRules discipline_rules;
    DisciplineFilters discipline_filters;
    DialogControl dialog_control;
};
// Never destroyed: plugins stay loaded until process exit and may call into the bus.
State* state = nullptr;
bool menus_done = false; // per engine start (checked again after a restart: the DLLs may have been reloaded)
bool world_saveload_done = false; // 0.7.2: role 1 installs save/load and player targets once game events are in

void __cdecl plugin_log(const char* message) { if (message) log::write(message); }

std::wstring module_path(HMODULE module) {
    std::wstring buffer(32768, L'\0');
    const DWORD n = GetModuleFileNameW(module, &buffer[0], static_cast<DWORD>(buffer.size()));
    if (!n || n >= buffer.size()) return std::wstring();
    buffer.resize(n);
    return buffer;
}

// Where a settings file lives (0.6.1): blse.ini beside blse.log; a mod's <name>.ini in its folder when
// Bin\loader\blse\mods\<name>\ exists (switched off or not); "" for the settings folder (config\).
std::wstring settings_root;
std::wstring locate_settings(const char* name) {
    if (!_stricmp(name, "blse")) return settings_root;
    if (!_stricmp(name, "mod")) return std::wstring(); // mod.ini is a mod folder's own description
    std::wstring dir = settings_root + L"mods\\";
    for (const char* c = name; *c; ++c) dir.push_back(static_cast<wchar_t>(*c)); // ini names are ASCII
    const DWORD a = GetFileAttributesW(dir.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? dir + L"\\" : std::wstring();
}

std::wstring self_directory() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&self_directory), &self)) return std::wstring();
    std::wstring path = module_path(self);
    const auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);
}

std::string utf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "<unprintable>";
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    s.resize(static_cast<std::size_t>(n - 1));
    return s;
}

// Hashes the four binaries and logs them, so reports from other installs identify the build.
void identify(State& s) {
    struct Item { const char* label; const wchar_t* name; ProfileModule slot; };
    const Item items[] = {{"Vampire.exe", nullptr, module_exe}, {"engine.dll", L"engine.dll", module_engine},
                          {"vampire_python21.dll", L"vampire_python21.dll", module_python}, {"vampire.dll", L"vampire.dll", module_vampire}};
    Sha256 hashes[module_count] = {};
    PeLayout layouts[module_count] = {};
    std::wstring paths[module_count];
    bool complete = true;
    for (const auto& item : items) {
        HMODULE m = GetModuleHandleW(item.name);
        const std::wstring path = m ? module_path(m) : std::wstring();
        paths[item.slot] = path;
        std::vector<std::uint8_t> head;
        if (path.empty() || !sha256_file(path, hashes[item.slot], &head, 4096)) {
            log::writef("  %-21s not loaded or unreadable", item.label);
            complete = false;
            continue;
        }
        read_pe_layout(head.data(), head.size(), layouts[item.slot]);
        log::writef("  %-21s %s  %s", item.label, to_hex(hashes[item.slot]).c_str(), utf8(path).c_str());
    }
    BuildMatch match = complete ? identify_build(hashes, layouts) : BuildMatch();
    // A DLL that a patch edited in place (each Unofficial Patch release does) has the analyzed
    // build's layout; it is accepted while the edit is small, and what changed is logged.
    static std::string edited; // host->build_edited, blse.build_edited()
    edited.clear();
    for (const auto& item : items) {
        if (!match.profile || !match.edited[item.slot]) continue;
        const BlockTable& analyzed = match.profile->blocks[item.slot];
        std::vector<std::uint32_t> blocks;
        if (!block_hashes_file(paths[item.slot], blocks)) {
            log::writef("  %s: has the analyzed build's layout but could not be read again to compare it", item.label);
            match = BuildMatch();
            break;
        }
        const std::vector<std::size_t> changed = changed_blocks(analyzed, blocks);
        if (!small_edit(changed.size(), analyzed.count)) {
            log::writef("  %s: has the analyzed build's layout, but %u of its %u blocks of 4 KB differ: too much for a patch "
                        "that edits it in place, so it is treated as another build", item.label,
                        static_cast<unsigned>(changed.size()), static_cast<unsigned>(analyzed.count));
            match = BuildMatch();
            break;
        }
        log::writef("  %s: the analyzed build, edited in place by a patch (as the Unofficial Patch does): %u of %u blocks of 4 KB "
                    "differ, at %s", item.label, static_cast<unsigned>(changed.size()), static_cast<unsigned>(analyzed.count),
                    describe_blocks(layouts[item.slot], changed, 12).c_str());
        if (!edited.empty()) edited += ",";
        edited += item.name ? utf8(item.name) : item.label;
    }
    s.info.build_profile = match.profile ? match.profile->id : nullptr;
    s.info.build_edited = match.profile ? edited.c_str() : nullptr;
    if (!match.profile) {
        log::write("build profile: unknown (Python API and plugins work; address-dependent features are disabled)");
        return;
    }
    log::writef("build profile: %s%s", match.profile->id, edited.empty() ? "" : " (edited in place, see above)");
    // Features check the first bytes of the functions they hook or call, so a patch that replaced
    // or redirected one turns that feature off (logged). A change deeper inside the game's code is
    // not detected; the ranges above say where the patch changed something.
    if (!edited.empty())
        log::write("  features check the game functions they use before using them; a feature whose function was changed stays off");
}

void bind_python(State& s) {
    HMODULE dll = GetModuleHandleW(L"vampire_python21.dll");
    const char* missing = nullptr;
    if (!dll) { log::write("Python: vampire_python21.dll is not loaded"); return; }
    if (!py::load(dll, s.python, &missing)) { log::writef("Python: required export missing: %s", missing ? missing : "?"); return; }
    const char* version = s.python.GetVersion();
    if (!version || std::strncmp(version, "2.1.", 4) != 0) { log::writef("Python: unsupported version '%.40s'", version ? version : "?"); return; }
    log::writef("Python: %.60s", version);
    s.python_bound = true;
}

// Built-in console command `blse`: status overview.
void builtin_blse(void* user, const CommandArgs&) {
    State& s = *static_cast<State*>(user);
    char line[300];
    const bool edited = s.info.build_edited && *s.info.build_edited;
    sprintf_s(line, "BLSE %s, build %s%s%.60s%s\n", runtime_version, s.info.build_profile ? s.info.build_profile : "unknown",
              edited ? " (edited in place: " : "", edited ? s.info.build_edited : "", edited ? ")" : "");
    s.console->print(line);
    const unsigned crashed = static_cast<unsigned>(s.plugins ? s.plugins->crashed_count() : 0);
    char crashes[64] = "";
    if (crashed) sprintf_s(crashes, " (%u disabled after a crash, see the log)", crashed);
    sprintf_s(line, "  plugins: %u%s, Python: %s, log: %.180s\n", static_cast<unsigned>(s.plugins ? s.plugins->loaded_count() : 0),
              crashes, s.python_bound ? "yes" : "no", utf8(log::path()).c_str());
    s.console->print(line);
    const std::vector<ModOff> off = mods_off();
    if (!mod_list().empty() || !off.empty()) {
        sprintf_s(line, "  mods: %u folder(s), %u game file(s), %u conflict(s) (see the log); a later one wins\n", static_cast<unsigned>(mod_list().size()),
                  static_cast<unsigned>(mod_file_count()), static_cast<unsigned>(mod_conflict_count()));
        s.console->print(line);
        unsigned n = 0;
        for (const auto& m : mod_list()) {
            sprintf_s(line, "    %u. %.80s%s%.40s\n", ++n, m.name.c_str(), m.manifest.version.empty() ? "" : " ", m.manifest.version.c_str());
            s.console->print(line);
        }
        for (const auto& o : off) {
            sprintf_s(line, "    off: %.80s: %.200s\n", o.name.c_str(), o.reason.c_str());
            s.console->print(line);
        }
    }
    PluginManager::for_each_meta([](const PluginMeta& m, bool crashed, void* user) {
        auto* console = static_cast<ConsoleRegistry*>(user);
        char entry[300];
        sprintf_s(entry, "    %.63s %.31s%s%.100s%s\n", m.name.c_str(), m.version.empty() ? "(no version)" : m.version.c_str(),
                  m.author.empty() ? "" : " by ", m.author.c_str(), crashed ? " (disabled after a crash)" : "");
        console->print(entry);
    }, s.console);
    s.console->print("  commands:");
    for (const auto& name : s.console->names()) { s.console->print(" "); s.console->print(name.c_str()); }
    s.console->print("\n");
}

// Built-in console command `blse_debug`: the process's memory and what BLSE holds, in the
// console and the log, to compare across many loads. Read-only; costs nothing until it is run.
void builtin_debug(void* user, const CommandArgs&) {
    State& s = *static_cast<State*>(user);
    char memory[220] = "memory: unknown";
    PROCESS_MEMORY_COUNTERS_EX pm = {};
    pm.cb = sizeof(pm);
    typedef BOOL (WINAPI* MemoryInfoFn)(HANDLE, PROCESS_MEMORY_COUNTERS*, DWORD);
    const auto memory_info = reinterpret_cast<MemoryInfoFn>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32GetProcessMemoryInfo"));
    MEMORYSTATUSEX ms = {};
    ms.dwLength = sizeof(ms);
    DWORD handles = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    if (memory_info && memory_info(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof(pm)) && GlobalMemoryStatusEx(&ms))
        sprintf_s(memory, "memory: private %u MB, working set %u MB, address space %u of %u MB used, handles %lu, GDI %lu, USER %lu",
                  static_cast<unsigned>(pm.PrivateUsage >> 20), static_cast<unsigned>(pm.WorkingSetSize >> 20),
                  static_cast<unsigned>((ms.ullTotalVirtual - ms.ullAvailVirtual) >> 20), static_cast<unsigned>(ms.ullTotalVirtual >> 20),
                  handles, GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS), GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS));
    std::size_t textures = 0, fonts = 0;
    hud_resource_counts(textures, fonts);
    std::size_t windows = 0;
    try { windows = window_names().size(); } catch (...) {}
    char held[400];
    sprintf_s(held, "held: %u subscriptions, %u console commands, %u plugin tasks, %u patches, %u HUD elements, %u HUD textures, %u HUD fonts, "
                    "%u mod windows; Python: %u subscriptions, %u queued messages, %u queued code, %u native functions",
              static_cast<unsigned>(s.bus.size()), static_cast<unsigned>(s.console ? s.console->size() : 0),
              static_cast<unsigned>(s.plugins ? s.plugins->queued_tasks() : 0), static_cast<unsigned>(patch_registry().size()),
              static_cast<unsigned>(hud_overlay().elements().size()), static_cast<unsigned>(textures), static_cast<unsigned>(fonts),
              static_cast<unsigned>(windows), static_cast<unsigned>(s.module ? s.module->python_subscriptions() : 0),
              static_cast<unsigned>(s.module ? s.module->deferred_count() : 0), static_cast<unsigned>(s.module ? s.module->queued_exec_count() : 0),
              static_cast<unsigned>(s.module ? s.module->function_count() : 0));
    // b0.5.49: drawing, menu sounds, model animations.
    std::size_t sounds = 0, models_seen = 0, files_read = 0;
    try { sounds = button_sounds().size(); } catch (...) {}
    model_anims_counts(models_seen, files_read);
    std::size_t scene_count = 0, scene_objects = 0, scene_natives = 0;
    scene_counts(scene_count, scene_objects, scene_natives);
    char held2[400];
    sprintf_s(held2, "held: %u draw callbacks, %u device callbacks, %u button sounds, %u button vtable copies, %u model animations, "
                     "%u models seen, %u model files read, %u scenes, %u scene objects, %u scene renderables",
              static_cast<unsigned>(draw_callback_count()), static_cast<unsigned>(device_callback_count()), static_cast<unsigned>(sounds),
              static_cast<unsigned>(menu_sound_copy_count()), static_cast<unsigned>(model_anim_registrations().size()),
              static_cast<unsigned>(models_seen), static_cast<unsigned>(files_read), static_cast<unsigned>(scene_count),
              static_cast<unsigned>(scene_objects), static_cast<unsigned>(scene_natives));
    // the engine's model table (1024 models; nothing is freed until the engine restarts).
    std::size_t models_added = 0, models_refused = 0;
    int engine_models = -1;
    scene_model_counts(models_added, engine_models, models_refused);
    char known[24] = "unknown";
    if (engine_models >= 0) sprintf_s(known, "%d", engine_models);
    char held3[300];
    sprintf_s(held3, "models: the engine knows %s of %d, BLSE added %u of at most %d (none once the engine knows %d), %u BLSE loads refused",
              known, engine_model_slots, static_cast<unsigned>(models_added), max_scene_new_models, scene_model_table_limit,
              static_cast<unsigned>(models_refused));
    for (const char* line : {static_cast<const char*>(memory), static_cast<const char*>(held), static_cast<const char*>(held2),
                             static_cast<const char*>(held3)}) {
        log::writef("blse_debug: %s", line);
        s.console->print(line);
        s.console->print("\n");
    }
}

// Built-in console command `anim_models [text]`: animation files added to models at load.
void builtin_anim_models(void*, const CommandArgs& a) {
    model_anims_console([](const char* text) { if (state && state->console) state->console->print(text); }, a.args);
}

// Built-in console command `file_trace <text>`: logs every file the game looks up whose path
// contains the text (mod folders: why a file is not used); `file_trace` alone stops.
void builtin_file_trace(void*, const CommandArgs& a) {
    mod_files_trace(a.args, [](const char* text) { if (state && state->console) state->console->print(text); });
}

// Built-in console command `item_classes`: new item classes from mods (docs/python/mod-folders.md).
void builtin_item_classes(void*, const CommandArgs&) {
    item_classes_console([](const char* text) { if (state && state->console) state->console->print(text); });
}

// Built-in console command `blse_screenshot [name]` (0.8): the next finished frame as a PNG.
void builtin_screenshot(void*, const CommandArgs& a) {
    if (split_refuse_window_feature("blse_screenshot", "this is the world process of the split; the window lives in the game window's process")) {
        if (state && state->console) state->console->print("screenshot: unavailable in the world process\n");
        return;
    }
    const bool ok = request_screenshot(a.argc > 1 ? a.argv[1] : nullptr);
    if (state && state->console) state->console->print(ok ? "screenshot: the next frame is saved in blse\\screenshots\n" : "screenshot: unavailable\n");
}

// Built-in console command `outfits`: registered player outfits and the worn one.
void builtin_outfits(void*, const CommandArgs&) {
    outfits_console([](const char* text) { if (state && state->console) state->console->print(text); });
}

// Native work at every safe point, before queued Python messages are delivered.
bool entity_events_ready = false;
void frame_work() {
    split_link_poll(); // Memory Expansion's process split: messages from the game process
    if (entity_events_ready) flush_spawned_entities();
    input_tick(true);
    saveload_tick();
    gameplay_tick();
    npc_ai_tick();
    animation_tick(); // b0.5.49: animation events' hooks on first use, 'still' plays
    companions_tick(); // companions: arrivals and their data, before kept looks are applied again
    camera_tick();
    hud_text_tick();   // text shown while the level loaded
    fx_tick();         // particle effects: lives, made again at level starts; screen overlays
    models_tick();
    appearance_tick(); // b0.5.47: held flex values, kept looks
    outfits_tick();    // the player's outfit, after loads and level changes
    chargen_tick();    // b0.5.47: the character creation's finish
    entity_data_tick(); // b0.5.40: a new level's stored values are matched to its entities
    item_tick(state ? &state->bus : nullptr);
    if (state && state->plugins) state->plugins->run_tasks();
    scenes_world_tick(); // 0.8: mirror player/entity world-light positions for bridged 3D scenes
    terminal_world_tick();
    split_bridge_sync_interest(); // 0.7.2: send world event interest when bus subscriptions changed
}
void flush_python();
// Memory Expansion's process split, game process: while the game shows a level of the world process,
// its painted frames are this process's game frames (its own vampire.dll runs no world, so it never
// calls GameFrame): plugin tasks, Python messages and blse.game_frame, as single player has them.
void split_game_frame() {
    input_tick(true);
    camera_tick(); // 0.7.2: third-person restore in the window process
    fx_tick(); // 0.7.2: client emitters and screen overlays in the window process
    item_tick(nullptr); // 0.7.2: apply item changes to client records parsed later
    dialog_hud_tick();  // 0.8: mirrored dialogue box state when watched by world
    weapon_select_tick(); // 0.8: mirrored weapon selection / discipline when watched by world
    flush_python();
    if (state && state->plugins) state->plugins->run_tasks();
    if (state && state->bus.subscriber_count(BLSE_MSG_GAME_FRAME)) {
        const char flag = '1';
        try { state->bus.publish(BLSE_MSG_GAME_FRAME, &flag, 1); } catch (...) {}
    }
}
void paint_tick() {
    split_link_poll(); // Memory Expansion's process split: messages from the world process
    split_client_level_tick();
    input_tick(false);
    scenes_tick(); // removed scenes' engine objects are freed on this (the main) thread
    game_hud_tick(); // parts that switch themselves on are hidden again while a mod hides the HUD
    menu_tick();
    waiting_sounds_tick(); // sounds asked for while the level loaded
    music_tick(); // 0.8: music that goes on over the paused game
    terminal_tick();
    console_ui_tick();
    try { screen_backdrop_tick(); } catch (...) {} // 0.8: hooks the menu / loading paints once they were open
    main_menu_press_tick(GetTickCount()); // mods' presses of the main menu's buttons, until the game acts on them
    cvar_tick(state ? &state->bus : nullptr);
    if (split_client_level_shown()) split_game_frame();
    else {
        if (split_role() == split_screen) screen_overlays_tick();
        if (!level_running() && state && state->plugins) state->plugins->run_tasks(); // no game frames then
    }
    if (state && (state->bus.subscriber_count(BLSE_MSG_UI_FRAME) || split_wanted(BLSE_MSG_UI_FRAME))) { // 0.8: every painted frame (menus and loading screens have no game frames)
        const char flag = level_running() ? '1' : '0';
        try { state->bus.publish(BLSE_MSG_UI_FRAME, &flag, 1); } catch (...) {}
    }
    if (state && state->module && state->module_installed) state->module->flush_output(); // what scripts printed
}

// Safe point (end of server frame, before level events): deliver queued Python messages.
void flush_python() {
    if (state && state->module && state->module_installed) {
        state->module->flush_deferred();
        state->module->flush_output(); // what scripts printed (the split's world process paints nothing)
    }
}

// Python scripts from <root>\scripts (the old loose folder, still read but not created; new mods
// use mod folders), then <mod>\blse\scripts; after plugins (so they can talk to them), before post_load.
void run_python_scripts(State& s) {
    MirroredScope mirrored;
    reload_translations(); // edited translation files and blse.ini are read again with the scripts
    if (!s.module_installed) return;
    if (s.module) s.module->capture_error_output(); // tracebacks also go to blse.log (b0.5.40; always, b0.5.43)
    const std::wstring dir = s.root + L"scripts";
    install_mod_files_python(s.python, plugin_log); // mod folders: blse functions, sys.path
    install_animation_python(s.python, plugin_log); // b0.5.49: blse.play_animation and friends
    install_item_classes_python(s.python, plugin_log); // new item classes: blse.add_item_class
    install_outfits_python(s.python, plugin_log); // blse.add_outfit, blse.wear_outfit
    install_scene_python(s.python, plugin_log);   // blse.scene_* (3D models in the HUD overlay)
    install_fx_python(s.python, plugin_log);      // blse.fx_*, blse.screen_effect (particle effects, screen overlays)
    install_skill_python(s.python, plugin_log);   // 0.7: blse.take_skill_attempts, skill_info, skill_result (lockpicking)
    install_time_scale_python(s.python, plugin_log); // 0.7: blse.time_scale (game speed shared by mods)
    install_game_hud_python(s.python, plugin_log);   // 0.7: blse.hide_game_hud (shared by mods)
    install_split_python(s.python, plugin_log);      // 0.7.1: blse.split_role, split_linked, split_send (Memory Expansion's process split)
    install_terminal_python(s.python, plugin_log);   // 0.8: blse.terminal_* (in-game computer terminals)
    const ScriptSplitPolicy loose_policy = split_role() == split_screen ? ScriptSplitPolicy::split_aware_only : ScriptSplitPolicy::run_all;
    const ScriptRun r = run_scripts(s.python, dir, plugin_log, loose_policy);
    if (r.run || r.failed || r.skipped)
        log::writef("%u script(s) run, %u failed, %u skipped", r.run, r.failed, r.skipped);
    run_mod_scripts(s.python, plugin_log); // <mod>/blse/scripts, in load order
}

// Binds the engine console once per engine start (engine.dll may have been reloaded).
void attach_console(State& s, bool final) {
    if (s.console_done || !s.console) return;
    const char* reason = "";
    EngineConsole* engine = EngineConsole::bind(GetModuleHandleW(L"engine.dll"), &reason); // never freed: tiny, once per start
    if (!init_cvars(GetModuleHandleW(L"engine.dll")) && (engine || final)) log::write("console variables unavailable (VEngineCvar001 not found)");
    init_time_scale(s.bus, s.main_thread, plugin_log); // 0.7: a new engine starts at normal speed
    init_weapon_select(plugin_log);                    // 0.8: the weapon selection list, the selected Discipline
    init_dialog_hud(plugin_log);                       // 0.8: the game's dialogue box
    init_subtitle_hud(plugin_log);                     // 0.8: ambient NPC subtitles (CHudChatLine)
    init_sign_hud(plugin_log);                         // 0.8: tutorial popups (CSignUI) & quest InfoBar notices
    init_player_trait(plugin_log);                    // 0.8.3: trait limits and prices as the character sheet has them
    init_barter_hud(plugin_log);                       // 0.8: shop barter state, actions & VBarterUI suppression
    init_terminal(plugin_log);                         // 0.8: in-game computer terminals
    init_main_menu_press(plugin_log);
    init_screen_backdrop(plugin_log);                  // 0.8: main menu / loading screen backdrops
    init_game_hud(s.bus, s.main_thread, plugin_log);   // 0.7: hiding the game's HUD, shared by mods
    if (engine || final) {
        const bool sounds = init_sound(GetModuleHandleW(L"engine.dll"));
        log::write(!sounds ? "sounds unavailable (IEngineSoundClient003 differs or is missing)"
                   : ui_sound_uses_ambient() ? "sounds: available (UI sounds as the main menu plays them)"
                                             : "sounds: available (UI sounds through play_sound's way: EmitAmbientSound differs)");
    }
    if (engine) {
        s.console_done = true;
        s.console->attach(engine);
        set_chargen_console(engine); // b0.5.47: the arguments of the character commands
        log::writef("console: ready (%u command(s))", static_cast<unsigned>(s.console->size()));
    } else if (final) {
        s.console_done = true;
        log::writef("console unavailable: %s", reason);
    }
}

// The loader calls loaded_vampire before vampire.dll's DllMain has run (it loads game DLLs with
// DONT_RESOLVE_DLL_REFERENCES and initializes them itself afterwards), so the interface registry
// is still empty then. Later loader callbacks retry; `final` reports a failure.
void hook_game_events(State& s, bool final) {
    if (s.hooks_done) return;
    const GameEventsResult r = install_game_events(GetModuleHandleW(L"vampire.dll"), s.bus, s.main_thread, plugin_log);
    if (r.installed) { s.hooks_done = true; log::writef("game events: %s", r.reason); }
    if (r.installed) {
        const char* why = install_level_change_event(GetModuleHandleW(L"engine.dll"));
        if (why) log::writef("level change event unavailable: %s", why);
        else log::write("level change event: installed");
    } else if (final) { s.hooks_done = true; log::writef("game events unavailable: %s", r.reason); }
    if (r.installed) {
        // Build-specific: only on a recognized profile. Needs the game events: their server-frame
        // hook is the safe point at which queued output messages reach Python.
        const EntityOutputsResult o = install_entity_outputs(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.main_thread, plugin_log);
        log::writef(o.installed ? "entity outputs: %s" : "entity outputs unavailable: %s", o.reason);
        const GameplayResult gp = install_gameplay_events(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.main_thread, plugin_log);
        log::writef(gp.installed ? "gameplay events: %s" : "gameplay events unavailable: %s", gp.reason);
        const SkillAttemptsResult sk = install_skill_attempts(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.main_thread, plugin_log);
        log::writef(sk.installed ? "skill attempts: %s" : "skill attempts unavailable: %s", sk.reason);
        const ChargenResult cg = install_chargen_server(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.main_thread);
        log::writef(cg.installed ? "character creation (server): %s" : "character creation events unavailable (server): %s", cg.reason);
        const NpcAiResult ai = install_npc_ai(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.main_thread, plugin_log);
        log::writef(ai.installed ? "npc ai: %s" : "npc ai unavailable: %s", ai.reason);
        const CompanionsResult cm = init_companions(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.main_thread, plugin_log);
        log::writef(cm.installed ? "companions: %s" : "companions unavailable: %s", cm.reason);
        const DamageResult d = install_damage(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.damage_rules,
                                              s.damage_filters, s.main_thread, plugin_log);
        log::writef(d.installed ? "damage: %s" : "damage unavailable: %s", d.reason);
        const StatsResult st = install_stats(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.main_thread, plugin_log);
        log::writef(st.installed ? "stats: %s" : "stats unavailable: %s", st.reason);
        if (st.installed) set_discipline_control(&s.discipline_rules, &s.discipline_filters);
        init_game_entities(GetModuleHandleW(L"vampire.dll"), s.info.build_profile);
        // Save integrity (always on since b0.5.49, part of the save system): saved script globals with
        // lines longer than 127 characters no longer break loads and level changes.
        if (s.saves)
            log::write(install_pickle_line_fix(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.python)
                           ? "saves: long saved lines read whole (the game's 127-character limit is lifted)"
                           : "saves: long saved lines cannot be fixed on this build (BLSE stores long values in pieces)");
        // b0.5.44: a failed piece of the game's own Python run as a string is logged with its code.
        {
            // b0.5.49: the [Fixes] section (written by b0.5.41-b0.5.48) is removed: game fixes belong to a
            // separate fixes mod, not to BLSE.
            ini_set("blse", "Fixes", "long_saved_lines", nullptr);
            ini_set("blse", "Fixes", "quiet_ccmd_calls", nullptr);
            ini_set("blse", "Fixes", "quiet_cubemap_call", nullptr);
            ini_remove_empty_section("blse", "Fixes");
            const bool watched = install_string_error_notes(GetModuleHandleW(L"vampire.dll"), s.python, plugin_log);
            log::write(watched ? "python: failed game code run as strings is logged" : "python: game code run as strings cannot be watched (imports differ)");
        }
        log::write(init_entity_actions(GetModuleHandleW(L"vampire.dll"), s.info.build_profile) ? "entities: velocity and pushes available"
                                                                                             : "entities: velocity and pushes unavailable for this build");
        if (const char* why = install_late_names(GetModuleHandleW(L"engine.dll")))
            log::writef("world: an entity with a model the map has not loaded may stay invisible: %s", why);
        if (const char* why = init_world(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.main_thread))
            log::writef("world: spawning, teleporting and inventories unavailable: %s", why);
        else log::write("world: spawning, teleporting and inventories available");
        log::write(init_models(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.main_thread)
                       ? "models: bones and scale available" : "models: bones and scale unavailable for this build");
        log::write(init_appearance(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.main_thread)
                       ? "appearance: bones, flexes, skins and colour available" : "appearance: unavailable for this build");
        const AnimationResult an = init_animation(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.main_thread, plugin_log);
        log::writef(an.installed ? "animation: %s" : "animation unavailable: %s", an.reason);
        log::write(init_model_anims(GetModuleHandleW(L"engine.dll"), s.info.build_profile, s.main_thread, plugin_log)
                       ? "model animations: available (hook installed when a mod adds animations)"
                       : "model animations: unavailable for this build (engine's Mod_LoadStudioModel differs)");
        log::write(init_items(GetModuleHandleW(L"vampire.dll"), s.info.build_profile) ? "items: item information available" : "items: item information unavailable for this build");
        log::write(init_item_classes(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.main_thread, plugin_log)
                       ? "item classes: available (hooks installed when a mod adds an item class)"
                       : "item classes: unavailable for this build (vampire's CreateEntityByName differs)");
        log::write(init_outfits(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.main_thread, plugin_log)
                       ? "outfits: available (hook installed when a mod first puts an outfit on the player)"
                       : "outfits: unavailable for this build (vampire's player model code differs)");
        const InventoryResult inv = install_inventory(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.main_thread, plugin_log);
        log::writef(inv.installed ? "inventory: %s" : "inventory unavailable: %s", inv.reason);
        if (inv.installed) {
            if (s.module) s.module->set_inventory_source(inventory_of);
            s.plugins->set_inventory_source(inventory_of);
        }
        const EntityEventsResult ee = install_entity_events(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.main_thread, plugin_log);
        log::writef(ee.installed ? "entity events: %s" : "entity events unavailable: %s", ee.reason);
        entity_events_ready = ee.installed;
        set_frame_work_callback(frame_work);
        if (init_hud_text(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.main_thread)) {
            if (s.module) s.module->set_text_sink(show_text);
            s.plugins->set_text_sink(show_text);
            log::write("on-screen text: available");
        } else log::write("on-screen text unavailable: not available for this game build");
        const DialogResult dl = install_dialog(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.bus, s.dialog_control, s.main_thread, plugin_log);
        log::writef(dl.installed ? "dialog: %s" : "dialog unavailable: %s", dl.reason);
        const DialogContentResult dc = install_dialog_content(GetModuleHandleW(L"vampire.dll"), s.info.build_profile, s.main_thread, plugin_log);
        log::writef(dc.installed ? "dialogue content: %s" : "dialogue content unavailable: %s", dc.reason);
    }
}

// b0.5.47: a character creation still open when the level ends is cancelled (or finished after Accept).
void on_level_shutdown(const char*, const void*, std::size_t, void*) {
    chargen_level_shutdown();
    hud_text_level_shutdown();
    sound_level_shutdown();
    inventory_level_shutdown();
    item_classes_level_shutdown(); // 0.7.2: drop window's remote item class map
    terminal_level_shutdown();
    dialog_hud_level_shutdown();
    weapon_select_level_shutdown();
    if (split_role() == split_world) reset_cursor_mode();
}

void on_entity_removed(const char*, const void* payload, std::size_t size, void*) {
    const std::string data(static_cast<const char*>(payload), size);
    const std::size_t a = data.find('\0');
    const std::size_t b = a == std::string::npos ? std::string::npos : data.find('\0', a + 1);
    if (b == std::string::npos) return;
    const std::uint32_t handle = static_cast<std::uint32_t>(std::strtoul(data.c_str() + b + 1, nullptr, 10));
    const std::string cls = data.substr(0, a);
    entity_data_entity_removed(handle, cls.c_str(), data.substr(a + 1, b - a - 1).c_str());
    inventory_entity_removed(handle);
    models_entity_removed(handle);     // b0.5.47: kept scales and looks end with their entity,
    appearance_entity_removed(handle); // not when a load replaces the level
    item_classes_entity_removed(handle, cls.c_str()); // 0.7.2: notify window of removed new-class item
}

// blse.new_game: a level start that is not a load, in a game state without BLSE's session marker
// (fresh script globals: a new game). A loaded save gets the marker at game_loaded, so saves from
// before b0.5.25 do not look new at their next level transition.
void on_level_init(const char*, const void* payload, std::size_t size, void* user) {
    State& s = *static_cast<State*>(user);
    camera_level_changed(); // a camera a mod placed in the last level does not carry over
    sound_level_started();
    if (split_role() == split_screen) input_bridge_sync_bindings(); // 0.8: refresh mirrored bindings after Options changes
    models_level_changed(); // scaled eye heights, boxes and hit boxes end with the level
    appearance_level_changed(); // bone modifiers and flex holds end with the level (kept ones come back)
    outfits_level_changed();    // the outfit slot is read from the save again
    inventory_level_init();     // 0.8: migrate vanilla saves & recover >224 expanded slots after load
    entity_data_level_changed(); // values on entities are looked up again for the new level
    const std::string data(static_cast<const char*>(payload), size);
    std::string fields[4];
    std::size_t at = 0;
    for (int i = 0; i < 4; ++i) {
        const std::size_t end = data.find('\0', at);
        fields[i] = data.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (end == std::string::npos) break;
        at = end + 1;
    }
    saveload_level_init(fields[3] == "1");
    chargen_level_init(fields[3] == "1", !fields[1].empty() || !fields[2].empty()); // no creation in a loaded game
    if (split_client_level()) return; // 0.7.2: skip only when showing the world's level; fallback role 2 still detects new games
    if (!s.saves || fields[3] == "1") return; // restored from a save: game_loaded marks it
    std::string marker;
    if (s.saves->get_reserved(session_key, marker)) return;
    if (!s.saves->set_reserved(session_key, "1", 1)) return; // script globals not ready: cannot tell
    log::writef("new game detected (%s)", fields[0].c_str());
    s.bus.publish(BLSE_MSG_NEW_GAME, fields[0].data(), fields[0].size());
}

void on_game_loaded(const char*, const void*, std::size_t, void* user) {
    State& s = *static_cast<State*>(user);
    inventory_level_init();
    std::string marker;
    if (s.saves && !s.saves->get_reserved(session_key, marker)) s.saves->set_reserved(session_key, "1", 1);
}

void first_start(State& s) {
    s.main_thread = GetCurrentThreadId();
    animation_set_main_thread(s.main_thread); // rules made by plugins and scripts before init_animation
    s.root = self_directory() + L"blse\\";
    set_ini_folder(s.root + L"config\\"); // settings files without a mod folder of their name (b0.5.37)
    settings_root = s.root;
    set_ini_locator(locate_settings); // 0.6.1: blse.ini beside blse.log, a mod's settings in its folder
    set_translations_folder(s.root + L"translations\\"); // mods' translated strings (b0.5.38)
    set_json_folder(s.root + L"data\\");                  // mods' JSON files (b0.5.40)
    set_entity_data_thread(s.main_thread);
    init_scenes(plugin_log, s.main_thread); // 3D scenes (checked when first used)
    CreateDirectoryW(s.root.c_str(), nullptr);
    // Memory Expansion's process split: the world's process (no window) has its own log
    log::open(s.root + (split_role() == split_world ? L"blse_server.log" : L"blse.log"));
    log::writef("BLSE %s starting (process %lu)", runtime_version, GetCurrentProcessId());
    split_link_start(s.bus, s.main_thread, plugin_log);
    init_hud_overlay_split();
    init_scenes_split();
    init_input_split();
    init_menus_split();
    init_menu_contents_split();
    init_menu_sounds_split();
    init_screen_backdrop_split();
    init_dialog_hud_split();
    init_weapon_select_split();
    init_inventory_split();
    init_terminal(plugin_log);
    identify(s);
    s.engine_dll = GetModuleHandleW(L"engine.dll");
    s.filesystem_dll = GetModuleHandleW(L"filesystem_stdio.dll");
    mod_files_start(s.root); // normally already done at loaded_filesystem_stdio
    mod_files_report(plugin_log);
    for (const auto& line : ini_move_old_files()) log::write(line.c_str()); // a 0.6 install's config\*.ini
    mod_files_mount_search_paths();
    model_anims_read_mod_files(plugin_log); // mods' blse/animations.txt, before plugins and scripts register theirs
    item_classes_read_mod_files(plugin_log); // new item classes: mods' blse/items.txt
    outfits_read_mod_files(plugin_log);      // mods' blse/outfits.txt
    const char* crash_reason = "";
    if (install_crash_report({runtime_version, s.info.build_profile, s.main_thread}, &crash_reason))
        log::write("crash report: BLSE section added to the game's crash log");
    else log::writef("crash report unavailable: %s", crash_reason);
    if (install_thread_crash_log({runtime_version, s.info.build_profile, s.main_thread}, s.root, &crash_reason))
        log::write("crash log: crashes the game does not report are written to blse\\crash-*.log");
    else log::writef("crash log unavailable: %s", crash_reason);
    bind_python(s);
    s.console = new ConsoleRegistry(s.main_thread, plugin_log);
    split_bridge_set_console(s.console); // 0.7.2: forwarded commands and [world] prints
    s.console->add(0, "blse", "Shows BLSE status, loaded plugins and mod console commands.", builtin_blse, &s);
    s.console->add(0, "blse_debug", "Logs the game's memory and what BLSE holds (to compare across loads).", builtin_debug, &s);
    s.console->add(0, "anim_models", "Lists animation files mods add to models, and the models changed so far (text: only those containing it).",
                   builtin_anim_models, &s);
    s.console->add(0, "file_trace", "Logs every file the game looks up whose path contains the text (file_trace sound/character); file_trace alone stops.",
                   builtin_file_trace, &s);
    s.console->add(0, "item_classes", "Lists the new item classes mods added (blse/items.txt, blse.add_item_class, plugins) and their templates.",
                   builtin_item_classes, &s);
    init_screen_capture(s.root, plugin_log);
    s.console->add(0, "blse_screenshot", "Saves the next frame as blse\\screenshots\\<name>.png (a time stamp without a name).",
                   builtin_screenshot, &s);
    s.console->add(0, "outfits", "Lists the player outfits mods registered (blse/outfits.txt, blse.add_outfit, plugins), the worn one and the player's model.",
                   builtin_outfits, &s);
    set_outfits_bus(&s.bus); // blse.outfit_changed
    init_console_ui(s.bus, s.main_thread, s.console, plugin_log); // 0.8: console overhaul capture/exec bridge
    if (s.python_bound) {
        s.module = new PythonModule(s.python, s.bus, s.info, plugin_log, s.console);
        if (entity_layout_for(s.info.build_profile)) {
            s.module->set_damage_rules(&s.damage_rules);
            s.module->set_discipline_rules(&s.discipline_rules);
            s.module->set_dialog_control(&s.dialog_control);
        }
        s.module_installed = s.module->install();
        if (s.module_installed) log::write("Python: 'blse' module installed");
        s.saves = new GameSaveStore(s.python);
        set_models_store(s.saves); // kept model scales (b0.5.39)
        set_appearance_store(s.saves); // kept looks (b0.5.47)
        set_outfits_store(s.saves);    // the worn outfit
        set_entity_data_store(s.saves); // values on entities (b0.5.40)
        set_companions_store(s.saves); // companions
        set_shared_db_store(s.saves, s.main_thread); // the shared database (b0.5.42)
    }
    set_safe_point_callback(flush_python);
    set_game_loaded_callback(saveload_game_loaded); // blse.after_load once blse.game_loaded reached everyone
    // Before plugins and scripts subscribe, so blse.new_game reaches them before level_init.
    if (!s.bus.subscribe(internal_owner, BLSE_MSG_LEVEL_INIT, on_level_init, &s) ||
        !s.bus.subscribe(internal_owner, BLSE_MSG_GAME_LOADED, on_game_loaded, &s))
        log::write("internal error: new-game detection unavailable");
    // A removed entity loses its stored values (b0.5.40). Payload: classname, name, handle.
    // animation's level clean-up (mods' plays, one entity's rules) before plugins' and
    // scripts' level_init handlers, which may play animations and make entity rules again.
    animation_subscribe_level(s.bus);
    init_fx(s.bus, s.main_thread, plugin_log); // particle effects: level, load and save events
    if (!s.bus.subscribe(internal_owner, BLSE_MSG_ENTITY_REMOVED, on_entity_removed, nullptr))
        log::write("internal error: values on removed entities are not cleaned up");
    if (!s.bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, on_level_shutdown, nullptr))
        log::write("internal error: character creation does not see the level end");
    s.plugins = new PluginManager(s.bus, plugin_log, s.info, s.saves, s.console, s.module);
    s.plugins->set_hud(&hud_overlay()); // used only once the overlay is installed (drawing needs it)
    if (s.module) s.module->set_hud(&hud_overlay());
    if (entity_layout_for(s.info.build_profile)) {
        s.plugins->set_damage_filters(&s.damage_filters);
        s.plugins->set_discipline_filters(&s.discipline_filters);
        s.plugins->set_dialog_control(&s.dialog_control);
    }
    if (s.module_installed) s.module->capture_error_output(); // a plugin may run Python that prints while it loads
    // The old loose plugins folder (still read, not created) and every loaded mod's blse\plugins.
    std::vector<PluginManager::PluginFolder> plugin_folders = {{s.root + L"plugins", std::string()}};
    for (const auto& d : mod_plugin_dirs()) plugin_folders.push_back({d.first, d.second});
    s.plugins->load_directories(plugin_folders);
    log::writef("%u plugin(s) loaded", static_cast<unsigned>(s.plugins->loaded_count()));
    if (split_role() != split_none && s.plugins->loaded_count() > 0)
        log::writef("split link: %u native DLL plugin(s) loaded in the %s process (native plugins run in both processes and use split_role/split_send for split mode)",
                    static_cast<unsigned>(s.plugins->loaded_count()), split_role() == split_world ? "world" : "game window");
    run_python_scripts(s);
    s.bus.publish(BLSE_MSG_POST_LOAD, nullptr, 0);
    log::write("startup complete");
}

// Where the game's DLLs are loaded (or "-" if not loaded): shows which ones an engine restart reloads.
void log_modules(const char* when) {
    const wchar_t* const names[] = {L"engine.dll", L"vampire.dll", L"client.dll", L"vgui2.dll", L"GameUI.dll", L"filesystem_stdio.dll",
                                    L"vguimatsurface.dll", L"vphysics.dll", L"vampire_python21.dll"};
    std::string line = "modules ";
    line += when;
    line += ":";
    for (const wchar_t* n : names) {
        char item[96];
        sprintf_s(item, " %ls=%p", n, static_cast<void*>(GetModuleHandleW(n)));
        line += item;
    }
    log::write(line.c_str());
}

void restart(State& s) {
    const std::uint32_t number = s.starts - 1;
    log::writef("engine restart #%u", number);
    log_modules("at the restart");
    // the GOG Vampire.exe loads engine.dll and
    // filesystem_stdio.dll again at an engine restart (often at another address, sometimes at the
    // same one); the Steam one keeps them. A reload at the same address is seen by BLSE's patches in
    // the DLL having their original bytes back, so this looks before forget_unloaded drops them.
    const HMODULE engine_now = GetModuleHandleW(L"engine.dll"), filesystem_now = GetModuleHandleW(L"filesystem_stdio.dll");
    const bool engine_again = patch_registry().module_loaded_again(reinterpret_cast<std::uintptr_t>(s.engine_dll),
                                                                   reinterpret_cast<std::uintptr_t>(engine_now));
    // The mod folders hook a reloaded file system again (if loaded_filesystem_stdio did not already),
    // before the search paths below and before scripts provide files.
    mod_files_filesystem_reloaded();
    const bool filesystem_again = mod_files_reload_seen() ||
                                  patch_registry().module_loaded_again(reinterpret_cast<std::uintptr_t>(s.filesystem_dll),
                                                                       reinterpret_cast<std::uintptr_t>(filesystem_now));
    if (filesystem_again)
        log::writef("engine restart: filesystem_stdio.dll loaded again (%p -> %p)", static_cast<void*>(s.filesystem_dll), static_cast<void*>(filesystem_now));
    if (engine_again)
        log::writef("engine restart: engine.dll loaded again (%p -> %p): key input waits for the new copy (loaded_client), console variables "
                    "bound to it now, sounds once the engine console is bound", static_cast<void*>(s.engine_dll), static_cast<void*>(engine_now));
    s.engine_dll = engine_now;
    s.filesystem_dll = filesystem_now;
    if (const std::size_t gone = patch_registry().forget_unloaded())
        log::writef("patches: %u record(s) of unloaded modules forgotten", static_cast<unsigned>(gone));
    // Scripts and plugins below must not reach the old engine.dll. Key input is hooked
    // again at loaded_client. Console variables: the engine ran Cvar_Init before it loads vampire.dll
    // (Host_Init, engine.dll 0x2008ec20), so the new copy's ICvar works now. Sounds: S_Init runs only
    // after vampire.dll is loaded, so they stay off until attach_console binds them again.
    input_engine_restart(engine_again);
    cvars_engine_restart();
    if (engine_again) {
        if (!init_cvars(engine_now)) log::write("console variables unavailable until the engine console is bound");
        init_sound(nullptr);
    }
    items_engine_restart(); // before the Python cleanup below resets Python's item changes
    inventory_engine_restart(); // vampire.dll is new: its inventory patches are made again with its hooks
    if (s.module) {
        s.module_installed = s.module->reinstall_after_restart();
        log::write(s.module_installed ? "Python: 'blse' module reinstalled" : "Python: 'blse' module not reinstalled");
    }
    mod_files_mount_search_paths(); // the launcher set the search paths again
    s.hooks_done = false; // vampire.dll was reloaded; hook its new vtable from the later callbacks
    animation_engine_restart(); // animation rules from the scripts below are kept until init_animation sees the new vampire.dll
    entity_events_ready = false; // set again if entity events install on the new vampire.dll
    world_saveload_done = false;
    menus_done = false;   // menu events and the HUD overlay are checked again at the final callback
    reset_menu_state();
    game_hud_engine_restart();
    subtitle_hud_engine_restart();
    sign_hud_engine_restart();
    barter_hud_engine_restart();
    player_trait_engine_restart();
    terminal_engine_restart();
    dialog_hud_engine_restart();
    weapon_select_engine_restart();
    screen_backdrop_engine_restart();
    main_menu_press_engine_restart();
    split_bridge_engine_restart();
    console_ui_engine_restart();
    screen_capture_reset();
    draw_callbacks_engine_restart(); // device loss watched again (MaterialSystem.dll may be new)
    scenes_engine_restart();         // scene definitions stay; their engine objects are made again
    fx_engine_restart();             // particle effects: client.dll is new; Python's effects end (scripts make them again)
    // The old engine console may be gone; commands added until it is bound again (e.g. by scripts
    // that run below) are kept and registered on attach.
    if (s.console) s.console->attach(nullptr);
    s.console_done = false;
    run_python_scripts(s); // the game discarded all Python state, including the scripts' modules
    s.bus.publish(BLSE_MSG_ENGINE_RESTART, &number, sizeof(number));
}
}

extern "C" __declspec(dllexport) void __cdecl loaded_vampire() {
    try {
        if (!state) state = new State();
        ++state->starts;
        if (state->starts == 1) first_start(*state);
        else restart(*state);
    } catch (const std::exception& e) {
        log::writef("internal error: %s", e.what());
    } catch (...) {
        log::write("internal error: unknown C++ exception");
    }
}

namespace {
void install_menus(State& s) {
    if (menus_done) return;
    menus_done = true;
    const MenuEventsResult m = install_menu_events(s.bus, s.main_thread, plugin_log);
    log::writef(m.installed ? "menu events: %s" : "menu events unavailable: %s", m.reason);
    if (s.info.build_profile) {
        if (const char* why = install_client_shutdown_hook(GetModuleHandleW(L"client.dll")))
            log::writef("menus: mods' windows are not removed before an engine restart (%s)", why);
    }
    const char* reason = "";
    reassert_thread_crash_log();
    if (install_hud_overlay(s.main_thread, &reason, plugin_log, paint_tick)) log::write("HUD overlay: installed");
    else log::writef("HUD overlay unavailable: %s", reason);
    const InputResult in = install_input(s.info.build_profile, s.bus, s.main_thread, plugin_log);
    log::writef(in.installed ? "input: %s" : "input unavailable: %s", in.reason);
    const SaveLoadResult sl = install_saveload(s.info.build_profile, s.bus, s.main_thread, plugin_log);
    log::writef(sl.installed ? "save/load: %s" : "save/load unavailable: %s", sl.reason);
}

void world_paused_work() {
    split_link_poll();
    terminal_world_tick();
    split_bridge_sync_interest();
}

void later_callback(bool final) {
    try {
        if (state && GetCurrentThreadId() == state->main_thread) {
            hook_game_events(*state, final);
            attach_console(*state, final);
            attach_console_ui(GetModuleHandleW(L"engine.dll"), GetModuleHandleW(L"GameUI.dll"));
            // 0.7.2: in the world process of a split, loaded_client never arrives, so install
            // save/load hooks and player targets here once game events are installed.
            if (!final && split_role() == split_world && state->hooks_done && !world_saveload_done) {
                world_saveload_done = true;
                const SaveLoadResult sl = install_saveload(state->info.build_profile, state->bus, state->main_thread, plugin_log);
                log::writef(sl.installed ? "save/load: %s" : "save/load unavailable: %s", sl.reason);
                // 0.7.2: the window's messages (main menu, Character Creation, typed commands) also while the world is paused or idle
                const char* why = install_world_paused_frames(GetModuleHandleW(L"engine.dll"), world_paused_work);
                if (why) log::writef("split link: messages wait while the world is paused: %s", why);
                else log::write("split link: messages from the game process also while the world is paused");
            }
            if (final) {
                log_modules("ready");
                if (!init_camera(GetModuleHandleW(L"client.dll"))) log::write("camera unavailable: client.dll is not loaded");
                const char* why = "";
                if (!install_model_scale_drawing(GetModuleHandleW(L"client.dll"), &why)) log::writef("model scale is not drawn: %s", why);
                else if (!install_appearance_drawing(GetModuleHandleW(L"client.dll"), &why)) log::writef("bone modifiers are not drawn: %s", why);
                if (!install_material_drawing(GetModuleHandleW(L"engine.dll"), GetModuleHandleW(L"client.dll"), &why))
                    log::writef("per-entity materials unavailable: %s", why);
                if (!install_eye_drawing(&why)) log::writef("eyes do not follow scaled bones: %s", why);
                const ChargenResult cg = install_chargen_client(GetModuleHandleW(L"client.dll"), state->info.build_profile);
                log::writef(cg.installed ? "character creation (screens): %s" : "character creation screens unavailable: %s", cg.reason);
                init_item_classes_client(GetModuleHandleW(L"client.dll")); // new item classes: the client reads their files
                split_client_level_wanted(); // process split, game process: client.dll's level (tried until its interfaces exist)
                install_menus(*state);
            }
        }
    } catch (...) {
        log::write("internal error while installing game events");
    }
}
}
// Loader callbacks for DLLs the engine loads after vampire.dll (in this order).
extern "C" __declspec(dllexport) void __cdecl loaded_studiorender() { later_callback(false); }
extern "C" __declspec(dllexport) void __cdecl loaded_gameui() { later_callback(false); }
extern "C" __declspec(dllexport) void __cdecl loaded_vaudio_miles() { later_callback(false); }
extern "C" __declspec(dllexport) void __cdecl loaded_client() { later_callback(true); }