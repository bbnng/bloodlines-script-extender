param([Parameter(Mandatory = $true)][string]$GameDirectory)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath $GameDirectory).Path
$expected = [ordered]@{
    'Vampire.exe' = '80d73e7454241b64c494ded4782b0a5f9d6e2da06856c95dbd1f7a78bc36eaf9'
    'Bin\engine.dll' = '9d00b2c1e5edbad052fb0b514634ba54574666e12d1b408c46ce141d51ed2313'
    'Bin\vampire_python21.dll' = '2ce854ddd5191721f38ccbe6c19988655632c5c9a79fdfef03a4cd8f49b04645'
    'Vampire\dlls\vampire.dll' = 'c546f4de2003624d72f54d03805e0dbe1d8157231adcc62368ff53fe6e48a76f'
}
$allMatch = $true
$files = foreach ($relative in $expected.Keys) {
    $path = Join-Path $root $relative
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        $allMatch = $false
        [pscustomobject]@{ path = $relative; state = 'missing'; sha256 = $null }
        continue
    }
    try {
        $actual = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
        $state = if ($actual -eq $expected[$relative]) { 'match' } else { $allMatch = $false; 'different' }
        [pscustomobject]@{ path = $relative; state = $state; sha256 = $actual }
    } catch {
        $allMatch = $false
        [pscustomobject]@{ path = $relative; state = 'unreadable'; sha256 = $null }
    }
}
[pscustomobject]@{ schema = 1; root = $root; matches_experimental_profile = $allMatch; files = @($files); note = 'Disk hashes do not verify active mod patches, module selection or compatibility.' } | ConvertTo-Json -Depth 4
