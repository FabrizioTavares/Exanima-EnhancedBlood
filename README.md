# Exanima-EnhancedBlood

## Main features

- Blood droplets create decals when they contact world surfaces or physical objects.
- Omnidirectional collision support for floors, walls and movable objects.
- Triplanar texture projection helps avoid stretched stains on steep or vertical surfaces.
- Native blood texture variations, with randomized rotation, scale, mirroring, shape and intensity.
- Additional selected stain patterns from the game's original stain atlas.
- Independent controls for decal count and lifetime, including unlimited options.
- Extended blood spray particle lifetime.
- Optional, injury-dependent visual bleeding with adjustable emission curves, duration and intensity.
- Dedicated decal shader and spatial indexing for efficient rendering.

All additional bleeding and decal effects are cosmetic. Damage, health, stamina and combat balance are unaffected.

## Main settings

### Stains

- **Enhanced Blood** — Enables the mod's blood effects. Enabled by default.
- **Particle Sampling (%)** — Percentage of blood particles tested for surface collisions. Range: 10–100%. Default: 50%.
- **Maximum Decals** — Maximum number of active blood stains. Range: -1 to 5,000. Default: 1,000. Set to -1 to remove the count limit, or 0 to prevent new stains.
- **Decal Lifetime (seconds)** — Duration before a stain fades and is removed. Range: 1–600 seconds, or -1 for unlimited lifetime. Default: 180 seconds. Stains fade during the final 40% of their lifetime.
- **Stain Size (%)** — Adjusts the size of blood stains. Range: 50–180%. Default: 100%.
- **Extra Stain Atlas (%)** — Chance of using selected irregular patterns from the game's additional stain atlas. Range: 0–100%. Default: 35%.

The decal count and lifetime settings operate independently. With both set to -1, stains can remain throughout the current level, within the available system and graphics memory.

### Blood Spray

- **Extended Spray Lifetime** — Gives native blood particles more time to reach surfaces. Enabled by default.
- **Lifetime Multiplier** — Multiplies the original particle lifetime of approximately 0.75 seconds by 1x to 5x. Default: 3x (approximately 2.25 seconds).

### Bleeding

When enabled, characters continue emitting blood droplets after an injury that produces the original blood spray. The visual effect follows the wound, and more severe red-health damage increases its duration.

- **Visual Bleeding** — Enables additional droplets from active wounds. Disabled by default.
- **Emission Curve** — Controls how the bleeding rate changes over time. Default: Quadratic.
- **Bleeding Duration** — Adjusts injury-dependent bleeding duration. Options: 0.5x, 0.75x, 1x, 1.5x and 2x. Default: 1x.
- **Bleeding Intensity (%)** — Controls the number of additional droplets emitted by each wound. Range: 50–200%. Default: 100%.

#### Available emission curves

- **Constant** — A steady rate throughout the bleeding effect.
- **Linear** — Gradually decreases the emission rate.
- **Quadratic** — Produces most droplets early, then progressively slows down.
- **Exponential** — A more rapid initial decline.
- **Smooth** — Smoothly reduces the bleeding rate over time.

## Requirements

- Exanima 0.9.5.2g (64-bit), supported executable fingerprint EX-00602000-F12F27F3.
- [Hearth Loader](https://github.com/cmfyanon12/Hearth_Loader) with the supported hook and settings APIs. Tested with version 0.9.33.
- A graphics driver supporting OpenGL 4.3 or the required shader storage buffer and explicit attribute location extensions.

## Installation

1. Install Hearth Loader and close Exanima.
2. Extract the EnhancedBlood archive.
3. Copy EnhancedBlood.dll and EnhancedBlood.hearth.ini from **HearthLoader/Mods** to the equivalent folder in your Exanima installation.
4. Launch Exanima and open Hearth Loader's settings menu (F10 by default).
5. Select Enhanced Blood and configure the effects to your preference.

## Updating

Close the game, replace the DLL and .hearth.ini manifest with the files from the new version, and restart. Existing EnhancedBlood preferences are retained.

## Compatibility and performance

The mod is experimental. Default settings balance the accumulation of blood with rendering and physics work. Enabling visual bleeding, increasing particle sampling or allowing unlimited decals can increase CPU, GPU and memory usage, especially during prolonged combat.

Blood stains remain associated with the current level and surface. They are cleared when changing levels or disabling the mod.
