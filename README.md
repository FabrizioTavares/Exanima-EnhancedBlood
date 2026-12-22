# EnhancedBlood for Exanima

EnhancedBlood adds persistent combat blood stains, extended blood spray and optional visual bleeding to Exanima. It follows the game's original blood particles and places decals where they collide with the environment. Blood can accumulate on floors, walls, doors and furniture, and stains on movable surfaces follow their movement and rotation.

The mod reads the game's original textures directly from its resources and applies blood-red pigment to ten isolated stain patterns. All additional bleeding and decal effects are cosmetic. Damage, health, stamina and combat balance are unaffected.

## Main features

- Omnidirectional surface collisions and mesh-local decal attachment.
- Triplanar texture projection, with seven individual blood patterns and three selected red spill patterns.
- Native gloss and tangent-space normal maps for wet-looking, view-dependent shading over the game's existing lighting.
- Random rotation, mirroring, uniform and non-uniform scale, and adjustable alpha erosion and softness.
- Optional value-noise UV distortion and blending of two distinct stain textures.
- Independent decal count and lifetime controls, including unlimited options.
- Extended spray lifetime and optional injury-dependent bleeding with configurable emission curves.
- Dedicated decal shader, event-driven appearance selection and spatial indexing.

See [CHANGELOG.md](CHANGELOG.md) for changes since the previous public release (v0.6.1).

## Settings

Open the Hearth Loader settings menu (F10 by default) and select **Enhanced Blood**.

### Stains

| Setting | Range or behavior | Default |
| --- | --- | --- |
| Enhanced Blood | Enable the mod | On |
| Particle sampling (%) | 10–100% of blood particles tested for surface contact | 50% |
| Maximum decals | -1 removes the count limit; 0 prevents new stains; up to 5,000 | 1,000 |
| Decal lifetime (seconds) | 1–600; -1 disables fading and expiry | 180 s |
| Stain size (%) | 50–180% of the base radius | 100% |
| Extra stain atlas (%) | 0–100% chance of selecting one of the additional red spill patterns | 35% |

The count and lifetime limits operate independently. Stains fade during the final 40% of their lifetime when it is enabled. With both limits set to -1, stains may remain throughout the current level within available system and graphics memory.

### Blood spray

| Setting | Range or behavior | Default |
| --- | --- | --- |
| Extended spray lifetime | Gives native particles more time to reach surfaces | On |
| Lifetime multiplier | 1x–5x the original lifetime of approximately 0.75 s | 3x |

### Bleeding

When enabled, characters emit additional droplets after an injury that produces native blood spray. The visual effect follows the wound, and more severe red-health damage increases its duration.

| Setting | Range or behavior | Default |
| --- | --- | --- |
| Visual bleeding | Additional droplets from active wounds | Off |
| Emission curve | Constant, Linear, Quadratic, Exponential, Smooth | Quadratic |
| Bleeding duration | 0.5x, 0.75x, 1x, 1.5x, 2x | 1x |
| Bleeding intensity (%) | 50–200% | 100% |

Constant maintains a steady emission rate. Linear gradually decreases the rate, while Quadratic and Exponential concentrate more droplets near the beginning of the effect. Smooth provides a gradual transition.

### Stain appearance

| Setting | Range or behavior | Default |
| --- | --- | --- |
| Stain size variation (%) | 0–50% random reduction from the configured size | 10% |
| Stain blur (%) | 0–100% softness using hardware mipmap filtering | 0% |
| Gloss strength (%) | 0–200% strength of the native gloss map contribution | 100% |
| Normal strength (%) | 0–200% strength of the native normal map contribution | 100% |
| Random mirroring | Random horizontal and vertical mirroring | On |
| Non-uniform scale (%) | 0–50% independent reduction along each UV axis | 10% |
| Alpha erosion (%) | 0–100% erosion of low-coverage details | 0% |
| UV distortion | Smooth value-noise deformation | Off |
| UV distortion strength (%) | 0–100% deformation strength | 35% |
| Texture blending | Combine two distinct stain patterns | Off |
| Texture blend amount (%) | 0–100% secondary-pattern strength | 50% |

A stain size of 100% with a size variation of 10% produces sizes from 90% to 100%. Non-uniform scale is applied independently to each axis and combines with the uniform variation. Rotation, mirroring, layer selection and scale are determined at impact, so changes to those settings affect new stains. Blur, gloss, normal, erosion, UV distortion and blending also affect existing stains.

UV distortion applies a consistent warped coordinate to the coverage, gloss and normal channels of each texture. Texture blending and UV distortion are independent optional GPU effects, both disabled by default.

## Requirements

- Exanima 0.9.5.2g (64-bit), executable fingerprint EX-00602000-F12F27F3.
- [Hearth Loader](https://github.com/cmfyanon12/Hearth_Loader) with the supported hook and settings APIs. Tested with version 0.9.33.
- A graphics driver supporting OpenGL 4.3 or the required shader storage buffer and explicit attribute location extensions.

## Installation and updating

1. Download the compiled package from [GitHub Releases](https://github.com/FabrizioTavares/Exanima-EnhancedBlood/releases).
2. Install Hearth Loader and close Exanima.
3. Extract the archive.
4. Copy `EnhancedBlood.dll` and `EnhancedBlood.hearth.ini` from `HearthLoader/Mods` into the equivalent folder in your Exanima installation.
5. Launch Exanima and open Hearth Loader's settings menu (F10 by default).

To update, replace both mod files while the game is closed. Existing EnhancedBlood settings are retained.

## Compatibility and performance

EnhancedBlood has been tested with Enhanced Graphics Settings and Hearth First Person loaded under Hearth Loader. Other mods that change particle, collision or graphics hooks may affect compatibility.

The dedicated decal shader is compiled during startup and reused. An additional render pass is submitted only for stained surfaces. Textures are isolated into hardware-filtered array layers, and appearance choices and spatial data are updated on events. Shader traversal is bounds-checked and limited to 256 recent candidates in exceptionally dense spatial buckets. Older decals remain stored but may be omitted from those buckets until density decreases.

The default settings balance combat effects and rendering work. Enabling bleeding, increasing sampling, enabling optional GPU effects or allowing unlimited decals can increase CPU, GPU and memory usage. Stains are cleared when changing levels or disabling the mod.

## Building from source

The C sources, Hearth SDK headers, manifest and build script are in `src/`. Build with PowerShell and a Windows x64 Clang/LLVM-MinGW toolchain.

```powershell
.\src\build.ps1 -Compiler x86_64-w64-mingw32-clang
```

The script generates a compiled release ZIP in `dist/` containing the DLL, manifest and applicable license files. The game textures are read from the installed game and are not distributed with the mod.

## Uninstallation

Close Exanima and remove `EnhancedBlood.dll` and `EnhancedBlood.hearth.ini` from `HearthLoader/Mods`.

## Credits

Fabrizio (design, testing and development), Bare Mettle Entertainment (Exanima and its original assets), and cmfyanon12 and contributors (Hearth Loader).
