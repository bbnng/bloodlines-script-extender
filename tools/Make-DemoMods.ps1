<#
.SYNOPSIS
  Packages the two demo mods released as separate downloads: Sprint (the native plugin) and
  Companion (the Python script), each as one mod folder in Bin\loader\blse\mods.

  Builds nothing: run build.cmd (or Make-Release.ps1) first, for build\sprint_plugin.dll.
  Output: build\release\BLSE-Sprint-<version>.zip and BLSE-Companion-<version>.zip.
#>
param([string]$SprintVersion = '1.1.0', [string]$CompanionVersion = '1.1.1', [string]$RequiresBlse = '0.6.1')
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
Set-Location $project
if (-not (Test-Path build\sprint_plugin.dll)) { throw 'build\sprint_plugin.dll is missing: run build.cmd first.' }
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

function New-Package([string]$name, [scriptblock]$fill) {
    $stage = Join-Path $project "build\release\$name"
    $zip = "$stage.zip"
    if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
    if (Test-Path $zip) { Remove-Item -Force $zip }
    New-Item -ItemType Directory -Force -Path $stage | Out-Null
    & $fill $stage
    # Zip entries with "/" (see Make-Release.ps1).
    $archive = [IO.Compression.ZipFile]::Open($zip, 'Create')
    try {
        foreach ($file in Get-ChildItem -Recurse -File $stage | Sort-Object FullName) {
            $entry = $file.FullName.Substring($stage.Length + 1).Replace([char]92, '/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $entry, 'Optimal')
        }
    } finally { $archive.Dispose() }
    Write-Output "Package: $zip"
    Get-ChildItem -Recurse -File $stage | ForEach-Object { '  ' + $_.FullName.Substring($stage.Length + 1) }
}

function Put([string]$stage, [string]$source, [string]$target) {
    $dest = Join-Path $stage $target
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dest) | Out-Null
    Copy-Item -LiteralPath (Join-Path $project $source) -Destination $dest
}

function Write-Text([string]$stage, [string]$target, [string[]]$lines) {
    $dest = Join-Path $stage $target
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dest) | Out-Null
    Set-Content -LiteralPath $dest -Encoding ascii -Value $lines
}

function Mod-Ini([string]$title, [string]$version, [string]$description) {
    @('; Tells BLSE and players what this mod folder is.', '[mod]', "name = $title", "version = $version",
      'author = BLSE', "description = $description", "requires_blse = $RequiresBlse")
}

New-Package "BLSE-Sprint-$SprintVersion" {
    param($stage)
    $mod = 'Bin\loader\blse\mods\sprint'
    Put $stage 'build\sprint_plugin.dll' "$mod\blse\plugins\sprint.dll"
    Write-Text $stage "$mod\mod.ini" (Mod-Ini 'Sprint' $SprintVersion 'Hold a key while running forward to sprint, with stamina.')
    Put $stage 'examples\sprint_plugin.cpp' 'Source\sprint_plugin.cpp'
    Put $stage 'examples\mods\sprint\blse\scripts\sprint.py' 'Source\python\sprint.py'
    Put $stage 'examples\mods\sprint\sprint.ini' 'Source\sprint.ini'
    Write-Text $stage 'README.txt' @(
        "Sprint for BLSE $SprintVersion",
        '',
        'Hold Alt while running forward to sprint. Stamina runs out after a few seconds and refills when',
        'you stop; a small bar above the HUD shows it while it is not full.',
        '',
        "Requires: the Bloodlines Script Extender (BLSE) $RequiresBlse or newer.",
        '',
        'Install: copy the "Bin" folder into your game folder (the one with Vampire.exe), merging it with',
        'the existing Bin folder. The mod is the folder Bin\loader\blse\mods\sprint. Uninstall: delete',
        'that folder.',
        'Upgrading from 1.0.0: delete Bin\loader\blse\plugins\sprint.dll (the old place). BLSE loads',
        'only the mod folder''s copy and logs the old one as not loaded, but it is no longer needed.',
        '',
        'Settings: Bin\loader\blse\mods\sprint\sprint.ini (key, speed, stamina), made with the defaults at the',
        'first start; Source\sprint.ini explains each setting. After editing it, type "sprint reload"',
        'in the console. Console: "sprint" shows the settings, "sprint on|off" switches it,',
        '"sprint_key <key>" sets the key.',
        '',
        'Source: Source\sprint_plugin.cpp is the plugin (build it as a 32-bit DLL with the BLSE SDK''s',
        'blse_api.h). Source\python\sprint.py is the same mod as a Python script: to use it instead,',
        'put it in the mod folder as blse\scripts\sprint.py and delete blse\plugins\sprint.dll (not both:',
        'they share the console commands and settings file).')
}

New-Package "BLSE-Companion-$CompanionVersion" {
    param($stage)
    $mod = 'Bin\loader\blse\mods\companion'
    Put $stage 'examples\mods\companion\blse\scripts\companion.py' "$mod\blse\scripts\companion.py"
    Write-Text $stage "$mod\mod.ini" (Mod-Ini 'Companion' $CompanionVersion 'NPCs that follow you through level changes and fight beside you.')
    Write-Text $stage 'README.txt' @(
        "Companion for BLSE $CompanionVersion",
        '',
        'NPCs that follow you through level changes and fight beside you.',
        '',
        "Requires: the Bloodlines Script Extender (BLSE) $RequiresBlse or newer.",
        '',
        'Install: copy the "Bin" folder into your game folder (the one with Vampire.exe), merging it with',
        'the existing Bin folder. The mod is the folder Bin\loader\blse\mods\companion. Uninstall: delete',
        'that folder.',
        'Upgrading from 1.0.0: delete Bin\loader\blse\scripts\companion.py (the old place), or the',
        'script runs twice.',
        '',
        'Console commands:',
        '  companion_spawn [weapon]   a fighting companion next to you (default weapon: item_w_glock_17c)',
        '  companion_hire             the nearest NPC becomes a companion',
        '  companion_dismiss          the nearest companion stops being one',
        '  companion_list             lists your companions',
        '  companion_stay / companion_come   the nearest companion waits here / follows again',
        '',
        'Companions fight whoever attacks you or them and whomever you attack, never hurt you, and are',
        'kept in your save games.',
        '',
        'Source: the mod is the Python script itself, blse\scripts\companion.py in the mod folder (Python',
        '2.1, the game''s interpreter); its comments explain how it works.')
}
