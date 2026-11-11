$ErrorActionPreference = 'Stop'
$root = Join-Path $PSScriptRoot ('..\build\profile-fixture-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path (Join-Path $root 'Bin'), (Join-Path $root 'Vampire\dlls') | Out-Null
$tool = Join-Path $PSScriptRoot '..\tools\Get-GameProfile.ps1'
$result = & $tool -GameDirectory $root | ConvertFrom-Json
if ($result.matches_experimental_profile -or @($result.files | Where-Object { $_.state -eq 'missing' }).Count -ne 4) { throw 'Missing files not reported correctly.' }
$names = @('Vampire.exe','Bin\engine.dll','Bin\vampire_python21.dll','Vampire\dlls\vampire.dll')
foreach ($name in $names) { [IO.File]::WriteAllText((Join-Path $root $name), 'not a game binary') }
$result = & $tool -GameDirectory $root | ConvertFrom-Json
if ($result.matches_experimental_profile -or @($result.files | Where-Object { $_.state -eq 'different' }).Count -ne 4) { throw 'Different files not reported correctly.' }
Write-Output 'Build profile inventory tests passed'

