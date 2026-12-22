param(
    [string]$Compiler = 'x86_64-w64-mingw32-clang',
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '../dist')
)

$ErrorActionPreference = 'Stop'
$manifest = Join-Path $PSScriptRoot 'EnhancedBlood.hearth.ini'
$versionLine = Get-Content -LiteralPath $manifest | Where-Object { $_ -match '^Version=' }
if ($versionLine -notmatch '^Version=(\d+\.\d+\.\d+)$') {
    throw 'The mod manifest must contain a semantic version.'
}
$version = $Matches[1]
$packageRoot = Join-Path $OutputDirectory "EnhancedBlood-$version"
$mods = Join-Path $packageRoot 'HearthLoader/Mods'
New-Item -ItemType Directory -Path $mods -Force | Out-Null

$destination = Join-Path $mods 'EnhancedBlood.dll'
& $Compiler -std=c11 -O2 -Wall -Wextra -Werror -shared -o $destination `
    (Join-Path $PSScriptRoot 'EnhancedBlood.c') `
    (Join-Path $PSScriptRoot 'surface_decals.c') `
    (Join-Path $PSScriptRoot 'stain_textures.c') `
    -lopengl32 -lgdi32
if ($LASTEXITCODE -ne 0) { throw "Compilation failed: $LASTEXITCODE" }

Copy-Item -LiteralPath $manifest -Destination $mods -Force
Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../LICENSE'),
    (Join-Path $PSScriptRoot 'Hearth-SDK-LICENSE.txt') -Destination $packageRoot -Force

$archive = Join-Path $OutputDirectory "EnhancedBlood-$version.zip"
Compress-Archive -LiteralPath (Join-Path $packageRoot 'HearthLoader'),
    (Join-Path $packageRoot 'LICENSE'),
    (Join-Path $packageRoot 'Hearth-SDK-LICENSE.txt') -DestinationPath $archive -Force
Write-Output "Release package: $archive"
