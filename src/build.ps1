param([string]$Compiler = 'x86_64-w64-mingw32-clang')
$ErrorActionPreference = 'Stop'
$destination = Join-Path $PSScriptRoot '../HearthLoader/Mods/EnhancedBlood.dll'
& $Compiler -std=c11 -O2 -Wall -Wextra -Werror -shared -o $destination (Join-Path $PSScriptRoot 'EnhancedBlood.c') (Join-Path $PSScriptRoot 'surface_decals.c') (Join-Path $PSScriptRoot 'stain_textures.c') -lopengl32 -lgdi32
if ($LASTEXITCODE -ne 0) { throw "Compilation failed: $LASTEXITCODE" }
