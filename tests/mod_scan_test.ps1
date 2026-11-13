$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$fixture = Join-Path $project ('build\scan-fixture-' + [Guid]::NewGuid().ToString('N'))
$mod = Join-Path $fixture 'mods\A\vdata'
$outside = Join-Path $fixture 'outside'
New-Item -ItemType Directory -Path $mod, $outside -Force | Out-Null
Set-Content -LiteralPath (Join-Path $mod 'ordinary.txt') -Value 'ordinary' -Encoding ascii
Set-Content -LiteralPath (Join-Path $outside 'outside.txt') -Value 'outside' -Encoding ascii
$junction = Join-Path $mod 'linked'
$loop = Join-Path $mod 'loop'
try {
    New-Item -ItemType Junction -Path $junction -Target $outside | Out-Null
    # A link back to the mod folder itself: the scan must end (depth limit), not loop.
    New-Item -ItemType Junction -Path $loop -Target (Join-Path $fixture 'mods\A') | Out-Null
    & (Join-Path $project 'build\mod_files_test.exe') --scan-fixture $fixture
    if ($LASTEXITCODE -ne 0) { throw 'Mod scan did not read a linked folder, lost the ordinary file, or looped.' }
    Write-Output 'Mod scan link regression passed'
} finally {
    # Delete the junctions themselves before removing the fixture; never recurse through them.
    foreach ($link in $junction, $loop) { if (Test-Path -LiteralPath $link) { [IO.Directory]::Delete($link) } }
    $resolved = [IO.Path]::GetFullPath($fixture)
    $build = [IO.Path]::GetFullPath((Join-Path $project 'build')) + '\'
    if (-not $resolved.StartsWith($build, [StringComparison]::OrdinalIgnoreCase)) { throw 'Fixture escaped build directory.' }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
