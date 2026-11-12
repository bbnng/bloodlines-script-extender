<#
.SYNOPSIS
  Builds BLSE (with all offline tests) and packages a release zip in build\release.

  The package contains only BLSE's own files: the runtime, the plugin SDK (header, example plugins,
  scripts and mod folders as sources) and the public documentation. It installs no mods. No game
  files, test fixtures or development notes.
#>
param([switch]$SkipBuild)
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
Set-Location $project

if (-not $SkipBuild) {
    cmd /c "`"$project\build.cmd`""
    if ($LASTEXITCODE -ne 0) { throw 'build.cmd failed; no release created.' }
}

$version = [regex]::Match((Get-Content src\host_info.h -Raw), 'runtime_version = "([^"]+)"').Groups[1].Value
if (-not $version) { throw 'Could not read the version from src\host_info.h.' }

$name = "BLSE-$version"
$stage = Join-Path $project "build\release\$name"
$zip = Join-Path $project "build\release\$name.zip"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
if (Test-Path $zip) { Remove-Item -Force $zip }

function Put([string]$source, [string]$target) {
    $dest = Join-Path $stage $target
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dest) | Out-Null
    Copy-Item -LiteralPath (Join-Path $project $source) -Destination $dest
}

# Game files: extract the "Bin" folder into the game folder.
Put 'build\blse.vtm' 'Bin\loader\blse.vtm'
New-Item -ItemType Directory -Force -Path (Join-Path $stage 'Bin\loader\blse\mods') | Out-Null
Set-Content -LiteralPath (Join-Path $stage 'Bin\loader\blse\mods\put mod folders here.txt') -Encoding ascii -Value @(
    'Place mod folders here, one folder per mod. A mod folder holds game files (materials, models, sound,',
    'vdata, ...) the game finds as if they were its own, without replacing anything, and what BLSE runs:',
    'Python scripts in <mod>\blse\scripts and plugin DLLs in <mod>\blse\plugins. config\loadorder.txt sets',
    'the order (a later line wins). Delete a folder to remove that mod.',
    'Only install plugins you trust: they run with the same rights as the game.')

# The package installs no mods: the example mods are source in the SDK only (the Companion and
# Sprint mods are released as separate downloads, tools\Make-DemoMods.ps1).
# Example mod folders (whereami, killcount, companion, sprint, blse_sample, guardtalk): SDK examples.
foreach ($file in Get-ChildItem -Recurse -File examples\mods) {
    $relative = $file.FullName.Substring((Resolve-Path examples\mods).Path.Length + 1)
    Put "examples\mods\$relative" "SDK\examples\mods\$relative"
}

# SDK
Put 'include\blse_api.h' 'SDK\include\blse_api.h'
foreach ($example in Get-ChildItem examples\*.cpp) { Put "examples\$($example.Name)" "SDK\examples\$($example.Name)" }
Put 'examples\config\sprint.ini' 'SDK\examples\config\sprint.ini'
Set-Content -LiteralPath (Join-Path $stage 'SDK\README.txt') -Encoding ascii -Value @(
    'BLSE SDK',
    '',
    'include\blse_api.h   The whole native plugin API (one header, C and C++).',
    'examples\*.cpp       Small native plugins. Build one from an x86 Visual Studio command prompt:',
    '                       cl /nologo /EHsc /LD /MT /Iinclude examples\hello_plugin.cpp /Fehello.dll',
    '                     and put the DLL in Bin\loader\blse\mods\<your mod>\blse\plugins.',
    'examples\mods\       Mod folders (copy one to Bin\loader\blse\mods). whereami, killcount, companion',
    '                     and sprint: Python mods (blse\scripts). blse_sample: a new file, a merge, a map',
    '                     entity patch, a BLSE script and a game Python module. guardtalk: a',
    '                     conversation, a reply in an existing one and a journal quest.',
    'examples\config\     The settings file of sprint (Bin\loader\blse\config\sprint.ini), with comments.',
    '',
    'Documentation is in the docs folder of this package: docs\README.md is the index.')

# Documentation: the public pages only (the index, installing, start here, where mod files go, the
# Python and plugin references).
# Nothing else from docs/ is shipped.
Put 'README.md' 'README.md'
Put 'LICENSE' 'LICENSE'   # the name README.md links to
Put 'docs\README.md' 'docs\README.md'
Put 'docs\installing.md' 'docs\installing.md'
Put 'docs\start-here.md' 'docs\start-here.md'       # linked from README.md and the Python pages
Put 'docs\features.md' 'docs\features.md'           # linked from README.md and docs\README.md
Put 'docs\mod-structure.md' 'docs\mod-structure.md' # linked from installing.md and the Python pages
foreach ($folder in 'python', 'plugins') {
    foreach ($doc in Get-ChildItem "docs\$folder" -Filter *.md) { Put "docs\$folder\$($doc.Name)" "docs\$folder\$($doc.Name)" }
}

Set-Content -LiteralPath (Join-Path $stage 'INSTALL.txt') -Encoding ascii -Value @(
    "Bloodlines Script Extender (BLSE) $version (beta)",
    '',
    'Requirements: Vampire: The Masquerade - Bloodlines with the Unofficial Patch (it provides the',
    'Bin\loader plugin loader that BLSE uses).',
    '',
    'Install',
    '  Copy the "Bin" folder from this package into your game folder (the folder that contains',
    '  Vampire.exe), merging it with the existing Bin folder. This adds:',
    '    Bin\loader\blse.vtm             the BLSE runtime',
    '    Bin\loader\blse\mods\           folder for mods: one folder per mod',
    '',
    'Check',
    '  Start the game, open the console (~) and type: blse',
    '  BLSE writes a log to Bin\loader\blse\blse.log',
    '',
    'Uninstall',
    '  Delete Bin\loader\blse.vtm and the Bin\loader\blse folder.',
    '',
    'Beta: BLSE is stable in normal use. Its API only grows: later versions keep mods and plugins working.',
    '',
    'For mod authors: see docs\README.md and the SDK folder. BLSE is released under the MIT license (the LICENSE file).')

# Zip entries with "/" (Compress-Archive in Windows PowerShell 5.1 writes "\", which mod managers
# and other unzip tools may take as part of a file name).
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$archive = [IO.Compression.ZipFile]::Open($zip, 'Create')
try {
    foreach ($file in Get-ChildItem -Recurse -File $stage | Sort-Object FullName) {
        $entry = $file.FullName.Substring($stage.Length + 1).Replace([char]92, '/')
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $entry, 'Optimal')
    }
} finally { $archive.Dispose() }
Write-Output "Release: $zip"
Get-ChildItem -Recurse -File $stage | ForEach-Object { $_.FullName.Substring($stage.Length + 1) }
