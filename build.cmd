@echo off
rem Builds BLSE and runs all offline tests. Usage: build.cmd [notest]
rem Works from any shell: sets up an x86 Visual Studio environment if needed.
setlocal EnableExtensions
cd /d "%~dp0"

call :ensure_x86_cl || exit /b 1
if not exist build mkdir build
if not exist build\obj mkdir build\obj

set "CXX=cl /nologo /std:c++17 /permissive- /utf-8 /W4 /EHsc /MT /O2 /Zi /Iinclude /Isrc /Fobuild\obj\ /Fdbuild\obj\"
set "CORE=src\log.cpp src\build_profile.cpp src\message_bus.cpp src\plugin_manager.cpp src\python_api.cpp src\python_module.cpp src\save_store.cpp src\console.cpp src\console_ui.cpp src\module_check.cpp src\script_loader.cpp src\inline_hook.cpp src\entity_outputs.cpp src\damage.cpp src\stats.cpp src\plugin_guard.cpp src\game_events.cpp src\crash_report.cpp src\dialog.cpp src\game_entities.cpp src\inventory.cpp src\entity_events.cpp src\hud_text.cpp src\menus.cpp src\hud_overlay.cpp src\hud_d3d9.cpp src\disciplines.cpp src\dialog_control.cpp src\input.cpp src\plugin_info.cpp src\saveload.cpp src\patch_registry.cpp src\gameplay_events.cpp src\signature.cpp src\cvars.cpp src\items.cpp src\menu_contents.cpp src\menu_sounds.cpp src\camera_sound.cpp src\game_files.cpp src\ini_files.cpp src\models.cpp src\appearance.cpp src\chargen.cpp src\translations.cpp src\frame_stats.cpp src\json_files.cpp src\entity_data.cpp src\python_strings.cpp src\shared_db.cpp src\npc_ai.cpp src\world.cpp src\mod_paths.cpp src\keyvalues_merge.cpp src\entity_lump.cpp src\mod_files.cpp src\mod_folders.cpp src\mod_files_python.cpp src\dialog_content.cpp src\python_content.cpp src\companions.cpp src\animation.cpp src\anim_events.cpp src\animation_python.cpp src\draw_callbacks.cpp src\model_anims.cpp src\item_classes.cpp src\item_classes_python.cpp src\outfits.cpp src\outfits_python.cpp src\scene_view.cpp src\scene_python.cpp src\fx_manager.cpp src\fx.cpp src\fx_screen.cpp src\fx_python.cpp src\skill_attempts.cpp src\skill_python.cpp src\time_scale.cpp src\game_hud.cpp src\weapon_select.cpp src\dialog_hud.cpp src\subtitle_hud.cpp src\sign_hud.cpp src\barter_hud.cpp src\player_trait.cpp src\screen_backdrop.cpp src\main_menu_press.cpp src\screen_capture.cpp src\split_link.cpp src\split_bridge.cpp src\split_python.cpp src\terminal.cpp src\terminal_python.cpp"

echo == runtime
%CXX% /MP /LD src\runtime.cpp %CORE% /Febuild\blse.vtm /link /INCREMENTAL:NO /PDB:build\blse.pdb /PDBALTPATH:%%_PDB%% /IMPLIB:build\obj\blse.lib >build\obj\runtime.txt || (type build\obj\runtime.txt & exit /b 1)

echo == examples and fixtures
for %%P in (examples\hello_plugin.cpp examples\messaging_plugin.cpp examples\savenotes_plugin.cpp examples\sprint_plugin.cpp tests\reject_plugin.cpp tests\no_entry_plugin.cpp tests\receiver_plugin.cpp tests\sender_plugin.cpp tests\legacy_plugin.cpp tests\info_plugin.cpp tests\save_plugin.cpp tests\command_plugin.cpp tests\python_plugin.cpp tests\damage_plugin.cpp tests\crash_plugin.cpp tests\crash_load_plugin.cpp tests\pyfunc_plugin.cpp tests\inventory_plugin.cpp tests\task_plugin.cpp tests\task_reject_plugin.cpp tests\hook_plugin.cpp tests\draw_plugin.cpp) do (
    %CXX% /LD %%P /Febuild\%%~nP.dll /link /INCREMENTAL:NO /PDBALTPATH:%%_PDB%% /IMPLIB:build\obj\%%~nP.lib >build\obj\%%~nP.txt || (type build\obj\%%~nP.txt & exit /b 1)
)
if not exist build\meta mkdir build\meta
for %%A in ("1 meta_base" "2 aaa_dependent" "3 meta_newer" "4 meta_missing" "5 meta_tooold" "6 meta_chain" "7 meta_bad") do for /f "tokens=1,2" %%M in (%%A) do (
    %CXX:/Fobuild\obj\=/Fobuild\obj\meta_%%M.obj% /LD /DMETA_MODE=%%M tests\meta_plugin.cpp /Febuild\meta\%%N.dll /link /INCREMENTAL:NO /IMPLIB:build\obj\meta_%%M.lib >build\obj\meta_%%M.txt || (type build\obj\meta_%%M.txt & exit /b 1)
)
%CXX:/Fobuild\obj\=/Fobuild\obj\draw_reject.obj% /LD /DDRAW_DECLINE tests\draw_plugin.cpp /Febuild\draw_reject_plugin.dll /link /INCREMENTAL:NO /IMPLIB:build\obj\draw_reject.lib >build\obj\draw_reject.txt || (type build\obj\draw_reject.txt & exit /b 1)
cl /nologo /W4 /MT /Iinclude /Fobuild\obj\ /LD tests\c_plugin.c /Febuild\c_plugin.dll /link /IMPLIB:build\obj\c_plugin.lib >build\obj\c_plugin.txt || (type build\obj\c_plugin.txt & exit /b 1)
if not exist build\plugin-dir mkdir build\plugin-dir
copy /y build\hello_plugin.dll build\plugin-dir\a_hello.dll >nul
copy /y tests\no_entry_plugin.cpp build\plugin-dir\not_a_dll.txt >nul
rem Plugins in two folders, as the loose plugins folder and a mod folder (load_directories).
if not exist build\plugin-mods\loose mkdir build\plugin-mods\loose
if not exist build\plugin-mods\modA mkdir build\plugin-mods\modA
copy /y build\meta\aaa_dependent.dll build\plugin-mods\loose\aaa_dependent.dll >nul
copy /y build\hello_plugin.dll build\plugin-mods\loose\a_hello.dll >nul
copy /y build\hello_plugin.dll build\plugin-mods\modA\a_hello.dll >nul
copy /y build\meta\meta_base.dll build\plugin-mods\modA\meta_base.dll >nul

echo == tests
%CXX% /MP tests\companion_arrivals_test.cpp %CORE:src\companions.cpp=% /Febuild\companion_arrivals_test.exe >build\obj\companion_arrivals_test.txt || (type build\obj\companion_arrivals_test.txt & exit /b 1)
%CXX% /DBLSE_OFFLINE_TESTS /MP tests\unit_tests.cpp %CORE% /Febuild\unit_tests.exe >build\obj\unit_tests.txt || (type build\obj\unit_tests.txt & exit /b 1)
%CXX% tests\runtime_smoke.cpp /Febuild\runtime_smoke.exe >build\obj\runtime_smoke.txt || (type build\obj\runtime_smoke.txt & exit /b 1)
%CXX% /MP src\signature.cpp tests\signature_test.cpp /Febuild\signature_test.exe >nul || exit /b 1
%CXX% /MP src\mod_paths.cpp src\keyvalues_merge.cpp src\entity_lump.cpp src\mod_files.cpp src\mod_folders.cpp src\inline_hook.cpp src\patch_registry.cpp src\module_check.cpp src\log.cpp src\ini_files.cpp src\plugin_info.cpp tests\mod_files_test.cpp /Febuild\mod_files_test.exe >build\obj\mod_files_test.txt || (type build\obj\mod_files_test.txt & exit /b 1)
%CXX% /MP src\address_resolver.cpp src\signature.cpp tests\address_resolver_test.cpp /Febuild\address_resolver_test.exe >nul || exit /b 1
%CXX% /MP src\address_catalog.cpp src\address_resolver.cpp src\signature.cpp tests\address_catalog_test.cpp /Febuild\address_catalog_test.exe >nul || exit /b 1
%CXX% /MP src\fx_manager.cpp tests\fx_test.cpp /Febuild\fx_test.exe >build\obj\fx_test.txt || (type build\obj\fx_test.txt & exit /b 1)
%CXX% /MP src\research_profile.cpp src\address_catalog.cpp src\address_resolver.cpp src\signature.cpp tests\research_profile_test.cpp /Febuild\research_profile_test.exe >nul || exit /b 1

if /i "%~1"=="notest" goto :done
build\companion_arrivals_test.exe || exit /b 1
if exist build\blse rmdir /s /q build\blse
build\unit_tests.exe || exit /b 1
build\runtime_smoke.exe build\blse.vtm || exit /b 1
build\signature_test.exe || exit /b 1
build\mod_files_test.exe || exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\mod_scan_test.ps1 || exit /b 1
build\address_resolver_test.exe || exit /b 1
build\address_catalog_test.exe || exit /b 1
build\research_profile_test.exe || exit /b 1
build\fx_test.exe || exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\game_profile_test.ps1 || exit /b 1
:done
echo == OK: build\blse.vtm
exit /b 0

:ensure_x86_cl
where cl >nul 2>&1 && (cl 2>&1 | findstr /c:"for x86" >nul) && exit /b 0
set "VSINSTALL="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%i"
if not defined VSINSTALL for %%v in (18 2022) do for %%e in (Community Professional Enterprise BuildTools) do if exist "%ProgramFiles%\Microsoft Visual Studio\%%v\%%e\Common7\Tools\VsDevCmd.bat" set "VSINSTALL=%ProgramFiles%\Microsoft Visual Studio\%%v\%%e"
if not defined VSINSTALL (echo error: Visual Studio with C++ x86 tools not found & exit /b 1)
set "VSCMD_SKIP_SENDTELEMETRY=1"
call "%VSINSTALL%\Common7\Tools\VsDevCmd.bat" -arch=x86 -host_arch=x64 >nul 2>&1
cd /d "%~dp0"
where cl >nul 2>&1 || (echo error: VsDevCmd did not provide cl.exe & exit /b 1)
exit /b 0
