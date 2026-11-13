<#
.SYNOPSIS
  Uploads the release zips to the GitLab package registry (generic package "blse", version = BLSE's).

  Uploads build\release\BLSE-<version>.zip and the newest BLSE-Sprint-*.zip and BLSE-Companion-*.zip
  (made by Make-Release.ps1 and Make-DemoMods.ps1), then downloads each one back and compares it.
  Needs glab, logged in to gitlab.com with access to the project. An existing file of the same name
  in the same version is replaced by GitLab's newer upload (the registry keeps both; the newest is served).

  .\tools\Publish-Packages.ps1                 # the current version's zips
  .\tools\Publish-Packages.ps1 -WhatIf         # only shows what would be uploaded
#>
[CmdletBinding(SupportsShouldProcess)]
param([string]$Project = 'bigbannng/bloodlines-script-extender', [string]$Package = 'blse')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$version = [regex]::Match((Get-Content src\host_info.h -Raw), 'runtime_version = "([^"]+)"').Groups[1].Value
if (-not $version) { throw 'Could not read the version from src\host_info.h.' }
if (-not (Get-Command glab -ErrorAction SilentlyContinue)) { throw 'glab is not installed (https://gitlab.com/gitlab-org/cli).' }

$release = Join-Path $root 'build\release'
$files = @(Join-Path $release "BLSE-$version.zip")
foreach ($pattern in 'BLSE-Sprint-*.zip', 'BLSE-Companion-*.zip') {
    $newest = Get-ChildItem $release -Filter $pattern -File -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($newest) { $files += $newest.FullName }
}
foreach ($f in $files) { if (-not (Test-Path -LiteralPath $f)) { throw "Missing ${f}: run tools\Make-Release.ps1 (and tools\Make-DemoMods.ps1) first." } }

$id = [uri]::EscapeDataString($Project)
$check = Join-Path ([IO.Path]::GetTempPath()) ("blse-publish-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $check | Out-Null
try {
    foreach ($f in $files) {
        $name = Split-Path -Leaf $f
        $url = "projects/$id/packages/generic/$Package/$version/$name"
        if (-not $PSCmdlet.ShouldProcess("$Package $version", "upload $name")) { continue }
        $answer = glab api --method PUT $url --input $f -H 'Content-Type: application/octet-stream'
        if ($LASTEXITCODE -ne 0) { throw "Upload of $name failed: $answer" }
        $back = Join-Path $check $name
        cmd /c "glab api `"$url`" > `"$back`""
        if ($LASTEXITCODE -ne 0) { throw "Could not download $name back to check it." }
        if ((Get-FileHash $f).Hash -ne (Get-FileHash $back).Hash) { throw "$name on GitLab differs from the local file." }
        Write-Output "$name uploaded and checked ($((Get-Item $f).Length) bytes)"
    }
} finally {
    Remove-Item -LiteralPath $check -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Output "Package registry: https://gitlab.com/$Project/-/packages (package $Package, version $version)"
